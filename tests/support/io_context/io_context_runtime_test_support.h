#pragma once

#include "io_context_test_support.h"

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/base/linux/ring.h>

#include "../ring_error.h"
#endif

namespace {

[[nodiscard]] bool context_available(const bnio::io_context& context) {
  if (!context.is_open()) return false;
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
  // Construction does not open a worker. Probe once per test process,
  // outside the timed loops and without consuming work from this context.
  static const int result = [] {
    bnio::base::ring ring;
    return ring.queue_init(2);
  }();
  if (bnio_test::is_unsupported_ring_error(result)) return false;
  EXPECT_GE(result, 0);
#endif
  return true;
}

// Validation results are already on the CPU queue. Even on a host without
// a native worker, stop() must deliver them while the operation is alive.
inline void run_or_drain_validation(bnio::io_context& context) {
  if (context_available(context)) {
    EXPECT_FALSE(context.run());
  } else {
    context.stop();
  }
}

}  // namespace
