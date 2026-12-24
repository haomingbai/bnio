#include <bnio/base/linux/liburing.h>
#include <bnio/io_context.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <semaphore>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;

struct startup {
  std::binary_semaphore waiting{0}, submitting{0}, fail{0}, rescheduled{0};
  bool saw_original = false;  // Only the sleeping worker touches this.
};

thread_local bool fail_timed_wait = false;
thread_local int fail_submit = 0;
thread_local startup* sleeper = nullptr;
thread_local startup* entrant = nullptr;
}  // namespace

extern "C" int __real_io_uring_wait_cqe_timeout(io_uring*, io_uring_cqe**,
                                                __kernel_timespec*);
extern "C" int __wrap_io_uring_wait_cqe_timeout(io_uring* ring,
                                                io_uring_cqe** cqe,
                                                __kernel_timespec* timeout) {
  if (std::exchange(fail_timed_wait, false)) return -EIO;
  // Observe the timeout passed to the kernel. The first worker may
  // wake spuriously before the earlier deadline is published.
  if (sleeper && timeout) {
    const auto remaining = std::chrono::seconds(timeout->tv_sec);
    if (!sleeper->saw_original && remaining > 1min) {
      sleeper->saw_original = true;
      sleeper->waiting.release();
    } else if (sleeper->saw_original && remaining > 30s && remaining <= 1min) {
      std::exchange(sleeper, nullptr)->rescheduled.release();
    }
  }
  return __real_io_uring_wait_cqe_timeout(ring, cqe, timeout);
}

extern "C" int __real_io_uring_submit(io_uring*);
extern "C" int __wrap_io_uring_submit(io_uring* ring) {
  if (fail_submit && --fail_submit == 0) return -EIO;
  auto* state = std::exchange(entrant, nullptr);
  if (!state) return __real_io_uring_submit(ring);
  // The second worker counts as awake while installing its first wake poll.
  state->submitting.release();
  state->fail.acquire();
  return -ENOMEM;
}

namespace {

TEST(TimerWorkerExitTest, fatal_wait_error_reaches_run_without_stopping_group) {
  bnio::io_context ctx;
  bnio::steady_timer timer(ctx, 1min);
  fail_timed_wait = true;
  const auto error = ctx.run();
  ASSERT_FALSE(std::exchange(fail_timed_wait, false));
  EXPECT_EQ(error, std::errc::io_error);
  EXPECT_FALSE(ctx.is_stopped());
  ctx.stop();
}

TEST(TimerWorkerExitTest, fatal_submit_error_reaches_receiver_and_run) {
  bnio::io_context ctx;
  int pipe_fds[2];
  ASSERT_EQ(::pipe(pipe_fds), 0);
  struct poll_result {
    int* calls;
    void set_value(std::error_code error, unsigned mask) noexcept {
      EXPECT_EQ(error, std::errc::io_error);
      EXPECT_EQ(mask, 0u);
      ++*calls;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  int calls = 0;
  auto op =
      bexec::connect(ctx.get_post_scheduler().async_poll(
                         bnio::async_io::descriptor_view(pipe_fds[0]), POLLIN),
                     poll_result{&calls});
  bexec::start(op);
  fail_submit = 3;  // First data request, after both startup polls.
  const auto error = ctx.run();
  EXPECT_EQ(std::exchange(fail_submit, 0), 0);
  EXPECT_EQ(error, std::errc::io_error);
  EXPECT_FALSE(ctx.is_stopped());
  ctx.stop();
  EXPECT_EQ(calls, 1);
  ::close(pipe_fds[0]);
  ::close(pipe_fds[1]);
}

TEST(TimerWorkerExitTest, earlier_deadline_survives_last_awake_worker_failure) {
  bnio::io_context ctx;
  bnio::steady_timer original(ctx, 2min);
  startup state;
  std::error_code first_error, second_error;
  std::thread first([&] {
    sleeper = &state;
    first_error = ctx.run();
  });
  if (!state.waiting.try_acquire_for(3s)) {
    ctx.stop();
    first.join();
    FAIL() << "worker did not reach its original wait: " << first_error;
  }

  std::thread second([&] {
    entrant = &state;
    second_error = ctx.run();
  });
  const bool entering = state.submitting.try_acquire_for(3s);

  // Keep both deadlines beyond the test timeout. Otherwise an entrant
  // delayed during startup can legally deliver the timer in its own drain.
  bnio::steady_timer earlier(ctx, 1min);
  state.fail.release();
  second.join();

  EXPECT_TRUE(entering);
  EXPECT_EQ(second_error, std::errc::not_enough_memory);
  // Stop wakes the sleeper too. Verify the handoff before that cleanup.
  EXPECT_TRUE(state.rescheduled.try_acquire_for(3s));
  ctx.stop();
  first.join();
  EXPECT_FALSE(first_error);
}

}  // namespace
