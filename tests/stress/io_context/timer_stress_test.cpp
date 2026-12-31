#include <bnio/io_context.h>
#include <gtest/gtest.h>

#include <atomic>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <semaphore>
#include <system_error>
#include <thread>
#include <vector>

#include "../../support/io_context/io_context_runtime_test_support.h"

namespace {

struct timer_stress_state {
  std::atomic<unsigned> completions{0};
  std::atomic<unsigned> errors{0};
  std::atomic<unsigned> stopped{0};
};

struct timer_stress_receiver {
  timer_stress_state* state;
  bnio::io_context* context;
  unsigned target_completions = 0;

  void set_value(std::error_code ec) noexcept {
    if (ec) {
      state->errors.fetch_add(1, std::memory_order_relaxed);
    }
    complete();
  }
  void set_stopped() noexcept {
    state->stopped.fetch_add(1, std::memory_order_relaxed);
    complete();
  }

 private:
  void complete() noexcept {
    unsigned completed =
        state->completions.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (completed >= target_completions && context != nullptr) {
      (void)context->stop();
    }
  }
};

struct count_only_receiver {
  timer_stress_state* state;

  void set_value(std::error_code ec) noexcept {
    if (ec) {
      state->errors.fetch_add(1, std::memory_order_relaxed);
    }
    state->completions.fetch_add(1, std::memory_order_acq_rel);
  }
  void set_stopped() noexcept {
    state->stopped.fetch_add(1, std::memory_order_relaxed);
    state->completions.fetch_add(1, std::memory_order_acq_rel);
  }
};

struct safety_stop_receiver {
  bnio::io_context* context;

  void set_value(std::error_code) noexcept { (void)context->stop(); }
  void set_stopped() noexcept { (void)context->stop(); }
};

}  // namespace

TEST(TimerStressTest, many_short_lived_timers) {
  bnio::io_context_options options;
  constexpr unsigned worker_count = 2;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  constexpr int num_timers = 500;
  constexpr unsigned target = static_cast<unsigned>(num_timers);

  timer_stress_state state;
  std::vector<bnio::steady_timer> timers;
  timers.reserve(static_cast<std::size_t>(num_timers));

  using wait_sender_type =
      decltype(std::declval<bnio::steady_timer&>().async_wait());
  using wait_op_type = decltype(bexec::connect(
      std::declval<wait_sender_type>(), std::declval<timer_stress_receiver>()));

  std::vector<std::unique_ptr<wait_op_type>> ops;
  ops.resize(static_cast<std::size_t>(num_timers));

  for (int i = 0; i < num_timers; ++i) {
    std::size_t idx = static_cast<std::size_t>(i);
    timers.emplace_back(context);
    (void)timers.back().expires_after(std::chrono::milliseconds(1));
    ops[idx].reset(new wait_op_type(
        bexec::connect(timers.back().async_wait(),
                       timer_stress_receiver{&state, &context, target})));
    bexec::start(*ops[idx]);
  }

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned i = 0; i < worker_count; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }
  for (auto& w : workers) {
    w.join();
  }

  EXPECT_EQ(state.completions.load(std::memory_order_acquire), target);
  EXPECT_EQ(state.errors.load(std::memory_order_acquire), 0);
  EXPECT_EQ(state.stopped.load(std::memory_order_acquire), 0);
}

TEST(TimerStressTest, concurrent_timer_rekey) {
  bnio::io_context_options options;
  constexpr unsigned worker_count = 4;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  (void)context.get_post_scheduler();

  std::srand(42);

  constexpr int num_timers = 100;
  constexpr int rekeys_per_timer = 10;
  constexpr unsigned target =
      static_cast<unsigned>(num_timers * rekeys_per_timer);

  timer_stress_state state;
  std::vector<bnio::steady_timer> timers;
  timers.reserve(static_cast<std::size_t>(num_timers));
  for (int i = 0; i < num_timers; ++i) {
    timers.emplace_back(context);
  }

  // rekey_receiver chains timer wait operations through pre-allocated slots.
  // Since the operation type depends on the receiver, we use a void* array
  // for operation storage to break the circular type dependency.
  struct rekey_receiver {
    timer_stress_state* state;
    bnio::io_context* context;
    std::vector<bnio::steady_timer>* timers;
    int rekeys_per_timer;
    unsigned target;
    int timer_index;
    int round;
    std::vector<void*>* ops_storage;

    void set_value(std::error_code ec) noexcept {
      unsigned total =
          state->completions.fetch_add(1, std::memory_order_acq_rel) + 1;
      if (ec) {
        state->errors.fetch_add(1, std::memory_order_relaxed);
      } else {
        int next_round = round + 1;
        if (next_round < rekeys_per_timer) {
          auto& timer = (*timers)[static_cast<std::size_t>(timer_index)];
          (void)timer.expires_after(
              std::chrono::milliseconds(std::rand() % 20 + 1));

          using next_op_type = decltype(bexec::connect(
              std::declval<decltype(timer.async_wait())>(),
              std::declval<rekey_receiver>()));

          int op_idx = timer_index * rekeys_per_timer + next_round;
          auto* op = new next_op_type(bexec::connect(
              timer.async_wait(),
              rekey_receiver{state, context, timers, rekeys_per_timer, target,
                             timer_index, next_round, ops_storage}));
          (*ops_storage)[static_cast<std::size_t>(op_idx)] = op;
          bexec::start(*op);
        }
      }
      if (total >= target && context != nullptr) {
        (void)context->stop();
      }
    }

    void set_stopped() noexcept {
      state->stopped.fetch_add(1, std::memory_order_relaxed);
      unsigned total =
          state->completions.fetch_add(1, std::memory_order_acq_rel) + 1;
      if (total >= target && context != nullptr) {
        (void)context->stop();
      }
    }
  };

  std::vector<void*> ops_storage(static_cast<std::size_t>(target), nullptr);

  for (int i = 0; i < num_timers; ++i) {
    (void)timers[static_cast<std::size_t>(i)].expires_after(
        std::chrono::milliseconds(std::rand() % 20 + 1));
    auto& timer = timers[static_cast<std::size_t>(i)];

    using init_op_type =
        decltype(bexec::connect(std::declval<decltype(timer.async_wait())>(),
                                std::declval<rekey_receiver>()));

    int op_idx = i * rekeys_per_timer;
    auto* op = new init_op_type(bexec::connect(
        timer.async_wait(),
        rekey_receiver{&state, &context, &timers, rekeys_per_timer, target, i,
                       0, &ops_storage}));
    ops_storage[static_cast<std::size_t>(op_idx)] = op;
    bexec::start(*op);
  }

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned i = 0; i < worker_count; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }
  for (auto& w : workers) {
    w.join();
  }

  EXPECT_EQ(state.completions.load(std::memory_order_acquire), target);
  EXPECT_EQ(state.errors.load(std::memory_order_acquire), 0);
  EXPECT_EQ(state.stopped.load(std::memory_order_acquire), 0);

  // Clean up
  using rekey_op_type =
      decltype(bexec::connect(std::declval<bnio::steady_timer&>().async_wait(),
                              std::declval<rekey_receiver>()));
  for (void* ptr : ops_storage) {
    delete static_cast<rekey_op_type*>(
        ptr);  // type-erased storage, typed delete
  }
}

TEST(TimerStressTest, many_concurrent_timers) {
  bnio::io_context_options options;
  constexpr unsigned worker_count = 4;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  std::srand(123);

  constexpr int num_timers = 200;

  timer_stress_state state;
  std::vector<bnio::steady_timer> timers;
  timers.reserve(static_cast<std::size_t>(num_timers));

  using wait_sender_type =
      decltype(std::declval<bnio::steady_timer&>().async_wait());
  using wait_op_type = decltype(bexec::connect(
      std::declval<wait_sender_type>(), std::declval<count_only_receiver>()));

  std::vector<std::unique_ptr<wait_op_type>> ops;
  ops.resize(static_cast<std::size_t>(num_timers));

  for (int i = 0; i < num_timers; ++i) {
    std::size_t idx = static_cast<std::size_t>(i);
    timers.emplace_back(context);
    (void)timers.back().expires_after(
        std::chrono::milliseconds(std::rand() % 51));
    ops[idx].reset(new wait_op_type(bexec::connect(
        timers.back().async_wait(), count_only_receiver{&state})));
    bexec::start(*ops[idx]);
  }

  // Safety timer: stops context after 200ms
  bnio::steady_timer safety_timer(context);
  (void)safety_timer.expires_after(std::chrono::milliseconds(200));

  using safety_sender_type = decltype(safety_timer.async_wait());
  using safety_op_type =
      decltype(bexec::connect(std::declval<safety_sender_type>(),
                              std::declval<safety_stop_receiver>()));

  auto safety_op =
      std::unique_ptr<safety_op_type>(new safety_op_type(bexec::connect(
          safety_timer.async_wait(), safety_stop_receiver{&context})));
  bexec::start(*safety_op);

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned i = 0; i < worker_count; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }
  for (auto& w : workers) {
    w.join();
  }

  EXPECT_GE(state.completions.load(std::memory_order_acquire), 190);
  EXPECT_EQ(state.errors.load(std::memory_order_acquire), 0);
}

TEST(TimerStressTest, external_arm_vs_all_workers_sleeping_race) {
  bnio::io_context_options options;
  constexpr unsigned worker_count = 4;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned i = 0; i < worker_count; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }

  struct sem_receiver {
    std::binary_semaphore* done;
    std::atomic<int>* last_ec;
    std::atomic<int>* stopped;
    void set_value(std::error_code ec) noexcept {
      last_ec->store(ec.value(), std::memory_order_relaxed);
      done->release();
    }
    void set_stopped() noexcept {
      stopped->fetch_add(1, std::memory_order_relaxed);
      done->release();
    }
  };

  constexpr int kRounds = 1000;
  bnio::steady_timer reusable_inactive(context);
  std::atomic<int> stopped_count{0};
  int completed_rounds = 0;

  for (int round = 0; round < kRounds; ++round) {
    // Vary spacing so workers hit every point of begin_wait() / Dekker check
    // / io_uring_enter without any unrelated background wakeup.
    const int phase = round % 4;
    if (phase == 1) {
      std::this_thread::yield();
    } else if (phase == 2) {
      std::this_thread::sleep_for(std::chrono::microseconds(20));
    } else if (phase == 3) {
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }

    std::binary_semaphore done{0};
    std::atomic<int> last_ec{-1};
    bool ok = false;
    const int mode = round % 3;

    if (mode == 0) {
      // Fresh timer registration vs sleeping workers.
      bnio::steady_timer fresh(context, bnio::steady_timer::clock::now() +
                                            std::chrono::microseconds(50));
      auto op = bexec::connect(fresh.async_wait(),
                               sem_receiver{&done, &last_ec, &stopped_count});
      bexec::start(op);
      ok = done.try_acquire_for(std::chrono::seconds(2));
      if (!ok) {
        (void)fresh.cancel();
        (void)context.stop();
        for (auto& w : workers) w.join();
        FAIL() << "Lost wakeup in round " << round << " (fresh timer)";
        return;
      }
      EXPECT_EQ(last_ec.load(std::memory_order_relaxed), 0);
    } else if (mode == 1) {
      // Reuse an inactive timer -> active heap -> expire.
      (void)reusable_inactive.expires_after(std::chrono::microseconds(50));
      auto op = bexec::connect(reusable_inactive.async_wait(),
                               sem_receiver{&done, &last_ec, &stopped_count});
      bexec::start(op);
      ok = done.try_acquire_for(std::chrono::seconds(2));
      if (!ok) {
        (void)reusable_inactive.cancel();
        (void)context.stop();
        for (auto& w : workers) w.join();
        FAIL() << "Lost wakeup in round " << round << " (reused inactive)";
        return;
      }
      EXPECT_EQ(last_ec.load(std::memory_order_relaxed), 0);
    } else {
      // Arm far-future timer, then immediately cancel (or immediate expiry).
      bnio::steady_timer active(context);
      (void)active.expires_after(std::chrono::hours(1));
      auto op = bexec::connect(active.async_wait(),
                               sem_receiver{&done, &last_ec, &stopped_count});
      bexec::start(op);
      if ((round / 3) % 2 == 0) {
        EXPECT_EQ(active.cancel(), 1U);
      } else {
        EXPECT_EQ(active.expires_after(std::chrono::nanoseconds(0)), 1U);
      }
      ok = done.try_acquire_for(std::chrono::seconds(2));
      if (!ok) {
        (void)context.stop();
        for (auto& w : workers) w.join();
        FAIL() << "Lost wakeup in round " << round << " (cancel/expire-now)";
        return;
      }
      EXPECT_EQ(last_ec.load(std::memory_order_relaxed),
                std::make_error_code(std::errc::operation_canceled).value());
    }
    ++completed_rounds;
  }

  (void)context.stop();
  for (auto& w : workers) {
    w.join();
  }
  EXPECT_EQ(completed_rounds, kRounds);
  EXPECT_EQ(stopped_count.load(std::memory_order_acquire), 0);
}

TEST(TimerStressTest, concurrent_postpone_and_sleep_race_no_deadlock) {
  bnio::io_context_options options;
  constexpr unsigned worker_count = 4;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned i = 0; i < worker_count; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }

  struct sem_receiver {
    std::binary_semaphore* done;
    std::atomic<int>* last_ec;
    std::atomic<int>* stopped;
    void set_value(std::error_code ec) noexcept {
      last_ec->store(ec.value(), std::memory_order_relaxed);
      done->release();
    }
    void set_stopped() noexcept {
      stopped->fetch_add(1, std::memory_order_relaxed);
      done->release();
    }
  };

  constexpr int kRounds = 500;
  std::atomic<bool> failed{false};
  std::atomic<int> stopped_count{0};

  // Two external threads each exclusively own one timer (respecting the
  // per-timer serialization contract) and hammer relink_by_expiry / sleep race
  // concurrently with zero unrelated background wakeups.
  auto driver = [&](int tid) {
    bnio::steady_timer timer(context);
    for (int round = 0;
         round < kRounds && !failed.load(std::memory_order_relaxed); ++round) {
      // Phase A: postpone sole active timer with a pending wait (50ms -> 100ms
      // cancels the wait and stages has_ready).
      std::binary_semaphore done_a{0};
      std::atomic<int> ec_a{-1};
      (void)timer.expires_after(std::chrono::milliseconds(50));
      auto op_a = bexec::connect(timer.async_wait(),
                                 sem_receiver{&done_a, &ec_a, &stopped_count});
      bexec::start(op_a);
      if ((round + tid) % 2 == 0) {
        std::this_thread::yield();
      }
      (void)timer.expires_after(std::chrono::milliseconds(100));
      if (!done_a.try_acquire_for(std::chrono::seconds(2))) {
        failed.store(true, std::memory_order_release);
        (void)context.stop();
        return;
      }

      // Phase B: postpone several times without waits, then shorten to 100us
      // and wait.
      (void)timer.expires_after(std::chrono::milliseconds(50));
      (void)timer.expires_after(std::chrono::milliseconds(100));
      (void)timer.expires_after(std::chrono::milliseconds(80));
      (void)timer.expires_after(std::chrono::microseconds(100));
      std::binary_semaphore done_b{0};
      std::atomic<int> ec_b{-1};
      auto op_b = bexec::connect(timer.async_wait(),
                                 sem_receiver{&done_b, &ec_b, &stopped_count});
      bexec::start(op_b);
      if (!done_b.try_acquire_for(std::chrono::seconds(2))) {
        failed.store(true, std::memory_order_release);
        (void)context.stop();
        return;
      }
    }
  };

  std::thread t0(driver, 0);
  std::thread t1(driver, 1);
  t0.join();
  t1.join();

  (void)context.stop();
  for (auto& w : workers) {
    w.join();
  }

  EXPECT_FALSE(failed.load(std::memory_order_acquire))
      << "Lost wakeup or deadlock under concurrent postpone + sleep race";
  EXPECT_EQ(stopped_count.load(std::memory_order_acquire), 0);
}
