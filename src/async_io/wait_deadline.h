#pragma once

#include <bnio/async_io/time.h>

namespace bnio::async_io::detail {

// Called after registering the sleeper, with no worker-list lock held.
template <class State, class Operation>
time_point wait_deadline(State& state, Operation*& operations) noexcept {
  auto fetch = state.fetch_before_wait;
  if (!fetch) fetch = state.try_fetch_timeout_operations;
  time_point deadline = time_point::max();
  if (fetch(state.timeout_heap, deadline, operations)) return deadline;

  // Another worker owns the gate. Never interpret an unknown heap as empty.
  operations = nullptr;
  return clock::now() + std::chrono::milliseconds(1);
}

}  // namespace bnio::async_io::detail
