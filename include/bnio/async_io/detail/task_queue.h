/**
 * @file task_queue.h
 * @brief Intrusive worker queues and shared scheduling state for POSIX
 * backends.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_DETAIL_TASK_QUEUE_H_
#define BNIO_ASYNC_IO_DETAIL_TASK_QUEUE_H_

#include <bnio/async_io/stop_transition.h>
#include <bnio/async_io/time.h>
#include <bnio/base/wake_channel.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <mutex>
#include <utility>

/** @cond BNIO_DETAIL */
namespace bnio::async_io::detail {

// Detach each task before execute() can destroy it or reuse its storage.
template <class Operation>
[[nodiscard]] inline bool execute_tasks(Operation* tasks) noexcept {
  if (tasks == nullptr) return false;
  do {
    Operation* current = tasks;
    tasks = std::exchange(current->next, nullptr);
    current->execute();
  } while (tasks != nullptr);
  return true;
}

// Only the owning worker touches the local queues. The backend selects the
// link used while an I/O operation is queued, independently of its CPU link.
template <class Operation, class IoOperation, auto IoLink>
struct local_task_queue_state {
  using operation_type = Operation;
  using io_operation_type = IoOperation;

  void push_cpu(Operation& operation) noexcept {
    operation.next = cpu_head;
    cpu_head = &operation;
  }

  void push_cpu(Operation* operations) noexcept {
    while (operations) {
      auto* current = operations;
      operations = current->next;
      push_cpu(*current);
    }
  }

  [[nodiscard]] Operation* pop_cpu_all() noexcept {
    return std::exchange(cpu_head, nullptr);
  }

  void push_io(IoOperation& operation) noexcept {
    operation.*IoLink = io_head;
    io_head = &operation;
  }

  void push_io(IoOperation* operations) noexcept {
    while (operations) {
      auto* current = operations;
      operations = static_cast<IoOperation*>(current->*IoLink);
      push_io(*current);
    }
  }

  [[nodiscard]] IoOperation* pop_io_all() noexcept {
    return std::exchange(io_head, nullptr);
  }

  Operation* cpu_head = nullptr;
  IoOperation* io_head = nullptr;
  local_task_queue_state* prev = nullptr;
  local_task_queue_state* next = nullptr;
  bnio::base::wake_channel wake_channel_;
};

// The lock protects both list membership and node lifetime. link(), unlink()
// and contains() are called with the lock held, including at worker exit.
template <class LocalState>
struct worker_state_list {
  std::mutex lock;
  LocalState* head = nullptr;
  LocalState* cursor = nullptr;

  void link(LocalState* node) noexcept {
    node->prev = nullptr;
    node->next = head;
    if (head) head->prev = node;
    head = node;
  }

  void unlink(LocalState* node) noexcept {
    // The cursor always names a live sleeper or is null (restart at head).
    // Updating it here keeps directed wakeups O(1), even under churn.
    if (cursor == node) cursor = node->next;
    if (node->prev) {
      node->prev->next = node->next;
    } else {
      head = node->next;
    }
    if (node->next) node->next->prev = node->prev;
    node->prev = nullptr;
    node->next = nullptr;
  }

  [[nodiscard]] bool contains(const LocalState* node) const noexcept {
    return node->prev != nullptr || head == node;
  }
};

// Shared queues are MPSC stacks. A release push publishes the entire
// operation and an acquire exchange transfers the whole list to one worker.
template <class Operation, class IoOperation, auto IoLink>
struct task_queue_state {
  using local_state = local_task_queue_state<Operation, IoOperation, IoLink>;
  using try_fetch_timeout_fn = bool (*)(void*, time_point&,
                                        Operation*&) noexcept;
  using complete_stop_fn = void (*)(void*) noexcept;

  void push_cpu(Operation& operation) noexcept {
    auto* head = cpu_head.load(std::memory_order_relaxed);
    do {
      operation.next = head;
    } while (!cpu_head.compare_exchange_weak(head, &operation,
                                             std::memory_order_release,
                                             std::memory_order_relaxed));
  }

  [[nodiscard]] Operation* pop_cpu_all() noexcept {
    if (cpu_head.load(std::memory_order_acquire) == nullptr) {
      return nullptr;
    }
    return cpu_head.exchange(nullptr, std::memory_order_acquire);
  }

  // Take one batch. Reentrant publications belong to a later drain.
  // As with drain_io_stopped(), no submit_lock may span a callback.
  [[nodiscard]] bool drain_cpu_all() noexcept {
    return execute_tasks(pop_cpu_all());
  }

  void push_io(IoOperation& operation) noexcept {
    auto* head = io_head.load(std::memory_order_relaxed);
    do {
      operation.*IoLink = head;
    } while (!io_head.compare_exchange_weak(head, &operation,
                                            std::memory_order_release,
                                            std::memory_order_relaxed));
  }

  [[nodiscard]] IoOperation* pop_io_all() noexcept {
    if (io_head.load(std::memory_order_acquire) == nullptr) {
      return nullptr;
    }
    return io_head.exchange(nullptr, std::memory_order_acquire);
  }

  // No worker remains to consume a CPU queue. Detach each operation before
  // invoking its receiver, which can destroy it or publish more work. The
  // caller must not hold submit_lock across the callbacks.
  [[nodiscard]] bool drain_io_stopped() noexcept {
    auto* head = pop_io_all();
    const bool found = head != nullptr;
    while (head) {
      auto* operation = head;
      head =
          static_cast<IoOperation*>(std::exchange(operation->*IoLink, nullptr));
      operation->result = -ECANCELED;
      operation->complete_submit_stopped();
      operation->execute();
    }
    return found;
  }

  [[nodiscard]] bool wake_one_sleeping() noexcept {
    std::lock_guard guard(workers.lock);
    auto* target = workers.cursor ? workers.cursor : workers.head;
    if (!target) return false;
    (void)target->wake_channel_.wake();
    workers.cursor = target->next;
    return true;
  }

  [[nodiscard]] bool closing_requested() const noexcept {
    return life_state.load(std::memory_order_acquire) ==
           static_cast<int>(stop_transition::stopping);
  }

  // Phase 1 is signal-safe. A worker that observes the request drives
  // phase 2 through the idempotent callback installed by io_context.
  void complete_pending_stop() noexcept {
    if (stop_requested.load(std::memory_order_acquire) != 0 &&
        !closing_requested() && complete_stop) {
      complete_stop(complete_stop_owner);
    }
  }

  // A departing worker will never check the timer heap again. A publisher
  // under submit_lock may have relied on the last awake worker to notice an
  // earlier deadline. Hand off to a sleeper before leaving the group.
  void leave_awake_worker() noexcept {
    if (awake_workers.fetch_sub(1, std::memory_order_acq_rel) != 1 ||
        !timeout_heap ||
        life_state.load(std::memory_order_acquire) !=
            static_cast<int>(stop_transition::none)) {
      return;
    }
    std::lock_guard guard(submit_lock);
    (void)wake_one_sleeping();
  }

  std::atomic<Operation*> cpu_head{nullptr};
  std::atomic<IoOperation*> io_head{nullptr};
  // Awake excludes workers blocked in the poller. Running includes them
  // and is maintained by io_context::run().
  std::atomic<std::size_t> awake_workers{0};
  std::atomic<std::size_t> running_workers{0};
  worker_state_list<local_state> workers;
  std::atomic<int> stop_requested{0};
  complete_stop_fn complete_stop = nullptr;
  void* complete_stop_owner = nullptr;
  std::atomic<int> life_state{0};

  // A successful snapshot returns the next deadline and any ready work.
  // A failed fetch leaves the deadline unknown. Only a successful snapshot
  // with time_point::max() and no ready work permits an unbounded wait.
  void* timeout_heap = nullptr;
  try_fetch_timeout_fn try_fetch_timeout_operations = nullptr;
  try_fetch_timeout_fn fetch_before_wait = nullptr;

  bnio::base::wake_channel wake_channel_;
  // Orders phase 2 against accepted submissions and shared wake draining.
  // The signal-safe request_stop() never acquires this lock.
  std::mutex submit_lock;
};

}  // namespace bnio::async_io::detail
/** @endcond */

#endif  // BNIO_ASYNC_IO_DETAIL_TASK_QUEUE_H_
