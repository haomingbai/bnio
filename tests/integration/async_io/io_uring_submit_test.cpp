#include <bnio/base/linux/liburing.h>
#include <gtest/gtest.h>

#include <cerrno>

#include "../../support/async_io/io_uring_context_test_support.h"

namespace {

using namespace bnio_async_io_io_uring_test;
using bnio::async_io::linux_native::io_uring_io_operation_base;

// Only the run thread touches this script. Start intercepting on the first
// data SQE, leaving the worker's startup polls alone.
struct submit_script {
  bool active = false;
  int bypass = 0;
  bool sqpoll_zero = false;
  int calls = 0;
  bool short_first = false;
  int failure = -EIO;
  int failures = 1;
};
submit_script script;

}  // namespace

extern "C" int __real_io_uring_submit(io_uring*);
extern "C" int __wrap_io_uring_submit(io_uring* ring) {
  if (!script.active) return __real_io_uring_submit(ring);
  if (script.bypass > 0) {
    --script.bypass;
    return __real_io_uring_submit(ring);
  }
  ++script.calls;
  if (script.sqpoll_zero) {
    EXPECT_NE(ring->flags & IORING_SETUP_SQPOLL, 0u);
    const int result = __real_io_uring_submit(ring);
    return result < 0 ? result : 0;
  }
  if (script.short_first && script.calls == 1) {
    // Publish just the first request. The rest still belong to this same SQ.
    auto& sq = ring->sq;
    const auto tail = sq.sqe_tail;
    sq.sqe_tail = sq.sqe_head + 1;
    const int result = __real_io_uring_submit(ring);
    sq.sqe_tail = tail;
    EXPECT_EQ(result, 1);
    return result;
  }
  // An unsuccessful enter can leave SQEs available to the next submit.
  // Leave the queue intact so a resubmission after delivery is visible.
  if (script.failures > 0) {
    --script.failures;
    return script.failure;
  }
  return __real_io_uring_submit(ring);
}

namespace {

struct recorded_nop : io_uring_io_operation_base {
  io_uring_context* worker = nullptr;
  recorded_nop* follow_up = nullptr;
  int* pending = nullptr;
  bool wait_for_wake = false;
  int prepared = 0;
  int errors = 0;
  int stopped = 0;
  int delivered = 0;
  int first_result = 0;
  bool open_at_delivery = false;

  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    script.active = true;
    ++prepared;
    if (wait_for_wake) {
      sqe.prep_poll_add(worker->get_global_state()->wake_channel_.read_fd(),
                        POLLIN);
    } else {
      sqe.prep_nop();
    }
  }

  void complete_submit_error(int error) noexcept override {
    ++errors;
    result = error;
  }

  void complete_submit_stopped() noexcept override { ++stopped; }

  void execute() noexcept override {
    if (++delivered != 1) return;
    first_result = result;
    open_at_delivery = worker->is_open();
    if (follow_up) worker->publish_io(*follow_up);
    if (--*pending == 0) (void)worker->stop();
  }

  void expect_delivery(int expected) const {
    EXPECT_EQ(delivered, 1);
    EXPECT_EQ(first_result, expected);
    EXPECT_EQ(errors, int(expected < 0 && expected != -ECANCELED));
    EXPECT_EQ(stopped, int(expected == -ECANCELED));
    if (expected < 0) {
      EXPECT_FALSE(open_at_delivery);
    }
  }
};

class IoUringSubmitTest : public testing::Test {
 protected:
  void SetUp() override { script = {}; }

  bool run(int count, unsigned entries = 8, bool follow_up = false) {
    io_uring_context_options options;
    options.entries = entries;
    options.cqe_batch_window = 1;
    if (!queue_init_shared_or_skip(worker, tasks, options)) {
      return false;
    }
    pending = count + int(follow_up);
    for (auto& op : ops) {
      op.worker = &worker;
      op.pending = &pending;
    }
    if (follow_up) ops[0].follow_up = &ops[count];
    // The queue is LIFO. Keep every operation alive until after ring teardown.
    for (int i = count; i > 0; --i) tasks.push_io(ops[i - 1]);
    worker.run();
    EXPECT_EQ(pending, 0);
    EXPECT_FALSE(tasks.closing_requested());
    return true;
  }

  int pending = 0;
  recorded_nop ops[4];
  io_uring_task_queue_state tasks;
  io_uring_context worker;
};

TEST_F(IoUringSubmitTest, failed_wake_rearm_never_prepares_a_second_poll) {
  if (!queue_init_shared_or_skip(worker, tasks)) GTEST_SKIP();
  ASSERT_EQ(tasks.wake_channel_.wake(), 0);
  script.active = true;
  script.bypass = 2;  // Both startup polls must succeed.
  script.failures = 2;
  worker.run();
  EXPECT_EQ(worker.enter_run_error(), 0);
  EXPECT_EQ(script.calls, 1);
  EXPECT_FALSE(tasks.closing_requested());
}

TEST_F(IoUringSubmitTest, sqpoll_zero_after_publication_is_not_a_failed_poll) {
  io_uring_context_options options;
  options.enable_sqpoll = true;
  if (!queue_init_shared_or_skip(worker, tasks, options)) GTEST_SKIP();
  script.active = script.sqpoll_zero = true;
  ops[0].worker = &worker;
  ops[0].pending = &pending;
  pending = 1;
  tasks.push_io(ops[0]);
  worker.run();
  EXPECT_EQ(worker.enter_run_error(), 0);
  ops[0].expect_delivery(0);
  EXPECT_EQ(ops[0].prepared, 1);
}

TEST_F(IoUringSubmitTest, fatal_error_covers_prepared_and_sq_full_remainder) {
  if (!run(3, 2)) GTEST_SKIP() << "io_uring unavailable";
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(ops[i].prepared, int(i < 2));
    ops[i].expect_delivery(-EIO);
  }
  EXPECT_EQ(script.calls, 1);
}

TEST_F(IoUringSubmitTest, callback_cannot_resubmit_a_failed_sqe) {
  if (!run(1, 8, true)) GTEST_SKIP() << "io_uring unavailable";
  ops[0].expect_delivery(-EIO);
  ops[1].expect_delivery(-ECANCELED);
  EXPECT_EQ(ops[1].prepared, 0);
  EXPECT_EQ(script.calls, 1);
}

TEST_F(IoUringSubmitTest, transient_failure_reuses_the_original_sqes) {
  script.failure = -EINTR;
  if (!run(3, 2)) GTEST_SKIP() << "io_uring unavailable";
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(ops[i].prepared, 1);
    ops[i].expect_delivery(0);
  }
  EXPECT_EQ(script.calls, 3);
}

TEST_F(IoUringSubmitTest, short_submit_resumes_before_wait) {
  script.short_first = true;
  script.failures = 0;
  if (!run(3)) GTEST_SKIP() << "io_uring unavailable";
  EXPECT_EQ(script.calls, 2);
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(ops[i].prepared, 1);
    ops[i].expect_delivery(0);
  }
}

TEST_F(IoUringSubmitTest, short_submit_preserves_ready_prefix_on_failure) {
  script.short_first = true;
  if (!run(3)) GTEST_SKIP() << "io_uring unavailable";
  ops[0].expect_delivery(0);
  ops[1].expect_delivery(-EIO);
  ops[2].expect_delivery(-EIO);
  EXPECT_EQ(script.calls, 2);
}

TEST_F(IoUringSubmitTest, short_submit_cancels_unfinished_prefix_separately) {
  script.short_first = true;
  ops[0].wait_for_wake = true;
  if (!run(3)) GTEST_SKIP() << "io_uring unavailable";
  ops[0].expect_delivery(-ECANCELED);
  ops[1].expect_delivery(-EIO);
  ops[2].expect_delivery(-EIO);
  EXPECT_EQ(script.calls, 2);
}

TEST_F(IoUringSubmitTest, persistent_transient_failure_is_bounded) {
  script.failure = -EBUSY;
  script.failures = 100;
  if (!run(3)) GTEST_SKIP() << "io_uring unavailable";
  for (int i = 0; i < 3; ++i) ops[i].expect_delivery(-EBUSY);
  EXPECT_EQ(script.calls, 2);
}

TEST_F(IoUringSubmitTest, repeated_no_progress_is_bounded) {
  script.failure = 0;
  script.failures = 100;
  if (!run(1)) GTEST_SKIP() << "io_uring unavailable";
  ops[0].expect_delivery(-EAGAIN);
  EXPECT_EQ(script.calls, 2);
}

}  // namespace
