/**
 * @file operation_base.h
 * @brief Base classes for kqueue operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_CONTEXT_BASE_OPERATION_BASE_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_CONTEXT_BASE_OPERATION_BASE_H_

#include <bnio/async_io/detail/task_queue.h>
#include <bnio/export.h>

#include <array>
#include <cstdint>
#include <mutex>

namespace bnio::async_io::bsd_native {

class kqueue_helper;
class kqueue_operation_base;
class kqueue_io_operation_base;

/**
 * Native action selected by prepare() through kqueue_helper and consumed
 * by the run loop when registering and dispatching.
 */
enum class kqueue_task : std::uint8_t {
  /** No action selected; the operation cannot be registered yet. */
  none,
  /** Completes without a native registration (prep_nop). */
  nop,
  /** One EVFILT_READ registration (prep_read). */
  read,
  /** One EVFILT_WRITE registration (prep_write). */
  write,
  /** EVFILT_READ and/or EVFILT_WRITE per the original poll mask. */
  poll,
};

/**
 * Each operation owns up to two nodes (READ and WRITE for poll). A node
 * belongs to at most one (ident, filter) queue. A fired node is detached
 * while its operation performs I/O and decides whether to retry.
 */
struct kqueue_registration_state {
  /** Back-pointer to the owning operation; also the kevent udata value. */
  kqueue_io_operation_base* operation = nullptr;

  /** Descriptor ident shared by every node of the owning operation. */
  std::uintptr_t ident = 0;

  /** Native filter (EVFILT_READ / EVFILT_WRITE). */
  std::int16_t filter = 0;

  /** Native action selected by prepare(). */
  kqueue_task task = kqueue_task::none;

  /** Original poll mask for poll tasks. */
  unsigned poll_mask = 0;

  /** Whether this node currently owns an armed kevent in the kernel. */
  bool armed = false;

  /** Initial preparation order. Retrying can move this node to the tail. */
  std::uint64_t sequence = 0;

  /** Intrusive wait-queue links for the (ident, filter) list. */
  kqueue_registration_state* wait_next = nullptr;
  /** Reverse link paired with wait_next for the (ident, filter) list. */
  kqueue_registration_state* wait_prev = nullptr;

  /** A singleton is armed, a longer queue's tail has a predecessor.
   *  A detached node also has no successor but satisfies neither test. */
  [[nodiscard]] constexpr bool is_queue_tail() const noexcept {
    return wait_next == nullptr && (armed || wait_prev != nullptr);
  }
};

/** Base class for operations scheduled by a kqueue_context. Descriptor and
 * readiness metadata live in the context, so CPU-only operations carry no
 * unused native I/O fields.
 */
class BNIO_EXPORT kqueue_operation_base {
 public:
  /** Intrusive next pointer used by context task queues. */
  kqueue_operation_base* next = nullptr;

  /** Completion result; a negative errno reports a recoverable failure. */
  int result = 0;

  /** Native kevent flags from the readiness notification. */
  unsigned flags = 0;

  /** Creates an unlinked operation base. */
  kqueue_operation_base() noexcept = default;

  /** Disabled: operations are queued intrusively. */
  kqueue_operation_base(const kqueue_operation_base&) = delete;

  /** Disabled: operations are queued intrusively. */
  kqueue_operation_base& operator=(const kqueue_operation_base&) = delete;

  /** Disabled: operations are queued intrusively. */
  kqueue_operation_base(kqueue_operation_base&&) = delete;

  /** Disabled: operations are queued intrusively. */
  kqueue_operation_base& operator=(kqueue_operation_base&&) = delete;

  /** Destroys the operation base. */
  virtual ~kqueue_operation_base() = default;

  /** Completes the operation on the context run loop. */
  virtual void execute() noexcept = 0;
};

/** I/O operation passively prepared by a kqueue_context run loop. */
class BNIO_EXPORT kqueue_io_operation_base : public kqueue_operation_base {
 public:
  kqueue_io_operation_base() noexcept = default;
  kqueue_io_operation_base(const kqueue_io_operation_base&) = delete;
  kqueue_io_operation_base& operator=(const kqueue_io_operation_base&) = delete;
  kqueue_io_operation_base(kqueue_io_operation_base&&) = delete;
  kqueue_io_operation_base& operator=(kqueue_io_operation_base&&) = delete;
  ~kqueue_io_operation_base() override = default;

  /** Intrusive link for the local/shared I/O queues and the inflight list's
   *  forward link; an operation is either queued or inflight, never both.
   *  `io_prev` is the reverse link. */
  kqueue_io_operation_base* io_next = nullptr;

  /** Reverse link for the inflight doubly-linked list. */
  kqueue_io_operation_base* io_prev = nullptr;

  /** Registration state filled by the run loop: one entry per filter (two
   *  for poll). `registration_count` is set by prepare_io() before
   *  registration. */
  std::array<kqueue_registration_state, 2> registrations{};
  /** Number of valid entries in registrations (0-2). */
  std::uint8_t registration_count = 0;

  /** Describes the native registration after the run loop takes this task. */
  virtual void prepare(kqueue_helper& helper) noexcept = 0;

  /** Selects error completion when preparation or registration fails. */
  virtual void complete_submit_error(int result) noexcept = 0;

  /** Selects set_stopped completion when io_context::stop() aborts inflight
   * I/O. */
  virtual void complete_submit_stopped() noexcept = 0;

  /** Returns whether this operation performs the syscall after readiness.
   *  Objectized read/write requests override this; the context never issues
   *  their native I/O calls. */
  [[nodiscard]] virtual bool owns_io_step() const noexcept { return false; }

  /** Performs one bounded nonblocking syscall after readiness. */
  [[nodiscard]] virtual int perform_io() noexcept { return 0; }
};

/** Stop phases shared by all workers in a group. */
using stop_transition = bnio::async_io::stop_transition;

/** Shared queues specialized for the native intrusive links. */
using kqueue_queue_base =
    async_io::detail::task_queue_state<kqueue_operation_base,
                                       kqueue_io_operation_base,
                                       &kqueue_io_operation_base::io_next>;
/** Private queues and wake channel of one worker. */
using kqueue_local_task_queue_state = kqueue_queue_base::local_state;
/** Registry of sleeping workers protected by its own mutex. */
using kqueue_worker_state_list =
    async_io::detail::worker_state_list<kqueue_local_task_queue_state>;

/**
 * Shared worker queues, wake pipe, timer hooks and stop-transition state.
 */
struct BNIO_EXPORT kqueue_task_queue_state : kqueue_queue_base {
  /**
   * Opens the shared pipe used to notify kqueue workers.
   *
   * The result is retained so every worker observes the same startup error.
   *
   * @return 0 on success or a negative errno on failure.
   * @see bnio::base::wake_channel::open()
   */
  int open_wake_channel() noexcept {
    wake_open_error = wake_channel_.open();
    return wake_open_error;
  }

  /** Wakes all workers after the shared stop transition. */
  void wake_all_sleeping() noexcept;
  /** Failure opening the shared pipe, recorded before workers start. */
  int wake_open_error = 0;
};

inline void kqueue_task_queue_state::wake_all_sleeping() noexcept {
  // The shared write is only a hint on kqueue; directed writes are
  // authoritative.
  (void)wake_channel_.wake();
  // The list lock also guards node lifetime, so a write cannot race a
  // channel close/destroy.
  std::lock_guard<std::mutex> guard(workers.lock);
  for (kqueue_local_task_queue_state* node = workers.head; node != nullptr;
       node = node->next) {
    (void)node->wake_channel_.wake();
  }
}

}  // namespace bnio::async_io::bsd_native

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_CONTEXT_BASE_OPERATION_BASE_H_
