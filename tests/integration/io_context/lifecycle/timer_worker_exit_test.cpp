#include <bnio/io_context.h>
#include <gtest/gtest.h>
#include <liburing.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <semaphore>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;

struct startup {
  std::binary_semaphore waiting{0}, submitting{0}, fail{0};
};

thread_local startup* sleeper = nullptr;
thread_local startup* entrant = nullptr;
}  // namespace

extern "C" int __real_io_uring_wait_cqe_timeout(io_uring*, io_uring_cqe**,
                                                __kernel_timespec*);
extern "C" int __wrap_io_uring_wait_cqe_timeout(io_uring* ring,
                                                io_uring_cqe** cqe,
                                                __kernel_timespec* timeout) {
  // The first worker has published sleep and selected its original timeout.
  if (auto* state = std::exchange(sleeper, nullptr)) state->waiting.release();
  return __real_io_uring_wait_cqe_timeout(ring, cqe, timeout);
}

extern "C" int __real_io_uring_submit(io_uring*);
extern "C" int __wrap_io_uring_submit(io_uring* ring) {
  auto* state = std::exchange(entrant, nullptr);
  if (!state) return __real_io_uring_submit(ring);
  // The second worker counts as awake while installing its first wake poll.
  state->submitting.release();
  state->fail.acquire();
  return -ENOMEM;
}

namespace {

TEST(TimerWorkerExitTest, earlier_deadline_survives_last_awake_worker_failure) {
  bnio::io_context ctx;
  bnio::steady_timer original(ctx, 1min);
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

  struct receiver {
    std::atomic<int>& calls;
    std::thread::id expected_worker;
    void set_value(std::error_code ec) noexcept {
      EXPECT_FALSE(ec);
      EXPECT_EQ(std::this_thread::get_id(), expected_worker);
      ++calls;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  std::atomic<int> calls{0};
  bnio::steady_timer earlier(ctx, 200ms);
  // Only the original sleeper may deliver this deadline. The main thread
  // can resume arbitrarily late after joining the failed entrant.
  auto wait = earlier.async_wait().connect(receiver{calls, first.get_id()});
  wait.start();
  state.fail.release();
  second.join();

  EXPECT_TRUE(entering);
  EXPECT_EQ(second_error, std::errc::not_enough_memory);
  // Observe delivery before cleanup. A stop would wake the first worker
  // and mask its stale deadline.
  const auto limit = earlier.expiry() + 1s;
  while (calls == 0 && bnio::steady_timer::clock::now() < limit)
    std::this_thread::sleep_for(1ms);
  EXPECT_EQ(calls.load(), 1);
  ctx.stop();
  first.join();
  EXPECT_FALSE(first_error);
  EXPECT_EQ(calls.load(), 1);
}

}  // namespace
