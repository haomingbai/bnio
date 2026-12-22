#include <gtest/gtest.h>

#include "../../../src/async_io/bsd/queue_tail.h"

TEST(KqueueTailTest, detached_singleton_and_linked_nodes) {
  using bnio::async_io::bsd_native::is_queue_tail;
  struct node {
    bool armed = false;
    node* wait_prev = nullptr;
    node* wait_next = nullptr;
  } head, tail;
  EXPECT_FALSE(is_queue_tail(head));
  head.armed = true;
  EXPECT_TRUE(is_queue_tail(head));
  head.wait_next = &tail;
  tail.wait_prev = &head;
  EXPECT_FALSE(is_queue_tail(head));
  EXPECT_TRUE(is_queue_tail(tail));
}
