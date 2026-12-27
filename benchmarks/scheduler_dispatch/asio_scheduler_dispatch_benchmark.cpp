#include <algorithm>
#include <asio.hpp>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iostream>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

#include "benchmark_common.h"

namespace {

template <scheduler_dispatch::dispatch_mode Mode>
class scheduler_dispatch_benchmark {
 public:
  scheduler_dispatch_benchmark(asio::io_context& ctx,
                               const scheduler_dispatch::config& config)
      : ctx_(ctx),
        config_(config),
        active_count_(static_cast<std::size_t>(
            std::min<std::uint64_t>(config.chains, config.total_ops))),
        active_chains_(active_count_) {
    const std::uint64_t base = config.total_ops / active_count_;
    const std::uint64_t rem = config.total_ops % active_count_;
    for (std::size_t i = 0; i < active_count_; ++i) {
      const std::uint64_t ops = base + (i < rem ? 1ULL : 0ULL);
      chains_.emplace_back(*this, ctx_, ops);
    }
  }

  void run() {
    auto work_guard = asio::make_work_guard(ctx_);

    auto record_start = [this]() noexcept {
      started_at_ = std::chrono::steady_clock::now();
    };
    std::barrier<decltype(record_start)> start_barrier(
        static_cast<std::ptrdiff_t>(config_.workers), std::move(record_start));

    std::vector<std::thread> workers;
    workers.reserve(config_.workers);
    for (std::size_t w = 0; w < config_.workers; ++w) {
      workers.emplace_back([this] { ctx_.run(); });
    }

    // Capture each worker one-by-one so every worker starts inside run() and
    // seeds its own shard of chains at the synchronized start barrier.
    for (std::size_t w = 0; w < config_.workers; ++w) {
      std::binary_semaphore captured{0};
      asio::post(ctx_, [this, w, &captured, &start_barrier] {
        captured.release();
        start_barrier.arrive_and_wait();
        start_shard(w);
      });
      captured.acquire();
    }

    for (std::thread& worker : workers) {
      worker.join();
    }
  }

  [[nodiscard]] bool successful() const noexcept {
    return finished_.load(std::memory_order_acquire);
  }

  [[nodiscard]] std::chrono::steady_clock::duration elapsed() const noexcept {
    return finished_at_ - started_at_;
  }

 private:
  struct alignas(64) chain_state {
    scheduler_dispatch_benchmark* bench;
    asio::io_context* ctx;
    std::uint64_t remaining;

    chain_state(scheduler_dispatch_benchmark& b, asio::io_context& c,
                std::uint64_t ops) noexcept
        : bench(&b), ctx(&c), remaining(ops) {}
  };

  struct step_fn {
    chain_state* state;

    void operator()() const {
      if (--state->remaining > 0) {
        schedule_next(state);
        return;
      }
      state->bench->on_chain_finished();
    }
  };

  static void schedule_next(chain_state* state) {
    if constexpr (Mode == scheduler_dispatch::dispatch_mode::defer) {
      asio::defer(*state->ctx, step_fn{state});
    } else {
      asio::post(*state->ctx, step_fn{state});
    }
  }

  void start_shard(std::size_t worker_index) {
    for (std::size_t i = worker_index; i < active_count_;
         i += config_.workers) {
      schedule_next(&chains_[i]);
    }
  }

  void on_chain_finished() noexcept {
    if (active_chains_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      finished_at_ = std::chrono::steady_clock::now();
      finished_.store(true, std::memory_order_release);
      ctx_.stop();
    }
  }

  asio::io_context& ctx_;
  scheduler_dispatch::config config_;
  std::size_t active_count_;
  std::deque<chain_state> chains_;
  alignas(64) std::atomic<std::size_t> active_chains_;
  std::chrono::steady_clock::time_point started_at_{};
  std::chrono::steady_clock::time_point finished_at_{};
  std::atomic<bool> finished_{false};
};

template <scheduler_dispatch::dispatch_mode Mode>
int run_benchmark(const scheduler_dispatch::config& config) {
  asio::io_context ctx(static_cast<int>(config.workers));
  scheduler_dispatch_benchmark<Mode> benchmark(ctx, config);
  benchmark.run();

  if (!benchmark.successful()) {
    std::cerr << "scheduler dispatch benchmark did not complete successfully\n";
    return 1;
  }

  scheduler_dispatch::print_results("asio", config, benchmark.elapsed());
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
    return run_benchmark<scheduler_dispatch::dispatch_mode::defer>(config);
  }
  return run_benchmark<scheduler_dispatch::dispatch_mode::post>(config);
}
