#include <bnio/common/manual_storage.h>
#include <bnio/io_context.h>
#include <bnio/local.h>
#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <atomic>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <chrono>
#include <cstddef>
#include <thread>
#include <vector>

#include "../../support/io_context/io_context_runtime_test_support.h"

namespace {

struct rw_stress_state {
  std::atomic<unsigned> completions{0};
  std::atomic<unsigned> errors{0};
  std::atomic<unsigned> stopped{0};
};

struct rw_stress_receiver {
  rw_stress_state* state;

  void set_value(std::error_code ec, std::size_t) noexcept {
    if (ec) {
      state->errors.fetch_add(1, std::memory_order_relaxed);
    } else {
      state->completions.fetch_add(1, std::memory_order_acq_rel);
    }
  }
  void set_stopped() noexcept {
    state->stopped.fetch_add(1, std::memory_order_relaxed);
  }
};

struct context_runtime {
  // A 4 KiB write fits the initial nonblocking attempt even on macOS.
  // Keep the sockets and buffers alive until both immovable children retire.
  bnio::io_context context;
  bnio::local::stream_socket writer;
  bnio::local::stream_socket reader;
  std::array<unsigned char, 4096> payload{};
  std::array<unsigned char, 4096> received{};

  using read_op_type = decltype(bexec::connect(
      reader.async_read(context.get_post_scheduler(), bnio::buffer(received)),
      rw_stress_receiver{}));
  using write_op_type = decltype(bexec::connect(
      writer.async_write(context.get_post_scheduler(), bnio::buffer(payload),
                         MSG_NOSIGNAL),
      rw_stress_receiver{}));

  bnio::detail::manual_lifetime<read_op_type> read_op;
  bnio::detail::manual_lifetime<write_op_type> write_op;
  std::array<std::thread, 2> workers;

  void start_io(rw_stress_state& state) {
    auto scheduler = context.get_post_scheduler();
    // Write first so an eager read can consume the data before registration.
    write_op.emplace_from([&] {
      return bexec::connect(
          writer.async_write(scheduler, bnio::buffer(payload), MSG_NOSIGNAL),
          rw_stress_receiver{&state});
    });
    bexec::start(*write_op);
    read_op.emplace_from([&] {
      return bexec::connect(
          reader.async_read(scheduler, bnio::buffer(received)),
          rw_stress_receiver{&state});
    });
    bexec::start(*read_op);
  }
};

void wait_for_transfers(const rw_stress_state& state, unsigned target) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (state.completions.load(std::memory_order_acquire) < target &&
         state.errors.load(std::memory_order_acquire) == 0) {
    if (std::chrono::steady_clock::now() > deadline) {
      ADD_FAILURE() << "timeout: only " << state.completions.load() << " of "
                    << target << " completions";
      return;
    }
    std::this_thread::yield();
  }
}

TEST(ReadWriteStressTest, many_contexts_random_payloads) {
  constexpr unsigned num_contexts = 20;
  constexpr unsigned target = num_contexts * 2;
  rw_stress_state state;
  // Size the vector once. No operation can move after it has been linked.
  std::vector<context_runtime> runtimes(num_contexts);
  for (unsigned i = 0; i < num_contexts; ++i) {
    auto& rt = runtimes[i];
    if (!context_available(rt.context)) {
      GTEST_SKIP() << "native I/O context is unavailable at context " << i;
    }
    int fds[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds), 0);
    rt.writer.assign(fds[0]);
    rt.reader.assign(fds[1]);
    ASSERT_TRUE(rt.writer.is_open());
    ASSERT_TRUE(rt.reader.is_open());
    for (std::size_t byte = 0; byte < rt.payload.size(); ++byte) {
      rt.payload[byte] = static_cast<unsigned char>((byte * 31 + i * 17) % 251);
    }
  }

  for (auto& rt : runtimes) rt.start_io(state);
  for (auto& rt : runtimes) {
    for (auto& worker : rt.workers) {
      worker = std::thread([&rt] { rt.context.run(); });
    }
  }
  wait_for_transfers(state, target);
  for (auto& rt : runtimes) (void)rt.context.stop();
  for (auto& rt : runtimes) {
    for (auto& worker : rt.workers) worker.join();
    EXPECT_EQ(rt.received, rt.payload);
    EXPECT_FALSE(rt.writer.close());
    EXPECT_FALSE(rt.reader.close());
  }
  EXPECT_EQ(state.completions.load(std::memory_order_acquire), target);
  EXPECT_EQ(state.errors.load(std::memory_order_acquire), 0u);
  EXPECT_EQ(state.stopped.load(std::memory_order_acquire), 0u);
}

}  // namespace
