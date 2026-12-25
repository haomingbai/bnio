/**
 * @file descriptor.h
 * @brief Shared POSIX descriptor flag operations.
 */

#pragma once
#ifndef BNIO_BASE_DETAIL_DESCRIPTOR_H_
#define BNIO_BASE_DETAIL_DESCRIPTOR_H_

#include <fcntl.h>

#include <cerrno>

namespace bnio::base::detail {

/** Enables O_NONBLOCK given the result of F_GETFL on this descriptor.
 *
 *  @return 0 on success, or a negative errno on failure.
 */
[[nodiscard]] inline int set_descriptor_nonblocking(int descriptor,
                                                    int flags) noexcept {
  if (flags < 0) {
    return -errno;
  }
  if ((flags & O_NONBLOCK) != 0) {
    return 0;
  }
  return ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -errno;
}

/** Queries the current status flags and enables O_NONBLOCK if needed. */
[[nodiscard]] inline int set_descriptor_nonblocking(int descriptor) noexcept {
  return set_descriptor_nonblocking(descriptor,
                                    ::fcntl(descriptor, F_GETFL, 0));
}

}  // namespace bnio::base::detail

#endif  // BNIO_BASE_DETAIL_DESCRIPTOR_H_
