#include <bnio/bnio.h>

#include <array>
#include <atomic>
#include <bexec/bexec.hpp>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <semaphore>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr unsigned long k_default_base_port = 9100;
constexpr unsigned long k_default_sockets = 16;
constexpr unsigned long k_max_sockets = 256;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;
constexpr std::size_t k_buffer_size = 2048;

std::atomic<bnio::io_context*> g_signal_context{nullptr};

void handle_signal(int) noexcept {
  if (bnio::io_context* ctx =
          g_signal_context.load(std::memory_order_acquire)) {
    ctx->request_stop();
  }
}

[[nodiscard]] unsigned long parse_arg(char** argv, int argc, int index,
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

[[nodiscard]] unsigned parse_clamped(char** argv, int argc, int index,
                                     unsigned long fallback,
                                     unsigned long maximum) {
  const unsigned long value = parse_arg(argv, argc, index, fallback);
  if (value > maximum) {
    return static_cast<unsigned>(maximum);
  }
  return static_cast<unsigned>(value);
}

template <class T>
class manual_lifetime {
 public:
  manual_lifetime() noexcept = default;
  ~manual_lifetime() noexcept { reset(); }

  manual_lifetime(const manual_lifetime&) = delete;
  manual_lifetime& operator=(const manual_lifetime&) = delete;
  manual_lifetime(manual_lifetime&&) = delete;
  manual_lifetime& operator=(manual_lifetime&&) = delete;

  template <class Fn>
  T& construct_from(Fn&& fn) noexcept(noexcept(std::forward<Fn>(fn)())) {
    reset();
    T* ptr = ::new (static_cast<void*>(storage_)) T(std::forward<Fn>(fn)());
    active_ = true;
    return *ptr;
  }

  void reset() noexcept {
    if (active_) {
      std::destroy_at(std::launder(reinterpret_cast<T*>(storage_)));
      active_ = false;
    }
  }

 private:
  alignas(T) std::byte storage_[sizeof(T)];
  bool active_ = false;
};

class udp_slot {
 public:
  udp_slot(bnio::io_context& ctx, bnio::udp::socket sk) noexcept
      : ctx_(&ctx), post_sched_(ctx.get_post_scheduler()), sk_(std::move(sk)) {}

  udp_slot(const udp_slot&) = delete;
  udp_slot& operator=(const udp_slot&) = delete;
  udp_slot(udp_slot&&) = delete;
  udp_slot& operator=(udp_slot&&) = delete;

  void start() noexcept {
    next_step_ = step::receive;
    drive();
  }

 private:
  enum class step : std::uint8_t {
    none,
    receive,
    send,
    stopped,
  };

  struct recv_receiver {
    udp_slot* slot;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      slot->on_receive(ec, n);
    }

    void set_stopped() noexcept { slot->on_stopped(); }
  };

  struct send_receiver {
    udp_slot* slot;

    [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

    void set_value(std::error_code ec, std::size_t n) noexcept {
      slot->on_send(ec, n);
    }

    void set_stopped() noexcept { slot->on_stopped(); }
  };

  using recv_op_t = decltype(bexec::connect(
      std::declval<bnio::udp::socket&>().async_receive_from(
          std::declval<bnio::io_context::post_scheduler>(),
          std::declval<bnio::mutable_buffer>(),
          std::declval<bnio::ip::endpoint&>(), 0),
      std::declval<recv_receiver>()));

  using send_op_t = decltype(bexec::connect(
      std::declval<bnio::udp::socket&>().async_send_to(
          std::declval<bnio::io_context::post_scheduler>(),
          std::declval<bnio::const_buffer>(),
          std::declval<const bnio::ip::endpoint&>(), 0),
      std::declval<send_receiver>()));

  void on_receive(std::error_code ec, std::size_t n) noexcept {
    if (ec) {
      if (ec == std::errc::operation_canceled || ctx_->is_stopped()) {
        next_step_ = step::stopped;
      } else {
        next_step_ = step::receive;
      }
    } else if (n == 0) {
      next_step_ = step::receive;
    } else {
      send_size_ = n;
      next_step_ = step::send;
    }

    if (!in_drive_) {
      drive();
    }
  }

  void on_send(std::error_code ec, std::size_t /*n*/) noexcept {
    if (ec && (ec == std::errc::operation_canceled || ctx_->is_stopped())) {
      next_step_ = step::stopped;
    } else {
      next_step_ = step::receive;
    }

    if (!in_drive_) {
      drive();
    }
  }

  void on_stopped() noexcept {
    next_step_ = step::stopped;
    if (!in_drive_) {
      drive();
    }
  }

  // Trampoline loop: prevents recursive stack growth if start() ever delivers
  // a completion synchronously inline.
  void drive() noexcept {
    in_drive_ = true;
    while (next_step_ != step::none && next_step_ != step::stopped) {
      const step current = std::exchange(next_step_, step::none);
      if (current == step::receive) {
        send_op_.reset();
        auto& op = recv_op_.construct_from([this]() noexcept {
          return bexec::connect(
              sk_.async_receive_from(post_sched_, bnio::buffer(buf_), peer_, 0),
              recv_receiver{this});
        });
        bexec::start(op);
      } else if (current == step::send) {
        recv_op_.reset();
        auto& op = send_op_.construct_from([this]() noexcept {
          return bexec::connect(
              sk_.async_send_to(post_sched_,
                                bnio::const_buffer(buf_.data(), send_size_),
                                peer_, 0),
              send_receiver{this});
        });
        bexec::start(op);
      }
    }

    if (next_step_ == step::stopped) {
      recv_op_.reset();
      send_op_.reset();
    }
    in_drive_ = false;
  }

  bnio::io_context* ctx_;
  bnio::io_context::post_scheduler post_sched_;
  bnio::udp::socket sk_;
  std::array<char, k_buffer_size> buf_{};
  bnio::ip::endpoint peer_{};
  std::size_t send_size_ = 0;
  manual_lifetime<recv_op_t> recv_op_;
  manual_lifetime<send_op_t> send_op_;
  step next_step_ = step::none;
  bool in_drive_ = false;
};

struct startup_sync {
  std::mutex mutex;
  std::condition_variable cv;
  std::size_t captured_count = 0;
  std::size_t armed_count = 0;
  std::size_t target_workers = 0;
  bool capture_done = false;
  bool failed = false;

  void signal_failure() noexcept {
    {
      std::lock_guard lock(mutex);
      failed = true;
    }
    cv.notify_all();
  }
};

struct bootstrap_receiver {
  std::deque<udp_slot>* slots;
  std::size_t worker_index;
  std::size_t worker_count;
  std::binary_semaphore* captured;
  startup_sync* sync;

  [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

  void set_value(std::error_code ec) noexcept {
    captured->release();
    if (ec) {
      sync->signal_failure();
      return;
    }
    {
      std::unique_lock lock(sync->mutex);
      if (++sync->captured_count == sync->target_workers) {
        sync->capture_done = true;
        lock.unlock();
        sync->cv.notify_all();
      } else {
        sync->cv.wait(lock,
                      [this] { return sync->capture_done || sync->failed; });
        if (sync->failed) {
          return;
        }
      }
    }
    for (std::size_t i = worker_index; i < slots->size(); i += worker_count) {
      (*slots)[i].start();
    }
    {
      std::lock_guard lock(sync->mutex);
      if (++sync->armed_count == sync->target_workers) {
        sync->cv.notify_all();
      }
    }
  }

  void set_stopped() noexcept {
    captured->release();
    sync->signal_failure();
  }
};

using bootstrap_op_t = decltype(bexec::connect(
    std::declval<bnio::io_context::defer_scheduler>().schedule(),
    std::declval<bootstrap_receiver>()));

}  // namespace

int main(int argc, char** argv) {
  const unsigned long base_port_ul =
      parse_arg(argv, argc, 1, k_default_base_port);
  const unsigned socket_count =
      parse_clamped(argv, argc, 2, k_default_sockets, k_max_sockets);
  const unsigned worker_count =
      parse_clamped(argv, argc, 3, k_default_workers, k_max_workers);

  if (base_port_ul > 65535UL || base_port_ul + socket_count - 1UL > 65535UL) {
    std::cerr << "port range exceeds 65535\n";
    return 1;
  }
  const auto base_port = static_cast<std::uint16_t>(base_port_ul);

  bnio::io_context_options opts;
  opts.concurrency_hint = static_cast<std::uint32_t>(worker_count);
  opts.platform.entries = 1024;
  bnio::io_context ctx(opts);
  if (!ctx.is_open()) {
    std::cerr << "ctx unavailable\n";
    return 1;
  }

  std::deque<udp_slot> slots;
  for (unsigned i = 0; i < socket_count; ++i) {
    bnio::udp::socket sk;
    if (const std::error_code ec = sk.open(bnio::ip::udp::v4())) {
      std::cerr << "open failed: " << ec.message() << '\n';
      return 1;
    }
    if (const std::error_code ec = sk.set_reuse_address(true)) {
      std::cerr << "set_reuse_address failed: " << ec.message() << '\n';
      return 1;
    }
    const auto port =
        static_cast<std::uint16_t>(static_cast<unsigned>(base_port) + i);
    if (const std::error_code ec =
            sk.bind(bnio::ip::endpoint::loopback_v4(port))) {
      std::cerr << "bind failed on port " << port << ": " << ec.message()
                << '\n';
      return 1;
    }
    slots.emplace_back(ctx, std::move(sk));
  }

  g_signal_context.store(&ctx, std::memory_order_release);
  std::signal(SIGINT, handle_signal);
  std::signal(SIGTERM, handle_signal);

  std::deque<manual_lifetime<bootstrap_op_t>> bootstrap_ops(worker_count);
  startup_sync sync;
  sync.target_workers = worker_count;
  std::atomic<int> run_error_code{0};

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned w = 0; w < worker_count; ++w) {
    workers.emplace_back([&ctx, &sync, &run_error_code] {
      const std::error_code ec = ctx.run();
      if (ec && ec != std::errc::operation_canceled) {
        int expected = 0;
        run_error_code.compare_exchange_strong(expected, ec.value(),
                                               std::memory_order_acq_rel);
        sync.signal_failure();
        (void)ctx.stop();
      }
    });
  }

  // Capture each worker one-by-one via defer_scheduler so every worker pins
  // an equal share of UDP sockets directly to its own local ring.
  auto defer_sched = ctx.get_defer_scheduler();
  for (unsigned w = 0; w < worker_count; ++w) {
    {
      std::lock_guard lock(sync.mutex);
      if (sync.failed) {
        break;
      }
    }
    std::binary_semaphore captured{0};
    auto& op = bootstrap_ops[w].construct_from([&]() noexcept {
      return bexec::connect(
          defer_sched.schedule(),
          bootstrap_receiver{&slots, w, worker_count, &captured, &sync});
    });
    bexec::start(op);
    captured.acquire();
  }

  bool failed = false;
  {
    std::unique_lock lock(sync.mutex);
    sync.cv.wait(lock, [&] {
      return sync.armed_count == sync.target_workers || sync.failed;
    });
    failed = sync.failed;
  }

  if (failed) {
    (void)ctx.stop();
    for (std::thread& worker : workers) {
      worker.join();
    }
    std::signal(SIGINT, SIG_DFL);
    std::signal(SIGTERM, SIG_DFL);
    g_signal_context.store(nullptr, std::memory_order_release);
    const int err = run_error_code.load(std::memory_order_acquire);
    if (err != 0) {
      std::cerr << "io_context::run failed: "
                << std::error_code(err, std::generic_category()).message()
                << '\n';
    }
    return 1;
  }

  std::cout << "bnio_udp_echo_benchmark " << base_port << " sockets "
            << socket_count << " workers " << worker_count << std::endl;

  for (std::thread& worker : workers) {
    worker.join();
  }

  std::signal(SIGINT, SIG_DFL);
  std::signal(SIGTERM, SIG_DFL);
  g_signal_context.store(nullptr, std::memory_order_release);
  return 0;
}
