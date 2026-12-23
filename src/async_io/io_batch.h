#pragma once

#include <bnio/async_io/stop_transition.h>

#include <atomic>

namespace bnio::async_io::detail {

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
