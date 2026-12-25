/**
 * @file local.cpp
 * @brief Local (AF_UNIX) socket and acceptor RAII operations.
 */

#include <bnio/local/acceptor.h>
#include <bnio/local/socket.h>
#include <sys/socket.h>

#include <system_error>
#include <utility>

#include "../async_io/posix/socket.h"

namespace bnio::local {

stream_socket::~stream_socket() noexcept { (void)close(); }

stream_socket::stream_socket(stream_socket&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)) {}

stream_socket& stream_socket::operator=(stream_socket&& other) noexcept {
  if (this != &other) {
    (void)close();
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

std::error_code stream_socket::open(
    async_io::local::stream_protocol protocol) noexcept {
  return async_io::detail::open_socket(fd_, protocol.family(), protocol.type(),
                                       protocol.protocol());
}

std::error_code stream_socket::bind(
    const async_io::local::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
}

std::error_code stream_socket::close() noexcept {
  return async_io::detail::close_socket(fd_);
}

stream_socket::native_handle_type stream_socket::release() noexcept {
  return std::exchange(fd_, -1);
}

void stream_socket::assign(native_handle_type fd) noexcept {
  async_io::detail::assign_socket(fd_, fd);
}

std::error_code stream_socket::shutdown(int how) noexcept {
  return view().shutdown(how);
}

std::error_code stream_socket::local_endpoint(
    async_io::local::endpoint& endpoint) const noexcept {
  return view().local_endpoint(endpoint);
}

std::error_code stream_socket::remote_endpoint(
    async_io::local::endpoint& endpoint) const noexcept {
  return view().remote_endpoint(endpoint);
}

stream_acceptor::~stream_acceptor() noexcept { (void)close(); }

stream_acceptor::stream_acceptor(stream_acceptor&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)) {}

stream_acceptor& stream_acceptor::operator=(stream_acceptor&& other) noexcept {
  if (this != &other) {
    (void)close();
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

std::error_code stream_acceptor::open(
    async_io::local::stream_protocol protocol) noexcept {
  return async_io::detail::open_socket(fd_, protocol.family(), protocol.type(),
                                       protocol.protocol());
}

std::error_code stream_acceptor::bind(
    const async_io::local::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
}

std::error_code stream_acceptor::listen(int backlog) noexcept {
  return view().listen(backlog);
}

std::error_code stream_acceptor::local_endpoint(
    async_io::local::endpoint& endpoint) const noexcept {
  return view().local_endpoint(endpoint);
}

std::error_code stream_acceptor::close() noexcept {
  return async_io::detail::close_socket(fd_);
}

stream_acceptor::native_handle_type stream_acceptor::release() noexcept {
  return std::exchange(fd_, -1);
}

void stream_acceptor::assign(native_handle_type fd) noexcept {
  async_io::detail::assign_socket(fd_, fd);
}

datagram_socket::~datagram_socket() noexcept { (void)close(); }

datagram_socket::datagram_socket(datagram_socket&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)) {}

datagram_socket& datagram_socket::operator=(datagram_socket&& other) noexcept {
  if (this != &other) {
    (void)close();
    fd_ = std::exchange(other.fd_, -1);
  }
  return *this;
}

std::error_code datagram_socket::open(
    async_io::local::datagram_protocol protocol) noexcept {
  return async_io::detail::open_socket(fd_, protocol.family(), protocol.type(),
                                       protocol.protocol());
}

std::error_code datagram_socket::bind(
    const async_io::local::endpoint& endpoint) noexcept {
  return view().bind(endpoint);
}

std::error_code datagram_socket::connect(
    const async_io::local::endpoint& endpoint) noexcept {
  return view().connect(endpoint);
}

std::error_code datagram_socket::close() noexcept {
  return async_io::detail::close_socket(fd_);
}

datagram_socket::native_handle_type datagram_socket::release() noexcept {
  return std::exchange(fd_, -1);
}

void datagram_socket::assign(native_handle_type fd) noexcept {
  async_io::detail::assign_socket(fd_, fd);
}

std::error_code datagram_socket::shutdown(int how) noexcept {
  return view().shutdown(how);
}

std::error_code datagram_socket::local_endpoint(
    async_io::local::endpoint& endpoint) const noexcept {
  return view().local_endpoint(endpoint);
}

std::error_code datagram_socket::remote_endpoint(
    async_io::local::endpoint& endpoint) const noexcept {
  return view().remote_endpoint(endpoint);
}

}  // namespace bnio::local
