#pragma once

namespace bnio::async_io::detail {

// Only the ready phase calls this after a nonempty CPU fetch. An empty
// fetch resets the counter in the caller. Zero disables counting.
[[nodiscard]] inline bool check_other_sources(unsigned interval,
                                              unsigned& batches) noexcept {
  if (!interval || ++batches < interval) return false;
  batches = 0;
  return true;
}
}  // namespace bnio::async_io::detail
