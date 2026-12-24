/**
 * @file factories.h
 * @brief Linux native I/O sender factories.
 */

#ifndef BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FACTORIES_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FACTORIES_H_

#include <bnio/async_io/linux/detail/socket_request.h>
#include <bnio/detail/linux/io_context_native_io/file_factories.h>

namespace bnio::detail {

// Network (IP) factories — keyed on the generic views.
[[nodiscard]] inline auto make_stream_read_request(
    async_io::stream_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::receive_request(socket.native_handle(),
                                                         buffer.view(), flags);
}

[[nodiscard]] inline auto make_stream_write_request(
    async_io::stream_socket_view socket, const_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::send_request(
      socket.native_handle(), buffer.data(), buffer.size(), flags);
}

[[nodiscard]] inline auto make_datagram_receive_request(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::receive_request(socket.native_handle(),
                                                         buffer.view(), flags);
}

[[nodiscard]] inline auto make_datagram_send_request(
    async_io::datagram_socket_view socket, const_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::send_request(
      socket.native_handle(), buffer.data(), buffer.size(), flags);
}

[[nodiscard]] inline auto make_datagram_receive_from_request(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    ip::endpoint& endpoint, int flags) noexcept {
  return async_io::linux_native::detail::receive_from_request(
      socket.native_handle(), buffer.view(), endpoint, flags);
}

[[nodiscard]] inline auto make_datagram_send_to_request(
    async_io::datagram_socket_view socket, const_buffer buffer,
    const ip::endpoint& endpoint, int flags) noexcept {
  return async_io::linux_native::detail::send_to_request(
      socket.native_handle(), buffer.data(), buffer.size(), endpoint, flags);
}

[[nodiscard]] inline auto make_accept_request(
    async_io::stream_socket_view socket, int flags) noexcept {
  return async_io::linux_native::detail::accept_request(socket.native_handle(),
                                                        flags);
}

[[nodiscard]] inline auto make_connect_request(
    async_io::stream_socket_view socket,
    const ip::endpoint& endpoint) noexcept {
  return async_io::linux_native::detail::connect_request(socket.native_handle(),
                                                         endpoint);
}

// Local (AF_UNIX) factories — keyed on the local views; the plain
// send/recv models, never a network-specific model.
[[nodiscard]] inline auto make_local_stream_read_request(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::receive_request(socket.native_handle(),
                                                         buffer.view(), flags);
}

[[nodiscard]] inline auto make_local_stream_write_request(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::send_request(
      socket.native_handle(), buffer.data(), buffer.size(), flags);
}

[[nodiscard]] inline auto make_local_datagram_receive_request(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::receive_request(socket.native_handle(),
                                                         buffer.view(), flags);
}

[[nodiscard]] inline auto make_local_datagram_send_request(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    int flags) noexcept {
  return async_io::linux_native::detail::send_request(
      socket.native_handle(), buffer.data(), buffer.size(), flags);
}

[[nodiscard]] inline auto make_local_datagram_receive_from_request(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    async_io::local::endpoint& endpoint, int flags) noexcept {
  return async_io::linux_native::detail::receive_from_request(
      socket.native_handle(), buffer.view(), endpoint, flags);
}

[[nodiscard]] inline auto make_local_datagram_send_to_request(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    const async_io::local::endpoint& endpoint, int flags) noexcept {
  return async_io::linux_native::detail::send_to_request(
      socket.native_handle(), buffer.data(), buffer.size(), endpoint, flags);
}

[[nodiscard]] inline auto make_local_accept_request(
    async_io::local::stream_socket_view socket, int flags) noexcept {
  return async_io::linux_native::detail::accept_request(socket.native_handle(),
                                                        flags);
}

[[nodiscard]] inline auto make_local_connect_request(
    async_io::local::stream_socket_view socket,
    const async_io::local::endpoint& endpoint) noexcept {
  return async_io::linux_native::detail::connect_request(socket.native_handle(),
                                                         endpoint);
}

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FACTORIES_H_
