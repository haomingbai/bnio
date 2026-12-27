#include <bnio/io_context.h>

#include <algorithm>
#include <atomic>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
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

#include "benchmark_common.h"

namespace {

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

template <bnio::io_context::schedule_kind Kind>
class scheduler_dispatch_benchmark {
 public:
  using scheduler_type = bnio::io_context::basic_scheduler<Kind>;

  scheduler_dispatch_benchmark(bnio::io_context& ctx,
                               const scheduler_dispatch::config& config)
      : ctx_(ctx),
        sched_(get_scheduler(ctx)),
        config_(config),
        active_count_(static_cast<std::size_t>(
            std::min<std::uint64_t>(config.chains, config.total_ops))),
        active_chains_(active_count_) {
    const std::uint64_t base = config.total_ops / active_count_;
    const std::uint64_t rem = config.total_ops % active_count_;
    for (std::size_t i = 0; i < active_count_; ++i) {
      const std::uint64_t ops = base + (i < rem ? 1ULL : 0ULL);
      chains_.emplace_back(*this, sched_, ops);
    }
  }

  void run() {
    struct start_gate {
      std::mutex mutex;
      std::condition_variable cv;
      std::size_t arrived = 0;
      std::size_t target = 0;
      bool released = false;
      bool aborted = false;

      void abort() noexcept {
        {
          std::lock_guard lock(mutex);
          aborted = true;
        }
        cv.notify_all();
      }
    };

    start_gate gate;
    gate.target = config_.workers;

    struct bootstrap_receiver {
      scheduler_dispatch_benchmark* bench;
      std::size_t worker_index;
      std::binary_semaphore* captured;
      start_gate* gate;

      [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

      void set_value(std::error_code ec) noexcept {
        captured->release();
        if (ec) {
          gate->abort();
          bench->fail();
          return;
        }
        {
          std::unique_lock lock(gate->mutex);
          if (++gate->arrived == gate->target) {
            bench->started_at_ = std::chrono::steady_clock::now();
            gate->released = true;
            lock.unlock();
            gate->cv.notify_all();
          } else {
            gate->cv.wait(lock,
                          [this] { return gate->released || gate->aborted; });
            if (gate->aborted) {
              return;
            }
          }
        }
        bench->start_shard(worker_index);
      }

      void set_stopped() noexcept {
        captured->release();
        gate->abort();
        bench->fail();
      }
    };

    using bootstrap_op_t = decltype(bexec::connect(
        std::declval<bnio::io_context::defer_scheduler>().schedule(),
        std::declval<bootstrap_receiver>()));

    std::deque<manual_lifetime<bootstrap_op_t>> bootstrap_ops(config_.workers);

    std::vector<std::thread> workers;
    workers.reserve(config_.workers);
    for (std::size_t w = 0; w < config_.workers; ++w) {
      workers.emplace_back([this, &gate] {
        const std::error_code ec = ctx_.run();
        if (ec && ec != std::errc::operation_canceled) {
          int expected = 0;
          run_error_.compare_exchange_strong(expected, ec.value(),
                                             std::memory_order_acq_rel);
          gate.abort();
          fail();
        }
      });
    }

    // Capture each worker one-by-one so every worker starts inside run() and
    // seeds its own shard of chains at the synchronized start gate.
    auto defer_sched = ctx_.get_defer_scheduler();
    for (std::size_t w = 0; w < config_.workers; ++w) {
      if (failed_.load(std::memory_order_acquire)) {
        break;
      }
      std::binary_semaphore captured{0};
      auto& op = bootstrap_ops[w].construct_from([&]() noexcept {
        return bexec::connect(defer_sched.schedule(),
                              bootstrap_receiver{this, w, &captured, &gate});
      });
      bexec::start(op);
      captured.acquire();
    }

    for (std::thread& worker : workers) {
      worker.join();
    }
  }

  [[nodiscard]] bool successful() const noexcept {
    return finished_.load(std::memory_order_acquire) &&
           !failed_.load(std::memory_order_acquire);
  }

  [[nodiscard]] std::chrono::steady_clock::duration elapsed() const noexcept {
    return finished_at_ - started_at_;
  }

  [[nodiscard]] int run_error() const noexcept {
    return run_error_.load(std::memory_order_acquire);
  }

 private:
  static scheduler_type get_scheduler(bnio::io_context& ctx) noexcept {
    if constexpr (Kind == bnio::io_context::schedule_kind::defer) {
      return ctx.get_defer_scheduler();
    } else {
      return ctx.get_post_scheduler();
    }
  }

  class alignas(64) chain_state {
   public:
    chain_state(scheduler_dispatch_benchmark& bench, scheduler_type sched,
                std::uint64_t ops) noexcept
        : bench_(&bench), sched_(sched), remaining_(ops) {}

    chain_state(const chain_state&) = delete;
    chain_state& operator=(const chain_state&) = delete;
    chain_state(chain_state&&) = delete;
    chain_state& operator=(chain_state&&) = delete;

    void start() noexcept { arm(); }

   private:
    struct step_receiver {
      chain_state* state;

      [[nodiscard]] bexec::empty_env get_env() const noexcept { return {}; }

      void set_value(std::error_code ec) noexcept { state->on_value(ec); }
      void set_stopped() noexcept { state->on_stopped(); }
    };

    using schedule_op_t =
        decltype(bexec::connect(std::declval<scheduler_type>().schedule(),
                                std::declval<step_receiver>()));

    void on_value(std::error_code ec) noexcept {
      if (ec) {
        op_.reset();
        bench_->fail();
        return;
      }

      if (--remaining_ > 0) {
        arm();
      } else {
        op_.reset();
        bench_->on_chain_finished();
      }
    }

    void on_stopped() noexcept {
      op_.reset();
      bench_->fail();
    }

    void arm() noexcept {
      auto& op = op_.construct_from([this]() noexcept {
        return bexec::connect(sched_.schedule(), step_receiver{this});
      });
      // Do not touch any member after start(): in defer mode, another worker
      // may execute on_value() concurrently before start() returns.
      bexec::start(op);
    }

    scheduler_dispatch_benchmark* bench_;
    scheduler_type sched_;
    std::uint64_t remaining_;
    manual_lifetime<schedule_op_t> op_;
  };

  void start_shard(std::size_t worker_index) noexcept {
    for (std::size_t i = worker_index; i < active_count_;
         i += config_.workers) {
      chains_[i].start();
    }
  }

  void on_chain_finished() noexcept {
    if (active_chains_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      finished_at_ = std::chrono::steady_clock::now();
      finished_.store(true, std::memory_order_release);
      (void)ctx_.stop();
    }
  }

  void fail() noexcept {
    failed_.store(true, std::memory_order_release);
    (void)ctx_.stop();
  }

  bnio::io_context& ctx_;
  scheduler_type sched_;
  scheduler_dispatch::config config_;
  std::size_t active_count_;
  std::deque<chain_state> chains_;
  alignas(64) std::atomic<std::size_t> active_chains_;
  std::chrono::steady_clock::time_point started_at_{};
  std::chrono::steady_clock::time_point finished_at_{};
  std::atomic<bool> finished_{false};
  std::atomic<bool> failed_{false};
  std::atomic<int> run_error_{0};
};

template <bnio::io_context::schedule_kind Kind>
int run_benchmark(const scheduler_dispatch::config& config) {
  bnio::io_context_options opts;
  opts.concurrency_hint = static_cast<std::uint32_t>(config.workers);
  bnio::io_context ctx(opts);
  if (!ctx.is_open()) {
    std::cerr << "failed to create an io_context\n";
    return 1;
  }

  scheduler_dispatch_benchmark<Kind> benchmark(ctx, config);
  benchmark.run();

  if (!benchmark.successful()) {
    if (const int err = benchmark.run_error(); err != 0) {
      std::cerr << "io_context::run failed: "
                << std::error_code(err, std::generic_category()).message()
                << '\n';
    }
    std::cerr << "scheduler dispatch benchmark did not complete successfully\n";
    return 1;
  }

  scheduler_dispatch::print_results("bnio", config, benchmark.elapsed());
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  scheduler_dispatch::config config;
  switch (scheduler_dispatch::parse_options(argc, argv, config)) {
    case scheduler_dispatch::parse_result::ok:
      break;
    case scheduler_dispatch::parse_result::help:
      scheduler_dispatch::print_usage(std::cout, argv[0]);
      return 0;
    case scheduler_dispatch::parse_result::error:
      return 2;
  }

  if (config.mode == scheduler_dispatch::dispatch_mode::defer) {
    return run_benchmark<bnio::io_context::schedule_kind::defer>(config);
  }
  return run_benchmark<bnio::io_context::schedule_kind::post>(config);
}
