#include <bnio/async_io/ip/endpoint.h>
#include <bnio/async_io/linux/io_uring_operations/random_access_file.h>
#include <bnio/async_io/linux/io_uring_operations/socket.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <limits>
#include <system_error>

#include "../../support/async_io/io_uring_context_test_support.h"

namespace {

using namespace bnio_async_io_io_uring_test;

TEST(IoUringSenderTest, raw_socket_io_waits_for_the_worker) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) GTEST_SKIP() << "io_uring is unavailable";

  int sockets[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  char source = 'x';
  char destination = 0;
  EXPECT_EQ(::write(sockets[0], &source, 1), 1);
  receiver reader, writer;
  const auto read = reader.state;
  const auto written = writer.state;
  io_uring_recv_operation receive(context, stream_socket_view(sockets[1]),
                                  {&destination, 1}, 0, std::move(reader));
  io_uring_send_operation send(context, stream_socket_view(sockets[1]),
                               {&source, 1}, MSG_NOSIGNAL, std::move(writer));
  bexec::start(receive);
  bexec::start(send);
  EXPECT_EQ(read->signal, signal_kind::none);
  EXPECT_EQ(written->signal, signal_kind::none);

  // The socket is both readable and writable. An eager probe would transfer
  // bytes even though teardown happens before the first worker iteration.
  context.queue_exit();
  EXPECT_EQ(read->error, std::errc::operation_canceled);
  EXPECT_EQ(written->error, std::errc::operation_canceled);
  EXPECT_EQ(destination, 0);
  EXPECT_EQ(::recv(sockets[1], &destination, 1, MSG_DONTWAIT), 1);
  EXPECT_EQ(destination, source);
  EXPECT_EQ(::recv(sockets[0], &destination, 1, MSG_DONTWAIT), -1);
  EXPECT_EQ(errno, EAGAIN);
  EXPECT_EQ(::close(sockets[0]), 0);
  EXPECT_EQ(::close(sockets[1]), 0);
}

TEST(IoUringSenderTest, raw_positioned_io_posts_overflow_before_submission) {
  using namespace bnio::async_io::linux_native;
  struct overflow_receiver {
    unsigned& calls;
    void set_value(std::error_code ec, int result, unsigned flags) noexcept {
      ++calls;
      EXPECT_EQ(ec, std::errc::value_too_large);
      EXPECT_EQ(result, -EOVERFLOW);
      EXPECT_EQ(flags, 0u);
    }
    void set_stopped() noexcept { ADD_FAILURE() << "no stop token"; }
  };
  io_uring_context context;
  if (!queue_init_or_skip(context)) GTEST_SKIP() << "io_uring is unavailable";

  unsigned calls = 0;
  bnio::async_io::random_access_file file(-1);
  io_uring_random_access_read_operation read(
      context, file, buffer_view{}, UINT64_MAX, overflow_receiver{calls});
  io_uring_random_access_write_operation write(
      context, file, buffer_view{}, UINT64_MAX, overflow_receiver{calls});
  bexec::start(read);
  bexec::start(write);
  EXPECT_EQ(calls, 0u);
  // Closing the ring before run() aborts pending I/O but delivers CPU results.
  context.queue_exit();
  EXPECT_EQ(calls, 2u);
}

TEST(IoUringSenderTest, pre_stopped_token_precedes_file_validation) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }
  bexec::inplace_stop_source source;
  ASSERT_TRUE(source.request_stop());
  stopped_receiver recv;
  recv.context = &context;
  recv.env = stop_env{source.get_token()};
  recv.stop_on_completion = true;
  auto state = recv.state;

  bnio::async_io::linux_native::io_uring_random_access_read_operation read(
      context, bnio::async_io::random_access_file{}, buffer_view{},
      std::numeric_limits<std::uint64_t>::max(), std::move(recv));
  bexec::start(read);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::stopped);
}

TEST(IoUringSenderTest, post_operation_runs_on_context_thread) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  receiver recv;
  recv.context = &context;
  recv.stop_on_completion = true;
  auto state = recv.state;

  io_uring_post_operation operation(context, std::move(recv));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_TRUE(state->in_context);
}

TEST(IoUringSenderTest, poll_sender_observes_pipe_readiness) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  int descriptors[2] = {-1, -1};
  EXPECT_EQ(::pipe2(descriptors, O_CLOEXEC), 0);

  poll_receiver recv;
  recv.context = &context;
  auto state = recv.state;

  auto sender = context.async_poll(descriptor_view(descriptors[0]),
                                   static_cast<unsigned>(POLLIN));
  auto operation = bexec::connect(std::move(sender), std::move(recv));
  bexec::start(operation);

  constexpr char byte = 'x';
  EXPECT_EQ(::write(descriptors[1], &byte, sizeof(byte)),
            static_cast<ssize_t>(sizeof(byte)));
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_TRUE((static_cast<unsigned>(state->result) &
               static_cast<unsigned>(POLLIN)) != 0);
  EXPECT_TRUE(state->in_context);

  EXPECT_EQ(::close(descriptors[0]), 0);
  EXPECT_EQ(::close(descriptors[1]), 0);
}

TEST(IoUringSenderTest, poll_sender_reports_bad_descriptor) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  poll_receiver recv;
  recv.context = &context;
  auto state = recv.state;

  auto sender =
      context.async_poll(descriptor_view(-1), static_cast<unsigned>(POLLIN));
  auto operation = bexec::connect(std::move(sender), std::move(recv));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::error);
  EXPECT_EQ(state->error, std::error_code(EBADF, std::generic_category()));
  EXPECT_TRUE(state->in_context);
}

TEST(IoUringSenderTest, resolve_sender_runs_on_context_thread) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  bnio::async_io::dns_query query("127.0.0.1", "8080");
  query.set_address_version(bnio::async_io::ip::address::version::v4);
  std::array<bnio::async_io::ip::endpoint, 8> results{};

  resolve_receiver recv;
  resolve_state state;
  recv.state = &state;
  recv.context = &context;

  auto sender = context.async_resolve(std::move(query),
                                      bnio::async_io::dns_result_view(results));
  auto operation = bexec::connect(std::move(sender), std::move(recv));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state.signal, signal_kind::value);
  EXPECT_GT(state.endpoint_count, 0);
  EXPECT_EQ(results[0].port(), 8080);
  EXPECT_EQ(results[0].address().type(),
            bnio::async_io::ip::address::version::v4);
  EXPECT_TRUE(state.in_context);
}

TEST(IoUringSenderTest, nop_operation_completes_with_raw_cqe) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  receiver recv;
  recv.context = &context;
  recv.stop_on_completion = true;
  auto state = recv.state;

  io_uring_nop_operation operation(context, std::move(recv));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->result, 0);
  EXPECT_TRUE(state->in_context);
}

TEST(IoUringSenderTest, stop_token_completes_stopped_before_submit) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());

  stopped_receiver recv;
  recv.context = &context;
  recv.env = stop_env{source.get_token()};
  recv.stop_on_completion = true;
  auto state = recv.state;

  io_uring_nop_operation operation(context, std::move(recv));
  bexec::start(operation);
  context.run();

  // User stop-token cancellation completes through set_stopped().
  EXPECT_EQ(state->signal, signal_kind::stopped);
  EXPECT_TRUE(state->in_context);
}

TEST(IoUringSenderTest, accept_cancel_preserves_remote_endpoint) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  const int listener_fd =
      ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
  EXPECT_TRUE(listener_fd >= 0);

  // 1.2.3.4 in host byte order.
  const bnio::async_io::ip::endpoint initial_endpoint(
      bnio::async_io::ip::address::v4(0x01020304), 5);
  bnio::async_io::ip::endpoint remote_endpoint = initial_endpoint;

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());

  stopped_receiver recv;
  recv.context = &context;
  recv.env = stop_env{source.get_token()};
  recv.stop_on_completion = true;
  auto state = recv.state;

  io_uring_accept_operation operation(context, stream_socket_view(listener_fd),
                                      remote_endpoint, 0, std::move(recv));
  bexec::start(operation);
  context.run();

  // User stop-token cancellation completes through set_stopped().
  EXPECT_EQ(state->signal, signal_kind::stopped);
  EXPECT_TRUE(remote_endpoint.address().is_v4());
  EXPECT_EQ(remote_endpoint.address().to_v4(),
            initial_endpoint.address().to_v4());
  EXPECT_EQ(remote_endpoint.port(), initial_endpoint.port());

  EXPECT_EQ(::close(listener_fd), 0);
}

TEST(IoUringSenderTest, receive_from_cancel_preserves_remote_endpoint) {
  io_uring_context context;
  if (!queue_init_or_skip(context)) {
    GTEST_SKIP() << "io_uring is unavailable";
  }

  const int receiver_fd =
      ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
  EXPECT_TRUE(receiver_fd >= 0);

  // 1.2.3.4 in host byte order.
  const bnio::async_io::ip::endpoint initial_endpoint(
      bnio::async_io::ip::address::v4(0x01020304), 5);
  bnio::async_io::ip::endpoint remote_endpoint = initial_endpoint;

  std::array<char, 32> bytes{};

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());

  stopped_receiver recv;
  recv.context = &context;
  recv.env = stop_env{source.get_token()};
  recv.stop_on_completion = true;
  auto state = recv.state;

  io_uring_receive_from_operation operation(
      context, datagram_socket_view(receiver_fd),
      buffer_view(bytes.data(), bytes.size()), remote_endpoint, 0,
      std::move(recv));
  bexec::start(operation);
  context.run();

  // User stop-token cancellation completes through set_stopped().
  EXPECT_EQ(state->signal, signal_kind::stopped);
  EXPECT_TRUE(remote_endpoint.address().is_v4());
  EXPECT_EQ(remote_endpoint.address().to_v4(),
            initial_endpoint.address().to_v4());
  EXPECT_EQ(remote_endpoint.port(), initial_endpoint.port());

  EXPECT_EQ(::close(receiver_fd), 0);
}

}  // namespace
