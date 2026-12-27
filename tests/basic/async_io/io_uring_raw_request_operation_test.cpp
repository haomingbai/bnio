#include <arpa/inet.h>
#include <bnio/async_io/linux/io_uring_operations/socket.h>
#include <bnio/common/error_code.h>
#include <gtest/gtest.h>
#include <netinet/in.h>

#include <cerrno>
#include <cstring>
#include <system_error>
#include <utility>

#include "../../support/async_io/io_uring_context_test_support.h"

namespace {

using namespace bnio_async_io_io_uring_test;
using namespace bnio::async_io;
using namespace bnio::async_io::linux_native;

TEST(IoUringRawRequestOperationTest,
     accept_refreshes_and_decodes_peer_storage) {
  io_uring_context context;
  const stream_socket_view listener(3);
  ip::endpoint remote_endpoint = ip::endpoint::loopback_v4(80);
  receiver recv;
  const auto state = recv.state;
  io_uring_accept_operation operation(context, listener, remote_endpoint,
                                      SOCK_CLOEXEC, std::move(recv));

  io_uring_sqe raw{};
  bnio::base::submission_queue_entry sqe(&raw);
  operation.prepare(sqe);
  ASSERT_EQ(raw.opcode, IORING_OP_ACCEPT);
  EXPECT_EQ(raw.accept_flags, static_cast<unsigned>(SOCK_CLOEXEC));
  ASSERT_NE(raw.addr, 0u);
  ASSERT_NE(raw.addr2, 0u);

  // A retry restores the address capacity after the kernel has changed it.
  *reinterpret_cast<socklen_t*>(raw.addr2) = sizeof(sockaddr_in);
  operation.prepare(sqe);
  ASSERT_NE(raw.addr, 0u);
  ASSERT_NE(raw.addr2, 0u);
  auto* peer_size = reinterpret_cast<socklen_t*>(raw.addr2);
  EXPECT_EQ(*peer_size, sizeof(sockaddr_storage));

  sockaddr_in peer{};
  peer.sin_family = AF_INET;
  peer.sin_port = htons(5050);
  peer.sin_addr.s_addr = htonl(0x01020304);
  std::memcpy(reinterpret_cast<void*>(raw.addr), &peer, sizeof(peer));
  *peer_size = sizeof(peer);
  operation.result = 41;
  operation.flags = 19u;
  operation.execute();

  EXPECT_EQ(remote_endpoint.address().to_v4(), 0x01020304u);
  EXPECT_EQ(remote_endpoint.port(), 5050);
  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->result, 41);
  EXPECT_EQ(state->flags, 19u);
}

TEST(IoUringRawRequestOperationTest, malformed_accept_peer_keeps_accepted_fd) {
  io_uring_context context;
  const stream_socket_view listener(3);
  ip::endpoint remote_endpoint = ip::endpoint::loopback_v4(80);
  receiver recv;
  const auto state = recv.state;
  io_uring_accept_operation operation(context, listener, remote_endpoint, 0,
                                      std::move(recv));

  io_uring_sqe raw{};
  bnio::base::submission_queue_entry sqe(&raw);
  operation.prepare(sqe);
  // The prepared address is zeroed, so the family is AF_UNSPEC.
  operation.result = 42;
  operation.flags = 11u;
  operation.execute();

  EXPECT_EQ(remote_endpoint.version(), ip::address::version::unspecified);
  EXPECT_EQ(remote_endpoint.port(), 0);
  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->result, 42);
  EXPECT_EQ(state->flags, 11u);
}

TEST(IoUringRawRequestOperationTest,
     malformed_receive_from_peer_preserves_raw_result_and_flags) {
  io_uring_context context;
  const datagram_socket_view socket(5);
  ip::endpoint remote_endpoint = ip::endpoint::loopback_v4(80);
  char data[8]{};
  receiver recv;
  const auto state = recv.state;
  io_uring_receive_from_operation operation(
      context, socket, buffer_view(data, sizeof(data)), remote_endpoint, 0,
      std::move(recv));

  io_uring_sqe raw{};
  bnio::base::submission_queue_entry sqe(&raw);
  operation.prepare(sqe);
  operation.result = 7;
  operation.flags = 23u;
  operation.execute();

  EXPECT_EQ(remote_endpoint.version(), ip::address::version::unspecified);
  EXPECT_EQ(remote_endpoint.port(), 0);
  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->result, 7);
  EXPECT_EQ(state->flags, 23u);
}

TEST(IoUringRawRequestOperationTest,
     typed_receive_from_rejects_the_same_malformed_peer) {
  struct count_receiver {
    int& calls;
    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      ++calls;
      EXPECT_EQ(ec, std::errc::address_family_not_supported);
      EXPECT_EQ(bytes, 0u);
    }
  };
  auto endpoint = ip::endpoint::loopback_v4(80);
  char data[8]{};
  io_uring_receive_from_request request(5, {data, sizeof(data)}, endpoint, 0);
  io_uring_sqe raw{};
  bnio::base::submission_queue_entry sqe(&raw);
  request.prepare(sqe);
  int calls = 0;
  request.set_value(count_receiver{calls}, bnio::detail::empty_error_code, 7,
                    23u);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(endpoint.version(), ip::address::version::unspecified);
}

TEST(IoUringRawRequestOperationTest, native_cancel_preserves_result_and_peer) {
  struct raw_receiver {
    int& calls;
    void set_value(std::error_code ec, int result, unsigned flags) noexcept {
      ++calls;
      EXPECT_EQ(ec, std::errc::operation_canceled);
      EXPECT_EQ(result, -ECANCELED);
      EXPECT_EQ(flags, 37u);
    }
    void set_stopped() noexcept { ADD_FAILURE() << "native CQE"; }
  };
  io_uring_context context;
  auto endpoint = ip::endpoint::loopback_v4(80);
  int calls = 0;
  io_uring_receive_from_operation op(context, datagram_socket_view(5),
                                     buffer_view{}, endpoint, 0,
                                     raw_receiver{calls});
  op.result = -ECANCELED;
  op.flags = 37u;
  op.execute();
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(endpoint.port(), 80);
}

}  // namespace
