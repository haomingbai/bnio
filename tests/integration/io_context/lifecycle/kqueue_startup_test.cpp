#include <bnio/io_context.h>
#include <gtest/gtest.h>
#include <sys/resource.h>

#include <cerrno>
#include <system_error>
#include <utility>

#include "../../../support/io_context/io_context_test_support.h"

namespace {

// This receiver also stops a broken implementation that ignored the error.
// The test can check run()'s result without parking a worker indefinitely.
struct scheduled_stop {
  explicit scheduled_stop(bnio::io_context& ctx)
      : op(ctx.get_post_scheduler().schedule().connect(
            void_receiver{state, &ctx, &calls})) {
    op.start();
  }

  std::shared_ptr<shared_state> state = std::make_shared<shared_state>();
  unsigned calls = 0;
  bnio::io_context::schedule_sender<
      bnio::io_context::schedule_kind::post>::operation<void_receiver>
      op;
};

TEST(KqueueStartupTest, shared_pipe_open_failure_preserves_errno_and_drains) {
  // Only construction runs under the limit. The native kqueue and the
  // worker's own pipe can both open after restoring it.
  rlimit saved{};
  ASSERT_EQ(::getrlimit(RLIMIT_NOFILE, &saved), 0);
  const rlimit exhausted{0, saved.rlim_max};
  if (::setrlimit(RLIMIT_NOFILE, &exhausted) != 0) {
    GTEST_SKIP() << "cannot exhaust the descriptor limit";
  }
  bnio::io_context ctx;
  ASSERT_EQ(::setrlimit(RLIMIT_NOFILE, &saved), 0);

  scheduled_stop task(ctx);
  EXPECT_EQ(ctx.run(), std::errc::too_many_files_open);
  EXPECT_EQ(task.calls, 1U);
  ctx.stop();
  EXPECT_EQ(task.calls, 1U);
}

#if defined(BNIO_TEST_WRAP_KQUEUE)

struct startup_failure {
  // A zero index targets pipe(). Positive indices count wake registrations.
  unsigned registration;
  bnio::io_context* stop_during_open = nullptr;
  bool injected = false;
};

thread_local startup_failure* fault = nullptr;

}  // namespace

extern "C" int __real_pipe(int*);
extern "C" int __wrap_pipe(int* fds) {
  if (!fault || fault->registration != 0) return __real_pipe(fds);
  auto* state = std::exchange(fault, nullptr);
  state->injected = true;
  // The last worker has its slot, but cannot enter the loop yet.
  if (state->stop_during_open) state->stop_during_open->stop();
  errno = EMFILE;
  return -1;
}

extern "C" int __real_kevent(int, const struct kevent*, int, struct kevent*,
                             int, const timespec*);
extern "C" int __wrap_kevent(int fd, const struct kevent* changes, int count,
                             struct kevent* events, int capacity,
                             const timespec* timeout) {
  if (fault && fault->registration && count == 1 &&
      changes->filter == EVFILT_READ && (changes->flags & EV_ADD) &&
      --fault->registration == 0) {
    std::exchange(fault, nullptr)->injected = true;
    errno = ENOMEM;
    return -1;
  }
  return __real_kevent(fd, changes, count, events, capacity, timeout);
}

namespace {

void check_private_open(bool stop_during_open) {
  bnio::io_context ctx;
  scheduled_stop task(ctx);
  startup_failure failure{0, stop_during_open ? &ctx : nullptr};
  fault = &failure;
  const auto error = ctx.run();
  fault = nullptr;
  EXPECT_TRUE(failure.injected);
  EXPECT_EQ(error, std::errc::too_many_files_open);
  EXPECT_EQ(task.calls, stop_during_open ? 1U : 0U);

  if (!stop_during_open) {
    // A failed open alone leaves the work for a replacement worker.
    EXPECT_FALSE(ctx.run());
    EXPECT_EQ(task.state->signal, signal_kind::value);
  } else {
    EXPECT_EQ(task.state->error, std::errc::operation_canceled);
  }
  ctx.stop();
  EXPECT_EQ(task.calls, 1U);
}

TEST(KqueueStartupTest, private_open_failure_leaves_work_for_retry) {
  check_private_open(false);
}

TEST(KqueueStartupTest, last_worker_hands_off_stop_during_private_open) {
  check_private_open(true);
}

TEST(KqueueStartupTest, registration_failure_reports_errno_after_delivery) {
  for (unsigned index : {1U, 2U}) {
    SCOPED_TRACE(index);
    bnio::io_context ctx;
    scheduled_stop task(ctx);
    startup_failure failure{index};
    fault = &failure;
    const auto error = ctx.run();
    fault = nullptr;
    EXPECT_TRUE(failure.injected);
    EXPECT_EQ(error, std::errc::not_enough_memory);
    EXPECT_EQ(task.calls, 1U);
    EXPECT_EQ(task.state->signal, signal_kind::value);
    ctx.stop();
    EXPECT_EQ(task.calls, 1U);
  }
}

#endif

}  // namespace
