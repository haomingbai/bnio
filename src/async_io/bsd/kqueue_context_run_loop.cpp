/**
 * @file kqueue_context_run_loop.cpp
 * @brief kqueue_context event loop: run, spin, wait, and finish phases.
 */

#include <cerrno>
#include <chrono>
#include <limits>

#include "../cpu_batch.h"
#include "../wait_deadline.h"
#include "kqueue_context_internal.h"

namespace bnio::async_io::bsd_native {
namespace {

/**
 * @brief Fills timeout with the remaining time until deadline (zero if past).
 */
void compute_wait_timespec(async_io::time_point deadline,
                           timespec& timeout) noexcept {
  const auto remaining =
      std::max(deadline - async_io::clock::now(), async_io::duration::zero());
  const auto nanoseconds =
      std::chrono::ceil<std::chrono::nanoseconds>(remaining);
  constexpr auto billion = std::chrono::nanoseconds::period::den;
  timeout.tv_sec = static_cast<time_t>(nanoseconds.count() / billion);
  timeout.tv_nsec = static_cast<long>(nanoseconds.count() % billion);
}

int register_wake_poll(bnio::base::kqueue& queue,
                       const bnio::base::wake_channel& channel,
                       void* tag) noexcept {
  if (!channel.is_open()) return -EBADF;
  bnio::base::event event(static_cast<std::uintptr_t>(channel.read_fd()),
                          EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, tag);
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
    error = register_wake_poll(queue_, global_state_->wake_channel_,
                               wakeup_user_data());
  } else {
    bnio::base::event user(options_.wakeup_ident, EVFILT_USER,
                           EV_ADD | EV_CLEAR, 0, 0, wakeup_user_data());
    error = queue_.control(&user, 1, nullptr, 0, nullptr);
  }
  if (error < 0) return error;
  return register_wake_poll(queue_, local_state_.wake_channel_,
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

  run_phase phase = run_phase::run_ready_tasks;
  while (phase != run_phase::finished) {
    switch (phase) {
      case run_phase::run_ready_tasks:
        phase = handle_run_ready_tasks();
        break;
      case run_phase::wait_for_work:
        phase = handle_wait_for_work();
        break;
      case run_phase::finish_drain:
        phase = handle_finish_drain();
        break;
      case run_phase::finished:
        break;
    }
  }

  // Unregister the local state before it is destroyed, so a concurrent
  // directed wakeup can never touch a dangling local_state.
  unregister_local_state();

  current_context_ = previous_context;
  if (global_state_ != nullptr) {
    global_state_->awake_workers.fetch_sub(1, std::memory_order_acq_rel);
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
  scheduling_state_.local_task_budget = options_.local_queue_threshold;

  // Poll only when inflight I/O could have produced a completion: without
  // it, kevent() always returns 0 and is pure syscall overhead.
  if (inflight_io_head_ != nullptr) {
    (void)collect_ready_events(false);
  }

  // Count the first CPU batch of each ready pass, local or shared.
  if (run_cpu_batch()) {
    if (!async_io::detail::check_other_sources(options_.cpu_batch_interval,
                                               scheduling_state_.cpu_batches)) {
      return run_phase::run_ready_tasks;
    }

    // Either batch can request stop. The extra shared batch does not
    // advance the counter or suppress the timer and I/O checks.
    if (should_finish()) return run_phase::finish_drain;
    if (global_state_) execute_tasks(global_state_->pop_cpu_all());
    if (should_finish()) return run_phase::finish_drain;
    (void)consume_timeout_operations();
    (void)consume_io_tasks();
    return run_phase::run_ready_tasks;
  }
  scheduling_state_.cpu_batches = 0;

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

kqueue_context::run_phase kqueue_context::handle_finish_drain() noexcept {
  finish();
  return run_phase::finished;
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

kqueue_context::run_phase kqueue_context::wait_for_io_work() noexcept {
  // Mark this worker sleeping so publishers can wake it.
  begin_wait();

  if (collect_ready_events(false) || run_cpu_batch() ||
      consume_timeout_operations() || consume_io_tasks() || should_finish()) {
    end_wait();
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  timespec timeout{};
  const timespec* timeout_pointer = nullptr;
  async_io::time_point deadline{};
  if (compute_io_wait_timeout(deadline, timeout, timeout_pointer)) {
    end_wait();
    return should_finish() ? run_phase::finish_drain
                           : run_phase::run_ready_tasks;
  }

  const bool collected_events = collect_ready_events(true, timeout_pointer);
  end_wait();

  // A finite wait can expire or be interrupted. In both cases return to
  // the ready phase and compute the next timeout from a fresh snapshot.
  if (collected_events || timeout_pointer != nullptr || run_cpu_batch() ||
      consume_timeout_operations() || consume_io_tasks()) {
    return run_phase::run_ready_tasks;
  }
  return should_finish() ? run_phase::finish_drain : run_phase::wait_for_work;
}

bool kqueue_context::compute_io_wait_timeout(
    async_io::time_point& deadline, timespec& timeout,
    const timespec*& timeout_pointer) noexcept {
  timeout_pointer = nullptr;
  if (global_state_ == nullptr || global_state_->timeout_heap == nullptr ||
      global_state_->try_fetch_timeout_operations == nullptr) {
    return false;
  }

  kqueue_operation_base* timeout_operations = nullptr;
  deadline =
      async_io::detail::wait_deadline(*global_state_, timeout_operations);

  if (timeout_operations != nullptr) {
    local_state_.push_cpu(timeout_operations);
  }
  // Runs while the worker is marked sleeping (only from wait_for_io_work()).
  if (timeout_operations != nullptr || run_cpu_batch() || consume_io_tasks() ||
      should_finish()) {
    return true;
  }

  if (deadline != async_io::time_point::max()) {
    compute_wait_timespec(deadline, timeout);
    timeout_pointer = &timeout;
  }
  return false;
}

void kqueue_context::complete_pending_stop() noexcept {
  if (global_state_ == nullptr) {
    return;
  }
  if (global_state_->stop_requested.load(std::memory_order_acquire) == 0) {
    return;
  }
  if (global_state_->life_state.load(std::memory_order_acquire) ==
      static_cast<int>(stop_transition::stopping)) {
    return;
  }
  // The thunk is installed by io_context and idempotently publishes
  // stopping, so an observer that ran phase 2 already is harmless.
  if (global_state_->complete_stop != nullptr) {
    global_state_->complete_stop(global_state_->complete_stop_owner);
  }
}

bool kqueue_context::closing_requested() const noexcept {
  // Only the published terminal phase ends the loop; aborting still runs.
  return global_state_ != nullptr &&
         global_state_->life_state.load(std::memory_order_acquire) ==
             static_cast<int>(stop_transition::stopping);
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
    return inflight_io_head_ == nullptr;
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

  run_state_.state.store(context_state::finished, std::memory_order_release);
}

}  // namespace bnio::async_io::bsd_native
