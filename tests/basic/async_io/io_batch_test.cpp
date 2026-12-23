#include "../../../src/async_io/io_batch.h"

#include <bnio/detail/posix/io_context/native_context.h>
#include <gtest/gtest.h>

TEST(IoBatchTest, changing_source_checks_native_and_shared_stop_independently) {
  using bnio::async_io::stop_transition;
  using bnio::async_io::detail::can_take_next_io_batch;
  bnio::detail::native_task_queue_state tasks;
  EXPECT_TRUE(can_take_next_io_batch(false, tasks));
  EXPECT_FALSE(can_take_next_io_batch(true, tasks));
  tasks.stop_requested = 1;
  EXPECT_FALSE(can_take_next_io_batch(false, tasks));

  // A native caller can also publish the group state directly.
  tasks.stop_requested = 0;
  for (auto phase : {stop_transition::aborting, stop_transition::stopping}) {
    tasks.life_state = static_cast<int>(phase);
    EXPECT_FALSE(can_take_next_io_batch(false, tasks));
  }
}
