/**
 * @file io_uring_context_task_queue.cpp
 * @brief Task queue operations: post, publish, CPU push, wait/notify, and
 * wake channel I/O.
 */

#include <poll.h>

#include <cassert>
#include <cerrno>
#include <mutex>

#include "io_uring_context_internal.h"

namespace bnio::async_io::linux_native {

int io_uring_context::post(io_uring_operation_base& operation) noexcept {
  assert_running();

  if (current_context_ == this) {
    local_state_.push_cpu(operation);
    return 0;
  }

  global_state_->push_cpu(operation);
  notify_one_waiter();
  return 0;
}

void io_uring_context::publish_io(
    io_uring_io_operation_base& operation) noexcept {
  assert_running();

  // Worker-local fast path; see kqueue_context::publish_io().
  if (current_context_ == this) {
    local_state_.push_io(operation);
    return;
  }

  global_state_->push_io(operation);
  notify_one_waiter();
}

void io_uring_context::push_cpu_tasks(operation_queue& operations) noexcept {
  io_uring_operation_base* tasks = operations.pop_all();
  if (tasks == nullptr) {
    return;
  }

  while (tasks != nullptr) {
    io_uring_operation_base* operation = tasks;
    tasks = tasks->next;
    operation->next = nullptr;
    global_state_->push_cpu(*operation);
  }
  notify_one_waiter();
}

io_uring_operation_base* io_uring_context::fetch_cpu_task() noexcept {
  // Local queue first (locality), then shared.
  if (io_uring_operation_base* operations = local_state_.pop_cpu_all()) {
    return operations;
  }
  return global_state_->pop_cpu_all();
}

bool io_uring_context::run_cpu_batch() noexcept {
  return execute_tasks(fetch_cpu_task());
}

void io_uring_context::unregister_local_state() noexcept {
  // Unlink from the suspend list if still linked; the normal wait path
  // already unlinked in end_wait().
  io_uring_worker_state_list& suspend = global_state_->workers;
  std::lock_guard<std::mutex> guard(suspend.lock);
  if (io_uring_local_state_in_list(suspend, &local_state_)) {
    io_uring_unlink_local_state(suspend, &local_state_);
  }
}

void io_uring_context::notify_one_waiter() noexcept {
  if (is_waiting()) {
    (void)signal_eventfd();
  }
}

bool io_uring_context::is_waiting() const noexcept {
  return run_state_.waiting.load(std::memory_order_acquire);
}

void io_uring_context::begin_wait() noexcept {
  run_state_.waiting.store(true, std::memory_order_release);
  // Link into the suspend list so a publisher can find and wake this worker.
  {
    io_uring_worker_state_list& suspend = global_state_->workers;
    std::lock_guard<std::mutex> guard(suspend.lock);
    io_uring_link_local_state(suspend, &local_state_);
  }
  [[maybe_unused]] const std::size_t previous =
      global_state_->awake_workers.fetch_sub(1, std::memory_order_acq_rel);
  assert(previous != 0);
}

void io_uring_context::end_wait() noexcept {
  // Unlink from the suspend list; the worker is awake again.
  {
    io_uring_worker_state_list& suspend = global_state_->workers;
    std::lock_guard<std::mutex> guard(suspend.lock);
    io_uring_unlink_local_state(suspend, &local_state_);
  }
  global_state_->awake_workers.fetch_add(1, std::memory_order_acq_rel);
  run_state_.waiting.store(false, std::memory_order_release);
}

int io_uring_context::signal_eventfd() noexcept {
  // Hold submit_lock so the destructor's close cannot race the write;
  // re-check after acquiring it, the channel may already be closed.
  std::lock_guard guard(global_state_->submit_lock);
  if (!global_state_->wake_channel_.is_open()) {
    return -EBADF;
  }
  return global_state_->wake_channel_.wake();
}

bool io_uring_task_queue_state::drain_shared_wake() noexcept {
  // A peer can be asleep while its SQPOLL thread still owes the POLL_ADD.
  // Order the read itself against complete_stop(): either it finishes before
  // stopping is published, or the final write stays visible to late polls.
  std::lock_guard guard(submit_lock);
  if (closing_requested()) return false;
  (void)wake_channel_.drain();
  return true;
}

int io_uring_context::arm_wake_polls(bool retry) noexcept {
  if (!ring_.is_open()) return -EINVAL;
  const auto arm = [&](int fd, void* tag, bool& pending) noexcept {
    if (fd < 0) return -EINVAL;
    if (pending) return 1;
    if (stop_requested()) return 0;

    auto sqe = ring_.get_sqe();
    if (!sqe.raw()) return -EAGAIN;
    sqe.prep_poll_add(fd, static_cast<unsigned>(POLLIN));
    sqe.set_data(tag);

    unsigned count = 1;
    const int error = submit_prepared(count, retry);
    if (error < 0) {
      // Distinguish a stalled submit from an SQ with no free slot.
      // The latter has no prepared entry and can safely be tried later.
      if (retry) loop_error_ = error;
      return error;
    }
    pending = true;
    return 1;
  };

  const int shared = arm(global_state_->wake_channel_.read_fd(),
                         eventfd_user_data(), poll_state_.eventfd_poll_pending);
  if (shared <= 0) return shared;
  return arm(local_state_.wake_channel_.read_fd(), local_eventfd_user_data(),
             poll_state_.local_eventfd_poll_pending);
}

void* io_uring_context::eventfd_user_data() noexcept {
  static int eventfd_sentinel = 0;
  return &eventfd_sentinel;
}

void* io_uring_context::local_eventfd_user_data() noexcept {
  static int local_eventfd_sentinel = 0;
  return &local_eventfd_sentinel;
}

}  // namespace bnio::async_io::linux_native
