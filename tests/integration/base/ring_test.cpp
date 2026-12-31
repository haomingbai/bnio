#include <bnio/base/linux/completion_queue_entry.h>
#include <bnio/base/linux/params.h>
#include <bnio/base/linux/ring.h>
#include <bnio/base/linux/setup_flags.h>
#include <bnio/base/linux/submission_queue_entry.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <thread>
#include <utility>

#include "../../support/ring_error.h"

namespace {

constexpr std::uint64_t k_user_data = 0x62757070ULL;

using bnio_test::is_unsupported_ring_error;

TEST(RingTest, move_closed_ring) {
  bnio::base::ring first;
  bnio::base::ring second(std::move(first));
  EXPECT_FALSE(first.is_open());
  EXPECT_FALSE(second.is_open());

  bnio::base::ring third;
  third = std::move(second);
  EXPECT_FALSE(second.is_open());
  EXPECT_FALSE(third.is_open());
}

TEST(RingTest, enable_disabled_ring_without_single_issuer) {
  bnio::base::ring ring;
  EXPECT_EQ(ring.enable(), -EINVAL);
  constexpr auto disabled = bnio::base::io_uring_setup_r_disabled;
  if (!disabled) GTEST_SKIP() << "missing R_DISABLED in liburing headers";
  const int result = ring.queue_init(8, disabled);
  if (result == -EINVAL || is_unsupported_ring_error(result)) {
    GTEST_SKIP() << "disabled rings are unavailable";
  }
  ASSERT_EQ(result, 0);
  EXPECT_EQ(ring.enable(), 0);
}

TEST(RingTest, nop_round_trip) {
  bnio::base::ring ring;
  bnio::base::params params;

  const int init_result = ring.queue_init_params(8, params);
  if (init_result < 0) {
    ASSERT_TRUE(is_unsupported_ring_error(init_result));
    EXPECT_FALSE(ring.is_open());
    GTEST_SKIP() << "io_uring is unavailable";
  }

  EXPECT_TRUE(ring.is_open());
  EXPECT_NE(ring.raw(), nullptr);

  bnio::base::submission_queue_entry sqe = ring.get_sqe();
  EXPECT_NE(sqe.raw(), nullptr);

  sqe.prep_nop();
  sqe.set_data64(k_user_data);

  const int submit_result = ring.submit();
  EXPECT_TRUE(submit_result >= 0);

  bnio::base::completion_queue_entry cqe;
  const int wait_result = ring.wait_cqe(cqe);
  EXPECT_EQ(wait_result, 0);
  EXPECT_NE(cqe.raw(), nullptr);
  EXPECT_EQ(cqe.res(), 0);
  EXPECT_EQ(cqe.get_data64(), k_user_data);

  ring.cqe_seen(cqe);

  bnio::base::ring moved(std::move(ring));
  EXPECT_FALSE(ring.is_open());
  EXPECT_TRUE(moved.is_open());
}

TEST(RingTest, consume_ready_cqes_respects_window) {
  bnio::base::ring ring;

  const int init_result = ring.queue_init(8);
  if (init_result < 0) {
    ASSERT_TRUE(is_unsupported_ring_error(init_result));
    EXPECT_FALSE(ring.is_open());
    GTEST_SKIP() << "io_uring is unavailable";
  }

  constexpr unsigned k_count = 3;
  for (unsigned index = 0; index < k_count; ++index) {
    bnio::base::submission_queue_entry sqe = ring.get_sqe();
    EXPECT_NE(sqe.raw(), nullptr);
    sqe.prep_nop();
    sqe.set_data64(k_user_data + index);
  }

  const int submit_result = ring.submit_and_wait(k_count);
  EXPECT_TRUE(submit_result >= 0);

  unsigned seen_count = 0;
  std::uint64_t seen_sum = 0;
  const auto record_cqe = [&seen_count, &seen_sum](
                              bnio::base::completion_queue_entry cqe) noexcept {
    EXPECT_NE(cqe.raw(), nullptr);
    EXPECT_EQ(cqe.res(), 0);
    seen_sum += cqe.get_data64();
    ++seen_count;
  };

  const unsigned first_batch = ring.consume_ready_cqes(2, record_cqe);
  EXPECT_EQ(first_batch, 2);
  EXPECT_EQ(seen_count, 2);

  const unsigned second_batch = ring.consume_ready_cqes(2, record_cqe);
  EXPECT_EQ(second_batch, 1);
  EXPECT_EQ(seen_count, k_count);
  EXPECT_EQ(seen_sum, (k_user_data * k_count) + 0 + 1 + 2);
}

TEST(RingTest, disabled_single_issuer_is_claimed_by_enabling_thread) {
  if (bnio::base::io_uring_setup_r_disabled == 0 ||
      bnio::base::io_uring_setup_single_issuer == 0) {
    GTEST_SKIP() << "liburing headers do not expose issuer handoff flags";
  }

  bnio::base::ring ring;
  bnio::base::params params;
  params.set_flags(bnio::base::io_uring_setup_r_disabled |
                   bnio::base::io_uring_setup_single_issuer);
  const int init_result = ring.queue_init_params(8, params);
  if (init_result == -EINVAL) {
    GTEST_SKIP() << "kernel does not support issuer handoff flags";
  }
  if (init_result < 0) {
    ASSERT_TRUE(is_unsupported_ring_error(init_result));
    GTEST_SKIP() << "io_uring is unavailable";
  }

  int enable_result = -1;
  int submit_result = -1;
  int wait_result = -1;
  int cqe_result = -1;
  std::uint64_t cqe_data = 0;
  std::thread issuer([&] {
    enable_result = ring.enable();
    if (enable_result < 0) {
      return;
    }

    bnio::base::submission_queue_entry sqe = ring.get_sqe();
    if (sqe.raw() == nullptr) {
      return;
    }
    sqe.prep_nop();
    sqe.set_data64(k_user_data);
    submit_result = ring.submit();
    if (submit_result <= 0) {
      return;
    }

    bnio::base::completion_queue_entry cqe;
    wait_result = ring.wait_cqe(cqe);
    if (wait_result < 0 || cqe.raw() == nullptr) {
      return;
    }
    cqe_result = cqe.res();
    cqe_data = cqe.get_data64();
    ring.cqe_seen(cqe);
  });
  issuer.join();

  EXPECT_EQ(enable_result, 0);
  EXPECT_GT(submit_result, 0);
  EXPECT_EQ(wait_result, 0);
  EXPECT_EQ(cqe_result, 0);
  EXPECT_EQ(cqe_data, k_user_data);
}

TEST(RingTest, defer_taskrun_delivers_cqe_via_consume_ready_cqes) {
  if (bnio::base::io_uring_setup_defer_taskrun == 0 ||
      bnio::base::io_uring_setup_taskrun_flag == 0 ||
      bnio::base::io_uring_setup_single_issuer == 0 ||
      bnio::base::io_uring_setup_r_disabled == 0) {
    GTEST_SKIP() << "liburing headers do not expose DEFER_TASKRUN flags";
  }

  bnio::base::ring ring;
  bnio::base::params params;
  params.set_flags(bnio::base::io_uring_setup_defer_taskrun |
                   bnio::base::io_uring_setup_taskrun_flag |
                   bnio::base::io_uring_setup_single_issuer |
                   bnio::base::io_uring_setup_r_disabled);
  const int init_result = ring.queue_init_params(8, params);
  if (init_result == -EINVAL) {
    GTEST_SKIP() << "kernel does not support DEFER_TASKRUN";
  }
  if (init_result < 0) {
    ASSERT_TRUE(is_unsupported_ring_error(init_result));
    GTEST_SKIP() << "io_uring is unavailable";
  }

  ASSERT_EQ(ring.enable(), 0);
  EXPECT_EQ(ring.cq_ready(), 0U);

  int fds[2] = {-1, -1};
  ASSERT_EQ(::pipe2(fds, O_CLOEXEC), 0);

  // Arm a poll, then trigger readiness on the same thread so DEFER_TASKRUN
  // sets IORING_SQ_TASKRUN and queues task work that consume_ready_cqes()
  // must flush via get_events().
  bnio::base::submission_queue_entry sqe = ring.get_sqe();
  ASSERT_NE(sqe.raw(), nullptr);
  sqe.prep_poll_add(fds[0], static_cast<unsigned>(POLLIN));
  sqe.set_data64(k_user_data);
  ASSERT_EQ(ring.submit(), 1);
  ASSERT_EQ(::write(fds[1], "x", 1), 1);
  EXPECT_TRUE(ring.cq_needs_flush());

  unsigned seen = 0;
  std::uint64_t data = 0;
  const unsigned consumed = ring.consume_ready_cqes(
      4, [&](bnio::base::completion_queue_entry cqe) noexcept {
        ++seen;
        data = cqe.get_data64();
        EXPECT_EQ(cqe.res(), POLLIN);
      });
  (void)::close(fds[0]);
  (void)::close(fds[1]);
  EXPECT_EQ(consumed, 1U);
  EXPECT_EQ(seen, 1U);
  EXPECT_EQ(data, k_user_data);
}

}  // namespace
