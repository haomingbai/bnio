/**
 * @file socket_request.h
 * @brief Linux nonblocking socket probes and io_uring submission requests.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_REQUEST_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_REQUEST_H_

#include <bnio/async_io/buffer_view.h>
#include <bnio/async_io/linux/io_uring_operations/helpers.h>
#include <bnio/async_io/linux/io_uring_operations/request_operation.h>
#include <bnio/async_io/linux/socket_address.h>
#include <sys/socket.h>
#include <sys/uio.h>

#include <cerrno>
#include <concepts>
#include <cstddef>
#include <system_error>
#include <utility>

namespace bnio::async_io::linux_native {

/** @cond BNIO_DETAIL */
namespace detail {

/** Normalizes a socket probe result. Interrupted calls fall back to the ring.
 */
inline int immediate_socket_result(ssize_t result) noexcept {
  if (result >= 0) return static_cast<int>(result);
  const int error = errno;
  return error == EINTR ? -EAGAIN : -error;
}

}  // namespace detail
/** @endcond */

/** One receive on a connected datagram or stream socket. */
class io_uring_receive_request : public detail::byte_result {
 public:
  /** Borrows the descriptor and writable buffer. */
  io_uring_receive_request(int descriptor, buffer_view buffer,
                           int flags) noexcept
      : descriptor_(descriptor), buffer_(buffer), flags_(flags) {}

  /** Prepares a recv SQE with the caller’s flags. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_recv(descriptor_, buffer_.data,
                  detail::bounded_io_size(buffer_.size), flags_);
  }

  /** Tries recv with MSG_DONTWAIT when eager. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    if (!eager) return -EAGAIN;
    return detail::immediate_socket_result(
        ::recv(descriptor_, buffer_.data, detail::bounded_io_size(buffer_.size),
               flags_ | MSG_DONTWAIT));
  }

 private:
  int descriptor_;
  buffer_view buffer_;
  int flags_;
};

/** One send on a connected datagram or stream socket. */
class io_uring_send_request : public detail::byte_result {
 public:
  /** Borrows the descriptor and payload, bounding the SQE length. */
  io_uring_send_request(int descriptor, const void* data, std::size_t size,
                        int flags) noexcept
      : descriptor_(descriptor),
        data_(data),
        size_(detail::bounded_io_size(size)),
        flags_(flags) {}

  /** Prepares a send SQE with the caller’s flags. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_send(descriptor_, data_, size_, flags_);
  }

  /** Tries send with MSG_DONTWAIT when eager. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    if (!eager) return -EAGAIN;
    return detail::immediate_socket_result(
        ::send(descriptor_, data_, size_, flags_ | MSG_DONTWAIT));
  }

 private:
  int descriptor_;
  const void* data_;
  unsigned size_;
  int flags_;
};

/**
 * Datagram receive with operation-owned address and message storage.
 * @tparam Endpoint An ip::endpoint or local::endpoint, borrowed through
 * completion. A successful receive updates it with the decoded peer.
 */
template <class Endpoint>
class io_uring_receive_from_request : public detail::byte_result {
 public:
  /** Borrows a buffer and destination for the decoded peer address. */
  io_uring_receive_from_request(int descriptor, buffer_view buffer,
                                Endpoint& endpoint, int flags) noexcept
      : descriptor_(descriptor),
        buffer_(buffer),
        endpoint_(&endpoint),
        flags_(flags) {}

  /** Binds the recvmsg vectors after the request reaches its final address. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    remote_address_ = {};
    buffer_entry_ = {buffer_.data, detail::bounded_io_size(buffer_.size)};
    message_ = {};
    message_.msg_name = &remote_address_;
    message_.msg_namelen = sizeof(remote_address_);
    message_.msg_iov = &buffer_entry_;
    message_.msg_iovlen = 1;
    sqe.prep_recvmsg(descriptor_, &message_, static_cast<unsigned>(flags_));
  }

  /** Tries recvfrom when eager and saves the returned address length. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    if (!eager) return -EAGAIN;
    message_.msg_namelen = sizeof(remote_address_);
    return detail::immediate_socket_result(::recvfrom(
        descriptor_, buffer_.data, detail::bounded_io_size(buffer_.size),
        flags_ | MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&remote_address_),
        &message_.msg_namelen));
  }

  /** Decodes the peer only on success and reports a zero count on failure. */
  template <class Receiver>
  void set_value(Receiver&& receiver, std::error_code ec, int result,
                 unsigned flags) noexcept {
    if (!ec && !update_remote_endpoint()) {
      ec = std::make_error_code(std::errc::address_family_not_supported);
      result = 0;
    }
    detail::byte_result::set_value(std::forward<Receiver>(receiver), ec, result,
                                   flags);
  }

  /**
   * Decodes a successful receive into the borrowed endpoint.
   * @return False if the address is invalid. This resets the endpoint while
   *         leaving the choice of completion policy to the caller.
   */
  [[nodiscard]] bool update_remote_endpoint() noexcept {
    const auto* address = reinterpret_cast<const sockaddr*>(&remote_address_);
    const auto endpoint = decode(address, message_.msg_namelen);
    if (!endpoint) {
      *endpoint_ = Endpoint{};
      return false;
    }
    *endpoint_ = *endpoint;
    return true;
  }

 private:
  static auto decode(const sockaddr* address, socklen_t size) noexcept {
    if constexpr (std::same_as<Endpoint, ip::endpoint>) {
      return make_endpoint(address, size);
    } else {
      return make_local_endpoint(address, size);
    }
  }

  int descriptor_;
  buffer_view buffer_;
  Endpoint* endpoint_;
  sockaddr_storage remote_address_{};
  iovec buffer_entry_{};
  msghdr message_{};
  int flags_;
};

/** Datagram send with an owned copy of the native destination. */
class io_uring_send_to_request : public detail::byte_result {
 public:
  /** Copies the endpoint and borrows the payload. */
  template <class Endpoint>
  io_uring_send_to_request(int descriptor, const void* data, std::size_t size,
                           const Endpoint& endpoint, int flags) noexcept
      : descriptor_(descriptor),
        data_(data),
        size_(detail::bounded_io_size(size)),
        flags_(flags),
        remote_address_(endpoint) {}

  /** Binds the sendmsg vectors after the request reaches its final address. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    buffer_entry_ = {const_cast<void*>(data_), size_};
    message_ = {};
    message_.msg_name = remote_address_.data();
    message_.msg_namelen = remote_address_.size();
    message_.msg_iov = &buffer_entry_;
    message_.msg_iovlen = 1;
    sqe.prep_sendmsg(descriptor_, &message_, static_cast<unsigned>(flags_));
  }

  /** Checks the explicit destination before either sendto or submission. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    if (!remote_address_.valid()) return -EINVAL;
    if (!eager) return -EAGAIN;
    return detail::immediate_socket_result(
        ::sendto(descriptor_, data_, size_, flags_ | MSG_DONTWAIT,
                 remote_address_.data(), remote_address_.size()));
  }

 private:
  int descriptor_;
  const void* data_;
  unsigned size_;
  int flags_;
  socket_address remote_address_;
  iovec buffer_entry_{};
  msghdr message_{};
};

/** Submission-only accept on a listening descriptor. */
class io_uring_accept_request {
 public:
  /** Reports the accepted descriptor or a stopped completion. */
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(std::error_code, int),
                                   bexec::set_stopped_t()>;

  /** Stores the listener and native accept flags. */
  io_uring_accept_request(int descriptor, int flags) noexcept
      : descriptor_(descriptor), flags_(flags) {}

  /** Prepares accept without requesting a peer address. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    prepare_with_peer(sqe, nullptr, nullptr);
  }

  /**
   * Prepares accept with optional borrowed peer storage.
   * Keep @p address and @p size alive through the CQE, or pass two null
   * pointers. Restore the address capacity in @p size before each attempt.
   */
  void prepare_with_peer(bnio::base::submission_queue_entry& sqe,
                         sockaddr* address, socklen_t* size) noexcept {
    sqe.prep_accept(descriptor_, address, size, flags_);
  }

  /** Forwards the signed descriptor, preserving negative failure values. */
  template <class Receiver>
  void set_value(Receiver&& receiver, std::error_code ec, int result,
                 unsigned) noexcept {
    bexec::set_value(std::forward<Receiver>(receiver), std::move(ec),
                     std::move(result));
  }

 private:
  int descriptor_;
  int flags_;
};

/** Submission-only connect with an owned destination address. */
class io_uring_connect_request {
 public:
  /** Reports connection status or a stopped completion. */
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(std::error_code),
                                   bexec::set_stopped_t()>;

  /** Encodes an IP destination. */
  io_uring_connect_request(int descriptor,
                           const ip::endpoint& endpoint) noexcept
      : descriptor_(descriptor), address_(endpoint) {}

  /** Encodes a local socket destination. */
  io_uring_connect_request(int descriptor,
                           const local::endpoint& endpoint) noexcept
      : descriptor_(descriptor), address_(endpoint) {}

  /** Validates the destination before handing the connect to the ring. */
  [[nodiscard]] int start_io(bool) const noexcept {
    return address_.valid() ? -EAGAIN : -EINVAL;
  }

  /** Prepares connect against the stored address. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_connect(descriptor_, address_.data(), address_.size());
  }

  /** Delivers the connection status. */
  template <class Receiver>
  void set_value(Receiver&& receiver, std::error_code ec, int,
                 unsigned) noexcept {
    bexec::set_value(std::forward<Receiver>(receiver), std::move(ec));
  }

 private:
  int descriptor_;
  socket_address address_;
};

}  // namespace bnio::async_io::linux_native
#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_SOCKET_REQUEST_H_
