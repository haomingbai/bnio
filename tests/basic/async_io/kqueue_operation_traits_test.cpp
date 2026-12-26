#include <bnio/async_io/bsd/kqueue_context.h>
#include <gtest/gtest.h>
#include <poll.h>

#include <array>
#include <bexec/completion_signatures.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

#include "../../../src/async_io/bsd/kqueue_context_internal.h"
#include "../../support/async_io/kqueue_context_test_support.h"

namespace {

using namespace bnio_async_io_kqueue_test;

struct queue_test_operation : kqueue_operation_base {
  void execute() noexcept override {}
};

struct io_queue_test_operation : kqueue_io_operation_base {
  void prepare(bnio::async_io::bsd_native::kqueue_helper&) noexcept override {}
  void complete_submit_error(int) noexcept override {}
  void complete_submit_stopped() noexcept override {}
  void execute() noexcept override {}
};

TEST(KqueueOperationTraitsTest, registration_error_replaces_previous_result) {
  struct completion {
    unsigned& calls;
    void set_value(std::error_code ec, int result, unsigned flags) noexcept {
      ++calls;
      EXPECT_EQ(ec.value(), EIO);
      EXPECT_EQ(result, -EIO);
      EXPECT_EQ(flags, 0u);
    }
    void set_stopped() noexcept { ADD_FAILURE() << "no stop token"; }
  };

  kqueue_context worker;
  unsigned calls = 0;
  kqueue_poll_operation op(worker, bnio::async_io::descriptor_view{}, POLLIN,
                           completion{calls});
  op.result = -EAGAIN;
  op.flags = 42u;
  op.complete_submit_error(-EIO);
  op.execute();
  EXPECT_EQ(calls, 1u);
}

TEST(KqueueOperationTraitsTest,
     invalid_event_count_is_rejected_before_allocation) {
  kqueue_context worker;
  kqueue_context_options options;
  options.event_batch_window =
      static_cast<unsigned>(std::numeric_limits<int>::max()) + 1u;
  EXPECT_EQ(worker.queue_init(options), -EINVAL);
  EXPECT_FALSE(worker.is_open());
  options.event_batch_window = 0;
  ASSERT_EQ(worker.queue_init(options), 0);
  EXPECT_TRUE(worker.is_open());
  options.event_batch_window = std::numeric_limits<unsigned>::max();
  EXPECT_EQ(worker.queue_init(options), -EALREADY);
  EXPECT_TRUE(worker.is_open());
}

TEST(KqueueOperationTraitsTest, only_a_running_unbounded_wait_retries_eintr) {
  using bnio::async_io::bsd_native::retry_interrupted_wait;
  const timespec remaining{1, 0};
  const timespec expired{};
  EXPECT_TRUE(retry_interrupted_wait(nullptr, false));
  EXPECT_FALSE(retry_interrupted_wait(nullptr, true));
  EXPECT_FALSE(retry_interrupted_wait(&remaining, false));
  EXPECT_FALSE(retry_interrupted_wait(&expired, false));
  EXPECT_FALSE(retry_interrupted_wait(&remaining, true));
}

TEST(KqueueOperationTraitsTest, last_awake_worker_hands_off_timer_checks) {
  using namespace bnio::async_io::bsd_native;
  kqueue_task_queue_state tasks;
  kqueue_local_task_queue_state peer;
  ASSERT_EQ(tasks.wake_channel_.open(), 0);
  ASSERT_EQ(peer.wake_channel_.open(), 0);
  tasks.workers.link(&peer);
  pollfd wake{peer.wake_channel_.read_fd(), POLLIN, 0};
  tasks.timeout_heap = &tasks;

  // Leaving the group while another worker sleeps is independent of
  // group shutdown. Only the last awake worker owes a directed wake.
  for (unsigned others : {1u, 0u}) {
    tasks.awake_workers = others;
    kqueue_context worker;
    worker.set_global_state(&tasks);
    ASSERT_EQ(worker.queue_init(), 0);
    ASSERT_EQ(worker.stop(), 0);
    worker.run();
    EXPECT_EQ(worker.enter_run_error(), 0);
    EXPECT_EQ(tasks.awake_workers.load(), others);
    EXPECT_EQ(::poll(&wake, 1, 0), others == 0 ? 1 : 0);
  }
  tasks.workers.unlink(&peer);
}

TEST(KqueueOperationTraitsTest, early_standalone_stop_leaves_a_readable_pipe) {
  kqueue_context worker;
  ASSERT_EQ(worker.queue_init(), 0);
  pollfd wake{worker.local_state()->wake_channel_.read_fd(), POLLIN, 0};
  EXPECT_EQ(::poll(&wake, 1, 0), 0);
  EXPECT_EQ(worker.stop(), 0);
  EXPECT_EQ(::poll(&wake, 1, 0), 1);
  EXPECT_NE(wake.revents & POLLIN, 0);
  worker.run();
  EXPECT_EQ(worker.enter_run_error(), 0);
  EXPECT_EQ(::poll(&wake, 1, 0), 0);
}

TEST(KqueueOperationTraitsTest, missing_wake_pipe_drains_before_return) {
  struct entry_observer : kqueue_operation_base {
    explicit entry_observer(kqueue_context& worker) : worker(worker) {}
    kqueue_context& worker;
    unsigned calls = 0;
    void execute() noexcept override {
      ++calls;
      EXPECT_TRUE(worker.is_in_context());
      EXPECT_EQ(worker.get_global_state()->awake_workers.load(), 0U);
      (void)worker.stop();
    }
  };

  for (bool close_shared : {false, true}) {
    SCOPED_TRACE(close_shared);
    kqueue_task_queue_state tasks;
    kqueue_context worker;
    ASSERT_EQ(tasks.wake_channel_.open(), 0);
    worker.set_global_state(&tasks);
    ASSERT_EQ(worker.queue_init(), 0);
    auto& pipe = close_shared ? tasks.wake_channel_
                              : worker.local_state()->wake_channel_;
    pipe.close();

    entry_observer observer(worker);
    tasks.push_cpu(observer);
    receiver completion;
    completion.context = &worker;
    kqueue_nop_operation<receiver> io(worker, completion);
    io.start();
    worker.run();
    EXPECT_EQ(worker.enter_run_error(), -EBADF);
    EXPECT_EQ(observer.calls, 1U);
    EXPECT_TRUE(completion.state->in_context);
    EXPECT_EQ(completion.state->error, std::errc::operation_canceled);
    EXPECT_FALSE(worker.is_in_context());
    EXPECT_FALSE(worker.is_waiting());
    EXPECT_EQ(tasks.awake_workers.load(), 0U);

    // A failed entry finished its own drain. A later batch belongs to
    // the other workers, even while this context is being destroyed.
    queue_test_operation later;
    tasks.push_cpu(later);
    worker.queue_exit();
    EXPECT_EQ(tasks.pop_cpu_all(), &later);
    ASSERT_EQ(worker.queue_init(), 0);
    EXPECT_EQ(worker.enter_run_error(), 0);
  }
}

TEST(KqueueOperationTraitsTest, shared_task_queue_separates_cpu_and_io) {
  kqueue_task_queue_state queue;
  queue_test_operation cpu;
  std::array<io_queue_test_operation, 3> io;

  for (io_queue_test_operation& operation : io) {
    queue.push_io(operation);
  }
  queue.push_cpu(cpu);

  EXPECT_EQ(queue.pop_cpu_all(), &cpu);
  EXPECT_EQ(queue.pop_cpu_all(), nullptr);

  std::size_t io_count = 0;
  for (auto* operation = queue.pop_io_all(); operation != nullptr;
       operation = operation->io_next) {
    ++io_count;
  }
  EXPECT_EQ(io_count, io.size());
  EXPECT_EQ(queue.pop_io_all(), nullptr);
  EXPECT_EQ(
      queue.life_state.load(std::memory_order_acquire),
      static_cast<int>(bnio::async_io::bsd_native::stop_transition::none));
}

TEST(KqueueOperationTraitsTest, unlink_advances_directed_wake_cursor) {
  using namespace bnio::async_io::bsd_native;
  kqueue_task_queue_state state;
  kqueue_local_task_queue_state first;
  kqueue_local_task_queue_state second;
  ASSERT_EQ(first.wake_channel_.open(), 0);
  ASSERT_EQ(second.wake_channel_.open(), 0);
  state.workers.link(&second);
  state.workers.link(&first);
  state.workers.cursor = &first;

  {
    std::lock_guard guard(state.workers.lock);
    state.workers.unlink(&first);
  }
  EXPECT_EQ(state.workers.cursor, &second);
  EXPECT_TRUE(state.wake_one_sleeping());
  ASSERT_EQ(second.wake_channel_.drain(), 0);
  {
    std::lock_guard guard(state.workers.lock);
    state.workers.unlink(&second);
  }
  EXPECT_EQ(state.workers.head, nullptr);
  EXPECT_EQ(state.workers.cursor, nullptr);
}

TEST(KqueueOperationTraitsTest, operation_state_concepts) {
  static_assert(bexec::operation_state<kqueue_post_operation<receiver>>);
  static_assert(bexec::operation_state<kqueue_nop_operation<receiver>>);
  static_assert(bexec::operation_state<kqueue_poll_operation<receiver>>);
  static_assert(bexec::operation_state<kqueue_read_operation<receiver>>);
  static_assert(bexec::operation_state<kqueue_write_operation<receiver>>);
}

TEST(KqueueOperationTraitsTest, buffer_operations_own_their_native_io_step) {
  kqueue_context context;
  std::array<char, 16> storage{};
  buffer_view buffer{storage.data(), storage.size()};

  kqueue_read_operation read_operation(context, descriptor_view(1), buffer,
                                       receiver{});
  kqueue_write_operation write_operation(context, descriptor_view(1), buffer,
                                         receiver{});

  EXPECT_TRUE(read_operation.owns_io_step());
  EXPECT_TRUE(write_operation.owns_io_step());

  kqueue_helper read_helper;
  kqueue_helper write_helper;
  read_operation.prepare(read_helper);
  write_operation.prepare(write_helper);
  EXPECT_EQ(read_helper.descriptor(), 1);
  EXPECT_EQ(write_helper.descriptor(), 1);
}

TEST(KqueueOperationTraitsTest, file_io_splits_streaming_and_positioned) {
  using bnio::async_io::random_access_file;

  // Streaming: descriptor_view without offset advances the kernel file
  // position; positioned: random_access_file with an explicit offset.
  using stream_read_sender =
      decltype(std::declval<kqueue_context&>().async_read(descriptor_view{},
                                                          buffer_view{}));
  using stream_write_sender =
      decltype(std::declval<kqueue_context&>().async_write(
          descriptor_view{}, static_cast<const void*>(nullptr),
          std::size_t{0}));
  using positioned_read_sender =
      decltype(std::declval<kqueue_context&>().async_read(
          random_access_file{}, buffer_view{}, std::uint64_t{0}));
  using positioned_write_sender =
      decltype(std::declval<kqueue_context&>().async_write(
          random_access_file{}, static_cast<const void*>(nullptr),
          std::size_t{0}, std::uint64_t{0}));

  static_assert(bexec::sender<stream_read_sender>);
  static_assert(bexec::sender<stream_write_sender>);
  static_assert(bexec::sender<positioned_read_sender>);
  static_assert(bexec::sender<positioned_write_sender>);

  using expected_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;
  static_assert(
      std::is_same_v<typename stream_read_sender::completion_signatures,
                     expected_signatures>);
  static_assert(
      std::is_same_v<typename stream_write_sender::completion_signatures,
                     expected_signatures>);
  static_assert(
      std::is_same_v<typename positioned_read_sender::completion_signatures,
                     expected_signatures>);
  static_assert(
      std::is_same_v<typename positioned_write_sender::completion_signatures,
                     expected_signatures>);
}

}  // namespace
