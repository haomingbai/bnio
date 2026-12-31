#pragma once

#include <bnio/async_io/stop_transition.h>

#include <atomic>

namespace bnio::async_io::detail {

inline constexpr unsigned k_max_deferred_io_yield_skips = 16;
inline constexpr long long k_deferred_io_yield_timeout_ns = 50'000;

template <class Timespec, class TimespecPtr>
void cap_deferred_io_wait_timeout(Timespec& storage,
                                  TimespecPtr& timeout_pointer) noexcept {
  if (timeout_pointer == nullptr || timeout_pointer->tv_sec > 0 ||
      timeout_pointer->tv_nsec > k_deferred_io_yield_timeout_ns) {
    storage.tv_sec = 0;
    storage.tv_nsec = k_deferred_io_yield_timeout_ns;
    timeout_pointer = &storage;
  }
}

// A batch can take long enough for another thread (or prepare() itself)
// to request stop. Leave the next queue for the normal stop drain. This
// check must not drive Phase 2 while a worker still owns unsubmitted SQEs.
template <class TaskQueue>
[[nodiscard]] bool can_take_next_io_batch(bool native_stop,
                                          const TaskQueue& tasks) noexcept {
  return !native_stop &&
         tasks.stop_requested.load(std::memory_order_acquire) == 0 &&
         tasks.life_state.load(std::memory_order_acquire) ==
             static_cast<int>(stop_transition::none);
}

}  // namespace bnio::async_io::detail
