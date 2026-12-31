#include <bnio/async_io/linux/io_uring_operations/file_request.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../../support/async_io/io_uring_context_test_support.h"

namespace {

using namespace bnio_async_io_io_uring_test;

TEST(IoUringRunLoopTest, nowait_hint_belongs_to_the_current_worker) {
  using context = io_uring_context;
  struct check_hint final : io_uring_operation_base {
    explicit check_hint(context& owner, context* inner = nullptr)
        : worker(owner), nested(inner) {}
    io_uring_context& worker;
    io_uring_context* nested;
    bool ran = false;

    void execute() noexcept override {
      ran = true;
      EXPECT_FALSE(context::try_skip_nowait_probe(5, false));
      context::record_nowait_unsupported(5, false);
      if (nested) nested->run();
      for (int i = 0; i < 31; ++i) {
        EXPECT_TRUE(context::try_skip_nowait_probe(5, false));
      }
      EXPECT_FALSE(context::try_skip_nowait_probe(5, false));

      context::record_nowait_unsupported(5, true);
      EXPECT_FALSE(context::try_skip_nowait_probe(5, false));
      EXPECT_FALSE(context::try_skip_nowait_probe(5, true));
      context::record_nowait_unsupported(5, true);
      EXPECT_FALSE(context::try_skip_nowait_probe(6, true));
      EXPECT_FALSE(context::try_skip_nowait_probe(5, true));
      (void)worker.stop();
    }
  };

  context::record_nowait_unsupported(5, false);
  EXPECT_FALSE(context::try_skip_nowait_probe(5, false));
  io_uring_task_queue_state outer_tasks, inner_tasks;
  io_uring_context outer, inner;
  if (!queue_init_shared_or_skip(outer, outer_tasks) ||
      !queue_init_shared_or_skip(inner, inner_tasks)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }
  check_hint first(outer, &inner), second(inner);
  ASSERT_EQ(inner.post(second), 0);
  ASSERT_EQ(outer.post(first), 0);
  outer.run();
  EXPECT_TRUE(first.ran);
  EXPECT_TRUE(second.ran);
}

#if defined(MFD_CLOEXEC)
TEST(IoUringRunLoopTest, unsupported_nowait_probes_back_off_then_retry) {
  using bnio::async_io::random_access_file;
  using bnio::async_io::linux_native::io_uring_read_request;
  io_uring_task_queue_state tasks;
  io_uring_context worker;
  if (!queue_init_shared_or_skip(worker, tasks, {})) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  const int fd = ::memfd_create("bnio-nowait", MFD_CLOEXEC);
  if (fd < 0) GTEST_SKIP() << "memfd is unavailable";
  char byte = 0;
  io_uring_read_request request(random_access_file(fd), {&byte, 1}, 0);
  // A failed syscall sets errno. An omitted probe leaves it alone.
  errno = 0;
  if (request.start_io(true) != -EAGAIN || errno != EOPNOTSUPP) {
    ::close(fd);
    GTEST_SKIP() << "this kernel does not reject NOWAIT on memfd";
  }

  struct probe {
    io_uring_context& worker;
    io_uring_read_request& request;
    int fd;
    int& attempts;
    void set_value(std::error_code ec) noexcept {
      EXPECT_FALSE(ec);
      for (int i = 0; i < 65; ++i) {
        errno = 0;
        const int result = request.start_io(true);
        if (errno == EOPNOTSUPP) ++attempts;
        EXPECT_EQ(result, -EAGAIN);
      }
      char data = 0;
      io_uring_read_request invalid(random_access_file(fd), {&data, 1},
                                    UINT64_MAX);
      EXPECT_EQ(invalid.start_io(true), -EOVERFLOW);
      io_uring_read_request other(random_access_file(-1), {&data, 1}, 0);
      EXPECT_EQ(other.start_io(true), -EBADF);
      (void)worker.stop();
    }
    void set_stopped() noexcept {
      ADD_FAILURE();
      (void)worker.stop();
    }
  };
  int attempts = 0;
  io_uring_post_operation<probe> work(worker,
                                      probe{worker, request, fd, attempts});
  bexec::start(work);
  worker.run();
  ::close(fd);

  EXPECT_EQ(attempts, 3);  // First probe, then attempts 33 and 65.
}
#endif

// Classifies terminal receiver calls for external posts: every op should
// complete via set_value() with an empty error_code; a set_value(error)
// lands in errors and set_stopped is a contract violation.
struct concurrent_post_state {
  std::atomic<unsigned> completed{0};
  std::atomic<unsigned> errors{0};
  std::atomic<unsigned> stopped{0};
  std::atomic_bool all_in_context{true};
};

struct concurrent_post_receiver {
  std::shared_ptr<concurrent_post_state> state =
      std::make_shared<concurrent_post_state>();
  io_uring_context* context = nullptr;
  unsigned target = 0;

  void set_value(std::error_code ec) noexcept {
    if (context == nullptr || !context->is_in_context()) {
      state->all_in_context.store(false, std::memory_order_release);
    }
    if (ec != std::error_code()) {
      state->errors.fetch_add(1, std::memory_order_acq_rel);
    }
    const unsigned completed =
        state->completed.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (completed == target && context != nullptr) {
      (void)context->stop();
    }
  }

  void set_stopped() noexcept {
    state->stopped.fetch_add(1, std::memory_order_acq_rel);
    if (context != nullptr) {
      (void)context->stop();
    }
  }
};

TEST(IoUringRunLoopTest, posted_tasks_accept_concurrent_external_posts) {
  io_uring_task_queue_state global_tasks;
  io_uring_context context;
  io_uring_context_options options;
  if (!queue_init_shared_or_skip(context, global_tasks, options)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  constexpr unsigned k_threads = 8;
  constexpr unsigned k_posts_per_thread = 128;
  constexpr unsigned k_count = k_threads * k_posts_per_thread;

  auto state = std::make_shared<concurrent_post_state>();
  std::vector<
      std::unique_ptr<io_uring_post_operation<concurrent_post_receiver>>>
      operations;
  operations.reserve(k_count);

  for (unsigned index = 0; index < k_count; ++index) {
    concurrent_post_receiver recv;
    recv.context = &context;
    recv.target = k_count;
    recv.state = state;
    operations.emplace_back(
        std::make_unique<io_uring_post_operation<concurrent_post_receiver>>(
            context, std::move(recv)));
  }

  std::thread runner([&context] { context.run(); });

  std::barrier ready(static_cast<std::ptrdiff_t>(k_threads + 1));
  std::vector<std::thread> producers;
  producers.reserve(k_threads);
  for (unsigned thread = 0; thread < k_threads; ++thread) {
    producers.emplace_back([&operations, &ready, thread] {
      ready.arrive_and_wait();
      const unsigned first = thread * k_posts_per_thread;
      const unsigned last = first + k_posts_per_thread;
      for (unsigned index = first; index < last; ++index) {
        bexec::start(*operations[index]);
      }
    });
  }

  ready.arrive_and_wait();

  for (std::thread& producer : producers) {
    producer.join();
  }

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (state->completed.load(std::memory_order_acquire) != k_count &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  if (state->completed.load(std::memory_order_acquire) != k_count) {
    (void)context.stop();
  }
  runner.join();

  EXPECT_EQ(state->completed.load(std::memory_order_acquire), k_count);
  EXPECT_EQ(state->errors.load(std::memory_order_acquire), 0u);
  EXPECT_EQ(state->stopped.load(std::memory_order_acquire), 0u);
  EXPECT_TRUE(state->all_in_context.load(std::memory_order_acquire));
}

TEST(IoUringRunLoopTest, shared_closing_state_finishes_the_worker) {
  io_uring_task_queue_state global_state;
  io_uring_context context;
  if (!queue_init_shared_or_skip(context, global_state)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  global_state.life_state.store(
      static_cast<int>(bnio::async_io::linux_native::stop_transition::stopping),
      std::memory_order_release);
  context.run();

  EXPECT_EQ(global_state.awake_workers.load(std::memory_order_acquire), 0);
}

TEST(IoUringRunLoopTest, terminal_wake_remains_readable_for_a_late_poll) {
  io_uring_task_queue_state tasks;
  io_uring_context worker;
  if (!queue_init_shared_or_skip(worker, tasks)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  // Force the early worker to see a ready shared poll on entry. Its CQE
  // must not consume the last wake before a peer's SQPOLL thread gets
  // around to installing that peer's POLL_ADD.
  {
    std::lock_guard lock(tasks.submit_lock);
    tasks.life_state.store(
        static_cast<int>(bnio::async_io::stop_transition::stopping),
        std::memory_order_release);
  }
  tasks.wake_all_sleeping();
  worker.run();
  ASSERT_EQ(worker.enter_run_error(), 0);

  // Register only after the early worker exits, without another write.
  pollfd late{tasks.wake_channel_.read_fd(), POLLIN, 0};
  ASSERT_EQ(::poll(&late, 1, 0), 1);
  EXPECT_NE(late.revents & POLLIN, 0);
}

// Two-phase stop: aborting (phase 2 in progress) is not yet terminal. A
// worker that wakes while the shared state is aborting must go back to
// waiting; only stopping may end the run loop.
TEST(IoUringRunLoopTest, shared_aborting_state_does_not_finish_the_worker) {
  io_uring_task_queue_state global_state;
  io_uring_context context;
  if (!queue_init_shared_or_skip(context, global_state)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  std::atomic<bool> finished{false};
  std::thread worker([&context, &finished] {
    context.run();
    finished.store(true, std::memory_order_release);
  });

  const auto park_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!context.is_waiting() &&
         std::chrono::steady_clock::now() < park_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (!context.is_waiting()) {
    (void)context.stop();
    worker.join();
    FAIL() << "worker never parked in the run loop wait";
    return;
  }

  // Wake the worker while the shared state is still aborting: phase 2 has
  // aborted timer waits but has not published stopping yet.
  global_state.life_state.store(
      static_cast<int>(bnio::async_io::linux_native::stop_transition::aborting),
      std::memory_order_release);
  (void)global_state.wake_channel_.wake();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_FALSE(finished.load(std::memory_order_acquire))
      << "worker finished while the shared state was aborting";

  // Publishing stopping is what permits finish().
  global_state.life_state.store(
      static_cast<int>(bnio::async_io::linux_native::stop_transition::stopping),
      std::memory_order_release);
  (void)global_state.wake_channel_.wake();

  const auto finish_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!finished.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < finish_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_TRUE(finished.load(std::memory_order_acquire))
      << "worker did not finish after the stopping state was published";
  if (!finished.load(std::memory_order_acquire)) {
    (void)context.stop();
  }
  worker.join();

  EXPECT_EQ(global_state.awake_workers.load(std::memory_order_acquire), 0);
}

TEST(IoUringRunLoopTest, sqpoll_strips_taskrun_flags_and_completes_poll) {
  io_uring_task_queue_state tasks;
  io_uring_context context;
  io_uring_context_options options;
  options.enable_sqpoll = true;
  if (!queue_init_shared_or_skip(context, tasks, options)) {
    GTEST_SKIP() << "io_uring SQPOLL is unavailable";
  }

  int fds[2] = {-1, -1};
  ASSERT_EQ(::pipe2(fds, O_CLOEXEC), 0);
  ASSERT_EQ(::write(fds[1], "x", 1), 1);

  struct poll_recv {
    io_uring_context* ctx;
    std::atomic<int>* status;
    void set_value(std::error_code ec, unsigned events) noexcept {
      status->store(ec ? -ec.value() : static_cast<int>(events),
                    std::memory_order_release);
      (void)ctx->stop();
    }
    void set_stopped() noexcept {
      status->store(-1, std::memory_order_release);
      (void)ctx->stop();
    }
  };
  std::atomic<int> status{0};
  bnio::async_io::linux_native::io_uring_poll_sender_operation<poll_recv> op(
      context, descriptor_view(fds[0]), static_cast<unsigned>(POLLIN),
      poll_recv{&context, &status});
  bexec::start(op);
  context.run();
  (void)::close(fds[0]);
  (void)::close(fds[1]);
  EXPECT_EQ(status.load(std::memory_order_acquire), POLLIN);
}

TEST(IoUringRunLoopTest,
     defer_taskrun_option_and_zero_setup_flags_complete_work) {
  struct complete_and_stop {
    io_uring_context* ctx;
    bool* ran;
    void set_value(std::error_code ec) noexcept {
      EXPECT_FALSE(ec);
      *ran = true;
      (void)ctx->stop();
    }
    void set_stopped() noexcept {
      ADD_FAILURE();
      (void)ctx->stop();
    }
  };

  for (int mode = 0; mode < 2; ++mode) {
    io_uring_task_queue_state tasks;
    io_uring_context context;
    io_uring_context_options options;
    if (mode == 0) {
      options.enable_defer_taskrun = false;
    } else {
      options.setup_flags = 0;
    }
    if (!queue_init_shared_or_skip(context, tasks, options)) {
      GTEST_SKIP() << "io_uring is unavailable";
    }
    bool ran = false;
    io_uring_post_operation<complete_and_stop> op(
        context, complete_and_stop{&context, &ran});
    bexec::start(op);
    context.run();
    EXPECT_TRUE(ran) << "mode=" << mode;
  }
}

}  // namespace
