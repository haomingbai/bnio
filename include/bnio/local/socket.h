/**
 * @file socket.h
 * @brief RAII local (AF_UNIX) socket owners.
 */

#pragma once
#ifndef BNIO_LOCAL_SOCKET_H_
#define BNIO_LOCAL_SOCKET_H_

#include <bnio/async_io/local/socket_view.h>
#include <bnio/buffer.h>
#include <bnio/export.h>
#include <bnio/local/protocol.h>
#include <sys/socket.h>

#include <system_error>
#include <utility>

namespace bnio::local {

/**
 * Move-only RAII owner for a native local stream socket.
 *
 * Use view() for a non-owning async_io::local::stream_socket_view.
 */
class BNIO_EXPORT stream_socket {
 public:
  /**
   * Native stream socket descriptor type.
   */
  using native_handle_type =
      async_io::local::stream_socket_view::native_handle_type;

  /**
   * Creates a closed socket owner.
   */
  stream_socket() noexcept = default;

  /**
   * Adopts @p fd as in assign(). Check is_open() before use.
   */
  explicit stream_socket(native_handle_type fd) noexcept { assign(fd); }

  /**
   * Closes the owned descriptor, if any.
   */
  ~stream_socket() noexcept;

  /**
   * Copy construction is disabled; the socket owns a descriptor.
   */
  stream_socket(const stream_socket&) = delete;

  /**
   * Copy assignment is disabled; the socket owns a descriptor.
   */
  stream_socket& operator=(const stream_socket&) = delete;

  /**
   * Moves descriptor ownership from another socket.
   */
  stream_socket(stream_socket&& other) noexcept;

  /**
   * Closes the current descriptor, then moves ownership from @p other.
   */
  stream_socket& operator=(stream_socket&& other) noexcept;

  /**
   * Returns the owned native descriptor, or -1 when closed.
   */
  [[nodiscard]] native_handle_type native_handle() const noexcept {
    return fd_;
  }

  /**
   * Alias of native_handle().
   */
  [[nodiscard]] native_handle_type get_native_handle() const noexcept {
    return native_handle();
  }

  /**
   * Returns whether a descriptor is currently owned.
   */
  [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

  /**
   * Returns a non-owning view of the owned descriptor.
   */
  [[nodiscard]] async_io::local::stream_socket_view view() const noexcept {
    return async_io::local::stream_socket_view(fd_);
  }

  /**
   * Returns *this; the stream is its own next layer.
   */
  [[nodiscard]] stream_socket& next_layer() noexcept { return *this; }

  /**
   * Const overload; returns *this.
   */
  [[nodiscard]] const stream_socket& next_layer() const noexcept {
    return *this;
  }

  /**
   * Returns *this; the stream is its own lowest layer.
   */
  [[nodiscard]] stream_socket& lowest_layer() noexcept { return *this; }

  /**
   * Const overload; returns *this.
   */
  [[nodiscard]] const stream_socket& lowest_layer() const noexcept {
    return *this;
  }

  /**
   * Reads until the buffer is full, EOF or an error.
   * @pre Flags must consume and store the reported bytes. Use
   * async_read_some() for MSG_PEEK. MSG_TRUNC is unsupported here.
   */
  template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
  [[nodiscard]] auto async_read(Scheduler scheduler, Buffer&& buffer,
                                int flags = 0);

  /** One read attempt; short reads are returned as-is. */
  template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
  [[nodiscard]] auto async_read_some(Scheduler scheduler, Buffer&& buffer,
                                     int flags = 0);

  /**
   * Creates a sender that writes the whole buffer, retrying short writes
   * until complete or an error/stopped signal occurs.
   */
  template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
  [[nodiscard]] auto async_write(Scheduler scheduler, Buffer&& buffer,
                                 int flags = 0);

  /**
   * Creates a sender for one write operation without retrying short writes.
   */
  template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
  [[nodiscard]] auto async_write_some(Scheduler scheduler, Buffer&& buffer,
                                      int flags = 0);

  /**
   * Creates a sender that connects this socket to @p endpoint via
   * @p scheduler.
   */
  template <class Scheduler>
  [[nodiscard]] auto async_connect(Scheduler scheduler,
                                   const async_io::local::endpoint& endpoint);

  /**
   * Opens a local stream socket for a local stream protocol tag.
   */
  [[nodiscard]] std::error_code open(
      async_io::local::stream_protocol protocol) noexcept;

  /**
   * Binds to @p endpoint; an endpoint that cannot convert to sockaddr_un
   * reports std::errc::invalid_argument without a syscall.
   */
  [[nodiscard]] std::error_code bind(
      const async_io::local::endpoint& endpoint) noexcept;

  /**
   * Closes the owned descriptor, if any.
   *
   * Does not cancel operations already in flight; they complete normally.
   */
  [[nodiscard]] std::error_code close() noexcept;

  /**
   * Releases ownership and returns the native descriptor.
   */
  [[nodiscard]] native_handle_type release() noexcept;

  /**
   * Adopts a valid socket, closing any different descriptor already owned.
   * Enables non-blocking mode even on reassignment of the same descriptor.
   * Leaves FD_CLOEXEC unchanged. On setup failure the transferred socket is
   * closed and is_open() returns false. A negative @p fd clears the owner.
   */
  void assign(native_handle_type fd) noexcept;

  /** Shuts down socket send and/or receive operations. */
  [[nodiscard]] std::error_code shutdown(int how) noexcept;

  /**
   * Stores the locally bound endpoint; an unnamed socket is reset to the
   * unspecified kind.
   */
  [[nodiscard]] std::error_code local_endpoint(
      async_io::local::endpoint& endpoint) const noexcept;

  /**
   * Stores the connected peer endpoint; an unnamed peer is reset to the
   * unspecified kind.
   */
  [[nodiscard]] std::error_code remote_endpoint(
      async_io::local::endpoint& endpoint) const noexcept;

 private:
  native_handle_type fd_ = -1;
};

/**
 * Move-only RAII owner for a native local datagram socket.
 *
 * Every async operation transfers exactly one datagram; no operation retries
 * with write-all/read-all. connect() sets the default peer for
 * async_send()/async_receive(); async_send_to()/async_receive_from()
 * address each datagram explicitly.
 */
class BNIO_EXPORT datagram_socket {
 public:
  /**
   * Native datagram socket descriptor type.
   */
  using native_handle_type =
      async_io::local::datagram_socket_view::native_handle_type;

  /**
   * Creates a closed socket owner.
   */
  datagram_socket() noexcept = default;

  /**
   * Adopts @p fd as in assign(). Check is_open() before use.
   */
  explicit datagram_socket(native_handle_type fd) noexcept { assign(fd); }

  /**
   * Closes the owned descriptor, if any.
   */
  ~datagram_socket() noexcept;

  datagram_socket(const datagram_socket&) = delete;
  datagram_socket& operator=(const datagram_socket&) = delete;

  /**
   * Moves descriptor ownership from @p other, leaving @p other closed.
   */
  datagram_socket(datagram_socket&& other) noexcept;

  /**
   * Moves descriptor ownership from @p other, closing any descriptor this
   * socket held; @p other is left closed.
   */
  datagram_socket& operator=(datagram_socket&& other) noexcept;

  /**
   * Returns the owned native descriptor, or -1 when closed.
   */
  [[nodiscard]] native_handle_type native_handle() const noexcept {
    return fd_;
  }

  /**
   * Alias of native_handle().
   */
  [[nodiscard]] native_handle_type get_native_handle() const noexcept {
    return native_handle();
  }

  /**
   * Returns whether a descriptor is currently owned.
   */
  [[nodiscard]] bool is_open() const noexcept { return fd_ >= 0; }

  /**
   * Returns a non-owning local datagram socket view of this socket.
   */
  [[nodiscard]] async_io::local::datagram_socket_view view() const noexcept {
    return async_io::local::datagram_socket_view(fd_);
  }

  /**
   * Opens a local datagram socket for a local datagram protocol tag.
   */
  [[nodiscard]] std::error_code open(
      async_io::local::datagram_protocol protocol) noexcept;

  /**
   * Binds to @p endpoint; an endpoint that cannot convert to sockaddr_un
   * reports std::errc::invalid_argument without a syscall.
   */
  [[nodiscard]] std::error_code bind(
      const async_io::local::endpoint& endpoint) noexcept;

  /**
   * Sets the default peer used by send/receive operations.
   */
  [[nodiscard]] std::error_code connect(
      const async_io::local::endpoint& endpoint) noexcept;

  /**
   * Closes the socket and returns any ::close error; the socket is left
   * closed either way.
   *
   * Does not cancel operations already in flight; they complete normally.
   */
  [[nodiscard]] std::error_code close() noexcept;

  /**
   * Releases ownership, leaving this socket closed.
   */
  [[nodiscard]] native_handle_type release() noexcept;

  /**
   * Adopts a valid socket, closing any different descriptor already owned.
   * Enables non-blocking mode even on reassignment of the same descriptor.
   * Leaves FD_CLOEXEC unchanged. On setup failure the transferred socket is
   * closed and is_open() returns false. A negative @p fd clears the owner.
   */
  void assign(native_handle_type fd) noexcept;

  /**
   * Shuts down socket send and/or receive operations.
   */
  [[nodiscard]] std::error_code shutdown(int how) noexcept;

  /**
   * Stores the locally bound endpoint; an unnamed socket is reset to the
   * unspecified kind.
   */
  [[nodiscard]] std::error_code local_endpoint(
      async_io::local::endpoint& endpoint) const noexcept;

  /**
   * Stores the connected peer endpoint; an unnamed peer is reset to the
   * unspecified kind.
   */
  [[nodiscard]] std::error_code remote_endpoint(
      async_io::local::endpoint& endpoint) const noexcept;

  /**
   * Sends exactly one datagram from @p buffer to the default peer set by
   * connect().
   */
  template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
  [[nodiscard]] auto async_send(Scheduler scheduler, Buffer&& buffer,
                                int flags = 0);

  /**
   * Receives exactly one datagram into @p buffer from the default peer.
   */
  template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
  [[nodiscard]] auto async_receive(Scheduler scheduler, Buffer&& buffer,
                                   int flags = 0);

  /**
   * Sends one datagram to @p endpoint. With io_context an invalid
   * destination reports invalid_argument even if a default peer is set.
   */
  template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
  [[nodiscard]] auto async_send_to(Scheduler scheduler, Buffer&& buffer,
                                   const async_io::local::endpoint& endpoint,
                                   int flags = 0);

  /**
   * Receives one datagram into @p buffer and stores the source endpoint in
   * @p endpoint.
   */
  template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
  [[nodiscard]] auto async_receive_from(Scheduler scheduler, Buffer&& buffer,
                                        async_io::local::endpoint& endpoint,
                                        int flags = 0);

 private:
  native_handle_type fd_ = -1;
};

}  // namespace bnio::local

#endif  // BNIO_LOCAL_SOCKET_H_
