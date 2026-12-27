/**
 * @file udp.cpp
 * @brief UDP socket RAII operations (open, close, bind, connect).
 */

#include <bnio/udp/socket.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <system_error>
#include <utility>

#include "socket_helpers.h"

namespace bnio::udp {

socket::~socket() noexcept { (void)close(); }

socket::socket(socket&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

socket& socket::operator=(socket&& other) noexcept {
  if (this != &other) {
    (void)close();
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

std::error_code socket::open(int family) noexcept {
  return detail::open_socket(fd_, family, SOCK_DGRAM, IPPROTO_UDP);
}

std::error_code socket::open(ip::udp protocol) noexcept {
  return detail::open_socket(fd_, protocol.version(), SOCK_DGRAM, IPPROTO_UDP);
}

std::error_code socket::bind(const ip::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
}

std::error_code socket::connect(const ip::endpoint& endpoint) noexcept {
  return view().connect(endpoint);
}

std::error_code socket::close() noexcept { return detail::close_socket(fd_); }

socket::native_handle_type socket::release() noexcept {
  return std::exchange(fd_, -1);
}

void socket::assign(native_handle_type fd) noexcept {
  detail::assign_socket(fd_, fd);
}

std::error_code socket::shutdown(int how) noexcept {
  return view().shutdown(how);
}

std::error_code socket::set_reuse_address(bool enabled) noexcept {
  return view().set_reuse_address(enabled);
}

std::error_code socket::local_endpoint(ip::endpoint& endpoint) const noexcept {
  return view().local_endpoint(endpoint);
}

std::error_code socket::remote_endpoint(ip::endpoint& endpoint) const noexcept {
  return view().remote_endpoint(endpoint);
}

}  // namespace bnio::udp
