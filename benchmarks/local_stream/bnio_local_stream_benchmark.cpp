// bnio local (AF_UNIX) stream echo throughput benchmark.
// Uses the defer scheduler for async_accept (rotating accepted sessions across
// workers) and the post scheduler with a zero-per-I/O-allocation,
// trampoline-driven receiver state machine for session I/O.

#include <bnio/bnio.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <bexec/bexec.hpp>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <new>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if !defined(SOCK_CLOEXEC)
#define SOCK_CLOEXEC 0
#endif

using namespace bnio;

namespace {

constexpr const char* k_default_socket_path = "/tmp/bnio-local-bench.sock";
constexpr int k_backlog = 512;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;
constexpr std::size_t k_default_buf_size = 65536;
constexpr std::size_t k_min_buf_size = 64;
constexpr std::size_t k_max_buf_size = 1048576;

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

[[nodiscard]] unsigned parse_workers(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_workers);
  return static_cast<unsigned>(std::min(value, k_max_workers));
}

[[nodiscard]] std::size_t parse_buf_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_buf_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_buf_size,
                    k_max_buf_size);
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

class local_echo_session {
 public:
  using scheduler_type = io_context::post_scheduler;

  local_echo_session(scheduler_type scheduler, local::stream_socket socket,
                     std::size_t buf_size)
      : scheduler_(scheduler), socket_(std::move(socket)), buf_(buf_size) {}

  void start() noexcept {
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
    local_echo_session* self;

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
    local_echo_session* self;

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
      std::declval<local::stream_socket&>().async_read_some(
          std::declval<scheduler_type>(), std::declval<mutable_buffer>(), 0),
      std::declval<read_receiver>()));

  using write_op_t = decltype(bexec::connect(
      std::declval<local::stream_socket&>().async_write(
          std::declval<scheduler_type>(), std::declval<const_buffer>(), 0),
      std::declval<write_receiver>()));

  void on_read(std::error_code ec, std::size_t n) noexcept {
    if (ec || n == 0) {
      next_ = next_step::close;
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
  local::stream_socket socket_;
  std::vector<char> buf_;
  std::size_t pending_write_ = 0;
  next_step next_ = next_step::none;
  bool in_drive_ = false;
  op_slot<read_op_t> read_op_;
  op_slot<write_op_t> write_op_;
};

class accept_driver {
 public:
  using accept_scheduler_type = io_context::defer_scheduler;
  using session_scheduler_type = io_context::post_scheduler;

  accept_driver(accept_scheduler_type accept_scheduler,
                session_scheduler_type session_scheduler,
                local::stream_acceptor& acceptor, std::size_t buf_size) noexcept
      : accept_scheduler_(accept_scheduler),
        session_scheduler_(session_scheduler),
        acceptor_(acceptor),
        buf_size_(buf_size) {}

  void start() noexcept { arm(); }

 private:
  struct accept_receiver {
    accept_driver* self;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, local::stream_socket sk) noexcept {
      auto* s = self;
      s->on_accept(ec, std::move(sk));
    }

    void set_stopped() noexcept {}
  };

  using accept_op_t = decltype(bexec::connect(
      std::declval<local::stream_acceptor&>().async_accept(
          std::declval<accept_scheduler_type>(), SOCK_CLOEXEC),
      std::declval<accept_receiver>()));

  void on_accept(std::error_code ec, local::stream_socket sk) noexcept {
    if (ec) {
      return;
    }
    auto* session =
        new local_echo_session(session_scheduler_, std::move(sk), buf_size_);
    session->start();
    arm();
  }

  void arm() noexcept {
    accept_op_.emplace_with([this] {
      return bexec::connect(
          acceptor_.async_accept(accept_scheduler_, SOCK_CLOEXEC),
          accept_receiver{this});
    });
    // Do not touch any member after start(): on defer_scheduler, another worker
    // thread may complete and re-arm accept_op_ concurrently before start()
    // returns.
    bexec::start(accept_op_.get());
  }

  accept_scheduler_type accept_scheduler_;
  session_scheduler_type session_scheduler_;
  local::stream_acceptor& acceptor_;
  std::size_t buf_size_;
  op_slot<accept_op_t> accept_op_;
};

std::error_code run_context(io_context& ctx, unsigned worker_count) {
  std::vector<std::thread> workers;
  std::vector<std::error_code> worker_errors(worker_count);
  workers.reserve(worker_count - 1);

  for (unsigned index = 1; index < worker_count; ++index) {
    workers.emplace_back([&ctx, &worker_errors, index] {
      const std::error_code ec = ctx.run();
      if (ec && ec != std::errc::operation_canceled) {
        worker_errors[index] = ec;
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

  (void)ctx.stop();

  for (const std::error_code ec : worker_errors) {
    if (ec) {
      return ec;
    }
  }
  return {};
}

}  // namespace

int main(int argc, char** argv) {
  const std::string socket_path =
      argc > 1 ? std::string(argv[1]) : std::string(k_default_socket_path);
  const unsigned worker_count = parse_workers(argv, argc, 2);
  const std::size_t buf_size = parse_buf_size(argv, argc, 3);

  std::signal(SIGPIPE, SIG_IGN);

  io_context_options opts;
  opts.concurrency_hint = worker_count;
  opts.platform.entries = 1024;
  io_context ctx(opts);
  if (!ctx.is_open()) {
    std::cerr << "ctx unavailable\n";
    return 1;
  }

  (void)::unlink(socket_path.c_str());

  local::stream_acceptor acceptor;
  if (const std::error_code ec = acceptor.open(local::stream_protocol{})) {
    std::cerr << "open failed: " << ec.message() << '\n';
    return 1;
  }
  if (const std::error_code ec = acceptor.bind(local::endpoint(socket_path))) {
    std::cerr << "bind failed: " << ec.message() << '\n';
    return 1;
  }
  if (const std::error_code ec = acceptor.listen(k_backlog)) {
    std::cerr << "listen failed: " << ec.message() << '\n';
    (void)::unlink(socket_path.c_str());
    return 1;
  }

  g_stop_ctx.store(&ctx, std::memory_order_relaxed);
  std::signal(SIGINT, handle_stop_signal);
  std::signal(SIGTERM, handle_stop_signal);

  accept_driver driver(ctx.get_defer_scheduler(), ctx.get_post_scheduler(),
                       acceptor, buf_size);
  driver.start();

  std::cout << "bnio_local_stream_benchmark " << socket_path << " workers "
            << worker_count << std::endl;
  const std::error_code run_ec = run_context(ctx, worker_count);

  std::signal(SIGINT, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  g_stop_ctx.store(nullptr, std::memory_order_relaxed);
  (void)acceptor.close();
  (void)::unlink(socket_path.c_str());

  if (run_ec) {
    std::cerr << "run failed: " << run_ec.message() << '\n';
    return 1;
  }
  return 0;
}
