/**
 * @file io_uring_context_cqe.cpp
 * @brief CQE collection and tiered dispatch (inline, local, shared CPU queue).
 */

#include <bnio/base/linux/completion_queue_entry.h>

#include <cerrno>
#include <limits>

#include "io_uring_context_internal.h"

namespace bnio::async_io::linux_native {

int io_uring_context::wait_for_cqe_event(__kernel_timespec* timeout) noexcept {
  if (!ring_.is_open()) {
    return -EINVAL;
  }

  if (timeout != nullptr) {
    bnio::base::completion_queue_entry cqe;
    return ring_.wait_cqe_timeout(cqe, timeout);
  }

  // Propagate -EINTR so the run loop can re-evaluate should_finish()
  // (e.g. a signal-driven stop()).
  return bnio::base::ring::wait_cqe_event(ring_.native_fd(), 1);
}

bool io_uring_context::collect_ready_cqes() noexcept {
  operation_queue cqe_tasks;
  const unsigned task_count = collect_cqe_tasks(cqe_tasks);
  if (task_count == 0) {
    return false;
  }

  dispatch_cqe_tasks(cqe_tasks, task_count);
  return true;
}

io_uring_context::cqe_user_data_kind io_uring_context::classify_cqe_user_data(
    void* user_data) noexcept {
  if (user_data == eventfd_user_data()) {
    return cqe_user_data_kind::eventfd;
  }
  if (user_data == local_eventfd_user_data()) {
    return cqe_user_data_kind::local_eventfd;
  }
  return cqe_user_data_kind::operation;
}

struct io_uring_context::cqe_collector {
  io_uring_context& context;
  operation_queue& tasks;
  unsigned count = 0;

  void operator()(bnio::base::completion_queue_entry cqe) noexcept {
    cqe_data data;
    data.user_data = cqe.get_data();
    data.result = cqe.res();
    data.flags = cqe.flags();

    switch (context.classify_cqe_user_data(data.user_data)) {
      case cqe_user_data_kind::eventfd:
        context.poll_state_.eventfd_poll_pending = false;
        // Rearm only before blocking. While this worker is awake it
        // checks the queues itself and new writes stay readable.
        (void)context.global_state_->drain_shared_wake();
        return;

      case cqe_user_data_kind::local_eventfd:
        // Only this worker can consume its directed notifications.
        context.poll_state_.local_eventfd_poll_pending = false;
        (void)context.local_state_.wake_channel_.drain();
        return;

      case cqe_user_data_kind::operation:
        if (context.enqueue_cqe_task(data, tasks)) {
          ++count;
        }
        return;
    }
  }
};

void io_uring_context::retire_ring(unsigned unconfirmed, int error) noexcept {
  // A ready CQE wins over any fallback. Record the fallback before collecting
  // because collecting unlinks an arbitrary subset of the inflight list.
  if (error) {
    for (auto* op = inflight_io_head_; op; op = op->io_next) {
      op->result = unconfirmed ? error : 0;
      if (unconfirmed) --unconfirmed;
    }
  }

  // Keep the final completions local until the ring is closed.
  operation_queue ready;
  cqe_collector collector{*this, ready};
  ring_.consume_ready_cqes(std::numeric_limits<unsigned>::max(), collector);
  if (inflight_io_head_) cancel_inflight(collector);
  ring_.queue_exit();
  local_state_.push_cpu(ready.pop_all());

  while (inflight_io_head_) {
    auto* op = inflight_io_head_;
    remove_inflight(*op);
    complete_unfinished_io(*op, error ? op->result : 0);
  }
}

void io_uring_context::cancel_inflight(cqe_collector& collector) noexcept {
  // Cancelled operations keep the stop path. A request that finished
  // concurrently still owns its real result, including an accepted fd.
  auto finish_cqe = [&](bnio::base::completion_queue_entry cqe) noexcept {
    if (cqe.res() != -ECANCELED) {
      collector(cqe);
      return;
    }
    auto* data = cqe.get_data();
    if (data && classify_cqe_user_data(data) == cqe_user_data_kind::operation) {
      auto* op = static_cast<io_uring_io_operation_base*>(
          static_cast<io_uring_operation_base*>(data));
      remove_inflight(*op);
      complete_unfinished_io(*op, 0);
    }
  };

#if defined(BNIO_HAS_SYNC_CANCEL)
  // Registration cannot submit an unconfirmed tail left by a failed enter.
  // With SQPOLL, normal cancellation must follow the requests on the SQ.
  if (!sqpoll_enabled() || loop_error_) {
    io_uring_sync_cancel_reg cancel{};
    cancel.flags = IORING_ASYNC_CANCEL_ANY | IORING_ASYNC_CANCEL_ALL;
    cancel.timeout = {-1, -1};
    while (ring_.register_sync_cancel(cancel) == -EINTR) {
    }
    // The CQEs, not the registration result, identify retired requests.
    // Peek also flushes CQ overflow and deferred task work.
    bnio::base::completion_queue_entry cqe;
    while (ring_.peek_cqe(cqe) == 0) {
      finish_cqe(cqe);
      ring_.cqe_seen(cqe);
    }
  }
#endif

  // Never flush a failed SQ again. An unusable ring must be closed.
  if (loop_error_) return;

  // Cancel remaining requests one at a time, including on older kernels.
  // Its null user data is distinct from both wake tags and every operation.
  while (auto* target = inflight_io_head_) {
    auto sqe = ring_.get_sqe();
    if (!sqe.raw() && sqpoll_enabled() && ring_.sqring_wait() == 0)
      sqe = ring_.get_sqe();
    if (!sqe.raw()) return;
    sqe.prep_cancel(static_cast<io_uring_operation_base*>(target), 0);
    sqe.set_data(nullptr);
    unsigned pending = 1;
    if (submit_prepared(pending, /*retry=*/true) < 0) return;
    bool acknowledged = false;
    while (!acknowledged || target == inflight_io_head_) {
      bnio::base::completion_queue_entry cqe;
      const int wait = ring_.wait_cqe(cqe);
      if (wait == -EINTR) continue;
      if (wait < 0) return;
      if (cqe.get_data() == nullptr) {
        const int status = cqe.res();
        if (status < 0 && status != -ENOENT && status != -EALREADY) return;
        acknowledged = true;
      } else {
        finish_cqe(cqe);
      }
      ring_.cqe_seen(cqe);
    }
  }
}

unsigned io_uring_context::collect_cqe_tasks(
    operation_queue& cqe_tasks) noexcept {
  if (!ring_.is_open()) {
    return 0;
  }

  cqe_collector collector{*this, cqe_tasks};
  (void)ring_.consume_ready_cqes(options_.cqe_batch_window, collector);
  return collector.count;
}

void io_uring_context::dispatch_cqe_tasks(operation_queue& cqe_tasks,
                                          unsigned task_count) noexcept {
  // Tier 1: small batch, always local.
  if (task_count <= options_.cqe_inline_completion_threshold) {
    local_state_.push_cpu(cqe_tasks.pop_all());
    return;
  }

  // Tier 2: within the per-iteration budget (threshold 0 = unlimited).
  if (options_.local_queue_threshold == 0 ||
      (scheduling_state_.local_task_budget > 0 &&
       task_count <= scheduling_state_.local_task_budget)) {
    local_state_.push_cpu(cqe_tasks.pop_all());
    if (options_.local_queue_threshold > 0) {
      scheduling_state_.local_task_budget -= task_count;
    }
    return;
  }

  // Tier 3: budget exhausted or batch too large; publish to the shared queue.
  push_cpu_tasks(cqe_tasks);
}

bool io_uring_context::enqueue_cqe_task(const cqe_data& data,
                                        operation_queue& tasks) noexcept {
  auto* operation = static_cast<io_uring_operation_base*>(data.user_data);
  if (operation == nullptr) {
    return false;
  }

  // Cast to I/O base; all CQEs (other than eventfd) originate from I/O ops.
  auto* io_op = static_cast<io_uring_io_operation_base*>(operation);
  remove_inflight(*io_op);

  operation->result = data.result;
  operation->flags = data.flags;

  // -EAGAIN reaches here only for REQ_F_NOWAIT requests (sockets become an
  // armed poll internally). Re-enter the submission pipeline instead of
  // delivering a terminal error; the operation stays in the pending state.
  if (data.result == -EAGAIN && io_op->rearm_on_eagain()) {
    local_state_.push_io(*io_op);
    return false;
  }

  tasks.push(*operation);
  return true;
}

}  // namespace bnio::async_io::linux_native
