#pragma once

namespace bnio::async_io::detail {

// Every exit goes through the backend's final drain. There is no phase
// that can skip it or dispatch another task after it has completed.
template <class Ready, class Wait>
void run_worker(Ready ready, Wait wait) noexcept {
  using phase = decltype(ready());
  auto next = phase::run_ready_tasks;
  while (next != phase::finish_drain) {
    next = next == phase::run_ready_tasks ? ready() : wait();
  }
}

// A ready pass polls the backend before fetching one CPU batch. Stop at
// an empty fetch (false) or a periodic check (true). Zero has no limit.
template <class RunBatch>
[[nodiscard]] bool run_cpu_batches(unsigned interval,
                                   RunBatch&& run_batch) noexcept {
  while (run_batch()) {
    if (interval && --interval == 0) return true;
  }
  return false;
}

}  // namespace bnio::async_io::detail
