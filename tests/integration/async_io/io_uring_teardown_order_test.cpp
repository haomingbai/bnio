#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>

#include "../../support/async_io/io_uring_context_test_support.h"

namespace {

using namespace bnio_async_io_io_uring_test;

// One-shot receiver for the trigger read: the pipe it reads is already
// readable, so it completes normally and forces teardown from inside the
// run loop while the other reads are still inflight in the kernel.
struct teardown_trigger_receiver {
  io_uring_context* context = nullptr;
  bool* delivered = nullptr;
  std::error_code* error = nullptr;

  bexec::inplace_stop_source* source = nullptr;
  bool shared_stop = false;

  void set_value(std::error_code ec, int /*result*/,
                 unsigned /*flags*/) noexcept {
    *delivered = true;
    if (error != nullptr) {
      *error = ec;
    }
    (void)source->request_stop();
    if (shared_stop) {
      context->get_global_state()->life_state.store(
          static_cast<int>(bnio::async_io::stop_transition::stopping),
          std::memory_order_release);
    } else {
      context->queue_exit();
    }
  }

  void set_stopped() noexcept {
    ADD_FAILURE() << "trigger read unexpectedly stopped";
    context->queue_exit();
  }
};

enum class delivery_kind {
  none,
  value,
  error,
  stopped,
};

struct pending_read {
  std::array<char, 16> buffer{};
  int pipe[2] = {-1, -1};
  int deliveries = 0;
  delivery_kind kind = delivery_kind::none;
  std::error_code error;
  bool with_token = false;
};

// Inspect each pipe before run() returns and the owner destroys the context.
struct abort_observer_receiver {
  io_uring_context* context;
  pending_read* read;
  stop_env env;

  [[nodiscard]] stop_env get_env() const noexcept { return env; }

  void observe() noexcept {
    ASSERT_EQ(++read->deliveries, 1);
    EXPECT_FALSE(context->is_open());
    // Drop the last application reference as a cancellation handler may.
    // An inflight kernel read would still keep the pipe reader alive.
    ASSERT_EQ(::close(std::exchange(read->pipe[0], -1)), 0);
    pollfd writer{read->pipe[1], 0, 0};
    ASSERT_EQ(::poll(&writer, 1, 0), 1);
    EXPECT_NE(writer.revents & POLLERR, 0);
  }

  void set_value(std::error_code ec, int /*result*/,
                 unsigned /*flags*/) noexcept {
    observe();
    if (ec) {
      read->kind = delivery_kind::error;
      read->error = ec;
    } else {
      read->kind = delivery_kind::value;
    }
  }

  void set_stopped() noexcept {
    observe();
    read->kind = delivery_kind::stopped;
  }
};

// Heap-owned so a teardown that never returns can be leaked instead of
// destroyed underneath the live run thread (see the bounded wait below).
struct teardown_owner {
  // Declared before the context so it is destroyed after it: queue_exit()
  // dereferences the shared state during the context destructor.
  std::unique_ptr<io_uring_task_queue_state> global_tasks;
  std::unique_ptr<io_uring_context> context;
  std::unique_ptr<io_uring_read_operation<teardown_trigger_receiver>>
      trigger_op;
  bexec::inplace_stop_source source;
  static constexpr unsigned pending_count = 6;
  std::array<pending_read, pending_count> reads;
  std::array<std::optional<io_uring_read_operation<abort_observer_receiver>>,
             pending_count>
      pending;
  std::array<char, 16> trigger_buffer{};
  int trigger_pipe[2] = {-1, -1};
  bool trigger_delivered = false;
  std::error_code trigger_error;

  std::atomic<bool> run_finished{false};
  std::thread runner;
};

// Regression for the io_uring unclean-teardown ordering: queue_exit() must
// close the ring before it delivers the operation_canceled completion.
// Before the fix the inflight read was aborted (and its receiver executed)
// while the ring was still open, so the kernel could still access the buffer
// the receiver was about to release.
void check_ring_closed_before_cancel(bool shared_stop, bool sqpoll = false) {
  auto owner = std::make_unique<teardown_owner>();
  owner->global_tasks = std::make_unique<io_uring_task_queue_state>();
  owner->context = std::make_unique<io_uring_context>();
  io_uring_context_options options;
  options.enable_sqpoll = sqpoll;
  if (!queue_init_shared_or_skip(*owner->context, *owner->global_tasks,
                                 options)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  ASSERT_EQ(::pipe2(owner->trigger_pipe, O_CLOEXEC), 0);
  constexpr char byte = 'x';
  ASSERT_EQ(::write(owner->trigger_pipe[1], &byte, sizeof(byte)),
            static_cast<ssize_t>(sizeof(byte)));

  teardown_trigger_receiver trigger_recv;
  trigger_recv.context = owner->context.get();
  trigger_recv.shared_stop = shared_stop;
  trigger_recv.source = &owner->source;
  trigger_recv.delivered = &owner->trigger_delivered;
  trigger_recv.error = &owner->trigger_error;
  owner->trigger_op =
      std::make_unique<io_uring_read_operation<teardown_trigger_receiver>>(
          *owner->context, descriptor_view(owner->trigger_pipe[0]),
          buffer_view(owner->trigger_buffer.data(),
                      owner->trigger_buffer.size()),
          std::move(trigger_recv));

  // Submit a single batch. Request the token only after the trigger read
  // completes so both forms of cancellation apply to kernel-owned requests.
  for (unsigned i = 0; i < owner->pending_count; ++i) {
    auto& read = owner->reads[i];
    ASSERT_EQ(::pipe2(read.pipe, O_CLOEXEC), 0);
    read.with_token = (i % 2) != 0;
    stop_env env{};
    if (read.with_token) env.token = owner->source.get_token();
    owner->pending[i].emplace(
        *owner->context, descriptor_view(read.pipe[0]),
        buffer_view(read.buffer.data(), read.buffer.size()),
        abort_observer_receiver{owner->context.get(), &read, env});
  }
  owner->trigger_op->start();
  for (auto& op : owner->pending) op->start();

  // Capture the pointee, not the owning unique_ptr: the timeout path below
  // leaks the pointee while this thread may still be running.
  teardown_owner* const state = owner.get();
  owner->runner = std::thread([state] {
    state->context->run();
    state->run_finished.store(true, std::memory_order_release);
  });

  // The trigger read is immediately ready, so a healthy run returns
  // in milliseconds for both ways of forcing teardown.
  // On timeout the owner is intentionally leaked: the parked run thread may
  // still reference it, and process exit reaps both.
  constexpr auto kRunBound = std::chrono::seconds(5);
  const auto deadline = std::chrono::steady_clock::now() + kRunBound;
  while (!owner->run_finished.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  if (!owner->run_finished.load(std::memory_order_acquire)) {
    ADD_FAILURE() << "run() did not return within "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         kRunBound)
                         .count()
                  << "ms: queue_exit() from the completion receiver did not "
                     "finish the run loop";
    teardown_owner* leaked = owner.release();
    leaked->runner.detach();
    return;
  }
  owner->runner.join();

  ASSERT_TRUE(owner->trigger_delivered)
      << "the immediately-readable read never completed";
  EXPECT_FALSE(owner->trigger_error)
      << "the trigger read unexpectedly failed: " << owner->trigger_error;

  for (const auto& read : owner->reads) {
    EXPECT_EQ(read.deliveries, 1);
    if (read.with_token) {
      EXPECT_EQ(read.kind, delivery_kind::stopped);
    } else {
      EXPECT_EQ(read.kind, delivery_kind::error);
      EXPECT_EQ(read.error,
                std::make_error_code(std::errc::operation_canceled));
    }
    if (read.pipe[0] >= 0) (void)::close(read.pipe[0]);
    (void)::close(read.pipe[1]);
  }
  (void)::close(owner->trigger_pipe[0]);
  (void)::close(owner->trigger_pipe[1]);
}

TEST(IoUringTeardownOrderTest, queue_exit_closes_ring_before_cancel_delivery) {
  check_ring_closed_before_cancel(false);
}

TEST(IoUringTeardownOrderTest, shared_stop_closes_ring_before_cancel_delivery) {
  check_ring_closed_before_cancel(true);
}

TEST(IoUringTeardownOrderTest, sqpoll_retires_pending_read_before_callback) {
  check_ring_closed_before_cancel(true, true);
}

}  // namespace
