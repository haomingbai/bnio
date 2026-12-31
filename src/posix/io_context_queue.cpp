/**
 * @file io_context_queue.cpp
 * @brief io_context I/O and CPU work queue operations and worker wakeup.
 */

#include <bnio/io_context.h>

#include <atomic>
#include <mutex>

namespace bnio {

detail::native_context* io_context::running_worker_native() const noexcept {
  // Nested run(): a worker native from another context must not receive the
  // operation (its local queue is never drained here); non-null implies alive.
  if (current_worker_native_ != nullptr &&
      current_worker_native_->get_global_state() == &global_state_) {
    return current_worker_native_;
  }
  return nullptr;
}

bool io_context::publish_io(operation_base& operation) noexcept {
  // Worker-local fast path: the publisher drains it, so no lock, wakeup, or
  // life_state check is needed; finish() completes leftovers as stopped.
  detail::native_context* worker = running_worker_native();
  if (worker != nullptr) {
    worker->local_state()->push_io(operation);
    return true;
  }
  return publish_io_deferred(operation);
}

bool io_context::publish_io_deferred(operation_base& operation) noexcept {
  // defer policy: never use the worker-local path, so I/O is not pinned to the
  // publisher. Running workers hold a running_workers slot, so they can push
  // lock-free via the queue's closed bit and take submit_lock only when a
  // sleeping peer needs a wakeup.
  if (auto* worker = running_worker_native(); worker != nullptr) {
    global_state_.set_last_io_deferrer(
        global_state_.running_workers.load(std::memory_order_relaxed) > 1
            ? worker->local_state()
            : nullptr);
    if (!global_state_.try_push_io(operation)) {
      return false;
    }
    if (global_state_.awake_workers.load(std::memory_order_seq_cst) <
        global_state_.running_workers.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> guard(global_state_.submit_lock);
      wake_one_sleeping_locked();
    }
    return true;
  }
  std::lock_guard<std::mutex> guard(global_state_.submit_lock);
  if (!accepts_shared_work()) {
    return false;
  }
  global_state_.set_last_io_deferrer(nullptr);
  if (!global_state_.try_push_io(operation)) {
    return false;
  }
  wake_one_sleeping_locked();
  return true;
}

bool io_context::publish_cpu(
    detail::native_operation_base& operation) noexcept {
  // Worker-local fast path: the worker drains its local queue during finish(),
  // so the operation completes even during shutdown (see the bound check).
  detail::native_context* worker = running_worker_native();
  if (worker != nullptr) {
    worker->local_state()->push_cpu(operation);
    return true;
  }
  return publish_cpu_deferred(operation);
}

bool io_context::publish_cpu_deferred(
    detail::native_operation_base& operation) noexcept {
  // defer policy: see publish_io_deferred(). Running workers enqueue lock-free
  // and take submit_lock only to wake a sleeper; external callers serialize
  // under submit_lock against Phase-2 shutdown and destruction.
  if (running_worker_native() != nullptr) {
    if (!global_state_.try_push_cpu(operation)) {
      return false;
    }
    if (global_state_.awake_workers.load(std::memory_order_seq_cst) <
        global_state_.running_workers.load(std::memory_order_acquire)) {
      std::lock_guard<std::mutex> guard(global_state_.submit_lock);
      wake_one_sleeping_locked();
    }
    return true;
  }
  std::lock_guard<std::mutex> guard(global_state_.submit_lock);
  if (!accepts_shared_work() || !global_state_.try_push_cpu(operation)) {
    return false;
  }
  wake_one_sleeping_locked();
  return true;
}

void io_context::wake_locked() noexcept {
  // Caller holds submit_lock. Skip after Phase 2 is published; the destructor
  // closes the channel under the same lock.
  if (!accepts_shared_work()) {
    return;
  }
  (void)global_state_.wake_channel_.wake();
}

void io_context::wake_one_sleeping_locked() noexcept {
  // Caller holds submit_lock. Prefer a directed wake of one sleeping worker
  // over the shared broadcast; fall back when nobody is suspended.
  if (!accepts_shared_work()) {
    return;
  }

  // Advisory racy check: if every worker that entered run() is still awake,
  // nobody is suspended; a false negative just delays the wake by one pass.
  if (global_state_.awake_workers.load(std::memory_order_acquire) >=
      global_state_.running_workers.load(std::memory_order_acquire)) {
    return;
  }

  if (!global_state_.wake_one_sleeping()) {
    wake_locked();
  }
}

void io_context::wake_one_if_all_workers_sleeping() noexcept {
  // Fast path: a running worker of this context that passed enter_run() will
  // recheck the timer heap before blocking, or hand off to a sleeper in
  // leave_awake_worker() on exit. Skip submit_lock and the atomic check.
  if (auto* worker = running_worker_native();
      worker != nullptr && worker->enter_run_error() == 0) {
    return;
  }
  std::lock_guard<std::mutex> guard(global_state_.submit_lock);
  // An awake worker rechecks the heap before sleeping. An exceptional
  // exit of the last awake worker hands this duty to a sleeper
  // under the same submit_lock (leave_awake_worker).
  if (global_state_.awake_workers.load(std::memory_order_acquire) != 0) {
    return;
  }
  wake_one_sleeping_locked();
}

}  // namespace bnio
