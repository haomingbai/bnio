#pragma once

namespace bnio::async_io::detail {
inline bool check_other_sources(unsigned interval, unsigned& batches) noexcept {
  if (!interval || ++batches < interval) return false;
  batches = 0;
  return true;
}
}  // namespace bnio::async_io::detail
