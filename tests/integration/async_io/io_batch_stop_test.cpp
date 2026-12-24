#include <bnio/detail/posix/io_context/native_context.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <semaphore>
#include <thread>

namespace {

using bnio::async_io::stop_transition;
using bnio::detail::native_context;
using bnio::detail::native_context_options;
using bnio::detail::native_io_operation_base;
using bnio::detail::native_operation_base;
using bnio::detail::native_task_queue_state;

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
using helper = bnio::base::submission_queue_entry;
#else
using helper = bnio::async_io::bsd_native::kqueue_helper;
#endif

// A nop makes an accidental submission visible without hanging on an
// unreadable descriptor during graceful stop.
struct recorded_io : native_io_operation_base {
  int prepared = 0;
  int stopped = 0;
  int completed = 0;
  void prepare(helper& request) noexcept override {
    ++prepared;
    request.prep_nop();
  }
  void complete_submit_error(int error) noexcept override { result = error; }
  void complete_submit_stopped() noexcept override { ++stopped; }
  void execute() noexcept override { ++completed; }

  void expect_cancelled_before_prepare() const {
    EXPECT_EQ(prepared, 0);
    EXPECT_EQ(stopped, 1);
    EXPECT_EQ(completed, 1);
    EXPECT_EQ(result, -ECANCELED);
  }
};

struct stop_during_prepare : recorded_io {
  native_context* worker = nullptr;
  recorded_io* follow_up = nullptr;
  void prepare(helper& request) noexcept override {
    recorded_io::prepare(request);
    if (follow_up) worker->publish_io(*follow_up);
    auto* tasks = worker->get_global_state();
    if (tasks->complete_stop) {
      tasks->stop_requested.store(1, std::memory_order_release);
    } else {
      EXPECT_EQ(worker->stop(), 0);
    }
  }
};

class IoBatchStopTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_EQ(tasks.wake_channel_.open(), 0);
    worker.set_global_state(&tasks);
    native_context_options options;
    options.cpu_batch_interval = 1;
    options.entries = 2;
    const int error = worker.queue_init(options);
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
    if (error == -EPERM || error == -EACCES || error == -ENOSYS) {
      GTEST_SKIP() << "io_uring is unavailable";
    }
#endif
    ASSERT_EQ(error, 0);
    first.worker = &worker;
  }

  void install_stop_hook() {
    tasks.complete_stop_owner = &tasks;
    tasks.complete_stop = [](void* owner) noexcept {
      auto& state = *static_cast<native_task_queue_state*>(owner);
      state.life_state.store(static_cast<int>(stop_transition::stopping),
                             std::memory_order_release);
    };
  }

  void run_local_then_shared() {
    worker.local_state()->push_io(first);
    tasks.push_io(next);
    worker.run();
    EXPECT_EQ(worker.enter_run_error(), 0);
    EXPECT_EQ(first.prepared, 1);
    EXPECT_EQ(first.completed, 1);
    next.expect_cancelled_before_prepare();
  }

  native_task_queue_state tasks;
  stop_during_prepare first;
  recorded_io next;
  native_context worker;
};

TEST_F(IoBatchStopTest, earliest_deadline_cannot_turn_into_a_long_sleep) {
  using bnio::async_io::time_point;
  struct clock_state {
    unsigned checks = 0;
    std::binary_semaphore rechecked{0};
  } clock;
  tasks.timeout_heap = &clock;
  tasks.try_fetch_timeout_operations =
      [](void*, time_point& deadline, native_operation_base*& ready) noexcept {
        deadline = time_point::max();
        ready = nullptr;
        return true;
      };
  tasks.fetch_before_wait = [](void* owner, time_point& deadline,
                               native_operation_base*& ready) noexcept {
    auto& clock = *static_cast<clock_state*>(owner);
    deadline = ++clock.checks == 1 ? time_point::min() : time_point::max();
    ready = nullptr;
    if (clock.checks == 2) clock.rechecked.release();
    return true;
  };

  std::thread runner([&] { worker.run(); });
  EXPECT_TRUE(clock.rechecked.try_acquire_for(std::chrono::seconds(2)));
  (void)worker.stop();
  runner.join();
  tasks.timeout_heap = nullptr;
  EXPECT_EQ(worker.run_error(), 0);
}

TEST_F(IoBatchStopTest, native_stop_during_local_batch_leaves_shared_queued) {
  run_local_then_shared();
  EXPECT_EQ(first.result, 0);
}

TEST_F(IoBatchStopTest, phase_one_during_local_batch_leaves_shared_queued) {
  install_stop_hook();
  run_local_then_shared();
  EXPECT_EQ(tasks.life_state.load(),
            static_cast<int>(stop_transition::stopping));
}

TEST_F(IoBatchStopTest,
       extra_shared_cpu_batch_requests_stop_before_timer_poll) {
  struct request_stop : native_operation_base {
    native_task_queue_state* tasks;
    void execute() noexcept override {
      tasks->stop_requested.store(1, std::memory_order_release);
    }
  } shared;
  shared.tasks = &tasks;
  install_stop_hook();

  // The local CPU batch reaches the interval. The extra shared batch
  // requests stop, so the next timer fetch must see the completed transition.
  tasks.timeout_heap = &tasks;
  tasks.try_fetch_timeout_operations =
      [](void* owner, bnio::async_io::time_point& deadline,
         native_operation_base*& operations) noexcept {
        auto& state = *static_cast<native_task_queue_state*>(owner);
        EXPECT_EQ(state.life_state.load(),
                  static_cast<int>(stop_transition::stopping));
        deadline = bnio::async_io::time_point::max();
        operations = nullptr;
        return true;
      };
  worker.local_state()->push_cpu(first);
  tasks.push_cpu(shared);
  tasks.push_io(next);
  worker.run();
  EXPECT_EQ(worker.enter_run_error(), 0);
  EXPECT_EQ(first.completed, 1);
  next.expect_cancelled_before_prepare();
}

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
TEST_F(IoBatchStopTest, stop_during_retry_leaves_new_local_work_queued) {
  // The LIFO batch fills both SQ slots before reaching first. Its retry
  // publishes a new local operation while one SQ slot is still available.
  recorded_io padding[2];
  first.follow_up = &next;
  tasks.push_io(first);
  for (auto& op : padding) tasks.push_io(op);
  worker.run();

  EXPECT_EQ(worker.enter_run_error(), 0);
  for (auto& op : padding) {
    EXPECT_EQ(op.completed, 1);
    EXPECT_EQ(op.result, 0);
  }
  EXPECT_EQ(first.prepared, 1);
  EXPECT_EQ(first.completed, 1);
  EXPECT_EQ(first.result, 0);
  next.expect_cancelled_before_prepare();
}
#endif

}  // namespace
