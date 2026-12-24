/**
 * @file kqueue_receiver_operation.h
 * @brief Internal kqueue receiver operation state.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_DETAIL_KQUEUE_RECEIVER_OPERATION_H_
#define BNIO_ASYNC_IO_BSD_DETAIL_KQUEUE_RECEIVER_OPERATION_H_

#include <bnio/async_io/bsd/kqueue_context_base.h>
#include <bnio/async_io/detail/receiver_operation.h>

namespace bnio::async_io::bsd_native::detail {

/** Raw result and flags delivery for the kqueue worker. */
template <class Receiver>
using kqueue_receiver_operation =
    async_io::detail::receiver_operation<kqueue_context,
                                         kqueue_io_operation_base, Receiver>;

}  // namespace bnio::async_io::bsd_native::detail

#endif  // BNIO_ASYNC_IO_BSD_DETAIL_KQUEUE_RECEIVER_OPERATION_H_
