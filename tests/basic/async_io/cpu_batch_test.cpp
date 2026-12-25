#include "../../../src/async_io/cpu_batch.h"

#include <bnio/detail/posix/io_context/native_context.h>
#include <gtest/gtest.h>

#include <initializer_list>
#include <limits>

namespace {
using bnio::async_io::detail::run_cpu_batches;

TEST(CpuBatchTest, default_keeps_fetching_until_empty) {
  const bnio::detail::native_context_options options{};
  ASSERT_EQ(options.cpu_batch_interval, 0U);
  unsigned calls = 0;
  EXPECT_FALSE(run_cpu_batches(options.cpu_batch_interval,
                               [&]() noexcept { return ++calls < 4; }));
  EXPECT_EQ(calls, 4U);
}

TEST(CpuBatchTest, bounded_batches_stop_at_interval) {
  for (unsigned interval : {1U, 2U, 3U}) {
    unsigned calls = 0;
    EXPECT_TRUE(run_cpu_batches(
        interval, [&]() noexcept { return ++calls <= interval; }));
    EXPECT_EQ(calls, interval);
  }
}

TEST(CpuBatchTest, empty_fetch_ends_and_resets_the_interval) {
  unsigned calls = 0;
  auto fetch = [&]() noexcept { return ++calls != 2 && calls < 6; };
  EXPECT_FALSE(run_cpu_batches(2, fetch));
  EXPECT_EQ(calls, 2U);
  EXPECT_TRUE(run_cpu_batches(2, fetch));
  EXPECT_EQ(calls, 4U);
}

TEST(CpuBatchTest, maximum_interval_still_stops_at_an_empty_fetch) {
  unsigned calls = 0;
  EXPECT_FALSE(run_cpu_batches(std::numeric_limits<unsigned>::max(),
                               [&]() noexcept { return ++calls < 3; }));
  EXPECT_EQ(calls, 3U);
}
}  // namespace
