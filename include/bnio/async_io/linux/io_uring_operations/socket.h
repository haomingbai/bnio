/**
 * @file socket.h
 * @brief io_uring socket operation adapters.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_H_

#include <bnio/async_io/buffer_view.h>
#include <bnio/async_io/ip/endpoint.h>
#include <bnio/async_io/linux/detail/io_uring_receiver_operation.h>
#include <bnio/async_io/linux/io_uring_operations/raw_request_operation.h>
#include <bnio/async_io/linux/io_uring_operations/socket_request.h>
#include <bnio/async_io/linux/io_uring_operations/views.h>
#include <bnio/async_io/linux/socket_address.h>
#include <bnio/async_io/socket_view.h>
#include <bnio/base/linux/submission_queue_entry.h>
#include <sys/socket.h>

#include <utility>

namespace bnio::async_io::linux_native {

/** Accepts a connection and optionally captures its IP peer endpoint. */
template <class Receiver>
class io_uring_accept_operation
    : public io_uring_raw_request_operation<io_uring_accept_request, Receiver,
                                            -1> {
  using base =
      io_uring_raw_request_operation<io_uring_accept_request, Receiver, -1>;

 public:
  /** Creates an accept operation without peer endpoint storage. */
  io_uring_accept_operation(io_uring_context& context,
                            stream_socket_view socket, int accept_flags,
                            Receiver receiver)
      : base(context, {socket.native_handle(), accept_flags},
             std::move(receiver)) {}

  /** Borrows @p remote_endpoint through completion of the accept. */
  io_uring_accept_operation(io_uring_context& context,
                            stream_socket_view socket,
                            ip::endpoint& remote_endpoint, int accept_flags,
                            Receiver receiver)
      : base(context, {socket.native_handle(), accept_flags},
             std::move(receiver)),
        remote_endpoint_(&remote_endpoint) {}

  /** Restores the peer address capacity before each accept attempt. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    if (remote_endpoint_ == nullptr) return base::prepare(sqe);
    remote_address_ = {};
    remote_address_size_ = sizeof(remote_address_);
    this->request_.prepare_with_peer(
        sqe, reinterpret_cast<sockaddr*>(&remote_address_),
        &remote_address_size_);
  }

  /** A malformed peer resets the endpoint but leaves the accepted fd intact. */
  void execute() noexcept override {
    if (remote_endpoint_ && this->succeeded()) {
      const auto peer =
          make_endpoint(reinterpret_cast<const sockaddr*>(&remote_address_),
                        remote_address_size_);
      if (peer) {
        *remote_endpoint_ = *peer;
      } else {
        remote_endpoint_->reset();
      }
    }
    base::execute();
  }

 private:
  // Only the raw accept overload captures a peer. Keep typed requests small.
  ip::endpoint* remote_endpoint_ = nullptr;
  sockaddr_storage remote_address_{};
  socklen_t remote_address_size_ = 0;
};

/** Connects a stream socket to an owned IP endpoint. */
template <class Receiver>
class io_uring_connect_operation
    : public io_uring_raw_request_operation<io_uring_connect_request,
                                            Receiver> {
  using base =
      io_uring_raw_request_operation<io_uring_connect_request, Receiver>;

 public:
  /** Creates a connect operation with an owned endpoint copy. */
  io_uring_connect_operation(io_uring_context& context,
                             stream_socket_view socket,
                             const ip::endpoint& remote_endpoint,
                             Receiver receiver)
      : base(context, {socket.native_handle(), remote_endpoint},
             std::move(receiver)) {}
};

/** Reads one buffer from a connected stream socket. */
template <class Receiver>
class io_uring_recv_operation
    : public io_uring_raw_request_operation<io_uring_receive_request,
                                            Receiver> {
  using base =
      io_uring_raw_request_operation<io_uring_receive_request, Receiver>;

 public:
  /** Creates a recv operation with a borrowed buffer and native flags. */
  io_uring_recv_operation(io_uring_context& context, stream_socket_view socket,
                          const buffer_view& buffer, int recv_flags,
                          Receiver receiver)
      : base(context, {socket.native_handle(), buffer, recv_flags},
             std::move(receiver)) {}
};

/** Sends one buffer on a connected stream socket. */
template <class Receiver>
class io_uring_send_operation
    : public io_uring_raw_request_operation<io_uring_send_request, Receiver> {
  using base = io_uring_raw_request_operation<io_uring_send_request, Receiver>;

 public:
  /** Creates a send operation with a borrowed buffer and native flags. */
  io_uring_send_operation(io_uring_context& context, stream_socket_view socket,
                          const buffer_view& buffer, int send_flags,
                          Receiver receiver)
      : base(context,
             {socket.native_handle(), buffer.data, buffer.size, send_flags},
             std::move(receiver)) {}
};

/** Receives one datagram from a connected UDP socket. */
template <class Receiver>
class io_uring_datagram_receive_operation
    : public io_uring_raw_request_operation<io_uring_receive_request,
                                            Receiver> {
  using base =
      io_uring_raw_request_operation<io_uring_receive_request, Receiver>;

 public:
  /** Creates a connected datagram receive operation. */
  io_uring_datagram_receive_operation(io_uring_context& context,
                                      datagram_socket_view socket,
                                      const buffer_view& buffer,
                                      int receive_flags, Receiver receiver)
      : base(context, {socket.native_handle(), buffer, receive_flags},
             std::move(receiver)) {}
};

/** Sends one datagram on a connected UDP socket. */
template <class Receiver>
class io_uring_datagram_send_operation
    : public io_uring_raw_request_operation<io_uring_send_request, Receiver> {
  using base = io_uring_raw_request_operation<io_uring_send_request, Receiver>;

 public:
  /** Creates a connected datagram send operation. */
  io_uring_datagram_send_operation(io_uring_context& context,
                                   datagram_socket_view socket,
                                   const buffer_view& buffer, int send_flags,
                                   Receiver receiver)
      : base(context,
             {socket.native_handle(), buffer.data, buffer.size, send_flags},
             std::move(receiver)) {}
};

/** Receives one datagram and captures its IP source endpoint. */
template <class Receiver>
class io_uring_receive_from_operation
    : public io_uring_raw_request_operation<
          io_uring_receive_from_request<ip::endpoint>, Receiver> {
  using request = io_uring_receive_from_request<ip::endpoint>;
  using base = io_uring_raw_request_operation<request, Receiver>;

 public:
  /** Creates a receive-from operation with borrowed buffer and endpoint. */
  io_uring_receive_from_operation(io_uring_context& context,
                                  datagram_socket_view socket,
                                  const buffer_view& buffer,
                                  ip::endpoint& remote_endpoint,
                                  unsigned receive_flags, Receiver receiver)
      : base(context,
             {socket.native_handle(), buffer, remote_endpoint,
              static_cast<int>(receive_flags)},
             std::move(receiver)) {}

  /**
   * Decodes the peer on success. A decode failure resets the endpoint but
   * preserves the original CQE result, error and flags.
   */
  void execute() noexcept override {
    if (this->succeeded()) (void)this->request_.update_remote_endpoint();
    base::execute();
  }
};

/** Sends one datagram to an owned IP destination. */
template <class Receiver>
class io_uring_send_to_operation
    : public io_uring_raw_request_operation<io_uring_send_to_request,
                                            Receiver> {
  using base =
      io_uring_raw_request_operation<io_uring_send_to_request, Receiver>;

 public:
  /** Creates a send-to operation with a borrowed payload and endpoint copy. */
  io_uring_send_to_operation(io_uring_context& context,
                             datagram_socket_view socket,
                             const buffer_view& buffer,
                             const ip::endpoint& remote_endpoint,
                             unsigned send_flags, Receiver receiver)
      : base(context,
             {socket.native_handle(), buffer.data, buffer.size, remote_endpoint,
              static_cast<int>(send_flags)},
             std::move(receiver)) {}
};

/**
 * io_uring recvmsg request.
 */
template <class Receiver>
class io_uring_recvmsg_operation
    : public detail::io_uring_receiver_operation<Receiver> {
 public:
  /**
   * Creates a recvmsg operation for a socket message.
   */
  io_uring_recvmsg_operation(io_uring_context& context,
                             stream_socket_view socket,
                             mutable_message_view message,
                             unsigned message_flags, Receiver receiver)
      : detail::io_uring_receiver_operation<Receiver>(context,
                                                      std::move(receiver)),
        socket_(socket),
        message_(message),
        message_flags_(message_flags) {
    this->enable_eagain_rearm();
  }

  /**
   * Prepares the recvmsg SQE.
   *
   * @see io_uring_prep_recvmsg
   */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    sqe.prep_recvmsg(socket_.native_handle(), message_.native_handle(),
                     message_flags_);
  }

 private:
  stream_socket_view socket_;
  mutable_message_view message_;
  unsigned message_flags_;
};

/**
 * io_uring sendmsg request.
 */
template <class Receiver>
class io_uring_sendmsg_operation
    : public detail::io_uring_receiver_operation<Receiver> {
 public:
  /**
   * Creates a sendmsg operation for a socket message.
   */
  io_uring_sendmsg_operation(io_uring_context& context,
                             stream_socket_view socket,
                             const_message_view message, unsigned message_flags,
                             Receiver receiver)
      : detail::io_uring_receiver_operation<Receiver>(context,
                                                      std::move(receiver)),
        socket_(socket),
        message_(message),
        message_flags_(message_flags) {
    this->enable_eagain_rearm();
  }

  /**
   * Prepares the sendmsg SQE.
   *
   * @see io_uring_prep_sendmsg
   */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    sqe.prep_sendmsg(socket_.native_handle(), message_.native_handle(),
                     message_flags_);
  }

 private:
  stream_socket_view socket_;
  const_message_view message_;
  unsigned message_flags_;
};

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_H_
