#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <vector>

#include "../../support/io_context/io_context_runtime_test_support.h"

namespace {

struct ordered_timer_receiver {
  std::shared_ptr<shared_state> state = std::make_shared<shared_state>();
  bnio::io_context* context = nullptr;
  std::atomic<unsigned>* next_order = nullptr;
  std::atomic<unsigned>* observed_order = nullptr;
  std::atomic<unsigned>* completions = nullptr;

  void set_value(std::error_code ec) noexcept {
    if (ec) {
      state->signal = signal_kind::error;
      state->error = ec;
    } else {
      state->signal = signal_kind::value;
      observed_order->store(
          next_order->fetch_add(1, std::memory_order_acq_rel) + 1,
          std::memory_order_release);
    }
    complete();
  }

  void set_stopped() noexcept {
    state->signal = signal_kind::stopped;
    complete();
  }

 private:
  void complete() noexcept {
    if (completions->fetch_add(1, std::memory_order_acq_rel) + 1 == 2) {
      (void)context->stop();
    }
  }
};

TEST(SteadyTimerTest, relative_expiry_saturates_instead_of_wrapping) {
  using timer = bnio::steady_timer;
  bnio::io_context context;
  timer far(context, timer::duration::max());
  EXPECT_EQ(far.expiry(), timer::time_point::max());
  EXPECT_EQ(far.expires_after(std::chrono::seconds::min()), 0u);
  EXPECT_EQ(far.expiry(), timer::time_point::min());
  using unsigned_seconds = std::chrono::duration<std::uint64_t>;
  EXPECT_EQ(far.expires_after(unsigned_seconds::max()), 0u);
  EXPECT_EQ(far.expiry(), timer::time_point::max());
  using real_seconds = std::chrono::duration<double>;
  EXPECT_EQ(far.expires_after(real_seconds::max()), 0u);
  EXPECT_EQ(far.expiry(), timer::time_point::max());
  EXPECT_EQ(far.expires_after(real_seconds::min()), 0u);
  EXPECT_EQ(far.expiry(), timer::time_point::min());
  const auto before = timer::clock::now();
  EXPECT_EQ(
      far.expires_after(real_seconds{std::numeric_limits<double>::quiet_NaN()}),
      0u);
  EXPECT_GE(far.expiry(), before);
  EXPECT_LE(far.expiry(), timer::clock::now());
}

TEST(SteadyTimerTest, steady_timer_completes) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::milliseconds(1)), 0);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, steady_timer_with_explicit_expiry) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  using clock = bnio::steady_timer::clock;
  auto soon = clock::now() + std::chrono::milliseconds(1);
  bnio::steady_timer timer(context, soon);

  EXPECT_EQ(timer.expiry(), soon);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, inactive_timer_wait_completes_on_loop_check) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  // The default expiry is now, so registration puts this timer on the
  // inactive list. Starting a wait must enter the timer-ready list and
  // complete during the next passive loop check, without native timer
  // submission.
  bnio::steady_timer timer(context);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto operation = bexec::connect(timer.async_wait(), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, steady_timer_cancel_stops_wait) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);

  EXPECT_EQ(timer.cancel(), 1);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::make_error_code(std::errc::operation_canceled));
}

TEST(SteadyTimerTest, steady_timer_expires_after_stops_old_wait) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);

  EXPECT_EQ(timer.expires_after(std::chrono::milliseconds(1)), 1);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::make_error_code(std::errc::operation_canceled));
}

TEST(SteadyTimerTest, steady_timer_rearms_after_cancel) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  unsigned completions = 0;
  void_receiver canceled_receiver;
  canceled_receiver.context = &context;
  canceled_receiver.completions = &completions;
  canceled_receiver.target = 2;
  auto canceled_state = canceled_receiver.state;
  auto canceled_operation =
      bexec::connect(timer.async_wait(), std::move(canceled_receiver));
  bexec::start(canceled_operation);

  EXPECT_EQ(timer.cancel(), 1);
  EXPECT_EQ(timer.expires_after(std::chrono::milliseconds(1)), 0);

  void_receiver rearmed_receiver;
  rearmed_receiver.context = &context;
  rearmed_receiver.completions = &completions;
  rearmed_receiver.target = 2;
  auto rearmed_state = rearmed_receiver.state;
  auto rearmed_operation =
      bexec::connect(timer.async_wait(), std::move(rearmed_receiver));
  bexec::start(rearmed_operation);

  context.run();

  EXPECT_EQ(completions, 2);
  EXPECT_EQ(canceled_state->signal, signal_kind::error);
  EXPECT_EQ(canceled_state->error,
            std::make_error_code(std::errc::operation_canceled));
  EXPECT_EQ(rearmed_state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, steady_timer_multiple_waits_complete) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::milliseconds(1)), 0);

  unsigned completions = 0;
  void_receiver first;
  first.context = &context;
  first.completions = &completions;
  first.target = 2;
  auto first_state = first.state;

  void_receiver second;
  second.context = &context;
  second.completions = &completions;
  second.target = 2;
  auto second_state = second.state;

  auto first_sender = timer.async_wait();
  auto second_sender = timer.async_wait();
  auto first_operation =
      bexec::connect(std::move(first_sender), std::move(first));
  auto second_operation =
      bexec::connect(std::move(second_sender), std::move(second));
  bexec::start(first_operation);
  bexec::start(second_operation);
  context.run();

  EXPECT_EQ(completions, 2);
  EXPECT_EQ(first_state->signal, signal_kind::value);
  EXPECT_EQ(second_state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, steady_timer_cancel_counts_all_queued_waits) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  unsigned completions = 0;
  void_receiver first;
  first.context = &context;
  first.completions = &completions;
  first.target = 2;
  auto first_state = first.state;

  void_receiver second;
  second.context = &context;
  second.completions = &completions;
  second.target = 2;
  auto second_state = second.state;

  auto first_operation = bexec::connect(timer.async_wait(), std::move(first));
  auto second_operation = bexec::connect(timer.async_wait(), std::move(second));
  bexec::start(first_operation);
  bexec::start(second_operation);

  EXPECT_EQ(timer.cancel(), 2);
  context.run();

  EXPECT_EQ(completions, 2);
  EXPECT_EQ(first_state->signal, signal_kind::error);
  EXPECT_EQ(second_state->signal, signal_kind::error);
  // timer.cancel() aborts every queued wait via operation_canceled.
  EXPECT_EQ(first_state->error,
            std::make_error_code(std::errc::operation_canceled));
  EXPECT_EQ(second_state->error,
            std::make_error_code(std::errc::operation_canceled));
}

TEST(SteadyTimerTest, timer_destruction_after_stop_does_not_post) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  std::optional<bnio::steady_timer> timer;
  timer.emplace(context);
  EXPECT_EQ(timer->expires_after(std::chrono::seconds(30)), 0);

  void_receiver receiver;
  auto operation = bexec::connect(timer->async_wait(), std::move(receiver));
  bexec::start(operation);

  EXPECT_GE(context.stop(), 0);
  timer.reset();
}

TEST(SteadyTimerTest, steady_timer_move_stops_old_wait) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  unsigned completions = 0;
  void_receiver receiver;
  receiver.context = &context;
  receiver.completions = &completions;
  receiver.target = 2;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);

  bnio::steady_timer moved_timer(std::move(timer));
  EXPECT_EQ(moved_timer.expires_after(std::chrono::milliseconds(1)), 0);

  void_receiver moved_receiver;
  moved_receiver.context = &context;
  moved_receiver.completions = &completions;
  moved_receiver.target = 2;
  auto moved_state = moved_receiver.state;
  auto moved_sender = moved_timer.async_wait();
  auto moved_operation =
      bexec::connect(std::move(moved_sender), std::move(moved_receiver));
  bexec::start(moved_operation);
  context.run();

  EXPECT_EQ(completions, 2);
  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::make_error_code(std::errc::operation_canceled));
  EXPECT_EQ(moved_state->signal, signal_kind::value);
}

TEST(SteadyTimerTest, steady_timer_pre_stopped_token_stops_wait) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());
  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  stopped_void_receiver receiver;
  receiver.context = &context;
  receiver.env = stop_env{source.get_token()};
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  // Contract: a stop token already canceled at start() is observed by the
  // timer wait and completes via set_stopped (not
  // set_value(operation_canceled)).
  EXPECT_EQ(state->signal, signal_kind::stopped);
}

TEST(SteadyTimerTest, passive_timer_wakes_workers_for_an_earlier_deadline) {
  constexpr unsigned worker_count = 4;
  bnio::io_context_options options;
  options.concurrency_hint = worker_count;
  bnio::io_context context(options);
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  std::atomic<unsigned> completions{0};
  std::atomic<unsigned> next_order{0};
  std::atomic<unsigned> first_order{0};
  std::atomic<unsigned> second_order{0};
  bnio::steady_timer first_timer(context);
  // This timer is registered before any native worker exists. The passive
  // timer heap must therefore be observed by the later run() workers without
  // relying on a construction-time primary context.
  EXPECT_EQ(first_timer.expires_after(std::chrono::milliseconds(500)), 0);

  ordered_timer_receiver first_receiver;
  first_receiver.context = &context;
  first_receiver.completions = &completions;
  first_receiver.next_order = &next_order;
  first_receiver.observed_order = &first_order;
  auto first_state = first_receiver.state;
  auto first_operation =
      bexec::connect(first_timer.async_wait(), std::move(first_receiver));
  bexec::start(first_operation);

  // Synchronization: post a schedule task that runs once workers enter
  // the run loop, then spin-wait for it before publishing the second timer.
  std::atomic<bool> workers_active{false};
  struct workers_active_receiver {
    std::atomic<bool>* flag;
    void set_value(std::error_code) noexcept {
      flag->store(true, std::memory_order_release);
    }
    void set_stopped() noexcept {
      flag->store(true, std::memory_order_release);
    }
  };
  auto schedule_sender = context.get_post_scheduler().schedule();
  auto schedule_op =
      bexec::connect(schedule_sender, workers_active_receiver{&workers_active});
  bexec::start(schedule_op);

  std::vector<std::thread> workers;
  workers.reserve(worker_count);
  for (unsigned index = 0; index < worker_count; ++index) {
    workers.emplace_back([&context] { context.run(); });
  }

  // Spin until at least one worker has executed the schedule task, confirming
  // workers are active and have likely parked on the passive timer heap.
  {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!workers_active.load(std::memory_order_acquire)) {
      if (std::chrono::steady_clock::now() >= deadline) {
        FAIL() << "Timed out waiting for workers to become active";
      }
      std::this_thread::yield();
    }
    // Brief margin to let workers settle into the passive wait before
    // publishing the shorter deadline.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  // Publish a shorter deadline. Registering it must wake a worker so its
  // passive wait timeout is recomputed.
  bnio::steady_timer second_timer(context);
  EXPECT_EQ(second_timer.expires_after(std::chrono::milliseconds(20)), 0);

  ordered_timer_receiver second_receiver;
  second_receiver.context = &context;
  second_receiver.completions = &completions;
  second_receiver.next_order = &next_order;
  second_receiver.observed_order = &second_order;
  auto second_state = second_receiver.state;
  auto second_operation =
      bexec::connect(second_timer.async_wait(), std::move(second_receiver));
  bexec::start(second_operation);

  for (std::thread& worker : workers) {
    worker.join();
  }

  EXPECT_EQ(completions.load(std::memory_order_acquire), 2);
  EXPECT_EQ(first_state->signal, signal_kind::value);
  EXPECT_EQ(second_state->signal, signal_kind::value);
  EXPECT_EQ(second_order.load(std::memory_order_acquire), 1);
  EXPECT_EQ(first_order.load(std::memory_order_acquire), 2);
}

// Contract coverage for io_context::stop() aborting an inflight timer wait:
// the completion must be set_value(operation_canceled), not set_stopped.
// Timer-object API cancellations (cancel()/expires_after()) also complete
// via set_value(operation_canceled); this test exercises the pure
// io_context::stop() path.
TEST(SteadyTimerTest, inflight_timer_wait_aborted_by_io_context_stop) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  void_receiver receiver;
  // context=nullptr: receiver does NOT self-stop; the main thread calls
  // context.stop() to interrupt the inflight wait.
  receiver.context = nullptr;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);

  // Synchronization: post a schedule task that runs once the worker enters
  // the run loop, confirming the worker is active and parked on the timer
  // before we call stop().
  std::atomic<bool> worker_active{false};
  struct active_receiver {
    std::atomic<bool>* flag;
    void set_value(std::error_code) noexcept {
      flag->store(true, std::memory_order_release);
    }
    void set_stopped() noexcept {
      flag->store(true, std::memory_order_release);
    }
  };
  auto schedule_sender = context.get_post_scheduler().schedule();
  auto schedule_op =
      bexec::connect(schedule_sender, active_receiver{&worker_active});
  bexec::start(schedule_op);

  std::thread worker([&context] { context.run(); });

  {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!worker_active.load(std::memory_order_acquire)) {
      if (std::chrono::steady_clock::now() >= deadline) {
        (void)context.stop();
        worker.join();
        FAIL() << "Timed out waiting for worker to become active";
      }
      std::this_thread::yield();
    }
  }

  // Worker is parked on the 30s timer. Interrupt via io_context::stop().
  EXPECT_GE(context.stop(), 0);
  worker.join();

  // Contract: context stop aborting an inflight timer wait completes via
  // set_value(operation_canceled), not set_stopped.
  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::make_error_code(std::errc::operation_canceled));
}

TEST(SteadyTimerTest, steady_timer_move_assignment) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::seconds(30)), 0);

  bnio::steady_timer other(context);
  EXPECT_EQ(other.expires_after(std::chrono::milliseconds(1)), 0);

  // Move-assign: should cancel timer's wait and take over other's state.
  timer = std::move(other);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
}

// Cover self-assignment guard in move assignment operator.
TEST(SteadyTimerTest, steady_timer_self_move_assignment) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bnio::steady_timer timer(context);
  EXPECT_EQ(timer.expires_after(std::chrono::milliseconds(1)), 0);

  // Self-move-assignment should be a no-op.
  timer = std::move(timer);

  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;

  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
}

// Contract (docs/usage/index.md, docs/design/timer.md): a timer whose slot
// was unregistered (context == nullptr — moved-from, or waits aborted by
// io_context::stop()) is legal to keep using. Its object APIs are safe
// no-ops and its async_wait() completes with set_value(operation_canceled);
// a cancelled receiver stop token wins with set_stopped().
TEST(SteadyTimerTest, moved_from_timer_object_apis_are_safe) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  using clock = bnio::steady_timer::clock;
  bnio::steady_timer t1(context);
  const auto original = clock::now() + std::chrono::seconds(30);
  EXPECT_EQ(t1.expires_at(original), 0U);

  bnio::steady_timer t2(std::move(t1));

  // t1 is moved-from: cancel reports zero canceled waits.
  EXPECT_EQ(t1.cancel(), 0U);
  // expiry() must not dereference a null context and returns the last
  // expiry that was set on this object.
  EXPECT_EQ(t1.expiry(), original);
  // Expiry replacement on a moved-from timer cancels nothing and still
  // updates the saved expiry (write-through).
  EXPECT_EQ(t1.expires_after(std::chrono::milliseconds(1)), 0U);
  const auto later = clock::now() + std::chrono::seconds(60);
  EXPECT_EQ(t1.expires_at(later), 0U);
  EXPECT_EQ(t1.expiry(), later);

  // async_wait() on a moved-from timer completes inline with
  // set_value(operation_canceled) (no token in this receiver's env).
  void_receiver wait_receiver;
  wait_receiver.context = nullptr;
  auto wait_state = wait_receiver.state;
  auto wait_sender = t1.async_wait();
  auto wait_operation =
      bexec::connect(std::move(wait_sender), std::move(wait_receiver));
  bexec::start(wait_operation);
  EXPECT_EQ(wait_state->signal, signal_kind::error);
  EXPECT_EQ(wait_state->error,
            std::make_error_code(std::errc::operation_canceled));

  // Move-assigning a moved-from timer unregisters t2; the same four APIs
  // must stay safe on t2 afterwards.
  t2 = std::move(t1);
  EXPECT_EQ(t2.cancel(), 0U);
  EXPECT_EQ(t2.expiry(), original);
  EXPECT_EQ(t2.expires_after(std::chrono::milliseconds(1)), 0U);

  void_receiver t2_receiver;
  t2_receiver.context = nullptr;
  auto t2_state = t2_receiver.state;
  auto t2_sender = t2.async_wait();
  auto t2_operation =
      bexec::connect(std::move(t2_sender), std::move(t2_receiver));
  bexec::start(t2_operation);
  EXPECT_EQ(t2_state->signal, signal_kind::error);
  EXPECT_EQ(t2_state->error,
            std::make_error_code(std::errc::operation_canceled));

  // Both destructors must unregister nothing and not crash.
}

// Same contract through the context-stop window: after stop() returns, the
// abort (abort_pending_timer_waits) has unregistered every surviving timer
// slot, so the object APIs and async_wait() must stay null-safe.
TEST(SteadyTimerTest, timer_object_apis_are_safe_after_context_stop) {
  auto context = std::make_unique<bnio::io_context>();
  if (!context_available(*context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  using clock = bnio::steady_timer::clock;
  bnio::steady_timer timer(*context);
  const auto original = clock::now() + std::chrono::seconds(30);
  EXPECT_EQ(timer.expires_at(original), 0U);

  EXPECT_GE(context->stop(), 0);

  EXPECT_EQ(timer.cancel(), 0U);
  EXPECT_EQ(timer.expiry(), original);
  const auto later = clock::now() + std::chrono::seconds(60);
  EXPECT_EQ(timer.expires_at(later), 0U);
  EXPECT_EQ(timer.expiry(), later);

  void_receiver receiver;
  receiver.context = nullptr;
  auto state = receiver.state;
  auto sender = timer.async_wait();
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::make_error_code(std::errc::operation_canceled));
}

TEST(SteadyTimerTest, wait_connected_before_stop_is_rejected_at_start) {
  for (bool cancel_token : {false, true}) {
    SCOPED_TRACE(cancel_token);
    bnio::io_context context;
    bnio::steady_timer timer(context);
    bexec::inplace_stop_source source;
    unsigned calls = 0;
    stopped_void_receiver receiver;
    receiver.env = stop_env{source.get_token()};
    receiver.completions = &calls;
    const auto state = receiver.state;
    auto op = bexec::connect(timer.async_wait(), std::move(receiver));

    // No worker can pick up a completion staged after this drain.
    context.stop();
    if (cancel_token) {
      source.request_stop();
    }
    bexec::start(op);
    EXPECT_EQ(calls, 1U);
    EXPECT_EQ(state->signal,
              cancel_token ? signal_kind::stopped : signal_kind::error);
    if (!cancel_token) {
      EXPECT_EQ(state->error, std::errc::operation_canceled);
    }

    context.stop();  // Drain late publications before destroying op on failure.
    EXPECT_EQ(calls, 1U);
  }
}

TEST(SteadyTimerTest, timer_created_after_stop_cannot_outlive_join_with_waits) {
  bnio::io_context context;
  context.stop();
  const auto expiry = bnio::steady_timer::time_point::max();
  bnio::steady_timer timer(context, expiry);
  EXPECT_FALSE(timer.has_context());
  EXPECT_EQ(timer.expiry(), expiry);

  unsigned calls = 0;
  void_receiver receiver;
  receiver.completions = &calls;
  const auto state = receiver.state;
  auto op = bexec::connect(timer.async_wait(), std::move(receiver));
  bexec::start(op);
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(state->error, std::errc::operation_canceled);

  struct joined {
    bool& done;
    void set_value() noexcept { done = true; }
  };
  bool done = false;
  auto barrier = bexec::connect(context.join(), joined{done});
  bexec::start(barrier);
  EXPECT_TRUE(done);
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(timer.cancel(), 0U);
  context.stop();
  EXPECT_EQ(calls, 1U);
}

TEST(SteadyTimerTest, connected_wait_uses_registration_at_start) {
  bnio::io_context old_context;
  bnio::io_context new_context;
  bnio::steady_timer timer(old_context);
  void_receiver receiver;
  const auto state = receiver.state;
  auto op = bexec::connect(timer.async_wait(), std::move(receiver));

  timer =
      bnio::steady_timer(new_context, bnio::steady_timer::time_point::max());
  bexec::start(op);
  old_context.stop();
  EXPECT_EQ(state->signal, signal_kind::none);
  EXPECT_EQ(timer.cancel(), 1U);
  new_context.stop();
  EXPECT_EQ(state->error, std::errc::operation_canceled);
}

}  // namespace
