/**
 * @file native_context.h
 * @brief Platform-native context types and worker startup error mapping.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_

#include <bnio/io_context/config.h>

#include <system_error>

#if defined(BNIO_HAS_IO_CONTEXT_POSIX)
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/async_io/linux/io_uring_context_base.h>
#include <bnio/async_io/linux/io_uring_operations/poll.h>
#include <bnio/async_io/linux/io_uring_operations/request_operation.h>
#elif defined(BNIO_HAS_IO_CONTEXT_BSD)
#include <bnio/async_io/bsd/kqueue_context_base.h>
#include <bnio/async_io/bsd/kqueue_operations/poll.h>
#include <bnio/async_io/bsd/kqueue_operations/request_operation.h>
#else
#error \
    "bnio::detail::native_context: POSIX platform requires Linux or BSD backend."
#endif
#else
#error "bnio::detail::native_context requires a POSIX platform."
#endif

/** @cond BNIO_DETAIL */
namespace bnio::detail {

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)

template <class Request>
using native_request_operation =
    async_io::linux_native::io_uring_request_operation<Request>;
using native_poll_request = async_io::linux_native::io_uring_poll_request;
using native_context = async_io::linux_native::io_uring_context;
using native_context_options = async_io::linux_native::io_uring_context_options;
using native_operation_base = async_io::linux_native::io_uring_operation_base;
using native_io_operation_base =
    async_io::linux_native::io_uring_io_operation_base;
using native_task_queue_state =
    async_io::linux_native::io_uring_task_queue_state;
inline constexpr bool default_enable_immediate_io = false;

// Only a failed queue_init() at the high-level run() boundary is mapped.
// The native context still exposes the kernel's original negative errno.
[[nodiscard]] inline std::error_code map_native_open_error(int) noexcept {
  return std::make_error_code(std::errc::not_enough_memory);
}

#elif defined(BNIO_HAS_IO_CONTEXT_BSD)

template <class Request>
using native_request_operation =
    async_io::bsd_native::kqueue_request_operation<Request>;
using native_poll_request = async_io::bsd_native::kqueue_poll_request;
using native_context = async_io::bsd_native::kqueue_context;
using native_context_options = async_io::bsd_native::kqueue_context_options;
using native_operation_base = async_io::bsd_native::kqueue_operation_base;
using native_io_operation_base = async_io::bsd_native::kqueue_io_operation_base;
using native_task_queue_state = async_io::bsd_native::kqueue_task_queue_state;
inline constexpr bool default_enable_immediate_io = true;

[[nodiscard]] inline std::error_code map_native_open_error(
    int open_result) noexcept {
  return std::error_code(-open_result, std::generic_category());
}

#endif

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_
