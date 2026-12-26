/**
 * @file native_context.h
 * @brief Platform-native context type alias.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_

#include <bnio/io_context/config.h>

#if defined(BNIO_HAS_IO_CONTEXT_POSIX)
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/async_io/linux/detail/io_uring_request_operation.h>
#include <bnio/async_io/linux/io_uring_context_base.h>
#include <bnio/async_io/linux/io_uring_operations/poll.h>
#elif defined(BNIO_HAS_IO_CONTEXT_BSD)
#include <bnio/async_io/bsd/kqueue_context_base.h>
#include <bnio/async_io/bsd/kqueue_operations/detail/io_request.h>
#include <bnio/async_io/bsd/kqueue_operations/poll.h>
#else
#error \
    "bnio::detail::native_context: POSIX platform requires Linux or BSD backend."
#endif
#else
#error "bnio::detail::native_context requires a POSIX platform."
#endif

namespace bnio::detail {

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)

template <class Request>
using native_request_operation =
    async_io::linux_native::detail::io_uring_request_operation<Request>;
using native_poll_request = async_io::linux_native::io_uring_poll_request;
using native_context = async_io::linux_native::io_uring_context;
using native_context_options = async_io::linux_native::io_uring_context_options;
using native_operation_base = async_io::linux_native::io_uring_operation_base;
using native_io_operation_base =
    async_io::linux_native::io_uring_io_operation_base;
using native_task_queue_state =
    async_io::linux_native::io_uring_task_queue_state;

#elif defined(BNIO_HAS_IO_CONTEXT_BSD)

template <class Request>
using native_request_operation =
    async_io::bsd_native::detail::kqueue_request_operation<Request>;
using native_poll_request = async_io::bsd_native::kqueue_poll_request;
using native_context = async_io::bsd_native::kqueue_context;
using native_context_options = async_io::bsd_native::kqueue_context_options;
using native_operation_base = async_io::bsd_native::kqueue_operation_base;
using native_io_operation_base = async_io::bsd_native::kqueue_io_operation_base;
using native_task_queue_state = async_io::bsd_native::kqueue_task_queue_state;

#endif

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_CONTEXT_H_
