#include <bnio/async_io/bsd/kqueue_operations/core.h>
#include <bnio/io_context.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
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
  // A zero index targets pipe(). Positive indices count matching EV_ADDs.
  unsigned registration;
  bnio::io_context* stop_during_open = nullptr;
  bool injected = false;
  int filter = EVFILT_READ;
  std::uintptr_t ident = 0;
  startup_failure* next = nullptr;
};

thread_local bnio::io_context* fail_wait = nullptr;
thread_local int wait_calls = 0;
thread_local startup_failure* fault = nullptr;

#if defined(LIBKQUEUE)
struct wake_filters {
  unsigned installed = 0;
  unsigned removed = 0;
};
thread_local wake_filters* watch = nullptr;
#endif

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
  if (fail_wait && !count && !timeout) {
    // Give an implementation that retries a fatal wait one way out.
    if (++wait_calls > 1) fail_wait->request_stop();
    errno = EIO;
    return -1;
  }
  if (fault && fault->registration && count == 1 &&
      changes->filter == fault->filter && (changes->flags & EV_ADD) &&
      --fault->registration == 0) {
    fault->ident = changes->ident;
    std::exchange(fault, fault->next)->injected = true;
    errno = ENOMEM;
    return -1;
  }
  const int result =
      __real_kevent(fd, changes, count, events, capacity, timeout);
#if defined(LIBKQUEUE)
  if (watch && result == 0 && count == 1 && changes->filter == EVFILT_READ) {
    if (changes->flags & EV_ADD) ++watch->installed;
    if (changes->flags & EV_DELETE) ++watch->removed;
  }
#endif
  return result;
}

namespace {

void check_failed_promotion(bool consecutive) {
  struct failed_poll {
    bnio::detail::native_task_queue_state& tasks;
    int peer;
    int& calls;
    void set_value(std::error_code ec, unsigned mask) noexcept {
      ++calls;
      EXPECT_EQ(ec, std::errc::not_enough_memory);
      EXPECT_EQ(mask, 0u);
      // Make the next read ready. The final drain cancels a stranded
      // reader instead of letting a missing filter hang the test.
      EXPECT_EQ(::write(peer, "x", 1), 1);
      tasks.life_state.store(
          static_cast<int>(bnio::async_io::stop_transition::stopping));
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };

  bnio::detail::native_task_queue_state tasks;
  ASSERT_EQ(tasks.wake_channel_.open(), 0);
  bnio::detail::native_context worker;
  worker.set_global_state(&tasks);
  ASSERT_EQ(worker.queue_init(), 0);
  int pair[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
  const bnio::async_io::descriptor_view fd(pair[0]);
  poll_receiver writer, reader;
  int calls = 0, next_calls = 0;
  auto first = worker.async_poll(fd, POLLOUT).connect(writer);
  auto both = worker.async_poll(fd, POLLIN | POLLOUT)
                  .connect(failed_poll{tasks, pair[1], calls});
  auto next = worker.async_poll(fd, POLLIN | POLLOUT)
                  .connect(failed_poll{tasks, pair[1], next_calls});
  auto last = worker.async_poll(fd, POLLIN).connect(reader);
  first.start();
  both.start();
  if (consecutive) next.start();
  last.start();
  // Only the first writer is ready. The dual poll owns the read filter
  // when its queued write filter is promoted and fails to register.
  startup_failure failure{2}, second{1};
  failure.filter = second.filter = EVFILT_WRITE;
  if (consecutive) failure.next = &second;
  fault = &failure;
  worker.run();
  fault = nullptr;
  EXPECT_TRUE(failure.injected);
  EXPECT_EQ(second.injected, consecutive);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(next_calls, consecutive ? 1 : 0);
  EXPECT_EQ(writer.state->poll_events, static_cast<unsigned>(POLLOUT));
  EXPECT_EQ(reader.state->poll_events, static_cast<unsigned>(POLLIN));
  EXPECT_FALSE(reader.state->error);
  EXPECT_EQ(::close(pair[0]), 0);
  EXPECT_EQ(::close(pair[1]), 0);
}

TEST(KqueueStartupTest, failed_write_promotion_preserves_next_reader) {
  check_failed_promotion(false);
}

TEST(KqueueStartupTest, repeated_failures_advance_both_poll_queues) {
  check_failed_promotion(true);
}

#if defined(LIBKQUEUE)
TEST(KqueueStartupTest, releases_wake_filters_before_libkqueue_close) {
  // The Linux compatibility library reclaims queues asynchronously.
  // Each successful pipe registration needs its own synchronous removal.
  for (bool fail_second : {false, true}) {
    SCOPED_TRACE(fail_second);
    bnio::io_context ctx;
    scheduled_stop task(ctx);
    startup_failure failure{2};
    wake_filters filters;
    fault = fail_second ? &failure : nullptr;
    watch = &filters;
    const auto ec = ctx.run();
    watch = nullptr;
    fault = nullptr;
    EXPECT_EQ(failure.injected, fail_second);
    if (fail_second) {
      EXPECT_EQ(ec, std::errc::not_enough_memory);
    } else {
      EXPECT_FALSE(ec);
    }
    EXPECT_EQ(filters.installed, fail_second ? 1U : 2U);
    EXPECT_EQ(filters.removed, filters.installed);
    EXPECT_EQ(task.calls, 1U);
    ctx.stop();
  }
}
#endif

TEST(KqueueStartupTest, fatal_wait_error_reaches_run_without_stopping_group) {
  bnio::io_context ctx;
  fail_wait = &ctx;
  wait_calls = 0;
  const auto result = ctx.run();
  fail_wait = nullptr;
  EXPECT_EQ(result, std::errc::io_error);
  EXPECT_EQ(wait_calls, 1);
  EXPECT_FALSE(ctx.is_stopped());
  ctx.stop();
}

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

TEST(KqueueStartupTest, user_filter_failure_drains_standalone_work) {
  bnio::detail::native_context_options options;
  options.wakeup_ident = 91;
  bnio::detail::native_context worker;
  ASSERT_EQ(worker.queue_init(options), 0);
  unsigned calls = 0;
  void_receiver receiver;
  receiver.completions = &calls;
  bnio::async_io::bsd_native::kqueue_post_operation task(worker, receiver);
  task.start();
  // Bound the run even if the registration hook is bypassed.
  EXPECT_EQ(worker.stop(), 0);
  startup_failure failure{1};
  failure.filter = EVFILT_USER;
  fault = &failure;
  worker.run();
  fault = nullptr;
  EXPECT_TRUE(failure.injected);
  EXPECT_EQ(failure.ident, options.wakeup_ident);
  EXPECT_EQ(worker.enter_run_error(), -ENOMEM);
  EXPECT_EQ(calls, 1U);
  EXPECT_FALSE(worker.is_waiting());
  worker.queue_exit();
  EXPECT_EQ(calls, 1U);
}

#endif

}  // namespace
