#pragma once

#include <bnio/async_io/stop_transition.h>
#include <bnio/async_io/time.h>

#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>

namespace bnio::async_io::detail {

// A callback may supply any time point, including min(). Compare before
// subtracting so an expired deadline can never become a long positive wait.
inline constexpr duration remaining_wait(time_point deadline,
                                         time_point now) noexcept {
  if (deadline <= now) return duration::zero();
  if (now < time_point{} && deadline > now + duration::max())
    return duration::max();
  return deadline - now;
}

template <class Timespec>
void compute_wait_timespec(time_point deadline, Timespec& timeout) noexcept {
  using namespace std::chrono;
  const auto ns =
      ceil<nanoseconds>(remaining_wait(deadline, clock::now())).count();
  constexpr auto billion = nanoseconds::period::den;
  using seconds_rep = decltype(timeout.tv_sec);
  constexpr auto limit = std::numeric_limits<seconds_rep>::max();
  const auto whole = ns / billion;
  timeout.tv_sec = whole > limit ? limit : static_cast<seconds_rep>(whole);
  timeout.tv_nsec = static_cast<decltype(timeout.tv_nsec)>(ns % billion);
}

// Unlike a worker entering a wait, a departing worker will never check
// the timer heap again. A publisher under submit_lock may have relied on
// the last awake worker to notice its earlier deadline.
template <class State>
void leave_awake_worker(State& state) noexcept {
  if (state.awake_workers.fetch_sub(1, std::memory_order_acq_rel) != 1 ||
      !state.timeout_heap ||
      state.life_state.load(std::memory_order_acquire) !=
          static_cast<int>(stop_transition::none)) {
    return;
  }
  std::lock_guard guard(state.submit_lock);
  (void)state.wake_one_sleeping();
}

// Called after registering the sleeper, with no worker-list lock held.
template <class State, class Operation>
time_point wait_deadline(State& state, Operation*& operations) noexcept {
  auto fetch = state.fetch_before_wait;
  if (!fetch) fetch = state.try_fetch_timeout_operations;
  time_point deadline = time_point::max();
  if (fetch(state.timeout_heap, deadline, operations)) return deadline;

  // A losing worker cannot rely on the winner to wake it. Discard any
  // partial output and bound this one sleep until we can check again.
  operations = nullptr;
  return clock::now() + std::chrono::milliseconds(1);
}

}  // namespace bnio::async_io::detail
