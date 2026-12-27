#include <bnio/async_io/config.h>
#if defined(BNIO_HAS_ASYNC_IO_LINUX)
#include <bnio/async_io/linux/io_uring_operations.h>
#elif defined(BNIO_HAS_ASYNC_IO_BSD)
#include <bnio/async_io/bsd/kqueue_operations.h>
#endif
#include <gtest/gtest.h>
#include <poll.h>

#include <cerrno>
#include <cstdint>
#include <utility>

namespace {
using namespace bnio::async_io;

#if defined(BNIO_HAS_ASYNC_IO_LINUX)
using namespace bnio::async_io::linux_native;
template <class Request>
using operation_base = io_uring_request_operation<Request>;
using receive_request = io_uring_receive_request;
using positioned_request = io_uring_read_request;
using poll_request = io_uring_poll_request;
#elif defined(BNIO_HAS_ASYNC_IO_BSD)
using namespace bnio::async_io::bsd_native;
template <class Request>
using operation_base = kqueue_request_operation<Request>;
using receive_request = kqueue_receive_request;
using positioned_request = kqueue_random_access_read_request;
using poll_request = kqueue_poll_request;
#endif

// Use only the native request contract, with no higher-level scheduler.
template <class Request>
struct operation final : operation_base<Request> {
  explicit operation(Request request)
      : operation_base<Request>(std::move(request)) {}
  using operation_base<Request>::try_complete;
  void complete_submit_error(int) noexcept override { ADD_FAILURE(); }
  void complete_submit_stopped() noexcept override { ADD_FAILURE(); }
  void execute() noexcept override { ADD_FAILURE(); }
};

TEST(RequestOperationTest, deferred_socket_skips_the_first_syscall) {
  char byte;
  operation deferred(receive_request(-1, {&byte, 1}, 0));
  EXPECT_FALSE(deferred.try_complete(false));
  EXPECT_EQ(deferred.result, -EAGAIN);
  operation eager(receive_request(-1, {&byte, 1}, 0));
  EXPECT_TRUE(eager.try_complete(true));
  EXPECT_EQ(eager.result, -EBADF);
#if defined(BNIO_HAS_ASYNC_IO_LINUX)
  EXPECT_TRUE(deferred.rearm_on_eagain());
  io_uring_sqe raw{};
  bnio::base::submission_queue_entry sqe(&raw);
  deferred.prepare(sqe);
  EXPECT_EQ(raw.opcode, IORING_OP_RECV);
  EXPECT_EQ(raw.len, 1u);
#elif defined(BNIO_HAS_ASYNC_IO_BSD)
  EXPECT_TRUE(deferred.owns_io_step());
  kqueue_helper helper;
  deferred.prepare(helper);
  EXPECT_EQ(helper.task(), kqueue_task::read);
  EXPECT_EQ(deferred.perform_io(), -EBADF);
#endif
}

TEST(RequestOperationTest, explicit_offset_is_always_validated) {
  char byte;
  for (bool eager : {false, true}) {
    operation op(
        positioned_request(random_access_file(-1), {&byte, 1}, UINT64_MAX));
    EXPECT_TRUE(op.try_complete(eager));
    EXPECT_EQ(op.result, -EOVERFLOW);
  }
}

TEST(RequestOperationTest, poll_has_no_initial_syscall) {
  operation op(poll_request(descriptor_view(7), POLLIN));
  EXPECT_FALSE(op.try_complete(true));
#if defined(BNIO_HAS_ASYNC_IO_BSD)
  EXPECT_FALSE(op.owns_io_step());
  kqueue_helper helper;
  op.prepare(helper);
  EXPECT_EQ(helper.task(), kqueue_task::poll);
  EXPECT_EQ(helper.poll_mask(), static_cast<unsigned>(POLLIN));
#endif
}
}  // namespace
