#pragma once

#include <bnio/async_io/time.h>

#include <chrono>
#include <limits>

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

// Called after registering the sleeper, with no worker-list lock held.
// Returns true when @p deadline and @p operations hold a valid snapshot.
// Returns false when a custom hook declined to supply a snapshot so the
// caller exits the wait attempt and retries immediately without a hardcoded
// fallback timeout.
template <class State, class Operation>
[[nodiscard]] bool wait_deadline(State& state, time_point& deadline,
                                 Operation*& operations) noexcept {
  auto fetch = state.fetch_before_wait;
  if (!fetch) fetch = state.try_fetch_timeout_operations;
  deadline = time_point::max();
  operations = nullptr;
  if (fetch(state.timeout_heap, deadline, operations)) {
    return true;
  }
  operations = nullptr;
  deadline = time_point::max();
  return false;
}

}  // namespace bnio::async_io::detail
