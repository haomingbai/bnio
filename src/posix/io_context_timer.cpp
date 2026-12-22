/**
 * @file io_context_timer.cpp
 * @brief io_context timer registration, cancellation, completion queue
 * management, and timeout fetch.
 */

#include <bnio/io_context.h>

#include <atomic>
#include <cstddef>
#include <mutex>
#include <utility>

#include "bnio/async_io/time.h"
#include "bnio/detail/posix/io_context/steady_timer.h"
#include "bnio/detail/posix/io_context/timer_types.h"

namespace bnio {

bool io_context::register_timer_locked(detail::timer_slot& timer,
                                       time_point now) noexcept {
  // Caller must hold timers_.mutex.
  if (!accepts_shared_work() || timer.owner() != nullptr) {
    return false;
  }

  timer.submitted = {};
  timer.previous = nullptr;
  timer.child = nullptr;
  timer.next = nullptr;
  const time_point previous_deadline = timers_.heap_deadline();
  // Already-expired timers go to the inactive list; others to the expiry heap.
  if (timer.expiry() > now) {
    timers_.push_heap(timer);
  } else {
    timers_.push_inactive(timer);
  }
  timer.set_owner(this);
  return timers_.heap_deadline() < previous_deadline;
}

void io_context::register_timer(detail::timer_slot& timer) noexcept {
  bool wake_worker = false;
  // Read the clock before the lock; steady_clock is monotonic, so a stale now
  // can only delay an expired timer's fire, never cause an early one.
  const time_point now = clock::now();
  {
    std::lock_guard context_lock(timers_.mutex);
    wake_worker = register_timer_locked(timer, now);
  }

  if (wake_worker) {
    wake_one_if_all_workers_sleeping();
  }
}

bool io_context::unregister_timer_locked(detail::timer_slot& timer) noexcept {
  // Caller must hold timers_.mutex.
  if (timer.owner() != this) {
    return false;
  }

  if (timer.active) {
    timers_.erase_heap(timer);
  } else {
    timers_.erase_inactive(timer);
  }
  const detail::timer_operation_queue canceled =
      take_timer_operations_locked(timer);
  enqueue_timer_operations_locked(canceled.head,
                                  detail::timer_completion_kind::canceled);
  timer.set_owner(nullptr);
  return canceled.head != nullptr;
}

void io_context::unregister_timer(detail::timer_slot& timer) noexcept {
  bool wake_worker = false;
  {
    std::lock_guard context_lock(timers_.mutex);
    wake_worker = unregister_timer_locked(timer);
  }

  if (wake_worker) {
    wake_one_if_all_workers_sleeping();
  }
}

std::pair<std::size_t, bool> io_context::cancel_timer_locked(
    detail::timer_slot& timer) noexcept {
  // Caller must hold timers_.mutex; returns {canceled count, wake needed}.
  if (timer.owner() != this) {
    return {0, false};
  }

  const detail::timer_operation_queue canceled =
      take_timer_operations_locked(timer);
  enqueue_timer_operations_locked(canceled.head,
                                  detail::timer_completion_kind::canceled);
  return {canceled.size, canceled.head != nullptr};
}

std::size_t io_context::cancel_timer(detail::timer_slot& timer) noexcept {
  std::pair<std::size_t, bool> result;
  {
    std::lock_guard context_lock(timers_.mutex);
    result = cancel_timer_locked(timer);
  }

  if (result.second) {
    wake_one_if_all_workers_sleeping();
  }
  return result.first;
}

std::pair<std::size_t, bool> io_context::set_timer_expiry_locked(
    detail::timer_slot& timer, time_point expiry, time_point now) noexcept {
  if (timer.owner() != this) {
    // Phase 2 detached the slot between the snapshot and this lock.
    timer.set_expiry(expiry);
    return {0, false};
  }

  const time_point previous_deadline = timers_.heap_deadline();
  const bool was_active = timer.active;
  if (was_active) {
    timers_.erase_heap(timer);
  } else {
    timers_.erase_inactive(timer);
  }

  timer.set_expiry(expiry);
  const detail::timer_operation_queue canceled =
      take_timer_operations_locked(timer);
  const bool has_canceled_operations = canceled.head != nullptr;
  enqueue_timer_operations_locked(canceled.head,
                                  detail::timer_completion_kind::canceled);

  if (expiry > now) {
    timers_.push_heap(timer);
  } else {
    timers_.push_inactive(timer);
  }
  const bool wake_worker =
      has_canceled_operations || timers_.heap_deadline() < previous_deadline;
  return {canceled.size, wake_worker};
}

std::size_t io_context::set_timer_expiry(detail::timer_slot& timer,
                                         time_point expiry) noexcept {
  // Same clock-before-lock rationale as register_timer().
  const time_point now = clock::now();
  std::pair<std::size_t, bool> result;
  {
    std::lock_guard context_lock(timers_.mutex);
    result = set_timer_expiry_locked(timer, expiry, now);
  }

  if (result.second) {
    wake_one_if_all_workers_sleeping();
  }
  return result.first;
}

io_context::time_point io_context::timer_expiry(
    const detail::timer_slot& timer) const noexcept {
  std::lock_guard context_lock(timers_.mutex);
  return timer.expiry();
}

io_context::wait_admission io_context::start_timer_wait_locked(
    detail::timer_operation_base& operation, detail::timer_slot& timer,
    bool token_stopped) noexcept {
  // Phase 2 scans under this same lock. If it starts after this check it
  // must see the submitted wait or the already chosen completion.
  if (!accepts_shared_work() || timer.owner() != this) {
    return wait_admission::rejected;
  }
  if (token_stopped || !timer.active) {
    const auto kind = token_stopped ? detail::timer_completion_kind::stopped
                                    : detail::timer_completion_kind::value;
    enqueue_timer_operations_locked(&operation, kind);
    return wait_admission::ready;
  }
  operation.timer_next_ = timer.submitted.head;
  timer.submitted.head = &operation;
  ++timer.submitted.size;
  return wait_admission::submitted;
}

bool io_context::start_timer_wait(detail::timer_operation_base& operation,
                                  detail::timer_slot& timer,
                                  bool token_stopped) noexcept {
  wait_admission admission;
  {
    std::lock_guard lock(timers_.mutex);
    admission = start_timer_wait_locked(operation, timer, token_stopped);
  }

  // Once accepted the operation may already have completed and been freed.
  if (admission == wait_admission::ready) {
    wake_one_if_all_workers_sleeping();
  }
  return admission != wait_admission::rejected;
}

detail::timer_operation_queue io_context::take_timer_operations_locked(
    detail::timer_slot& timer) noexcept {
  // Detach all submitted waits from this timer slot. Caller must hold
  // timers_.mutex.
  const detail::timer_operation_queue operations = timer.submitted;
  timer.submitted = {};
  return operations;
}

void io_context::enqueue_timer_operations_locked(
    detail::timer_operation_base* operations,
    detail::timer_completion_kind completion) noexcept {
  // Prepend each operation to the ready list, setting the completion kind
  // so the run loop can dispatch them. Caller must hold timers_.mutex.
  while (operations != nullptr) {
    detail::timer_operation_base* const operation = operations;
    operations = operation->timer_next_;
    operation->timer_completion_ = completion;
    operation->timer_next_ = timers_.ready;
    timers_.ready = operation;
  }
}

void io_context::drain_expired_timers_locked(time_point now) noexcept {
  // Caller must hold timers_.mutex. Moves every timer whose deadline has
  // passed out of the heap and enqueues its waits as value completions.
  while (timers_.heap_deadline() <= now) {
    detail::timer_slot* const timer = timers_.pop_heap();
    if (timer == nullptr) {
      break;
    }

    const detail::timer_operation_queue ready =
        take_timer_operations_locked(*timer);
    timers_.push_inactive(*timer);
    enqueue_timer_operations_locked(ready.head,
                                    detail::timer_completion_kind::value);
  }
}

void io_context::reverse_ready_operations(
    detail::timer_operation_base* ready,
    detail::native_operation_base*& operations) noexcept {
  // Reverses the lock-protected ready list into the caller's output list so
  // the run loop executes the waits in submission order.
  while (ready != nullptr) {
    detail::timer_operation_base* const operation = ready;
    ready = operation->timer_next_;
    operation->timer_next_ = nullptr;
    operation->next = operations;
    operations = operation;
  }
}

bool io_context::try_fetch_timeout_operations(
    time_point& deadline, detail::native_operation_base*& operations) noexcept {
  operations = nullptr;
  // CAS gate: serialize concurrent heap drains; losers skip the heap walk.
  bool expected = false;
  if (!timers_.timeout_fetching.compare_exchange_strong(
          expected, true, std::memory_order_acq_rel,
          std::memory_order_acquire)) {
    return false;
  }

  // The mutex is held elsewhere; release the gate so the caller can retry.
  std::unique_lock context_lock(timers_.mutex, std::try_to_lock);
  if (!context_lock.owns_lock()) {
    timers_.timeout_fetching.store(false, std::memory_order_release);
    return false;
  }

  // The clock read stays inside the critical section: this path runs once
  // per run-loop iteration, so a pre-gate read would be wasted on retries.
  const time_point now = clock::now();
  drain_expired_timers_locked(now);

  deadline = timers_.heap_deadline();
  detail::timer_operation_base* ready = timers_.ready;
  timers_.ready = nullptr;
  context_lock.unlock();
  timers_.timeout_fetching.store(false, std::memory_order_release);

  reverse_ready_operations(ready, operations);
  return true;
}

bool io_context::try_fetch_timeout_operations_thunk(
    void* state, time_point& deadline,
    detail::native_operation_base*& operations) noexcept {
  auto* timers = static_cast<detail::timer_state_data*>(state);
  if (timers == nullptr || timers->owner == nullptr) {
    operations = nullptr;
    return false;
  }
  return timers->owner->try_fetch_timeout_operations(deadline, operations);
}

steady_timer::steady_timer(io_context& context) noexcept
    : steady_timer(context, clock::now()) {}

steady_timer::steady_timer(io_context& context, time_point expiry) noexcept {
  timer_.set_expiry(expiry);
  context.register_timer(timer_);
}

steady_timer::~steady_timer() noexcept {
  if (auto* context = timer_.owner()) {
    context->unregister_timer(timer_);
  }
}

void steady_timer::transfer_from(steady_timer& other) noexcept {
  // Unregister the source and re-register this slot with its context, so the
  // moved-from timer leaves no registration behind.
  if (auto* context = other.timer_.owner()) {
    const time_point expiry = context->timer_expiry(other.timer_);
    context->unregister_timer(other.timer_);
    timer_.set_expiry(expiry);
    context->register_timer(timer_);
  }
}

steady_timer::steady_timer(steady_timer&& other) noexcept {
  transfer_from(other);
}

steady_timer& steady_timer::operator=(steady_timer&& other) noexcept {
  if (this == &other) {
    return *this;
  }

  if (auto* context = timer_.owner()) {
    context->unregister_timer(timer_);
  }

  transfer_from(other);
  return *this;
}

steady_timer::time_point steady_timer::expiry() const noexcept {
  if (auto* context = timer_.owner()) {
    return context->timer_expiry(timer_);
  }
  return timer_.expiry();
}

std::size_t steady_timer::expires_at(time_point expiry) noexcept {
  if (auto* context = timer_.owner()) {
    return context->set_timer_expiry(timer_, expiry);
  }
  timer_.set_expiry(expiry);
  return 0;
}

std::size_t steady_timer::cancel() noexcept {
  if (auto* context = timer_.owner()) {
    return context->cancel_timer(timer_);
  }
  return 0;
}

void io_context::abort_pending_timer_waits() noexcept {
  std::lock_guard lock(timers_.mutex);
  // Unregister both lists through the same path as destruction. It detaches
  // pending waits before publishing null, leaving staged results untouched.
  while (auto* slot = timers_.heap_front()) {
    (void)unregister_timer_locked(*slot);
  }
  while (timers_.inactive != nullptr) {
    (void)unregister_timer_locked(*timers_.inactive);
  }
}

}  // namespace bnio
