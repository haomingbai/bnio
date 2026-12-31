/**
 * @file io_context_timer.cpp
 * @brief io_context timer registration, cancellation, completion queue
 * management, and timeout fetch.
 */

#include <bnio/async_io/time.h>
#include <bnio/detail/posix/io_context/steady_timer.h>
#include <bnio/detail/posix/io_context/timer_types.h>
#include <bnio/io_context.h>

#include <atomic>
#include <cstddef>
#include <mutex>
#include <utility>

namespace bnio {

bool io_context::register_timer_locked(detail::timer_slot& timer,
                                       time_point now) noexcept {
  // Caller must hold timers_.mutex.
  if (!accepts_shared_work() || timer.owner() != nullptr) {
    return false;
  }

  const time_point previous_deadline = timers_.heap_deadline();
  timers_.link_by_expiry(timer, now);
  // Publish ownership only after the slot belongs to exactly one container.
  timer.set_owner(this);
  return timers_.heap_deadline() < previous_deadline;
}

void io_context::register_timer(detail::timer_slot& timer,
                                time_point now) noexcept {
  bool wake_worker = false;
  {
    std::lock_guard context_lock(timers_.mutex);
    wake_worker = register_timer_locked(timer, now);
  }

  if (wake_worker) {
    wake_one_if_all_workers_sleeping();
  }
}

void io_context::register_timer(detail::timer_slot& timer) noexcept {
  // Read the clock before the lock; steady_clock is monotonic, so a stale now
  // can only delay an expired timer's fire, never cause an early one.
  register_timer(timer, clock::now());
}

bool io_context::unregister_timer_locked(detail::timer_slot& timer) noexcept {
  // Caller must hold timers_.mutex.
  if (timer.owner() != this) {
    return false;
  }

  // Stage pending waits (setting has_ready with seq_cst) before unlinking so
  // a sleeping worker's Dekker check never observes k_no_deadline while waits
  // are still transitioning.
  const auto canceled = stage_submitted_waits_locked(
      timer, detail::timer_completion_kind::canceled);
  timers_.unlink(timer);
  // A destructor that observes null can immediately release the slot.
  timer.set_owner(nullptr);
  return canceled != 0;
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

std::size_t io_context::cancel_timer(detail::timer_slot& timer) noexcept {
  std::size_t canceled;
  {
    std::lock_guard lock(timers_.mutex);
    if (timer.owner() != this) return 0;
    canceled = stage_submitted_waits_locked(
        timer, detail::timer_completion_kind::canceled);
  }

  if (canceled != 0) wake_one_if_all_workers_sleeping();
  return canceled;
}

std::size_t io_context::set_timer_expiry(detail::timer_slot& timer,
                                         time_point expiry) noexcept {
  const time_point now = clock::now();
  std::size_t canceled;
  bool earlier;
  {
    std::lock_guard lock(timers_.mutex);
    if (timer.owner() != this) {
      // Phase 2 detached the slot after the caller took its owner snapshot.
      // Save the new expiry without re-registering on the stopped context.
      timer.set_expiry(expiry);
      return 0;
    }

    const time_point previous_deadline = timers_.heap_deadline();
    // Stage canceled waits before relinking so has_ready is published before
    // any transition to k_no_deadline, and relink publishes the heap deadline
    // only once so postponing the sole active timer never exposes
    // k_no_deadline transiently.
    canceled = stage_submitted_waits_locked(
        timer, detail::timer_completion_kind::canceled);
    timers_.relink_by_expiry(timer, expiry, now);
    earlier = timers_.heap_deadline() < previous_deadline;
  }

  // The wake path takes submit_lock and may then lock the sleeper list.
  if (canceled != 0 || earlier) wake_one_if_all_workers_sleeping();
  return canceled;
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

std::size_t io_context::stage_submitted_waits_locked(
    detail::timer_slot& timer,
    detail::timer_completion_kind completion) noexcept {
  // Take the head and count together. Each wait gets its final result here,
  // while all paths that could claim it still share the timer mutex.
  const auto pending = std::exchange(timer.submitted, {});
  enqueue_timer_operations_locked(pending.head, completion);
  return pending.size;
}

void io_context::enqueue_timer_operations_locked(
    detail::timer_operation_base* operations,
    detail::timer_completion_kind completion) noexcept {
  // Prepend each operation to the ready list, setting the completion kind
  // so the run loop can dispatch them. Caller must hold timers_.mutex.
  if (operations == nullptr) {
    return;
  }
  while (operations != nullptr) {
    detail::timer_operation_base* const operation = operations;
    operations = operation->timer_next_;
    operation->timer_completion_ = completion;
    operation->timer_next_ = timers_.ready;
    timers_.ready = operation;
  }
  // seq_cst pairs with begin_wait()'s fetch_sub(1, seq_cst) and the pre-sleep
  // empty check's seq_cst loads of has_ready and next_deadline_rep.
  timers_.has_ready.store(true, std::memory_order_seq_cst);
}

void io_context::drain_expired_timers_locked(time_point now) noexcept {
  // Caller must hold timers_.mutex. Moves every timer whose deadline has
  // passed out of the heap and enqueues its waits as value completions.
  while (timers_.heap_deadline() <= now) {
    detail::timer_slot* const timer = timers_.pop_heap();
    if (timer == nullptr) {
      break;
    }

    timers_.push_inactive(*timer);
    (void)stage_submitted_waits_locked(*timer,
                                       detail::timer_completion_kind::value);
  }
}

void io_context::reverse_ready_operations(
    detail::timer_operation_base* ready,
    detail::native_operation_base*& operations) noexcept {
  // The batch is private now. Switch from timer links to native CPU links.
  // Local push_cpu(list) prepends each item, reversing this list again.
  while (ready != nullptr) {
    detail::timer_operation_base* const operation = ready;
    ready = operation->timer_next_;
    operation->timer_next_ = nullptr;
    operation->next = operations;
    operations = operation;
  }
}

bool io_context::try_fetch_timeout_operations(
    bool before_wait, time_point& deadline,
    detail::native_operation_base*& operations) noexcept {
  operations = nullptr;
  if (!before_wait) {
    // Fast path for active loop and spin checks: skip timers_.mutex and
    // (when empty) clock::now() when no ready waits exist and no active timer
    // deadline has been reached.
    if (!timers_.has_ready.load(std::memory_order_acquire)) {
      const auto next_rep =
          timers_.next_deadline_rep.load(std::memory_order_acquire);
      if (next_rep == detail::timer_state_data::k_no_deadline) {
        return false;
      }
      if (clock::now().time_since_epoch().count() < next_rep) {
        return false;
      }
    }
  } else if (!timers_.has_ready.load(std::memory_order_seq_cst) &&
             timers_.next_deadline_rep.load(std::memory_order_seq_cst) ==
                 detail::timer_state_data::k_no_deadline) {
    // Dekker-ordered pre-sleep fast path: begin_wait() already published
    // awake_workers.fetch_sub(1, seq_cst). Producers store has_ready or
    // next_deadline_rep with seq_cst before checking awake_workers(seq_cst).
    deadline = time_point::max();
    return true;
  }

  // Only pre-sleep callers may block on timers_.mutex (begin_wait() already
  // released the worker-list lock, and timer mutations release timers_.mutex
  // before taking submit_lock or waking workers). Active-loop polls use
  // try_lock() and skip contended checks.
  std::unique_lock context_lock(timers_.mutex, std::defer_lock);
  if (before_wait) {
    context_lock.lock();
  } else if (!context_lock.try_lock()) {
    return false;
  }

  // Sample after acquiring the mutex so time spent waiting for a writer
  // counts toward expiry.
  const time_point now = clock::now();
  drain_expired_timers_locked(now);

  deadline = timers_.heap_deadline();
  auto* ready = timers_.take_ready();
  context_lock.unlock();

  reverse_ready_operations(ready, operations);
  return true;
}

steady_timer::steady_timer(io_context& context) noexcept {
  const time_point now = clock::now();
  timer_.set_expiry(now);
  context.register_timer(timer_, now);
}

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
  // Transfer only a live registration. An unregistered source leaves the
  // target detached with its prior expiry (the epoch for a new target).
  // Unregistering cancels the source waits. Phase 2 can reject re-registration.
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
