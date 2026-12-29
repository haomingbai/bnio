/**
 * @file socket_view.cpp
 * @brief POSIX socket view operations.
 */

#include <bnio/async_io/ip/endpoint.h>
#include <bnio/async_io/local/socket_view.h>
#include <bnio/async_io/socket_view.h>
#include <bnio/base/socket.h>
#include <bnio/common/error_code.h>
#include <bnio/config/system.h>
#include <sys/socket.h>

#include <cerrno>
#include <system_error>

#include "native_address.h"

namespace bnio::async_io {
namespace {

std::error_code last_error() noexcept {
  return std::error_code(errno, std::generic_category());
}

std::error_code result_to_error_code(int result) noexcept {
  return result == 0 ? bnio::detail::empty_error_code : last_error();
}

template <class Endpoint>
std::error_code bind_socket(int descriptor, const Endpoint& endpoint) noexcept {
  const native::socket_address address(endpoint);
  if (!address.valid())
    return std::make_error_code(std::errc::invalid_argument);
  return result_to_error_code(
      ::bind(descriptor, address.data(), address.size()));
}

template <class Endpoint>
std::error_code connect_socket(int descriptor,
                               const Endpoint& endpoint) noexcept {
  const native::socket_address address(endpoint);
  if (!address.valid())
    return std::make_error_code(std::errc::invalid_argument);
  return result_to_error_code(
      ::connect(descriptor, address.data(), address.size()));
}

template <class Endpoint, class Decode>
std::error_code get_socket_endpoint(int descriptor, bool peer,
                                    Endpoint& endpoint,
                                    Decode decode) noexcept {
  sockaddr_storage storage{};
  auto* const address = reinterpret_cast<sockaddr*>(&storage);
  socklen_t size = sizeof(storage);
  const int result =
      peer ? bnio::base::peer_address(descriptor, address, &size)
           : bnio::base::local_address(descriptor, address, &size);
  if (result != 0) {
    endpoint = Endpoint{};
    return std::error_code(-result, std::generic_category());
  }
  const auto converted = decode(address, size);
  if (!converted) {
    endpoint = Endpoint{};
    return std::make_error_code(std::errc::address_family_not_supported);
  }
  endpoint = *converted;
  return bnio::detail::empty_error_code;
}

}  // namespace

std::error_code stream_socket_view::bind(
    const ip::endpoint& endpoint) noexcept {
  return bind_socket(native_handle(), endpoint);
}

std::error_code stream_socket_view::listen(int backlog) noexcept {
  return result_to_error_code(::listen(native_handle(), backlog));
}

std::error_code stream_socket_view::connect(
    const ip::endpoint& endpoint) noexcept {
  return connect_socket(native_handle(), endpoint);
}

std::error_code stream_socket_view::shutdown(int how) noexcept {
#if defined(BNIO_SYSTEM_DARWIN)
  if (how == SHUT_RDWR) {
    // XNU skips the write side if the read side is already shut down.
    const int fd = native_handle();
    const auto read_ec = result_to_error_code(::shutdown(fd, SHUT_RD));
    const auto write_ec = result_to_error_code(::shutdown(fd, SHUT_WR));
    return read_ec ? read_ec : write_ec;
  }
#endif
  return result_to_error_code(::shutdown(native_handle(), how));
}

std::error_code stream_socket_view::set_reuse_address(bool enabled) noexcept {
  const int value = enabled ? 1 : 0;
  return result_to_error_code(::setsockopt(
      native_handle(), SOL_SOCKET, SO_REUSEADDR, &value, sizeof(value)));
}

std::error_code stream_socket_view::local_endpoint(
    ip::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), false, endpoint,
                             native::make_endpoint);
}

std::error_code stream_socket_view::remote_endpoint(
    ip::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), true, endpoint,
                             native::make_endpoint);
}

std::error_code datagram_socket_view::bind(
    const ip::endpoint& endpoint) noexcept {
  return bind_socket(native_handle(), endpoint);
}

std::error_code datagram_socket_view::connect(
    const ip::endpoint& endpoint) noexcept {
  return connect_socket(native_handle(), endpoint);
}

std::error_code datagram_socket_view::shutdown(int how) noexcept {
  return result_to_error_code(::shutdown(native_handle(), how));
}

std::error_code datagram_socket_view::set_reuse_address(bool enabled) noexcept {
  const int value = enabled ? 1 : 0;
  return result_to_error_code(::setsockopt(
      native_handle(), SOL_SOCKET, SO_REUSEADDR, &value, sizeof(value)));
}

std::error_code datagram_socket_view::local_endpoint(
    ip::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), false, endpoint,
                             native::make_endpoint);
}

std::error_code datagram_socket_view::remote_endpoint(
    ip::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), true, endpoint,
                             native::make_endpoint);
}

std::error_code local::stream_socket_view::bind(
    const local::endpoint& endpoint) noexcept {
  return bind_socket(native_handle(), endpoint);
}

std::error_code local::stream_socket_view::listen(int backlog) noexcept {
  return result_to_error_code(::listen(native_handle(), backlog));
}

std::error_code local::stream_socket_view::connect(
    const local::endpoint& endpoint) noexcept {
  return connect_socket(native_handle(), endpoint);
}

std::error_code local::stream_socket_view::shutdown(int how) noexcept {
  return result_to_error_code(::shutdown(native_handle(), how));
}

std::error_code local::stream_socket_view::local_endpoint(
    local::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), false, endpoint,
                             native::make_local_endpoint);
}

std::error_code local::stream_socket_view::remote_endpoint(
    local::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), true, endpoint,
                             native::make_local_endpoint);
}

std::error_code local::datagram_socket_view::bind(
    const local::endpoint& endpoint) noexcept {
  return bind_socket(native_handle(), endpoint);
}

std::error_code local::datagram_socket_view::connect(
    const local::endpoint& endpoint) noexcept {
  return connect_socket(native_handle(), endpoint);
}

std::error_code local::datagram_socket_view::shutdown(int how) noexcept {
  return result_to_error_code(::shutdown(native_handle(), how));
}

std::error_code local::datagram_socket_view::local_endpoint(
    local::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), false, endpoint,
                             native::make_local_endpoint);
}

std::error_code local::datagram_socket_view::remote_endpoint(
    local::endpoint& endpoint) const noexcept {
  return get_socket_endpoint(native_handle(), true, endpoint,
                             native::make_local_endpoint);
}

}  // namespace bnio::async_io
