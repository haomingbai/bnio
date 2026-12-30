// bnio SSL/TLS echo, stream, and full-duplex benchmark server.
// Uses zero-per-I/O-allocation inline op_slot<T> state machines with
// lock-free completion trampolines so synchronous and cross-worker completions
// never recurse or race.

#include <bnio/bnio.h>
#include <bnio/ssl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>
#include <atomic>
#include <bexec/bexec.hpp>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "certs.h"

#if !defined(SOCK_CLOEXEC)
#define SOCK_CLOEXEC 0
#endif

using namespace bnio;

namespace {

constexpr std::uint16_t k_default_port = 8094;
constexpr int k_backlog = 512;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 1024;
constexpr std::size_t k_default_chunk_size = 4096;
constexpr std::size_t k_min_chunk_size = 64;
constexpr std::size_t k_max_chunk_size = 1048576;

enum class bench_mode {
  echo,
  stream,
  duplex,
};

std::atomic<io_context*> g_stop_ctx{nullptr};

void handle_stop_signal(int) noexcept {
  if (auto* ctx = g_stop_ctx.load(std::memory_order_relaxed)) {
    ctx->request_stop();
  }
}

[[nodiscard]] unsigned long parse_ulong(char** argv, int argc, int index,
                                        unsigned long fallback) {
  if (argc <= index) {
    return fallback;
  }
  char* end = nullptr;
  const unsigned long value = std::strtoul(argv[index], &end, 10);
  if (end == argv[index] || *end != '\0' || value == 0) {
    return fallback;
  }
  return value;
}

[[nodiscard]] std::uint16_t parse_port(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_port);
  if (value > 65535UL) {
    return k_default_port;
  }
  return static_cast<std::uint16_t>(value);
}

[[nodiscard]] unsigned parse_workers(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_workers);
  return static_cast<unsigned>(std::min(value, k_max_workers));
}

[[nodiscard]] std::size_t parse_chunk_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_chunk_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_chunk_size,
                    k_max_chunk_size);
}

[[nodiscard]] bool parse_mode(char** argv, int argc, int index,
                              bench_mode& out) {
  if (argc <= index) {
    out = bench_mode::echo;
    return true;
  }
  const std::string_view arg(argv[index]);
  if (arg == "echo") {
    out = bench_mode::echo;
    return true;
  }
  if (arg == "stream") {
    out = bench_mode::stream;
    return true;
  }
  if (arg == "duplex") {
    out = bench_mode::duplex;
    return true;
  }
  return false;
}

[[nodiscard]] std::string_view mode_name(bench_mode mode) noexcept {
  switch (mode) {
    case bench_mode::echo:
      return "echo";
    case bench_mode::stream:
      return "stream";
    case bench_mode::duplex:
      return "duplex";
  }
  return "echo";
}

void set_tcp_nodelay(int fd) noexcept {
  int one = 1;
  (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

template <class T>
class op_slot {
 public:
  op_slot() noexcept {}
  ~op_slot() noexcept { reset(); }

  op_slot(const op_slot&) = delete;
  op_slot& operator=(const op_slot&) = delete;

  template <class Factory>
  T& emplace_with(Factory&& factory) noexcept(
      noexcept(std::forward<Factory>(factory)())) {
    reset();
    ::new (static_cast<void*>(&storage_.value))
        T(std::forward<Factory>(factory)());
    engaged_ = true;
    return storage_.value;
  }

  void reset() noexcept {
    if (engaged_) {
      engaged_ = false;
      storage_.value.~T();
    }
  }

  [[nodiscard]] T& get() noexcept { return storage_.value; }

 private:
  union storage_t {
    storage_t() noexcept {}
    ~storage_t() noexcept {}
    T value;
  } storage_;
  bool engaged_ = false;
};

class ssl_session {
 public:
  using scheduler_type = io_context::post_scheduler;

  ssl_session(scheduler_type scheduler, tcp::socket socket,
              ssl::context& ssl_ctx, bench_mode mode, std::size_t chunk_size)
      : scheduler_(scheduler),
        stream_(std::move(socket), ssl_ctx),
        mode_(mode),
        read_buf_(chunk_size),
        write_buf_(mode == bench_mode::duplex ? chunk_size : 0, 's') {}

  ~ssl_session() noexcept {
    handshake_op_.reset();
    read_op_.reset();
    write_op_.reset();
    (void)stream_.lowest_layer().close();
  }

  void start() noexcept {
    if (mode_ == bench_mode::echo || mode_ == bench_mode::duplex) {
      set_tcp_nodelay(stream_.lowest_layer().native_handle());
    }
    handshake_op_.emplace_with([this] {
      return bexec::connect(
          stream_.async_handshake(scheduler_, ssl::handshake_type::server),
          handshake_receiver{this});
    });
    bexec::start(handshake_op_.get());
  }

 private:
  static constexpr int k_idle = 0;
  static constexpr int k_driving = 1;
  static constexpr int k_ready = 2;

  enum class seq_step {
    read,
    write,
    close,
  };

  struct handshake_receiver {
    ssl_session* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec) noexcept {
      auto* s = self;
      s->on_handshake(ec);
    }

    void set_stopped() noexcept {
      auto* s = self;
      delete s;
    }
  };

  struct read_receiver {
    ssl_session* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      auto* s = self;
      s->on_read(ec, n);
    }

    void set_stopped() noexcept {
      auto* s = self;
      s->on_read(std::make_error_code(std::errc::operation_canceled), 0);
    }
  };

  struct write_receiver {
    ssl_session* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      auto* s = self;
      s->on_write(ec, n);
    }

    void set_stopped() noexcept {
      auto* s = self;
      s->on_write(std::make_error_code(std::errc::operation_canceled), 0);
    }
  };

  using handshake_op_t = decltype(bexec::connect(
      std::declval<ssl::stream<>&>().async_handshake(
          std::declval<scheduler_type>(), ssl::handshake_type::server),
      std::declval<handshake_receiver>()));

  using read_op_t = decltype(bexec::connect(
      std::declval<ssl::stream<>&>().async_read_some(
          std::declval<scheduler_type>(), std::declval<mutable_buffer>(), 0),
      std::declval<read_receiver>()));

  using write_op_t = decltype(bexec::connect(
      std::declval<ssl::stream<>&>().async_write(
          std::declval<scheduler_type>(), std::declval<const_buffer>(), 0),
      std::declval<write_receiver>()));

  void on_handshake(std::error_code ec) noexcept {
    if (ec) {
      delete this;
      return;
    }

    if (mode_ == bench_mode::duplex) {
      active_ops_.store(2, std::memory_order_relaxed);
      drive_duplex_read();
      drive_duplex_write();
      return;
    }

    seq_next_ = seq_step::read;
    drive_seq();
  }

  void on_read(std::error_code ec, std::size_t n) noexcept {
    if (mode_ == bench_mode::duplex) {
      read_done_ = (ec || n == 0 || closing_.load(std::memory_order_acquire));
      if (read_state_.exchange(k_ready, std::memory_order_acq_rel) == k_idle) {
        if (read_done_) {
          finish_duplex_read();
        } else {
          drive_duplex_read();
        }
      }
      return;
    }

    if (ec || n == 0) {
      seq_next_ = seq_step::close;
    } else if (mode_ == bench_mode::stream) {
      seq_next_ = seq_step::read;
    } else {
      pending_write_ = n;
      seq_next_ = seq_step::write;
    }
    if (seq_state_.exchange(k_ready, std::memory_order_acq_rel) == k_idle) {
      drive_seq();
    }
  }

  void on_write(std::error_code ec, std::size_t n) noexcept {
    if (mode_ == bench_mode::duplex) {
      write_done_ = (ec || n != write_buf_.size() ||
                     closing_.load(std::memory_order_acquire));
      if (write_state_.exchange(k_ready, std::memory_order_acq_rel) == k_idle) {
        if (write_done_) {
          finish_duplex_write();
        } else {
          drive_duplex_write();
        }
      }
      return;
    }

    if (ec || n != pending_write_) {
      seq_next_ = seq_step::close;
    } else {
      seq_next_ = seq_step::read;
    }
    if (seq_state_.exchange(k_ready, std::memory_order_acq_rel) == k_idle) {
      drive_seq();
    }
  }

  void drive_seq() noexcept {
    while (true) {
      const seq_step step = seq_next_;
      if (step == seq_step::close) {
        delete this;
        return;
      }
      seq_state_.store(k_driving, std::memory_order_release);
      if (step == seq_step::read) {
        write_op_.reset();
        read_op_.emplace_with([this] {
          return bexec::connect(
              stream_.async_read_some(scheduler_, buffer(read_buf_), 0),
              read_receiver{this});
        });
        bexec::start(read_op_.get());
      } else {
        read_op_.reset();
        write_op_.emplace_with([this] {
          return bexec::connect(
              stream_.async_write(
                  scheduler_, const_buffer(read_buf_.data(), pending_write_),
                  0),
              write_receiver{this});
        });
        bexec::start(write_op_.get());
      }

      int expected = k_driving;
      if (seq_state_.compare_exchange_strong(expected, k_idle,
                                             std::memory_order_acq_rel)) {
        return;
      }
    }
  }

  void request_close() noexcept {
    if (!closing_.exchange(true, std::memory_order_acq_rel)) {
      const int fd = stream_.lowest_layer().native_handle();
      if (fd >= 0) {
        (void)::shutdown(fd, SHUT_RDWR);
      }
    }
  }

  void drive_duplex_read() noexcept {
    while (true) {
      if (closing_.load(std::memory_order_acquire)) {
        finish_duplex_read();
        return;
      }
      read_state_.store(k_driving, std::memory_order_release);
      read_op_.emplace_with([this] {
        return bexec::connect(
            stream_.async_read_some(scheduler_, buffer(read_buf_), 0),
            read_receiver{this});
      });
      bexec::start(read_op_.get());

      int expected = k_driving;
      if (read_state_.compare_exchange_strong(expected, k_idle,
                                              std::memory_order_acq_rel)) {
        return;
      }
      if (read_done_) {
        finish_duplex_read();
        return;
      }
    }
  }

  void drive_duplex_write() noexcept {
    while (true) {
      if (closing_.load(std::memory_order_acquire)) {
        finish_duplex_write();
        return;
      }
      write_state_.store(k_driving, std::memory_order_release);
      write_op_.emplace_with([this] {
        return bexec::connect(
            stream_.async_write(
                scheduler_, const_buffer(write_buf_.data(), write_buf_.size()),
                0),
            write_receiver{this});
      });
      bexec::start(write_op_.get());

      int expected = k_driving;
      if (write_state_.compare_exchange_strong(expected, k_idle,
                                               std::memory_order_acq_rel)) {
        return;
      }
      if (write_done_) {
        finish_duplex_write();
        return;
      }
    }
  }

  void finish_duplex_read() noexcept {
    request_close();
    read_op_.reset();
    if (active_ops_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      delete this;
    }
  }

  void finish_duplex_write() noexcept {
    request_close();
    write_op_.reset();
    if (active_ops_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      delete this;
    }
  }

  scheduler_type scheduler_;
  ssl::stream<> stream_;
  bench_mode mode_;
  std::vector<char> read_buf_;
  std::vector<char> write_buf_;
  std::size_t pending_write_ = 0;

  seq_step seq_next_ = seq_step::read;
  std::atomic<int> seq_state_{k_idle};

  std::atomic<bool> closing_{false};
  std::atomic<int> active_ops_{0};
  std::atomic<int> read_state_{k_idle};
  std::atomic<int> write_state_{k_idle};
  bool read_done_ = false;
  bool write_done_ = false;

  op_slot<handshake_op_t> handshake_op_;
  op_slot<read_op_t> read_op_;
  op_slot<write_op_t> write_op_;
};

class accept_driver {
 public:
  using accept_scheduler_type = io_context::defer_scheduler;
  using io_scheduler_type = io_context::post_scheduler;

  accept_driver(accept_scheduler_type accept_scheduler,
                io_scheduler_type io_scheduler, tcp::acceptor& acceptor,
                ssl::context& ssl_ctx, bench_mode mode,
                std::size_t chunk_size) noexcept
      : accept_scheduler_(accept_scheduler),
        io_scheduler_(io_scheduler),
        acceptor_(acceptor),
        ssl_ctx_(ssl_ctx),
        mode_(mode),
        chunk_size_(chunk_size) {}

  void start() noexcept { arm(); }

 private:
  struct accept_receiver {
    accept_driver* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, tcp::socket sk) noexcept {
      auto* s = self;
      s->on_accept(ec, std::move(sk));
    }

    void set_stopped() noexcept {}
  };

  using accept_op_t = decltype(bexec::connect(
      std::declval<tcp::acceptor&>().async_accept(
          std::declval<accept_scheduler_type>(), SOCK_CLOEXEC),
      std::declval<accept_receiver>()));

  void on_accept(std::error_code ec, tcp::socket sk) noexcept {
    if (ec) {
      return;
    }
    auto* session = new ssl_session(io_scheduler_, std::move(sk), ssl_ctx_,
                                    mode_, chunk_size_);
    session->start();
    arm();
  }

  void arm() noexcept {
    accept_op_.emplace_with([this] {
      return bexec::connect(
          acceptor_.async_accept(accept_scheduler_, SOCK_CLOEXEC),
          accept_receiver{this});
    });
    bexec::start(accept_op_.get());
  }

  accept_scheduler_type accept_scheduler_;
  io_scheduler_type io_scheduler_;
  tcp::acceptor& acceptor_;
  ssl::context& ssl_ctx_;
  bench_mode mode_;
  std::size_t chunk_size_;
  op_slot<accept_op_t> accept_op_;
};

std::error_code run_context(io_context& ctx, unsigned worker_count) {
  std::vector<std::thread> workers;
  std::vector<std::error_code> worker_errors(worker_count);
  workers.reserve(worker_count > 0 ? worker_count - 1 : 0);

  for (unsigned i = 1; i < worker_count; ++i) {
    workers.emplace_back([&ctx, &worker_errors, i] {
      const std::error_code ec = ctx.run();
      if (ec && ec != std::errc::operation_canceled) {
        worker_errors[i] = ec;
        ctx.request_stop();
      }
    });
  }

  const std::error_code main_ec = ctx.run();
  if (main_ec && main_ec != std::errc::operation_canceled) {
    worker_errors[0] = main_ec;
    ctx.request_stop();
  }

  for (std::thread& worker : workers) {
    worker.join();
  }

  for (const std::error_code ec : worker_errors) {
    if (ec) {
      return ec;
    }
  }
  return {};
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint16_t port = parse_port(argv, argc, 1);
  bench_mode mode = bench_mode::echo;
  if (!parse_mode(argv, argc, 2, mode)) {
    std::cerr << "invalid mode: " << argv[2]
              << " (expected 'echo', 'stream', or 'duplex')\n";
    return 2;
  }
  const unsigned worker_count = parse_workers(argv, argc, 3);
  const std::size_t chunk_size = parse_chunk_size(argv, argc, 4);

  std::signal(SIGPIPE, SIG_IGN);

  ssl::context ssl_ctx(ssl::context_method::tls_server);
  if (!ssl_ctx.valid()) {
    std::cerr << "failed to create SSL context\n";
    return 1;
  }
  if (const std::error_code ec = ssl_bench::load_server_credentials(ssl_ctx)) {
    std::cerr << "failed to load server credentials: " << ec.message() << '\n';
    return 1;
  }

  io_context_options opts;
  opts.concurrency_hint = worker_count;
  opts.platform.entries = 1024;
  io_context ctx(opts);
  if (!ctx.is_open()) {
    std::cerr << "ctx unavailable\n";
    return 1;
  }

  tcp::acceptor acceptor;
  if (const std::error_code ec = acceptor.open(ip::tcp::v4())) {
    std::cerr << "open failed: " << ec.message() << '\n';
    return 1;
  }
  if (const std::error_code ec = acceptor.set_reuse_address(true)) {
    std::cerr << "setsockopt failed: " << ec.message() << '\n';
    return 1;
  }
  if (const std::error_code ec =
          acceptor.bind(ip::endpoint::loopback_v4(port))) {
    std::cerr << "bind failed: " << ec.message() << '\n';
    return 1;
  }
  if (const std::error_code ec = acceptor.listen(k_backlog)) {
    std::cerr << "listen failed: " << ec.message() << '\n';
    return 1;
  }

  g_stop_ctx.store(&ctx, std::memory_order_relaxed);
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);

  accept_driver driver(ctx.get_defer_scheduler(), ctx.get_post_scheduler(),
                       acceptor, ssl_ctx, mode, chunk_size);
  driver.start();

  std::cout << "bnio_ssl_benchmark " << port << " mode " << mode_name(mode)
            << " workers " << worker_count << " chunk " << chunk_size
            << std::endl;
  const std::error_code run_ec = run_context(ctx, worker_count);
  (void)ctx.stop();

  std::signal(SIGINT, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  g_stop_ctx.store(nullptr, std::memory_order_relaxed);
  (void)acceptor.close();

  if (run_ec) {
    std::cerr << "run failed: " << run_ec.message() << '\n';
    return 1;
  }
  return 0;
}
