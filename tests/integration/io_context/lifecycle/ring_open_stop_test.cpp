#include <bnio/bnio.h>
#include <gtest/gtest.h>
#include <liburing.h>

#include <cerrno>
#include <chrono>
#include <semaphore>
#include <thread>

#include "../../../support/io_context/io_context_test_support.h"

namespace {
struct startup {
  std::binary_semaphore creating{0}, proceed{0};
};
thread_local startup* entrant = nullptr;
}  // namespace

// Hold the only worker after it acquired its slot and before it can run.
extern "C" int __wrap_io_uring_queue_init_params(unsigned, io_uring*,
                                                 io_uring_params*) {
  entrant->creating.release();
  entrant->proceed.acquire();
  return -ENOMEM;
}

namespace {

void check_ring_open_failure(bool request_stop) {
  bnio::io_context ctx;
  unsigned calls = 0;
  void_receiver receiver;
  receiver.completions = &calls;
  auto task = ctx.get_post_scheduler().schedule().connect(receiver);
  task.start();

  startup state;
  std::error_code error;
  std::thread worker([&] {
    entrant = &state;
    error = ctx.run();
  });
  if (!state.creating.try_acquire_for(std::chrono::seconds(5))) {
    // The worker might still be entering run(). Let it finish before
    // draining the queue or inspecting the non-atomic receiver state.
    state.proceed.release();
    worker.join();
    ctx.stop();
    FAIL() << "worker did not reach ring initialization";
  }

  if (request_stop) ctx.stop();
  // The live worker slot prevents a no-worker drain. Only its exit can
  // deliver the queued task after this failed open.
  EXPECT_EQ(calls, 0U);
  state.proceed.release();
  worker.join();

  EXPECT_EQ(error, std::errc::not_enough_memory);
  EXPECT_EQ(ctx.is_stopped(), request_stop);
  EXPECT_EQ(calls, request_stop ? 1U : 0U);

  // Without a stop, work remains available to a later worker. Drain it
  // here, also keeping the operation alive on a failing build.
  ctx.stop();
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(receiver.state->error, std::errc::operation_canceled);
}

TEST(RingOpenStopTest, last_worker_delivers_work_before_returning_error) {
  check_ring_open_failure(true);
}

TEST(RingOpenStopTest, open_failure_alone_leaves_work_for_retry) {
  check_ring_open_failure(false);
}

}  // namespace
