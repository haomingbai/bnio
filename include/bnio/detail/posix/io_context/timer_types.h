/**
 * @file timer_types.h
 * @brief Internal timer slot and queue types.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_TYPES_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_TYPES_H_

#include <bnio/async_io/time.h>
#include <bnio/detail/posix/io_context/native_context.h>
#include <bnio/export.h>

#include <atomic>
#include <cstddef>
#include <mutex>

namespace bnio {

class io_context;
class steady_timer;

namespace detail {

/** @cond BNIO_DETAIL */

class timer_operation_base;
template <class Receiver>
class timer_wait_operation;
class timer_wait_sender;

enum class timer_completion_kind {
  value,
  canceled,
  stopped,
};

class BNIO_EXPORT timer_operation_base : public native_operation_base {
 public:
  timer_operation_base() noexcept = default;

  timer_operation_base(const timer_operation_base&) = delete;
  timer_operation_base& operator=(const timer_operation_base&) = delete;
  timer_operation_base(timer_operation_base&&) = delete;
  timer_operation_base& operator=(timer_operation_base&&) = delete;

  ~timer_operation_base() override = default;

 protected:
  [[nodiscard]] timer_completion_kind timer_completion() const noexcept {
    return timer_completion_;
  }

  friend class bnio::io_context;

  timer_operation_base* timer_next_ = nullptr;
  timer_completion_kind timer_completion_ = timer_completion_kind::value;
};

struct timer_operation_queue {
  timer_operation_base* head = nullptr;
  std::size_t size = 0;
};

struct timer_slot {
  // A snapshot selects the mutex. Only its owner, under that mutex, can
  // admit waits. Publishing null is the owner's last access to the slot.
  [[nodiscard]] io_context* owner() const noexcept {
    return context_.load(std::memory_order_acquire);
  }

  void set_owner(io_context* context) noexcept {
    context_.store(context, std::memory_order_release);
  }

  // The mutex orders heap changes, and the owner publishes detachment.
  // Relaxed ticks keep the saved time readable even with no owner to lock.
  // They never publish the slot links or the submitted wait list.
  [[nodiscard]] async_io::time_point expiry() const noexcept {
    return async_io::time_point(
        async_io::duration(expiry_ticks_.load(std::memory_order_relaxed)));
  }

  void set_expiry(async_io::time_point time) noexcept {
    expiry_ticks_.store(time.time_since_epoch().count(),
                        std::memory_order_relaxed);
  }

 private:
  std::atomic<io_context*> context_{nullptr};
  std::atomic<async_io::duration::rep> expiry_ticks_{0};

 public:
  timer_operation_queue submitted;

  // Active: previous = parent or previous sibling, child/next = first-child
  // and next-sibling links. Inactive: previous/next list, child is null.
  timer_slot* previous = nullptr;
  timer_slot* child = nullptr;
  timer_slot* next = nullptr;
  bool active = false;
};

struct BNIO_EXPORT timer_state_data {
  io_context* owner = nullptr;

  // Only registration and expiry replacement choose a container by time.
  // The caller holds mutex and supplies an unlinked slot.
  void link_by_expiry(timer_slot& timer, async_io::time_point now) noexcept;
  // Unlinks, updates expiry, and relinks while publishing the heap deadline
  // only once so postponing the sole active timer never exposes k_no_deadline.
  void relink_by_expiry(timer_slot& timer, async_io::time_point expiry,
                        async_io::time_point now) noexcept;
  void unlink(timer_slot& timer) noexcept;

  void push_heap(timer_slot& timer) noexcept;

  [[nodiscard]] timer_slot* pop_heap() noexcept;

  void erase_heap(timer_slot& timer) noexcept;

  void push_inactive(timer_slot& timer) noexcept;

  void erase_inactive(timer_slot& timer) noexcept;

  [[nodiscard]] timer_slot* heap_front() const noexcept;

  [[nodiscard]] async_io::time_point heap_deadline() const noexcept;

  [[nodiscard]] timer_operation_base* take_ready() noexcept;

  void clear() noexcept;

 private:
  void push_heap_no_publish(timer_slot& timer) noexcept;
  [[nodiscard]] bool erase_heap_no_publish(timer_slot& timer) noexcept;
  void publish_heap_deadline() noexcept;

  [[nodiscard]] timer_slot* meld(timer_slot* first,
                                 timer_slot* second) noexcept;

  [[nodiscard]] timer_slot* merge_pairs(timer_slot* first) noexcept;

  [[nodiscard]] static bool timer_less(const timer_slot& first,
                                       const timer_slot& second) noexcept;

 public:
  static constexpr async_io::time_point::rep k_no_deadline =
      async_io::time_point::max().time_since_epoch().count();

  mutable std::mutex mutex;
  timer_slot* heap = nullptr;
  timer_slot* inactive = nullptr;
  // Completed/cancelled waits awaiting transfer to a worker-local task queue.
  timer_operation_base* ready = nullptr;
  // Lock-free hints updated under mutex (or clear) with seq_cst stores so
  // both active-loop polls (acquire) and Dekker-ordered pre-sleep checks
  // (seq_cst) can skip mutex and clock reads when no timer work is due.
  std::atomic<bool> has_ready{false};
  std::atomic<async_io::time_point::rep> next_deadline_rep{k_no_deadline};
};

/** @endcond */

}  // namespace detail

}  // namespace bnio

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_TYPES_H_
