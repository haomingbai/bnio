#include <bnio/base/linux/liburing.h>
#include <bnio/bnio.h>
#include <gtest/gtest.h>

#include <cerrno>
#include <chrono>
#include <semaphore>
#include <thread>

#include "../../../support/io_context/io_context_test_support.h"

namespace {
struct startup {
  bool fail_open;
  int open_result = 0;
  std::binary_semaphore creating{0}, proceed{0};
};
thread_local startup* entrant = nullptr;
}  // namespace

extern "C" int __real_io_uring_queue_init_params(unsigned, io_uring*,
                                                 io_uring_params*);

// Hold the only worker after it acquired its slot and before it can run.
extern "C" int __wrap_io_uring_queue_init_params(unsigned entries,
                                                 io_uring* ring,
                                                 io_uring_params* params) {
  entrant->creating.release();
  entrant->proceed.acquire();
  // Distinguish the raw negative errno from io_context::run()'s mapping.
  if (entrant->fail_open) return -EIO;
  entrant->open_result =
      __real_io_uring_queue_init_params(entries, ring, params);
  return entrant->open_result;
}

namespace {

TEST(RingOpenStopTest, native_queue_init_preserves_the_kernel_error) {
  startup state{true};
  state.proceed.release();
  entrant = &state;
  bnio::detail::native_context worker;
  const int result = worker.queue_init({});
  entrant = nullptr;
  EXPECT_EQ(result, -EIO);
  EXPECT_FALSE(worker.is_open());
}

void check_ring_open(bool request_stop, bool fail_open) {
  bnio::io_context_options options;
  // No optional flags, so even an EINVAL cannot cause a second open.
  options.platform.setup_flags = 0;
  bnio::io_context ctx(options);
  unsigned calls = 0;
  void_receiver receiver;
  receiver.completions = &calls;
  auto task = ctx.get_post_scheduler().schedule().connect(receiver);
  task.start();

  startup state{fail_open};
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
  // The live worker slot prevents a no-worker drain. The queued
  // task stays pending until the blocked worker resumes.
  EXPECT_EQ(calls, 0U);
  state.proceed.release();
  worker.join();

  if (state.open_result == -EPERM || state.open_result == -EACCES ||
      state.open_result == -ENOSYS) {
    ctx.stop();
    GTEST_SKIP() << "io_uring is unavailable";
  }
  EXPECT_EQ(error, fail_open ? std::errc::not_enough_memory
                             : std::errc::operation_canceled);
  EXPECT_EQ(ctx.is_stopped(), request_stop);
  EXPECT_EQ(calls, request_stop ? 1U : 0U);

  // Without a stop, work remains available to a later worker. Drain it
  // here, also keeping the operation alive on a failing build.
  ctx.stop();
  EXPECT_EQ(calls, 1U);
  EXPECT_EQ(receiver.state->error, std::errc::operation_canceled);
}

TEST(RingOpenStopTest, last_worker_delivers_work_before_returning_error) {
  check_ring_open(/*request_stop=*/true, /*fail_open=*/true);
}

TEST(RingOpenStopTest, stop_during_successful_open_cancels_before_native_run) {
  check_ring_open(/*request_stop=*/true, /*fail_open=*/false);
}

TEST(RingOpenStopTest, open_failure_alone_leaves_work_for_retry) {
  check_ring_open(/*request_stop=*/false, /*fail_open=*/true);
}

}  // namespace
