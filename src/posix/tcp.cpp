/**
 * @file tcp.cpp
 * @brief TCP socket and acceptor RAII operations (open, close, bind, listen).
 */

#include <bnio/tcp.h>
#include <sys/socket.h>

#include <system_error>
#include <utility>

#include "../async_io/posix/socket.h"

namespace bnio::tcp {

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
  return async_io::detail::open_socket(fd_, family, SOCK_STREAM);
}

std::error_code socket::open(ip::tcp protocol) noexcept {
  return async_io::detail::open_socket(fd_, protocol.version(), SOCK_STREAM);
}

std::error_code socket::close() noexcept {
  return async_io::detail::close_socket(fd_);
}

socket::native_handle_type socket::release() noexcept {
  return std::exchange(fd_, -1);
}

void socket::assign(native_handle_type fd) noexcept {
  async_io::detail::assign_socket(fd_, fd);
}

std::error_code socket::bind(const ip::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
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

acceptor::~acceptor() noexcept { (void)close(); }

acceptor::acceptor(acceptor&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)) {}

acceptor& acceptor::operator=(acceptor&& other) noexcept {
  if (this != &other) {
    (void)close();
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

std::error_code acceptor::open(int family) noexcept {
  return async_io::detail::open_socket(fd_, family, SOCK_STREAM);
}

std::error_code acceptor::open(ip::tcp protocol) noexcept {
  return async_io::detail::open_socket(fd_, protocol.version(), SOCK_STREAM);
}

std::error_code acceptor::bind(const ip::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
}

std::error_code acceptor::listen(int backlog) noexcept {
  return view().listen(backlog);
}

std::error_code acceptor::local_endpoint(
    ip::endpoint& endpoint) const noexcept {
  return view().local_endpoint(endpoint);
}

std::error_code acceptor::close() noexcept {
  return async_io::detail::close_socket(fd_);
}

acceptor::native_handle_type acceptor::release() noexcept {
  return std::exchange(fd_, -1);
}

void acceptor::assign(native_handle_type fd) noexcept {
  async_io::detail::assign_socket(fd_, fd);
}

std::error_code acceptor::shutdown(int how) noexcept {
  return view().shutdown(how);
}

std::error_code acceptor::set_reuse_address(bool enabled) noexcept {
  return view().set_reuse_address(enabled);
}

}  // namespace bnio::tcp
