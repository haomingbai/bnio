/**
 * @file descriptor.h
 * @brief Descriptor setup shared by BSD wake pipes and kqueue operations.
 */

#pragma once
#ifndef BNIO_BASE_BSD_DETAIL_DESCRIPTOR_H_
#define BNIO_BASE_BSD_DETAIL_DESCRIPTOR_H_

#include <fcntl.h>

#include <cerrno>

namespace bnio::base::detail {

/** Enables O_NONBLOCK on the descriptor if not already set.
 *
 *  @return 0 on success, or a negative errno on failure.
 */
[[nodiscard]] inline int set_descriptor_nonblocking(int descriptor) noexcept {
  const int flags = ::fcntl(descriptor, F_GETFL, 0);
  if (flags < 0) {
    return -errno;
  }
  if ((flags & O_NONBLOCK) != 0) {
    return 0;
  }
  return ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -errno;
}

}  // namespace bnio::base::detail

#endif  // BNIO_BASE_BSD_DETAIL_DESCRIPTOR_H_
