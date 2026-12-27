/**
 * @file operation_base.h
 * @brief Base classes for io_uring operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_

#include <bnio/async_io/detail/task_queue.h>
#include <bnio/export.h>

#include <mutex>

namespace bnio::base {
class submission_queue_entry;
}

namespace bnio::async_io::linux_native {

class io_uring_operation_base;
class io_uring_io_operation_base;

/** Base class for operations scheduled by an io_uring_context. */
class BNIO_EXPORT io_uring_operation_base {
 public:
  /** Intrusive next pointer used by context task queues. */
  io_uring_operation_base* next = nullptr;

  /** Completion result copied from the CQE (see io_uring_cqe). */
  int result = 0;

  /** Completion flags copied from the CQE (see io_uring_cqe). */
  unsigned flags = 0;

  /** Creates an unlinked operation base. */
  io_uring_operation_base() noexcept = default;

  /** Disabled: operations are queued intrusively. */
  io_uring_operation_base(const io_uring_operation_base&) = delete;

  /** Disabled: operations are queued intrusively. */
  io_uring_operation_base& operator=(const io_uring_operation_base&) = delete;

  /** Disabled: operations are queued intrusively. */
  io_uring_operation_base(io_uring_operation_base&&) = delete;

  /** Disabled: operations are queued intrusively. */
  io_uring_operation_base& operator=(io_uring_operation_base&&) = delete;

  /** Destroys the operation base. */
  virtual ~io_uring_operation_base() = default;

  /** Completes the operation on the context run loop. */
  virtual void execute() noexcept = 0;
};

/** I/O operation passively prepared by an io_uring_context run loop. */
class BNIO_EXPORT io_uring_io_operation_base : public io_uring_operation_base {
 public:
  io_uring_io_operation_base() noexcept = default;
  io_uring_io_operation_base(const io_uring_io_operation_base&) = delete;
  io_uring_io_operation_base& operator=(const io_uring_io_operation_base&) =
      delete;
  io_uring_io_operation_base(io_uring_io_operation_base&&) = delete;
  io_uring_io_operation_base& operator=(io_uring_io_operation_base&&) = delete;
  ~io_uring_io_operation_base() override = default;

  /** Fills one SQE after the run loop takes this operation from the queue. */
  virtual void prepare(bnio::base::submission_queue_entry& sqe) noexcept = 0;

  /** Selects the completion delivered when SQE preparation fails. */
  virtual void complete_submit_error(int result) noexcept = 0;

  /** Selects set_stopped completion when io_context::stop() aborts inflight
   * I/O. */
  virtual void complete_submit_stopped() noexcept = 0;

  /** True when a -EAGAIN CQE is transient and must be re-submitted through
   *  the I/O queue instead of delivered as a terminal error. Read/write
   *  classes opt in; poll/nop/timeout keep the default (false). */
  [[nodiscard]] virtual bool rearm_on_eagain() const noexcept { return false; }

  /** Next operation in the inflight doubly-linked list. */
  io_uring_io_operation_base* io_next = nullptr;
  /** Previous operation in the inflight doubly-linked list. */
  io_uring_io_operation_base* io_prev = nullptr;
};

/** Stop phases shared by all workers in a group. */
using stop_transition = bnio::async_io::stop_transition;

/** Shared queues specialized for the native intrusive links. */
using io_uring_queue_base =
    async_io::detail::task_queue_state<io_uring_operation_base,
                                       io_uring_io_operation_base,
                                       &io_uring_operation_base::next>;
/** Private queues and wake channel of one worker. */
using io_uring_local_task_queue_state = io_uring_queue_base::local_state;
/** Registry of sleeping workers protected by its own mutex. */
using io_uring_worker_state_list =
    async_io::detail::worker_state_list<io_uring_local_task_queue_state>;

/**
 * Shared worker queues, eventfd, timer hooks and stop-transition state.
 */
struct BNIO_EXPORT io_uring_task_queue_state : io_uring_queue_base {
  /**
   * Opens the shared eventfd wake channel.
   *
   * @return 0 on success or a negative errno on failure.
   * @see bnio::base::wake_channel::open()
   */
  int open_wake_channel() noexcept { return wake_channel_.open(); }

  /** Signals the shared eventfd once for all workers at shutdown. */
  void wake_all_sleeping() noexcept;
  /** Leave the terminal notification readable for late one-shot polls. */
  [[nodiscard]] bool drain_shared_wake() noexcept;
};

inline void io_uring_task_queue_state::wake_all_sleeping() noexcept {
  (void)wake_channel_.wake();
}

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_
