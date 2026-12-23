#include "../../../src/async_io/cpu_batch.h"

#include <bnio/detail/posix/io_context/native_context.h>
#include <gtest/gtest.h>

#include <limits>

namespace {
using bnio::async_io::detail::check_other_sources;

TEST(CpuBatchTest, disabled_by_default) {
  const bnio::detail::native_context_options options{};
  ASSERT_EQ(options.cpu_batch_interval, 0U);
  unsigned batches = 0;
  EXPECT_FALSE(check_other_sources(options.cpu_batch_interval, batches));
  EXPECT_EQ(batches, 0U);
}

TEST(CpuBatchTest, resets_at_each_interval) {
  unsigned batches = 0;
  for (int cycle = 0; cycle < 3; ++cycle) {
    EXPECT_FALSE(check_other_sources(2, batches));
    EXPECT_EQ(batches, 1U);
    EXPECT_TRUE(check_other_sources(2, batches));
    EXPECT_EQ(batches, 0U);
  }
  EXPECT_TRUE(check_other_sources(1, batches));
  EXPECT_TRUE(check_other_sources(1, batches));
  EXPECT_EQ(batches, 0U);
}

TEST(CpuBatchTest, largest_interval_resets_before_overflow) {
  constexpr unsigned interval = std::numeric_limits<unsigned>::max();
  unsigned batches = interval - 1;
  EXPECT_TRUE(check_other_sources(interval, batches));
  EXPECT_EQ(batches, 0U);
  EXPECT_FALSE(check_other_sources(interval, batches));
}

}  // namespace
