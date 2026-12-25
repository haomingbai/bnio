#pragma once

#include <cerrno>

namespace bnio_test {

// Other failures, including resource exhaustion, must still fail a test.
constexpr bool is_unsupported_ring_error(int result) noexcept {
  return result == -ENOSYS || result == -EPERM || result == -EACCES;
}

}  // namespace bnio_test
