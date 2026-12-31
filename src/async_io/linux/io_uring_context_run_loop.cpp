/**
 * @file io_uring_context_run_loop.cpp
 * @brief io_uring_context event loop: run, spin, wait, and finish phases.
 */

#include <bnio/async_io/detail/task_queue.h>

#include <cassert>
#include <cerrno>
#include <utility>

#include "../cpu_batch.h"
#include "../io_batch.h"
#include "../wait_deadline.h"
#include "io_uring_context_internal.h"

namespace bnio::async_io::linux_native {

bool io_uring_context::enter_run() noexcept {
  bool expected_active = false;
  if (!run_state_.run_active.compare_exchange_strong(
          expected_active, true, std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    return false;
  }
  // Only the CAS winner checks state; losers must not assert on a value left
  // by a previous run cycle (a stop may leave the state non-running).
  assert_running();

  if (!is_open()) {
    run_state_.run_active.store(false, std::memory_order_release);
    return false;
  }

  // With SINGLE_ISSUER | R_DISABLED this makes the run-loop thread the
  // designated issuer before any SQE is submitted.
  const int enable_result = enable_ring();
  if (enable_result < 0) {
    // enable_ring() runs before awake_workers is incremented below.
    enter_run_error_ = enable_result;
    return fail_enter_run(/*awake_worker_added=*/false);
  }

  current_context_ = this;
  run_state_.waiting.store(false, std::memory_order_release);
  global_state_->awake_workers.fetch_add(1, std::memory_order_acq_rel);
  const int result = arm_wake_polls(/*retry=*/false);
  if (result < 0) {
    enter_run_error_ = result;
    return fail_enter_run(/*awake_worker_added=*/true);
  }
  return true;
}

bool io_uring_context::fail_enter_run(bool awake_worker_added) noexcept {
  // run() must not return while posted operations still owe terminal calls:
  // deliver them through finish() (receivers run on this thread) before
  // bailing out. finish() tolerates the broken ring.
  finish();
  if (awake_worker_added) {
    global_state_->leave_awake_worker();
  }
  run_state_.run_active.store(false, std::memory_order_release);
  return false;
}

void io_uring_context::run() noexcept {
  io_uring_context* previous_context = current_context_;
  if (!enter_run()) {
    current_context_ = previous_context;
    return;
  }

  async_io::detail::run_worker([this] { return handle_run_ready_tasks(); },
                               [this] { return handle_wait_for_work(); });
  finish();

  // Unregister the local state before it is destroyed, so a concurrent
  // directed wakeup can never touch a dangling local_state.
  unregister_local_state();

  current_context_ = previous_context;
  global_state_->leave_awake_worker();
  run_state_.run_active.store(false, std::memory_order_release);
}

int io_uring_context::stop() noexcept {
  context_state expected = context_state::running;
  if (!run_state_.state.compare_exchange_strong(
          expected, context_state::finishing, std::memory_order_acq_rel,
          std::memory_order_acquire) &&
      expected != context_state::finishing) {
    return 0;
  }

  // Before binding there can be no waiter. A later run observes finishing.
  return global_state_ ? signal_eventfd() : 0;
}

bool io_uring_context::is_in_context() const noexcept {
  return current_context_ == this;
}

io_uring_operation_base* io_uring_context::fetch_cpu_task() noexcept {
  // Local queue first (locality), then shared.
  if (io_uring_operation_base* operations = local_state_.pop_cpu_all()) {
    return operations;
  }
  return global_state_->pop_cpu_all();
}

bool io_uring_context::run_cpu_batch() noexcept {
  return async_io::detail::execute_tasks(fetch_cpu_task());
}

bool io_uring_context::consume_timeout_operations() noexcept {
  if (global_state_->timeout_heap == nullptr ||
      global_state_->try_fetch_timeout_operations == nullptr) {
    return false;
  }

  async_io::time_point deadline{};
  io_uring_operation_base* operations = nullptr;
  if (!global_state_->try_fetch_timeout_operations(global_state_->timeout_heap,
                                                   deadline, operations) ||
      operations == nullptr) {
    return false;
  }

  local_state_.push_cpu(operations);
  return true;
}

io_uring_context::run_phase
io_uring_context::handle_run_ready_tasks() noexcept {
  const auto run_batch = [this]() noexcept {
    local_task_budget_ = options_.local_queue_threshold;
    (void)collect_ready_cqes();
    return run_cpu_batch();
  };
  if (async_io::detail::run_cpu_batches(options_.cpu_batch_interval,
                                        run_batch)) {
    // Either batch can request stop. The extra shared batch does not
    // count toward the next interval or replace the timer and I/O checks.
    if (should_finish()) return run_phase::finish_drain;
    (void)global_state_->drain_cpu_all();
    if (should_finish()) return run_phase::finish_drain;
    (void)consume_timeout_operations();
    (void)consume_io_tasks();
    return run_phase::run_ready_tasks;
  }

  if (consume_timeout_operations()) {
    return run_phase::run_ready_tasks;
  }

  if (consume_io_tasks()) {
    return run_phase::run_ready_tasks;
  }

  return should_finish() ? run_phase::finish_drain : run_phase::wait_for_work;
}

io_uring_context::run_phase io_uring_context::handle_wait_for_work() noexcept {
  const run_phase spin_result = spin_for_work();
  if (spin_result != run_phase::wait_for_work) {
    return spin_result;
  }

  return wait_for_io_work();
}

io_uring_context::run_phase io_uring_context::spin_for_work() noexcept {
  // Bounded busy-spin: check CQEs, CPU tasks, and timers up to
  // wait_spin_count times to avoid the syscall cost of a quick completion.
  for (unsigned round = 0; round < options_.wait_spin_count; ++round) {
    if (collect_ready_cqes() || run_cpu_batch() ||
        consume_timeout_operations()) {
      return run_phase::run_ready_tasks;
    }
    if (should_finish()) {
      return run_phase::finish_drain;
    }
  }

  return run_phase::wait_for_work;
}

io_uring_context::run_phase io_uring_context::wait_for_io_work() noexcept {
  // Mark this worker sleeping so publishers can wake it via eventfd.
  begin_wait();

  if (has_pending_work_for_wait() || should_finish()) {
    end_wait();
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  __kernel_timespec timeout{};
  __kernel_timespec* timeout_pointer = nullptr;
  const run_phase timeout_result =
      prepare_wait_timeout(timeout, timeout_pointer);
  if (timeout_result != run_phase::wait_for_work) {
    end_wait();
    return timeout_result;
  }

  const bool yielded_wait = std::exchange(deferred_io_yielded_, false);
  if (yielded_wait) {
    async_io::detail::cap_deferred_io_wait_timeout(timeout, timeout_pointer);
  }

  const run_phase rearmed = rearm_wake_polls_for_wait();
  if (rearmed != run_phase::wait_for_work) {
    end_wait();
    return rearmed;
  }

  // Invariant: io_uring_enter below is never entered unbounded without a
  // wake source. A submitted poll may still be in the SQ, so the terminal
  // wake must stay readable. A timeout or graceful I/O can also end the wait.
  const int wait_result = wait_for_cqe_event(timeout_pointer);
  end_wait();

  if (yielded_wait && wait_result == -ETIME) {
    global_state_->clear_last_io_deferrer(&local_state_);
    deferred_io_yield_skips_ = 0;
  }

  // -EINTR is a spurious wakeup (e.g. a signal-driven stop()), never fatal;
  // it falls through to the re-evaluation below.
  if (wait_result < 0 && wait_result != -ETIME && wait_result != -EINTR &&
      !should_finish()) {
    loop_error_ = wait_result;
    return run_phase::finish_drain;
  }

  if (collect_pending_work()) {
    return run_phase::run_ready_tasks;
  }

  if (timeout_pointer != nullptr) {
    return run_phase::run_ready_tasks;
  }

  return should_finish() ? run_phase::finish_drain : run_phase::wait_for_work;
}

bool io_uring_context::has_pending_io_for_wait() noexcept {
  if (pending_io_retry_ != nullptr || local_state_.io_head != nullptr) {
    return true;
  }
  bool yielded = false;
  const auto* skip_deferrer =
      deferred_io_yield_skips_ < async_io::detail::k_max_deferred_io_yield_skips
          ? &local_state_
          : nullptr;
  if (global_state_->has_io_work_or_yield(skip_deferrer, yielded)) {
    return true;
  }
  if (yielded) {
    deferred_io_yielded_ = true;
  } else {
    deferred_io_yield_skips_ = 0;
    deferred_io_yielded_ = false;
  }
  return false;
}

bool io_uring_context::has_pending_work_for_wait() noexcept {
  return collect_ready_cqes() || local_state_.cpu_head != nullptr ||
         global_state_->has_cpu_work() || consume_timeout_operations() ||
         has_pending_io_for_wait();
}

bool io_uring_context::collect_pending_work() noexcept {
  return collect_ready_cqes() || run_cpu_batch() ||
         consume_timeout_operations() || consume_io_tasks();
}

io_uring_context::run_phase
io_uring_context::rearm_wake_polls_for_wait() noexcept {
  const int result = arm_wake_polls(/*retry=*/true);
  if (result < 0) {
    if (result == -EAGAIN && !loop_error_) return run_phase::run_ready_tasks;
    loop_error_ = result;
    return run_phase::finish_drain;
  }
  // A skipped poll is safe only with an independent wake source.
  if (result == 0 && should_finish()) return run_phase::finish_drain;
  return run_phase::wait_for_work;
}

io_uring_context::run_phase io_uring_context::prepare_wait_timeout(
    __kernel_timespec& timeout, __kernel_timespec*& timeout_pointer) noexcept {
  // No timer heap configured: block without a deadline.
  if (global_state_->timeout_heap == nullptr ||
      global_state_->try_fetch_timeout_operations == nullptr) {
    return run_phase::wait_for_work;
  }

  async_io::time_point deadline = async_io::time_point::max();
  io_uring_operation_base* timeout_operations = nullptr;
  if (!async_io::detail::wait_deadline(*global_state_, deadline,
                                       timeout_operations)) {
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  if (timeout_operations != nullptr) {
    local_state_.push_cpu(timeout_operations);
  }
  // Runs while the worker is marked sleeping (only from wait_for_io_work());
  // do not execute callbacks before end_wait() unlinks from the suspend list.
  if (timeout_operations != nullptr || local_state_.cpu_head != nullptr ||
      global_state_->has_cpu_work() || has_pending_io_for_wait() ||
      should_finish()) {
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  // No work found; arm the blocking wait with the nearest timer deadline.
  if (deadline != async_io::time_point::max()) {
    async_io::detail::compute_wait_timespec(deadline, timeout);
    timeout_pointer = &timeout;
  }
  return run_phase::wait_for_work;
}

void io_uring_context::complete_pending_stop() noexcept {
  if (global_state_) global_state_->complete_pending_stop();
}

bool io_uring_context::stop_requested() const noexcept {
  return run_state_.state.load(std::memory_order_acquire) !=
         context_state::running;
}

bool io_uring_context::should_finish() noexcept {
  // A shared-phase stop must reach stopping before any worker finishes, so
  // complete the pending transition first. A normal stop() waits for every
  // inflight I/O to produce its CQE, so finish() cannot race them.
  complete_pending_stop();
  if (global_state_->closing_requested()) {
    return true;
  }
  if (stop_requested()) {
    return inflight_io_head_ == nullptr;
  }
  return false;
}

void io_uring_context::drain_local_tasks(bool include_cqe) noexcept {
  for (;;) {
    if (include_cqe) {
      (void)collect_ready_cqes();
    }
    (void)consume_timeout_operations();
    if (!run_cpu_batch()) {
      break;
    }
  }
}

void io_uring_context::finish() noexcept {
  // Reentrant submissions during any drain must not prepare new SQEs.
  run_state_.state.store(context_state::finishing, std::memory_order_release);
  // Error exits reach finish() with phase 2 still pending; close it first so
  // timer waits are aborted before the drain below.
  complete_pending_stop();

  // Deliver every completion, tolerating a broken ring or closed wake channel,
  // so no operation is silently dropped.
  drain_local_tasks(/*include_cqe=*/true);

  // Only a forced exit can still have inflight requests. Retire their
  // ring before a cancellation receiver can release operation storage.
  if (inflight_io_head_ != nullptr) retire_ring();

  // Cancellation receivers can publish more I/O on this worker.
  (void)drain_queued_io();
  do {
    drain_local_tasks(/*include_cqe=*/false);
  } while (consume_io_tasks());

  run_state_.state.store(context_state::finished, std::memory_order_release);
}

}  // namespace bnio::async_io::linux_native
