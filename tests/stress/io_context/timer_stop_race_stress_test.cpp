/**
 * @file timer_stop_race_stress_test.cpp
 * @brief Stress test that amplifies the timer-stop race condition.
 *
 * Race description: When stop() publishes the terminal phase before
 * abort_pending_timer_waits() has drained the timer waits, a worker that is
 * actively spinning (not sleeping in a syscall) can observe the terminal
 * state, enter finish(), drain the still-empty timers_.ready, and exit — all
 * before abort_pending_timer_waits() moves operations to timers_.ready.
 * The two-phase design fixes the ordering: phase 2 (aborting) aborts timer
 * waits before publishing stopping.
 *
 * Amplification strategy:
 * 1. Use many short-lived timers to keep the worker busy in
 *    handle_run_ready_tasks() / spin_for_work()
 * 2. Submit a burst of far-future timers (the ones that should be
 *    cancelled by stop) immediately before calling stop()
 * 3. Run many iterations to increase the probability of hitting the
 *    scheduling window
 */

#include <bnio/bnio.h>
#include <gtest/gtest.h>

#include <atomic>
#include <barrier>
#include <chrono>
#include <memory>
#include <semaphore>
#include <system_error>
#include <thread>
#include <vector>

namespace {

struct op_holder_base {
  virtual ~op_holder_base() = default;
};

template <typename Op>
struct op_holder : op_holder_base {
  Op op;
  template <typename Sender, typename Receiver>
  explicit op_holder(Sender&& s, Receiver&& r)
      : op(bexec::connect(std::forward<Sender>(s), std::forward<Receiver>(r))) {
  }
};

// Classifies terminal receiver calls instead of lumping them together.
// The lifecycle contract: context stop() aborting a pending timer wait
// completes via set_value(operation_canceled), never via set_stopped.
struct timer_recv {
  std::atomic<int>* counter = nullptr;   // every terminal call
  std::atomic<int>* canceled = nullptr;  // set_value(operation_canceled)
  std::atomic<int>* stopped = nullptr;   // set_stopped (contract violation)
  void set_value(std::error_code ec) noexcept {
    if (counter) counter->fetch_add(1, std::memory_order_relaxed);
    if (canceled && ec == std::make_error_code(std::errc::operation_canceled)) {
      canceled->fetch_add(1, std::memory_order_relaxed);
    }
  }
  void set_stopped() noexcept {
    if (counter) counter->fetch_add(1, std::memory_order_relaxed);
    if (stopped) stopped->fetch_add(1, std::memory_order_relaxed);
  }
};

// Test A: Repeated stop while pending timers exist.
// Each iteration starts timers with far-future expiry, then immediately
// stops.  Running many iterations amplifies the scheduling race.
TEST(TimerStopRaceStressTest, repeated_stop_with_pending_timers) {
  constexpr int kIterations = 200;
  constexpr int kTimersPerIteration = 20;

  int failures = 0;

  for (int iter = 0; iter < kIterations; ++iter) {
    auto ctx = std::make_unique<bnio::io_context>();
    if (!ctx->is_open()) {
      GTEST_SKIP() << "native I/O context is unavailable";
    }

    std::atomic<int> completed{0};
    std::atomic<int> canceled{0};
    std::atomic<int> stopped{0};
    std::vector<std::unique_ptr<op_holder_base>> ops;
    std::vector<bnio::steady_timer> timers;

    for (int i = 0; i < kTimersPerIteration; ++i) {
      timers.emplace_back(*ctx);
    }

    // Start the worker and wait for it to enter the run loop.
    std::thread worker([&ctx]() { ctx->run(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // Set all timers far in the future.  The first expires_at() call
    // wakes the worker (heap_deadline changes from max() to far-future),
    // bringing it into handle_run_ready_tasks() / spin_for_work() —
    // exactly where we want it when stop() is called.
    auto far = std::chrono::steady_clock::now() + std::chrono::hours(24);
    for (auto& timer : timers) {
      (void)timer.expires_at(far);
      auto sender = timer.async_wait();
      using Op = decltype(bexec::connect(sender, timer_recv{nullptr, nullptr}));
      auto h = std::make_unique<op_holder<Op>>(
          sender, timer_recv{&completed, &canceled, &stopped});
      bexec::start(h->op);
      ops.push_back(std::move(h));
    }

    // stop() triggers the race: phase 1 records the request and phase 2
    // moves through aborting to stopping; if the worker observes stopping
    // before abort_pending_timer_waits() drains the timers, ops are stranded.
    ctx->stop();
    worker.join();

    if (completed.load() != kTimersPerIteration) {
      ++failures;
    }
    // Every far-future timer is pending when stop() lands, so every one
    // must complete through set_value(operation_canceled).
    if (canceled.load() != kTimersPerIteration) {
      ++failures;
    }
    if (stopped.load() != 0) {
      ++failures;
    }
  }

  EXPECT_EQ(failures, 0)
      << failures << " / " << kIterations
      << " iterations had stranded timer operations, a missing "
         "operation_canceled abort, or a contract-violating set_stopped";
}

// Test B: Burst-stop pattern — submit many far-future timers while the
// worker is processing short-lived timers, then stop immediately.
// This keeps the worker in the run_ready_tasks phase, maximizing the
// chance that it sees the stopping state before abort_pending_timer_waits().
TEST(TimerStopRaceStressTest, burst_stop_during_active_worker) {
  constexpr int kIterations = 100;
  constexpr int kBurstTimers = 50;
  constexpr int kBusyTimers = 20;

  int failures = 0;

  for (int iter = 0; iter < kIterations; ++iter) {
    auto ctx = std::make_unique<bnio::io_context>();
    if (!ctx->is_open()) {
      GTEST_SKIP() << "native I/O context is unavailable";
    }

    std::atomic<int> burst_completed{0};
    std::atomic<int> busy_completed{0};
    std::atomic<int> burst_canceled{0};
    std::atomic<int> stopped{0};
    std::vector<std::unique_ptr<op_holder_base>> burst_ops;
    std::vector<std::unique_ptr<op_holder_base>> busy_ops;
    std::vector<bnio::steady_timer> burst_timers;
    std::vector<bnio::steady_timer> busy_timers;

    for (int i = 0; i < kBurstTimers; ++i) {
      burst_timers.emplace_back(*ctx);
    }
    for (int i = 0; i < kBusyTimers; ++i) {
      busy_timers.emplace_back(*ctx);
    }

    // Start worker.
    std::thread worker([&ctx]() { ctx->run(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));

    // Submit busy timers with very short expiry — they will expire
    // and keep the worker active in handle_run_ready_tasks().
    for (auto& timer : busy_timers) {
      (void)timer.expires_after(std::chrono::microseconds(1));
      auto sender = timer.async_wait();
      using Op = decltype(bexec::connect(sender, timer_recv{nullptr, nullptr}));
      auto h = std::make_unique<op_holder<Op>>(
          sender, timer_recv{&busy_completed, nullptr, &stopped});
      bexec::start(h->op);
      busy_ops.push_back(std::move(h));
    }

    // Submit burst timers with far-future expiry — stop() aborts these
    // pending waits through set_value(operation_canceled).
    auto far = std::chrono::steady_clock::now() + std::chrono::hours(24);
    for (auto& timer : burst_timers) {
      (void)timer.expires_at(far);
      auto sender = timer.async_wait();
      using Op = decltype(bexec::connect(sender, timer_recv{nullptr, nullptr}));
      auto h = std::make_unique<op_holder<Op>>(
          sender, timer_recv{&burst_completed, &burst_canceled, &stopped});
      bexec::start(h->op);
      burst_ops.push_back(std::move(h));
    }

    // Immediate stop — worker may be in handle_run_ready_tasks when the
    // terminal phase is published.
    ctx->stop();
    worker.join();

    // Every started operation must reach a terminal receiver call.
    if (burst_completed.load() != kBurstTimers) {
      ++failures;
    }
    if (busy_completed.load() != kBusyTimers) {
      ++failures;
    }
    // All burst timers are still pending at stop(): each must abort via
    // set_value(operation_canceled).  Busy timers may have expired
    // already, so their split between normal completion and cancellation
    // is timing-dependent and only the terminal count is asserted.
    if (burst_canceled.load() != kBurstTimers) {
      ++failures;
    }
    if (stopped.load() != 0) {
      ++failures;
    }
  }

  EXPECT_EQ(failures, 0)
      << failures << " / " << kIterations
      << " iterations had stranded timer operations, a missing "
         "operation_canceled abort, or a contract-violating set_stopped";
}

struct pause_timer_drain {
  std::binary_semaphore& entered;
  std::binary_semaphore& resume;

  void set_value(std::error_code) noexcept {
    entered.release();
    (void)resume.try_acquire_for(std::chrono::seconds(5));
  }
  void set_stopped() noexcept { set_value({}); }
};

TEST(TimerStopRaceStressTest, wait_admission_during_workerless_stop) {
  constexpr int kRounds = 32;
  constexpr int kSlots = 512;
  const auto far = bnio::steady_timer::time_point::max();

  for (int round = 0; round < kRounds; ++round) {
    SCOPED_TRACE(round);
    bnio::io_context ctx;
    // The extra heap nodes lengthen the Phase-2 walk under the timer mutex.
    std::vector<bnio::steady_timer> timers;
    timers.reserve(kSlots);
    for (int i = 0; i < kSlots; ++i) {
      timers.emplace_back(ctx, far);
    }

    std::binary_semaphore entered{0}, resume{0};
    auto pause = bexec::connect(timers.back().async_wait(),
                                pause_timer_drain{entered, resume});
    bexec::start(pause);
    std::atomic<int> raced{0}, late{0}, fresh{0}, canceled{0};
    auto racing_wait = bexec::connect(timers.front().async_wait(),
                                      timer_recv{&raced, &canceled});
    auto late_wait = bexec::connect(timers.back().async_wait(),
                                    timer_recv{&late, &canceled});

    std::barrier gate(2);
    std::thread stopper([&] {
      gate.arrive_and_wait();
      (void)ctx.stop();
    });
    gate.arrive_and_wait();
    const bool detached = !timers.front().has_context();
    bexec::start(racing_wait);
    const bool raced_inline = raced.load() == 1;

    // Only racing_wait above can overlap the scan. The callback below
    // runs after stopping was published and holds the first drain open.
    // Subsequent waits must finish without waiting for a second batch.
    const bool draining = entered.try_acquire_for(std::chrono::seconds(5));
    bexec::start(late_wait);
    const int late_at_return = late.load();
    bnio::steady_timer created(ctx, far);
    auto fresh_wait =
        bexec::connect(created.async_wait(), timer_recv{&fresh, &canceled});
    bexec::start(fresh_wait);
    const int fresh_at_return = fresh.load();
    resume.release();
    stopper.join();

    // Keep even a stranded wait alive through cleanup on a broken build.
    const int raced_after_stop = raced.load();
    const auto pending = created.cancel();
    (void)ctx.stop();
    ASSERT_TRUE(draining);
    EXPECT_TRUE(!detached || raced_inline);
    EXPECT_EQ(raced_after_stop, 1);
    EXPECT_EQ(late_at_return, 1);
    EXPECT_EQ(fresh_at_return, 1);
    EXPECT_FALSE(created.has_context());
    EXPECT_EQ(created.expiry(), far);
    EXPECT_EQ(pending, 0U);
    EXPECT_EQ(raced.load(), 1);
    EXPECT_EQ(late.load(), 1);
    EXPECT_EQ(fresh.load(), 1);
    EXPECT_EQ(canceled.load(), 3);
    if (HasFailure()) return;
  }
}

TEST(TimerStopRaceStressTest, mutations_during_phase_two_detachment) {
  using timer = bnio::steady_timer;
  enum class action { reschedule, cancel, destroy };
  for (int round = 0; round < 8; ++round) {
    for (const auto change :
         {action::reschedule, action::cancel, action::destroy}) {
      SCOPED_TRACE(round);
      SCOPED_TRACE(static_cast<int>(change));
      bnio::io_context ctx;
      const auto far = timer::time_point::max();
      // A unique earliest slot signals that Phase 2 holds the heap lock.
      // The intervening nodes widen the window in which target still has
      // an owner but its mutation must wait for the scan to finish.
      timer first(ctx, far - std::chrono::hours(2));
      std::vector<timer> padding;
      constexpr int slots = 2048;
      padding.reserve(slots);
      for (int i = 0; i < slots; ++i) {
        padding.emplace_back(ctx, far - std::chrono::hours(1));
      }
      auto target = std::make_unique<timer>(ctx, far);
      std::atomic<int> calls{0}, canceled{0};
      auto wait = target->async_wait().connect(timer_recv{&calls, &canceled});
      wait.start();

      std::atomic<bool> done{false};
      std::thread stopper([&] {
        ctx.stop();
        done.store(true);
      });
      while (first.has_context() && !done.load()) std::this_thread::yield();

      if (change == action::reschedule) {
        EXPECT_EQ(target->expires_at(timer::time_point{}), 0U);
        EXPECT_EQ(target->expiry(), timer::time_point{});
      } else if (change == action::cancel) {
        EXPECT_EQ(target->cancel(), 0U);
      } else {
        target.reset();
      }

      stopper.join();
      if (target) {
        EXPECT_FALSE(target->has_context());
      }
      EXPECT_EQ(calls.load(), 1);
      EXPECT_EQ(canceled.load(), 1);
      if (HasFailure()) return;
    }
  }
}

}  // namespace
