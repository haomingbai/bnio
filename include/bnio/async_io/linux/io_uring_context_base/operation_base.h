/**
 * @file operation_base.h
 * @brief Base classes for io_uring operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_

#include <bnio/async_io/stop_transition.h>
#include <bnio/async_io/time.h>
#include <bnio/base/wake_channel.h>
#include <bnio/export.h>

#include <atomic>
#include <cstddef>
#include <mutex>

namespace bnio::base {
class submission_queue_entry;
}

namespace bnio::async_io::linux_native {

class io_uring_operation_base;
class io_uring_io_operation_base;

/** Per-worker local CPU and I/O queues plus directed-wake state.
 *
 * Owned exclusively by the worker thread, which alone pushes and pops them.
 * The local I/O queue needs no wakeup because only this worker's run loop
 * publishes to it. A sleeping node is guarded by the shared suspend list's
 * lock, which keeps its owner alive.
 */
struct BNIO_EXPORT io_uring_local_task_queue_state {
  /** Pushes one operation onto the local CPU queue as its new LIFO head. */
  void push_cpu(io_uring_operation_base& operation) noexcept;

  /** Pushes a linked list of tasks (order preserved relative to the caller's
   *  reversed FIFO). */
  void push_cpu(io_uring_operation_base* operations) noexcept;

  /** Removes the whole CPU queue in bulk; used by fetch. */
  [[nodiscard]] io_uring_operation_base* pop_cpu_all() noexcept;

  /** Head of the local CPU task queue. */
  io_uring_operation_base* cpu_head = nullptr;

  /** Pushes one I/O operation onto the local I/O queue (LIFO, via next). */
  void push_io(io_uring_io_operation_base& operation) noexcept;

  /** Pushes a linked list of I/O tasks (the caller's order is preserved
   *  relative to the reversed FIFO the consumer re-establishes). */
  void push_io(io_uring_io_operation_base* operations) noexcept;

  /** Removes the whole I/O queue in bulk; used by consume_io_tasks(). */
  [[nodiscard]] io_uring_io_operation_base* pop_io_all() noexcept;

  /** Head of the local I/O queue. */
  io_uring_io_operation_base* io_head = nullptr;

  /** Previous node in the shared suspend list. */
  io_uring_local_task_queue_state* prev = nullptr;
  /** Next node in the shared suspend list. */
  io_uring_local_task_queue_state* next = nullptr;

  /** Per-worker wake channel for directed wakeups. */
  bnio::base::wake_channel wake_channel_;
};

/** Intrusive list of sleeping worker local states, guarded by its own lock.
 *
 * The lock also guards node lifetime: a node is unlinked under it before its
 * owner is destroyed. */
struct BNIO_EXPORT io_uring_worker_state_list {
  /** Guards the list and the lifetime of its nodes. */
  std::mutex lock;
  /** Head of the intrusive list. */
  io_uring_local_task_queue_state* head = nullptr;
  /** Round-robin cursor; points into the list so repeated wake-ups rotate
   *  fairly (wake_one_sleeping()). */
  io_uring_local_task_queue_state* cursor = nullptr;
};

/** Shared stop-transition state (see async_io/stop_transition.h). */
using stop_transition = bnio::async_io::stop_transition;

/** Shared MPSC CPU/I/O queues and worker-group lifecycle state. */
struct BNIO_EXPORT io_uring_task_queue_state {
  /** A successful snapshot returns the next deadline and any ready work.
   *  False means the deadline is unknown. Only a successful snapshot with
   *  time_point::max() and no work permits an unbounded timer wait. */
  using try_fetch_timeout_fn = bool (*)(void*, async_io::time_point&,
                                        io_uring_operation_base*&) noexcept;

  /** Lock-free MPSC push onto the shared CPU queue (release publication). */
  void push_cpu(io_uring_operation_base& operation) noexcept;

  /** Atomically removes and returns the whole shared CPU queue. */
  [[nodiscard]] io_uring_operation_base* pop_cpu_all() noexcept;

  /** MPSC push onto the shared I/O queue; the publisher must pair it with a
   *  wakeup of a possibly sleeping worker. */
  void push_io(io_uring_io_operation_base& operation) noexcept;

  /** Atomically removes and returns the whole shared I/O queue. */
  [[nodiscard]] io_uring_io_operation_base* pop_io_all() noexcept;

  /** Pops the shared I/O queue and completes every operation inline as
   *  stopped: result = -ECANCELED, complete_submit_stopped(), then execute().
   *  Must not run while holding submit_lock. @return true if any operation
   *  was delivered. */
  [[nodiscard]] bool drain_io_stopped() noexcept;

  /** Retires an awake worker after its final drain. Unlike begin_wait(),
   *  this worker will never check the shared timer heap again. */
  void leave_awake_worker() noexcept;

  /** Wakes one sleeping worker via its per-worker wake channel, taking only
   *  the suspend-list lock. A listed node is kept alive by its owner
   *  unregistering under that lock, so this cannot race a close.
   *  @return false if none. */
  [[nodiscard]] bool wake_one_sleeping() noexcept;

  /** Publishes one shared wake. After stopping the counter stays readable
   *  even for a poll that the kernel has not installed yet. */
  void wake_all_sleeping() noexcept;

  /** True only once the terminal state has been published. */
  [[nodiscard]] bool closing_requested() const noexcept {
    return life_state.load(std::memory_order_acquire) ==
           static_cast<int>(stop_transition::stopping);
  }

  /** Drains a shared notification. False leaves the terminal wake intact
   *  and tells the calling worker to retire its one-shot poll. */
  [[nodiscard]] bool drain_shared_wake() noexcept;

  /** Head of the shared MPSC CPU task queue. */
  std::atomic<io_uring_operation_base*> cpu_head{nullptr};
  /** Head of the shared MPSC I/O task queue. */
  std::atomic<io_uring_io_operation_base*> io_head{nullptr};
  /** Workers not blocked in the native poller; incremented by enter_run(),
   *  decremented by begin_wait(), restored by end_wait(). Feeds the wake fast
   *  path and the all-sleeping timer check. */
  std::atomic<std::size_t> awake_workers{0};
  /** Workers inside io_context::run() (active, suspended, or entering); only
   *  run() updates it. Feeds the wake fast path. */
  std::atomic<std::size_t> running_workers{0};

  /** Sleeping worker local states (directed-wake targets), guarded by its
   *  own lock. */
  io_uring_worker_state_list workers;

  /** Stop request: 0 = none, 1 = requested. Set without any lock by
   *  io_context::request_stop(); the Phase-2 transition is elected on
   *  life_state. */
  std::atomic<int> stop_requested{0};

  /** Phase-2 transition entry: aborts pending timers, publishes stopping,
   *  and wakes sleeping workers. Idempotent; installed by io_context with its
   *  owner. */
  using complete_stop_fn = void (*)(void*) noexcept;
  /** Phase-2 transition hook installed and cleared by the owning io_context. */
  complete_stop_fn complete_stop = nullptr;
  /** Opaque owner passed to complete_stop; nulled with the hook. */
  void* complete_stop_owner = nullptr;

  /** Context lifecycle state: a stop_transition value. none (0) accepts new
   *  work, aborting (1) while the phase-2 transition aborts timer waits,
   *  stopping (2) once the terminal state is published. Workers may finish
   *  only at stopping. */
  std::atomic<int> life_state{0};

  /** Opaque pointer to the shared lazy timer heap; created and owned by
   *  io_context. */
  void* timeout_heap = nullptr;
  /** Nonblocking poll used while processing work. */
  try_fetch_timeout_fn try_fetch_timeout_operations = nullptr;
  /** Final snapshot after publishing sleep. Only the elected worker can
   *  block on the heap mutex. Native callers may omit this hook to reuse
   *  the ordinary poll with a bounded retry on contention. */
  try_fetch_timeout_fn fetch_before_wait = nullptr;

  /** Shared eventfd owned by io_context. All rings observe the same counter.
   *  Normal directed wakes use a per-worker channel (wake_one_sleeping). */
  bnio::base::wake_channel wake_channel_;

  /** Orders the stopping publication after accepted submissions and the
   *  last shared wake drain. request_stop() does not take this lock. */
  std::mutex submit_lock;
};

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

inline void io_uring_local_task_queue_state::push_cpu(
    io_uring_operation_base& operation) noexcept {
  // Owner-only access (no stealing), so this is a plain LIFO head insert.
  operation.next = cpu_head;
  cpu_head = &operation;
}

inline void io_uring_local_task_queue_state::push_cpu(
    io_uring_operation_base* operations) noexcept {
  while (operations != nullptr) {
    io_uring_operation_base* operation = operations;
    operations = operations->next;
    operation->next = nullptr;
    push_cpu(*operation);
  }
}

inline io_uring_operation_base*
io_uring_local_task_queue_state::pop_cpu_all() noexcept {
  io_uring_operation_base* operations = cpu_head;
  cpu_head = nullptr;
  return operations;
}

inline void io_uring_local_task_queue_state::push_io(
    io_uring_io_operation_base& operation) noexcept {
  // Owner-only access (no stealing): plain LIFO insert. Links through the
  // inherited `next`; io_next/io_prev belong to the inflight list.
  operation.next = io_head;
  io_head = &operation;
}

inline void io_uring_local_task_queue_state::push_io(
    io_uring_io_operation_base* operations) noexcept {
  while (operations != nullptr) {
    io_uring_io_operation_base* operation = operations;
    operations = static_cast<io_uring_io_operation_base*>(operations->next);
    operation->next = nullptr;
    push_io(*operation);
  }
}

inline io_uring_io_operation_base*
io_uring_local_task_queue_state::pop_io_all() noexcept {
  io_uring_io_operation_base* operations = io_head;
  io_head = nullptr;
  return operations;
}

inline void io_uring_task_queue_state::push_cpu(
    io_uring_operation_base& operation) noexcept {
  io_uring_operation_base* head = cpu_head.load(std::memory_order_relaxed);
  do {
    operation.next = head;
  } while (!cpu_head.compare_exchange_weak(
      head, &operation, std::memory_order_release, std::memory_order_relaxed));
}

inline io_uring_operation_base*
io_uring_task_queue_state::pop_cpu_all() noexcept {
  return cpu_head.exchange(nullptr, std::memory_order_acquire);
}

inline void io_uring_task_queue_state::push_io(
    io_uring_io_operation_base& operation) noexcept {
  io_uring_io_operation_base* head = io_head.load(std::memory_order_relaxed);
  do {
    operation.next = head;
  } while (!io_head.compare_exchange_weak(
      head, &operation, std::memory_order_release, std::memory_order_relaxed));
}

inline io_uring_io_operation_base*
io_uring_task_queue_state::pop_io_all() noexcept {
  return io_head.exchange(nullptr, std::memory_order_acquire);
}

inline bool io_uring_task_queue_state::drain_io_stopped() noexcept {
  io_uring_io_operation_base* head = pop_io_all();
  if (head == nullptr) {
    return false;
  }
  // Shared I/O queue chains through inherited `next`, not io_next/io_prev.
  while (head != nullptr) {
    io_uring_io_operation_base* next =
        static_cast<io_uring_io_operation_base*>(head->next);
    head->next = nullptr;
    head->result = -ECANCELED;
    head->complete_submit_stopped();
    // Stop-drain path has no worker: deliver inline, since re-queueing
    // onto a local CPU queue would never be fetched again.
    head->execute();
    head = next;
  }
  return true;
}

/** Links a local state at the head of a worker list. Caller holds the
 *  list's lock. */
inline void io_uring_link_local_state(
    io_uring_worker_state_list& list,
    io_uring_local_task_queue_state* node) noexcept {
  node->prev = nullptr;
  node->next = list.head;
  if (list.head != nullptr) {
    list.head->prev = node;
  }
  list.head = node;
}

/** Unlinks a local state from its worker list. Caller holds the list's
 *  lock. */
inline void io_uring_unlink_local_state(
    io_uring_worker_state_list& list,
    io_uring_local_task_queue_state* node) noexcept {
  if (node->prev != nullptr) {
    node->prev->next = node->next;
  } else {
    list.head = node->next;
  }
  if (node->next != nullptr) {
    node->next->prev = node->prev;
  }
  node->prev = nullptr;
  node->next = nullptr;
}

/** Returns whether the node is currently linked into the given list.
 *  Caller holds the list's lock. */
inline bool io_uring_local_state_in_list(
    const io_uring_worker_state_list& list,
    const io_uring_local_task_queue_state* node) noexcept {
  return node->prev != nullptr || list.head == node;
}

inline void io_uring_task_queue_state::leave_awake_worker() noexcept {
  if (awake_workers.fetch_sub(1, std::memory_order_acq_rel) != 1 ||
      timeout_heap == nullptr ||
      life_state.load(std::memory_order_acquire) !=
          static_cast<int>(stop_transition::none)) {
    return;
  }

  // A timer publisher may have relied on us to observe an earlier deadline.
  // Pair with its awake-count check under submit_lock. An earlier publisher
  // is covered by our wake, a later one sees our departure. As in publication,
  // take the sleeper-list lock second and never hold the timer mutex here.
  std::lock_guard guard(submit_lock);
  (void)wake_one_sleeping();
}

inline bool io_uring_task_queue_state::wake_one_sleeping() noexcept {
  io_uring_worker_state_list& suspend = workers;
  std::lock_guard<std::mutex> guard(suspend.lock);
  // Validate the saved cursor is still in the list; otherwise restart from
  // the head. The cursor advances so repeated wake-ups rotate fairly.
  io_uring_local_task_queue_state* start = suspend.head;
  if (suspend.cursor != nullptr) {
    io_uring_local_task_queue_state* scan = start;
    while (scan != nullptr && scan != suspend.cursor) {
      scan = scan->next;
    }
    if (scan != nullptr) {
      start = suspend.cursor;
    } else {
      suspend.cursor = nullptr;
    }
  }
  if (start == nullptr) {
    return false;
  }
  (void)start->wake_channel_.wake();
  suspend.cursor = start->next;
  return true;
}

inline void io_uring_task_queue_state::wake_all_sleeping() noexcept {
  (void)wake_channel_.wake();
}

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_CONTEXT_BASE_OPERATION_BASE_H_
