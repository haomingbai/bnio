/**
 * @file native_io.h
 * @brief Shared native descriptor helpers for kqueue operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_NATIVE_IO_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_NATIVE_IO_H_

#include <bnio/base/bsd/detail/descriptor.h>

#include <algorithm>
#include <climits>
#include <cstddef>

namespace bnio::async_io::bsd_native::detail {

/** Clamps the requested byte count to the maximum the native I/O syscalls
 *  accept (INT_MAX). */
[[nodiscard]] inline std::size_t bounded_io_size(std::size_t size) noexcept {
  return std::min(size, static_cast<std::size_t>(INT_MAX));
}

using bnio::base::detail::set_descriptor_nonblocking;

}  // namespace bnio::async_io::bsd_native::detail

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_NATIVE_IO_H_
