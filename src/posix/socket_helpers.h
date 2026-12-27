/**
 * @file socket_helpers.h
 * @brief Descriptor setup for the owning socket APIs.
 */

#pragma once
#ifndef BNIO_SRC_POSIX_SOCKET_HELPERS_H_
#define BNIO_SRC_POSIX_SOCKET_HELPERS_H_

#include <bnio/async_io/ip/native_family.h>
#include <bnio/base/descriptor.h>
#include <bnio/common/error_code.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#include <utility>

namespace bnio::detail {

inline std::error_code close_socket(int& socket) noexcept {
  const int fd = std::exchange(socket, -1);
  if (fd >= 0 && ::close(fd) != 0) return {errno, std::generic_category()};
  return bnio::detail::empty_error_code;
}

// assign() has no error channel. A failed adoption leaves the owner
// closed and preserves the setup error for an enclosing async_accept().
inline void assign_socket(int& socket, int fd) noexcept {
  if (socket != fd) (void)close_socket(socket);
  if (fd < 0) return;
  const int flags = ::fcntl(fd, F_GETFL, 0);
  const int result = base::set_descriptor_nonblocking(fd, flags);
  if (result == 0) {
    socket = fd;
    return;
  }
  socket = -1;
  // EBADF on the lookup means there was no descriptor to close. A
  // successful lookup followed by a failed change still transfers it.
  if (flags >= 0 || result != -EBADF) (void)::close(fd);
  errno = -result;
}

[[nodiscard]] inline std::error_code open_socket(int& socket, int family,
                                                 int type,
                                                 int protocol = 0) noexcept {
  if (socket >= 0) return bnio::detail::empty_error_code;
#ifdef SOCK_CLOEXEC
  type |= SOCK_CLOEXEC;
#endif
#ifdef SOCK_NONBLOCK
  type |= SOCK_NONBLOCK;
#endif
  const int fd = ::socket(family, type, protocol);
  if (fd < 0) return {errno, std::generic_category()};

#ifndef SOCK_CLOEXEC
  if (::fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
    const int error = errno;
    (void)::close(fd);
    return {error, std::generic_category()};
  }
#endif
#ifdef SOCK_NONBLOCK
  socket = fd;
#else
  assign_socket(socket, fd);
  if (socket < 0) return {errno, std::generic_category()};
#endif
  return bnio::detail::empty_error_code;
}

[[nodiscard]] inline std::error_code open_socket(
    int& socket, async_io::ip::address::version version, int type,
    int protocol = 0) noexcept {
  const int family = async_io::ip::native_family(version);
  if (family == AF_UNSPEC) return {EAFNOSUPPORT, std::generic_category()};
  return open_socket(socket, family, type, protocol);
}

}  // namespace bnio::detail

#endif  // BNIO_SRC_POSIX_SOCKET_HELPERS_H_
