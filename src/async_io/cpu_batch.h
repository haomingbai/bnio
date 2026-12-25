#pragma once

namespace bnio::async_io::detail {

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
