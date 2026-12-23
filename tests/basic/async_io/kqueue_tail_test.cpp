#include <bnio/async_io/bsd/kqueue_context_base/operation_base.h>
#include <gtest/gtest.h>

TEST(KqueueTailTest, detached_singleton_and_linked_nodes) {
  using bnio::async_io::bsd_native::kqueue_registration_state;
  kqueue_registration_state head, middle, tail;
  EXPECT_FALSE(head.is_queue_tail());
  head.armed = true;
  EXPECT_TRUE(head.is_queue_tail());
  head.wait_next = &middle;
  middle.wait_prev = &head;
  middle.wait_next = &tail;
  tail.wait_prev = &middle;
  EXPECT_FALSE(head.is_queue_tail());
  EXPECT_FALSE(middle.is_queue_tail());
  EXPECT_TRUE(tail.is_queue_tail());
}
