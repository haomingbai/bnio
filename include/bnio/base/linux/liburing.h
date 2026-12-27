/**
 * @file liburing.h
 * @brief liburing capability detection.
 */

#pragma once
#ifndef BNIO_BASE_LINUX_LIBURING_H_
#define BNIO_BASE_LINUX_LIBURING_H_

#if defined(__has_include)
#if __has_include(<linux/openat2.h>)
#include <linux/openat2.h>
#endif
#endif

#include <liburing.h>

#include <cstdint>

namespace bnio::base::detail {

/** Stores a 64-bit user data tag in an SQE. */
inline void io_uring_sqe_set_data64(io_uring_sqe* sqe,
                                    std::uint64_t data) noexcept {
  sqe->user_data = data;
}

/** Returns the 64-bit user data tag carried by a CQE. */
[[nodiscard]] inline std::uint64_t io_uring_cqe_get_data64(
    const io_uring_cqe* cqe) noexcept {
  return cqe->user_data;
}

}  // namespace bnio::base::detail

#endif  // BNIO_BASE_LINUX_LIBURING_H_
