#pragma once

namespace bnio::async_io::bsd_native {

// A fired node remains inflight during retry but has lost both its kernel
// registration and its links. Only a singleton or a linked tail qualifies.
template <class Node>
constexpr bool is_queue_tail(const Node& node) noexcept {
  return node.wait_next == nullptr && (node.armed || node.wait_prev != nullptr);
}

}  // namespace bnio::async_io::bsd_native
