/**
 * @file kqueue_context_run_loop.cpp
 * @brief kqueue_context event loop: run, spin, wait, and finish phases.
 */

#include <bnio/async_io/detail/task_queue.h>

#include <cerrno>
#include <cstdint>
#include <utility>

#include "../cpu_batch.h"
#include "../io_batch.h"
#include "../wait_deadline.h"
#include "kqueue_context_internal.h"

namespace bnio::async_io::bsd_native {
namespace {

int change_wake_poll(bnio::base::kqueue& queue,
                     const bnio::base::wake_channel& channel,
                     std::uint16_t flags, void* tag = nullptr) noexcept {
  if (!channel.is_open()) return -EBADF;
  bnio::base::event event(static_cast<std::uintptr_t>(channel.read_fd()),
                          EVFILT_READ, flags, 0, 0, tag);
  return queue.control(&event, 1, nullptr, 0, nullptr);
}

}  // namespace

int kqueue_context::register_wake_filters() noexcept {
  // The caller can bind shared state after queue_init(). Only a worker
  // still using local queues at run entry needs its own user event.
  int error;
  if (global_state_) {
    if (global_state_->wake_open_error < 0) {
      return global_state_->wake_open_error;
    }
    error = change_wake_poll(queue_, global_state_->wake_channel_,
                             EV_ADD | EV_CLEAR, wakeup_user_data());
  } else {
    bnio::base::event user(options_.wakeup_ident, EVFILT_USER,
                           EV_ADD | EV_CLEAR, 0, 0, wakeup_user_data());
    error = queue_.control(&user, 1, nullptr, 0, nullptr);
  }
  if (error < 0) return error;
  return change_wake_poll(queue_, local_state_.wake_channel_, EV_ADD | EV_CLEAR,
                          local_wakeup_user_data());
}

bool kqueue_context::enter_run() noexcept {
  bool expected_active = false;
  if (!run_state_.run_active.compare_exchange_strong(
          expected_active, true, std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    return false;
  }
  // Only the CAS winner checks state; losers must not assert on a value left
  // by a previous run cycle.
  assert_running();

  if (!is_open()) {
    run_state_.run_active.store(false, std::memory_order_release);
    return false;
  }

  current_context_ = this;
  run_state_.waiting.store(false, std::memory_order_release);
  enter_run_error_ = register_wake_filters();
  if (enter_run_error_ < 0) {
    // Keep the worker bound while finish() delivers callbacks and cancels
    // queued I/O. No filter failure may lead to a blocking wait.
    run_state_.state.store(context_state::finishing, std::memory_order_release);
    finish();
    run_state_.run_active.store(false, std::memory_order_release);
    return false;
  }

  // Only a worker committed to checking timers may suppress a directed
  // wake. While registration can still fail, publishers wake a sleeper.
  if (global_state_) {
    global_state_->awake_workers.fetch_add(1, std::memory_order_acq_rel);
  }
  return true;
}

void kqueue_context::run() noexcept {
  kqueue_context* previous_context = current_context_;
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
  if (global_state_ != nullptr) {
    global_state_->leave_awake_worker();
  }
  run_state_.run_active.store(false, std::memory_order_release);
}

int kqueue_context::stop() noexcept {
  context_state expected = context_state::running;
  if (!run_state_.state.compare_exchange_strong(
          expected, context_state::finishing, std::memory_order_acq_rel,
          std::memory_order_acquire) &&
      expected != context_state::finishing) {
    return 0;
  }
  return trigger_wakeup();
}

bool kqueue_context::is_in_context() const noexcept {
  return current_context_ == this;
}

kqueue_operation_base* kqueue_context::fetch_cpu_task() noexcept {
  // Local queue first (locality), then shared.
  if (kqueue_operation_base* operations = local_state_.pop_cpu_all()) {
    return operations;
  }
  return global_state_ ? global_state_->pop_cpu_all() : nullptr;
}

bool kqueue_context::run_cpu_batch() noexcept {
  return async_io::detail::execute_tasks(fetch_cpu_task());
}

bool kqueue_context::consume_timeout_operations() noexcept {
  if (global_state_ == nullptr || global_state_->timeout_heap == nullptr ||
      global_state_->try_fetch_timeout_operations == nullptr) {
    return false;
  }

  async_io::time_point deadline{};
  kqueue_operation_base* operations = nullptr;
  if (!global_state_->try_fetch_timeout_operations(global_state_->timeout_heap,
                                                   deadline, operations) ||
      operations == nullptr) {
    return false;
  }

  local_state_.push_cpu(operations);
  return true;
}

kqueue_context::run_phase kqueue_context::handle_run_ready_tasks() noexcept {
  const auto run_batch = [this]() noexcept {
    scheduling_state_.local_task_budget = options_.local_queue_threshold;
    // No inflight I/O means a poll can only waste a syscall.
    if (inflight_io_head_ != nullptr) (void)collect_ready_events(false);
    return run_cpu_batch();
  };
  if (async_io::detail::run_cpu_batches(options_.cpu_batch_interval,
                                        run_batch)) {
    // Either batch can request stop. The extra shared batch does not
    // count toward the next interval or replace the timer and I/O checks.
    if (should_finish()) return run_phase::finish_drain;
    if (global_state_) (void)global_state_->drain_cpu_all();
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

kqueue_context::run_phase kqueue_context::handle_wait_for_work() noexcept {
  const run_phase spin_result = spin_for_work();
  if (spin_result != run_phase::wait_for_work) {
    return spin_result;
  }
  return wait_for_io_work();
}

kqueue_context::run_phase kqueue_context::spin_for_work() noexcept {
  // Bounded busy-spin: check for events and CPU tasks up to wait_spin_count
  // times before falling through to a blocking kevent().
  for (unsigned round = 0; round < options_.wait_spin_count; ++round) {
    if (collect_ready_events(false) || run_cpu_batch() ||
        consume_timeout_operations()) {
      return run_phase::run_ready_tasks;
    }
    if (should_finish()) {
      return run_phase::finish_drain;
    }
  }
  return run_phase::wait_for_work;
}

bool kqueue_context::has_pending_cpu_for_wait() const noexcept {
  return local_state_.cpu_head != nullptr ||
         (global_state_ != nullptr && global_state_->has_cpu_work());
}

bool kqueue_context::has_pending_io_for_wait() noexcept {
  if (local_state_.io_head != nullptr) {
    return true;
  }
  if (global_state_ == nullptr) {
    return false;
  }
  bool yielded = false;
  const auto* skip_deferrer =
      scheduling_state_.deferred_io_yield_skips <
              async_io::detail::k_max_deferred_io_yield_skips
          ? &local_state_
          : nullptr;
  if (global_state_->has_io_work_or_yield(skip_deferrer, yielded)) {
    return true;
  }
  if (yielded) {
    scheduling_state_.deferred_io_yielded = true;
  } else {
    scheduling_state_.deferred_io_yield_skips = 0;
    scheduling_state_.deferred_io_yielded = false;
  }
  return false;
}

kqueue_context::run_phase kqueue_context::wait_for_io_work() noexcept {
  // Mark this worker sleeping so publishers can wake it.
  begin_wait();

  if (collect_ready_events(false) || has_pending_cpu_for_wait() ||
      consume_timeout_operations() || has_pending_io_for_wait() ||
      should_finish()) {
    end_wait();
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  timespec timeout{};
  const timespec* timeout_pointer = nullptr;
  if (compute_io_wait_timeout(timeout, timeout_pointer)) {
    end_wait();
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  const bool yielded_wait =
      std::exchange(scheduling_state_.deferred_io_yielded, false);
  if (yielded_wait) {
    async_io::detail::cap_deferred_io_wait_timeout(timeout, timeout_pointer);
  }
  const bool collected_events = collect_ready_events(true, timeout_pointer);
  end_wait();
  if (yielded_wait && !collected_events && global_state_ != nullptr) {
    global_state_->clear_last_io_deferrer(&local_state_);
    scheduling_state_.deferred_io_yield_skips = 0;
  }

  // A finite wait can expire or be interrupted. In both cases return to
  // the ready phase and compute the next timeout from a fresh snapshot.
  if (collected_events || timeout_pointer != nullptr || run_cpu_batch() ||
      consume_timeout_operations() || consume_io_tasks()) {
    return run_phase::run_ready_tasks;
  }
  return should_finish() ? run_phase::finish_drain : run_phase::wait_for_work;
}

bool kqueue_context::compute_io_wait_timeout(
    timespec& timeout, const timespec*& timeout_pointer) noexcept {
  timeout_pointer = nullptr;
  if (global_state_ == nullptr || global_state_->timeout_heap == nullptr ||
      global_state_->try_fetch_timeout_operations == nullptr) {
    return false;
  }

  async_io::time_point deadline = async_io::time_point::max();
  kqueue_operation_base* timeout_operations = nullptr;
  if (!async_io::detail::wait_deadline(*global_state_, deadline,
                                       timeout_operations)) {
    return true;
  }

  if (timeout_operations != nullptr) {
    local_state_.push_cpu(timeout_operations);
  }
  // Runs while the worker is marked sleeping (only from wait_for_io_work());
  // do not execute callbacks before end_wait() unlinks from the suspend list.
  if (timeout_operations != nullptr || has_pending_cpu_for_wait() ||
      has_pending_io_for_wait() || should_finish()) {
    return true;
  }

  if (deadline != async_io::time_point::max()) {
    async_io::detail::compute_wait_timespec(deadline, timeout);
    timeout_pointer = &timeout;
  }
  return false;
}

void kqueue_context::complete_pending_stop() noexcept {
  if (global_state_) global_state_->complete_pending_stop();
}

bool kqueue_context::closing_requested() const noexcept {
  // Only the published terminal phase ends the loop; aborting still runs.
  return global_state_ && global_state_->closing_requested();
}

bool kqueue_context::stop_requested() const noexcept {
  return run_state_.state.load(std::memory_order_acquire) !=
         context_state::running;
}

bool kqueue_context::should_finish() noexcept {
  // A worker that observes phase 1 completes phase 2 itself, so a stop
  // never strands the timer waits it must abort.
  complete_pending_stop();
  // Closing forces finish regardless of inflight. A normal stop() waits for
  // every inflight I/O to produce its event, so finish() cannot race them.
  if (closing_requested()) {
    return true;
  }
  if (stop_requested()) {
    return loop_error_ || inflight_io_head_ == nullptr;
  }
  return false;
}

void kqueue_context::drain_local_cpu_tasks() noexcept {
  for (;;) {
    (void)consume_timeout_operations();
    if (!run_cpu_batch()) {
      break;
    }
  }
}

void kqueue_context::finish() noexcept {
  // Complete a pending shared stop first, so the timer waits it aborts are
  // fetched by the drain below instead of being stranded.
  complete_pending_stop();

  // Drain ready kevents, CPU tasks, and expired timers.
  for (;;) {
    (void)collect_ready_events(false);
    (void)consume_timeout_operations();
    if (!run_cpu_batch() && !consume_io_tasks()) break;
  }

  // Abort remaining inflight I/O. Only abnormal shutdown reaches here with
  // any: stop() waits for inflight_io_head_ to become null.
  abort_inflight_io();

  // Execute the abort completions. set_stopped() receivers may publish new
  // I/O on this thread into the local queue, so repeat until none remains.
  drain_local_cpu_tasks();
  while (consume_io_tasks()) {
    abort_inflight_io();
    drain_local_cpu_tasks();
  }

#if defined(LIBKQUEUE)
  // libkqueue defers close processing and can lose pipe registrations
  // when fd numbers are reused. Remove them while both ends are live.
  // A failed startup may have installed only the shared filter.
  (void)change_wake_poll(queue_, local_state_.wake_channel_, EV_DELETE);
  if (global_state_) {
    (void)change_wake_poll(queue_, global_state_->wake_channel_, EV_DELETE);
  }
#endif
  run_state_.state.store(context_state::finished, std::memory_order_release);
}

}  // namespace bnio::async_io::bsd_native
