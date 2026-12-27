#pragma once

#include "context_available.h"
#include "io_context_test_support.h"

namespace {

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
