#include "../../../src/async_io/cpu_batch.h"

#include <bnio/detail/posix/io_context/native_context.h>
#include <gtest/gtest.h>

#include <initializer_list>
#include <limits>

namespace {
using bnio::async_io::detail::run_cpu_batches;

TEST(CpuBatchTest, shared_drain_unlinks_before_reentrant_publication) {
  struct task final : bnio::detail::native_operation_base {
    void execute() noexcept override {
      EXPECT_EQ(next, nullptr);
      ++calls;
      if (republish && calls == 1) republish->push_cpu(*this);
    }

    bnio::detail::native_task_queue_state* republish = nullptr;
    int calls = 0;
  };

  bnio::detail::native_task_queue_state queue;
  task first, second;
  second.republish = &queue;
  EXPECT_FALSE(queue.drain_cpu_all());
  queue.push_cpu(first);
  queue.push_cpu(second);
  EXPECT_TRUE(queue.drain_cpu_all());
  EXPECT_EQ(first.calls, 1);
  EXPECT_EQ(second.calls, 1);
  EXPECT_TRUE(queue.drain_cpu_all());
  EXPECT_EQ(second.calls, 2);
  EXPECT_FALSE(queue.drain_cpu_all());
}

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
