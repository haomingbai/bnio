// bnio single-connection TCP streaming & echo throughput benchmark.
// Uses a zero-per-I/O-allocation, trampoline-driven receiver state machine so
// eager synchronous completions never recurse on the stack.

#include <bnio/bnio.h>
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
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(SOCK_CLOEXEC)
#define SOCK_CLOEXEC 0
#endif

using namespace bnio;

namespace {

constexpr std::uint16_t k_default_port = 8092;
constexpr int k_backlog = 128;
constexpr std::size_t k_default_chunk_size = 65536;
constexpr std::size_t k_min_chunk_size = 64;
constexpr std::size_t k_max_chunk_size = 1048576;

enum class bench_mode {
  stream,
  echo,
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

[[nodiscard]] std::size_t parse_chunk_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_chunk_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_chunk_size,
                    k_max_chunk_size);
}

[[nodiscard]] bool parse_mode(char** argv, int argc, int index,
                              bench_mode& out) {
  if (argc <= index) {
    out = bench_mode::stream;
    return true;
  }
  const std::string_view arg(argv[index]);
  if (arg == "stream") {
    out = bench_mode::stream;
    return true;
  }
  if (arg == "echo") {
    out = bench_mode::echo;
    return true;
  }
  return false;
}

[[nodiscard]] std::string_view mode_name(bench_mode mode) noexcept {
  return mode == bench_mode::stream ? "stream" : "echo";
}

void set_tcp_nodelay(int fd) noexcept {
  int one = 1;
  (void)::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

// In-place storage for immovable operation states using guaranteed copy
// elision.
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

class tcp_session {
 public:
  using scheduler_type = io_context::post_scheduler;

  tcp_session(scheduler_type scheduler, tcp::socket socket, bench_mode mode,
              std::size_t chunk_size)
      : scheduler_(scheduler),
        socket_(std::move(socket)),
        mode_(mode),
        buf_(chunk_size) {}

  void start() noexcept {
    if (mode_ == bench_mode::echo) {
      set_tcp_nodelay(socket_.native_handle());
    }
    next_ = next_step::read;
    drive();
  }

 private:
  enum class next_step {
    none,
    read,
    write,
    close,
  };

  struct read_receiver {
    tcp_session* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      auto* s = self;
      s->on_read(ec, n);
    }

    void set_stopped() noexcept {
      auto* s = self;
      s->on_stop();
    }
  };

  struct write_receiver {
    tcp_session* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      auto* s = self;
      s->on_write(ec, n);
    }

    void set_stopped() noexcept {
      auto* s = self;
      s->on_stop();
    }
  };

  using read_op_t = decltype(bexec::connect(
      std::declval<tcp::socket&>().async_read_some(
          std::declval<scheduler_type>(), std::declval<mutable_buffer>(), 0),
      std::declval<read_receiver>()));

  using write_op_t = decltype(bexec::connect(
      std::declval<tcp::socket&>().async_write(std::declval<scheduler_type>(),
                                               std::declval<const_buffer>(), 0),
      std::declval<write_receiver>()));

  void on_read(std::error_code ec, std::size_t n) noexcept {
    if (ec || n == 0) {
      next_ = next_step::close;
    } else if (mode_ == bench_mode::stream) {
      next_ = next_step::read;
    } else {
      pending_write_ = n;
      next_ = next_step::write;
    }
    drive();
  }

  void on_write(std::error_code ec, std::size_t n) noexcept {
    if (ec || n != pending_write_) {
      next_ = next_step::close;
    } else {
      next_ = next_step::read;
    }
    drive();
  }

  void on_stop() noexcept {
    next_ = next_step::close;
    drive();
  }

  void drive() noexcept {
    if (in_drive_) {
      return;
    }
    in_drive_ = true;

    bool should_delete = false;
    while (next_ != next_step::none) {
      const next_step step = std::exchange(next_, next_step::none);
      switch (step) {
        case next_step::read:
          write_op_.reset();
          read_op_.emplace_with([this] {
            return bexec::connect(
                socket_.async_read_some(scheduler_, buffer(buf_), 0),
                read_receiver{this});
          });
          bexec::start(read_op_.get());
          break;
        case next_step::write:
          read_op_.reset();
          write_op_.emplace_with([this] {
            return bexec::connect(
                socket_.async_write(scheduler_,
                                    const_buffer(buf_.data(), pending_write_),
                                    MSG_NOSIGNAL),
                write_receiver{this});
          });
          bexec::start(write_op_.get());
          break;
        case next_step::close:
          read_op_.reset();
          write_op_.reset();
          (void)socket_.close();
          should_delete = true;
          break;
        case next_step::none:
          break;
      }
    }

    in_drive_ = false;
    if (should_delete) {
      delete this;
    }
  }

  scheduler_type scheduler_;
  tcp::socket socket_;
  bench_mode mode_;
  std::vector<char> buf_;
  std::size_t pending_write_ = 0;
  next_step next_ = next_step::none;
  bool in_drive_ = false;
  op_slot<read_op_t> read_op_;
  op_slot<write_op_t> write_op_;
};

class accept_driver {
 public:
  using scheduler_type = io_context::post_scheduler;

  accept_driver(scheduler_type scheduler, tcp::acceptor& acceptor,
                bench_mode mode, std::size_t chunk_size) noexcept
      : scheduler_(scheduler),
        acceptor_(acceptor),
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

  using accept_op_t =
      decltype(bexec::connect(std::declval<tcp::acceptor&>().async_accept(
                                  std::declval<scheduler_type>(), SOCK_CLOEXEC),
                              std::declval<accept_receiver>()));

  void on_accept(std::error_code ec, tcp::socket sk) noexcept {
    if (ec) {
      return;
    }
    auto* session =
        new tcp_session(scheduler_, std::move(sk), mode_, chunk_size_);
    session->start();
    arm();
  }

  void arm() noexcept {
    accept_op_.emplace_with([this] {
      return bexec::connect(acceptor_.async_accept(scheduler_, SOCK_CLOEXEC),
                            accept_receiver{this});
    });
    bexec::start(accept_op_.get());
  }

  scheduler_type scheduler_;
  tcp::acceptor& acceptor_;
  bench_mode mode_;
  std::size_t chunk_size_;
  op_slot<accept_op_t> accept_op_;
};

}  // namespace

int main(int argc, char** argv) {
  const std::uint16_t port = parse_port(argv, argc, 1);
  bench_mode mode = bench_mode::stream;
  if (!parse_mode(argv, argc, 2, mode)) {
    std::cerr << "invalid mode: " << argv[2]
              << " (expected 'stream' or 'echo')\n";
    return 2;
  }
  const std::size_t chunk_size = parse_chunk_size(argv, argc, 3);

  std::signal(SIGPIPE, SIG_IGN);

  io_context_options opts;
  opts.concurrency_hint = 1;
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

  accept_driver driver(ctx.get_post_scheduler(), acceptor, mode, chunk_size);
  driver.start();

  std::cout << "bnio_single_conn_benchmark " << port << " mode "
            << mode_name(mode) << " chunk " << chunk_size << std::endl;
  const std::error_code run_ec = ctx.run();
  (void)ctx.stop();

  std::signal(SIGINT, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  g_stop_ctx.store(nullptr, std::memory_order_relaxed);
  (void)acceptor.close();

  if (run_ec && run_ec != std::errc::operation_canceled) {
    std::cerr << "run failed: " << run_ec.message() << '\n';
    return 1;
  }
  return 0;
}
