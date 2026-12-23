/**
 * @file io_context.cpp
 * @brief io_context construction, destruction, run loop entry.
 */

#include <bnio/async_io/stop_transition.h>
#include <bnio/io_context.h>

#include <atomic>
#include <mutex>
#include <utility>

#include "../async_io/execute_tasks.h"

namespace bnio {

thread_local io_context* io_context::current_context_ = nullptr;
thread_local detail::native_context* io_context::current_worker_native_ =
    nullptr;

io_context::io_context() noexcept : io_context(io_context_options{}) {}

io_context::io_context(const io_context_options& options) noexcept
    : native_options_(options.platform),
      immutable_flags_(options.enable_immediate_io) {
  // One shared hint can start Phase 2. Each backend is responsible for
  // reaching all sleepers after the terminal state is published.
#if defined(BNIO_HAS_IO_CONTEXT_BSD)
  global_state_.wake_open_error = global_state_.wake_channel_.open();
#else
  (void)global_state_.wake_channel_.open();
#endif

  global_state_.timeout_heap = &timers_;
  global_state_.try_fetch_timeout_operations =
      &io_context::try_fetch_timeout_operations_thunk<false>;
  global_state_.fetch_before_wait =
      &io_context::try_fetch_timeout_operations_thunk<true>;
  global_state_.complete_stop = &io_context::complete_stop_thunk;
  global_state_.complete_stop_owner = this;
  timers_.owner = this;
}

io_context::~io_context() noexcept {
  {
    std::lock_guard context_lock(timers_.mutex);
    timers_.clear();
    timers_.owner = nullptr;
    global_state_.timeout_heap = nullptr;
    global_state_.try_fetch_timeout_operations = nullptr;
    global_state_.fetch_before_wait = nullptr;
  }

  // Close the channel under submit_lock after publishing the terminal state:
  // later submissions observe stopping, and no wake can race the close. No
  // Phase-2 work runs here: timers are already cleared above.
  {
    std::lock_guard guard(global_state_.submit_lock);
    global_state_.stop_requested.store(1, std::memory_order_release);
    global_state_.life_state.store(
        static_cast<int>(async_io::stop_transition::stopping),
        std::memory_order_release);
    global_state_.complete_stop = nullptr;
    global_state_.complete_stop_owner = nullptr;
    global_state_.wake_channel_.close();
  }
}

bool io_context::is_open() const noexcept {
  // The backend is selected at compile time and construction always
  // succeeds; run() probes runtime availability and reports it via error_code.
  return true;
}

bool io_context::can_start_run() const noexcept {
  // Phase 1 alone already rejects entry; the Phase-2 states reject as well.
  return global_state_.stop_requested.load(std::memory_order_acquire) == 0 &&
         accepts_shared_work();
}

void io_context::drain_without_worker_slot(
    std::unique_lock<std::mutex>& lock) noexcept {
  // An empty queue cannot tell join() whether another drainer still owns
  // a batch. Register while the caller's zero-worker observation is current.
  // Receivers may re-enter stop(), so all callbacks run outside this lock.
  ++shutdown_.drains;
  lock.unlock();
  drain_shared_queues_for_stop();
  lock.lock();
  --shutdown_.drains;
  // Keep the lock through notification. The last joiner may observe
  // quiescence as soon as we unlock.
  shutdown_.changed.notify_all();
}

void io_context::release_worker_slot() noexcept {
  std::unique_lock lock(shutdown_.mutex);
  if (global_state_.running_workers.fetch_sub(1, std::memory_order_acq_rel) !=
      1) {
    return;
  }
  // The last slot and its fallback drain are exchanged under one lock.
  // This also covers a failed open, where native finish() never ran.
  if (is_stopped()) {
    drain_without_worker_slot(lock);
  } else {
    shutdown_.changed.notify_all();
  }
}

std::error_code io_context::run() noexcept {
  {
    std::lock_guard lock(shutdown_.mutex);
    // Once a joiner has observed both counts at zero, no later run may
    // acquire a slot, even to drain an already stopped context.
    if (shutdown_.sealed) {
      return std::make_error_code(std::errc::operation_canceled);
    }
    global_state_.running_workers.fetch_add(1, std::memory_order_acq_rel);
  }

  if (!can_start_run()) {
    // No native finish() will run on this worker; deliver the shared work it
    // would otherwise leave behind.
    drain_shared_queues_for_stop();
    release_worker_slot();
    return std::make_error_code(std::errc::operation_canceled);
  }

  const std::error_code result = run_native_loop();
  release_worker_slot();
  return result;
}

std::error_code io_context::run_native_loop() noexcept {
  // Destroy the native context (including queue_exit) before run() releases
  // its worker slot. A failed open has no work to drain on its own.
  detail::native_context ctx;
  const int open_result = ctx.queue_init(native_options_);
  ctx.set_global_state(&global_state_);
  if (open_result < 0) {
#if defined(BNIO_HAS_IO_CONTEXT_BSD)
    return std::error_code(-open_result, std::generic_category());
#else
    // Preserve the documented Linux ring-open mapping.
    return std::make_error_code(std::errc::not_enough_memory);
#endif
  }
  if (!can_start_run()) {
    // A stop raced the open. No native loop will take the queued work.
    drain_shared_queues_for_stop();
    (void)ctx.stop();
    return std::make_error_code(std::errc::operation_canceled);
  }

  // Nested run() temporarily replaces both thread-local publication paths.
  auto* previous_context = std::exchange(current_context_, this);
  auto* previous_worker = std::exchange(current_worker_native_, &ctx);
  ctx.run();
  current_worker_native_ = previous_worker;
  current_context_ = previous_context;
  return std::error_code(-ctx.enter_run_error(), std::generic_category());
}

int io_context::stop() noexcept {
  request_stop();
  std::unique_lock lock(shutdown_.mutex);
  if (!shutdown_.sealed && global_state_.running_workers.load() == 0) {
    drain_without_worker_slot(lock);
  }
  return 0;
}

void io_context::request_stop() noexcept {
  // Phase 1: the flag and a wake hint only. No lock, no timer access, no
  // state transition, no drain; safe from an async signal handler.
  global_state_.stop_requested.store(1, std::memory_order_release);
  (void)global_state_.wake_channel_.wake();
}

void io_context::complete_stop() noexcept {
  constexpr int k_none = static_cast<int>(async_io::stop_transition::none);
  constexpr int k_aborting =
      static_cast<int>(async_io::stop_transition::aborting);
  constexpr int k_stopping =
      static_cast<int>(async_io::stop_transition::stopping);

  if (global_state_.life_state.load(std::memory_order_acquire) == k_stopping) {
    return;
  }

  // Elect exactly one Phase-2 transition.
  int expected = k_none;
  if (!global_state_.life_state.compare_exchange_strong(
          expected, k_aborting, std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    // Another caller is mid-transition (or already finished it); a loser
    // returns only once stopping is visible.
    while (global_state_.life_state.load(std::memory_order_acquire) ==
           k_aborting) {
      global_state_.life_state.wait(k_aborting, std::memory_order_acquire);
    }
    return;
  }

  // Abort timer waits before stopping is visible, so a worker entering its
  // finish drain observes the full timers_.ready list.
  abort_pending_timer_waits();

  // Order stopping after accepted submissions and, on Linux, the last
  // shared eventfd read. No worker can drain the final wake below.
  {
    std::lock_guard<std::mutex> guard(global_state_.submit_lock);
    global_state_.life_state.store(k_stopping, std::memory_order_release);
  }
  global_state_.life_state.notify_all();

  // A worker parked in the kernel may be the only thread that can observe the
  // terminal state, so every sleeping worker is woken through the
  // backend-native mechanism.
  global_state_.wake_all_sleeping();
}

void io_context::complete_stop_thunk(void* state) noexcept {
  static_cast<io_context*>(state)->complete_stop();
}

void io_context::join_internal() noexcept {
  // Closing shared admission is independent of waiting for callbacks.
  // Drive it here even when the context has never had a worker.
  request_stop();
  complete_stop();

  std::unique_lock lock(shutdown_.mutex);
  const auto no_workers = [this] {
    return global_state_.running_workers.load() == 0;
  };
  shutdown_.changed.wait(lock, no_workers);
  if (shutdown_.sealed) {
    return;
  }
  drain_without_worker_slot(lock);

  // Never count ourselves while waiting for another join. A late run can
  // enter during the drain, so recheck both counts before closing entry.
  shutdown_.changed.wait(lock,
                         [&] { return no_workers() && shutdown_.drains == 0; });
  shutdown_.sealed = true;
}

bool io_context::drain_ready_timers() noexcept {
  detail::timer_operation_base* ready;
  {
    std::lock_guard lock(timers_.mutex);
    ready = std::exchange(timers_.ready, nullptr);
  }
  if (ready == nullptr) return false;

  // Phase 2 only cancels pending waits. Each ready wait retains the result
  // selected when it was staged, including a prior value or token stop.
  do {
    auto* current = ready;
    ready = std::exchange(current->timer_next_, nullptr);
    current->execute();
  } while (ready != nullptr);
  return true;
}

void io_context::drain_shared_queues_for_stop() noexcept {
  // Phase 2 closes shared admission. Workers may still finish alongside us.
  // Each pop transfers exclusive ownership, and no queue lock spans a call
  // into user code. Scan all sources even when the first one had work.
  complete_stop();
  for (;;) {
    const bool cpu =
        async_io::detail::execute_tasks(global_state_.pop_cpu_all());
    const bool io = global_state_.drain_io_stopped();
    const bool timers = drain_ready_timers();
    if (!cpu && !io && !timers) return;
  }
}

io_context::join_sender io_context::join() noexcept {
  return join_sender(*this);
}

bool io_context::is_in_context() const noexcept {
  return current_context_ == this;
}

io_context::dispatch_scheduler io_context::get_dispatch_scheduler() noexcept {
  return dispatch_scheduler(*this);
}

io_context::post_scheduler io_context::get_post_scheduler() noexcept {
  return post_scheduler(*this);
}

io_context::defer_scheduler io_context::get_defer_scheduler() noexcept {
  return defer_scheduler(*this);
}

}  // namespace bnio
