/**
 * @file descriptor.h
 * @brief POSIX descriptor flag operations.
 */

#pragma once
#ifndef BNIO_BASE_DESCRIPTOR_H_
#define BNIO_BASE_DESCRIPTOR_H_

#include <bnio/base/config.h>

#if defined(BNIO_HAS_BASE_POSIX)

#include <fcntl.h>

#include <cerrno>

namespace bnio::base {

/**
 * Enables O_NONBLOCK given the result of F_GETFL on this descriptor.
 *
 * @param descriptor Borrowed POSIX file descriptor.
 * @param flags Current file status flags, or a failed F_GETFL result with
 *              errno still set by that call.
 * @return 0 on success, or a negative errno on failure.
 * @see fcntl(2)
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

/**
 * Queries the current status flags and enables O_NONBLOCK if needed.
 *
 * @param descriptor Borrowed POSIX file descriptor.
 * @return 0 on success, or a negative errno on failure.
 * @see fcntl(2)
 */
[[nodiscard]] inline int set_descriptor_nonblocking(int descriptor) noexcept {
  return set_descriptor_nonblocking(descriptor,
                                    ::fcntl(descriptor, F_GETFL, 0));
}

}  // namespace bnio::base

#endif  // defined(BNIO_HAS_BASE_POSIX)

#endif  // BNIO_BASE_DESCRIPTOR_H_
