/**
 * @file request_operation.h
 * @brief SQE preparation and optional nonblocking completion of one request.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_REQUEST_OPERATION_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_REQUEST_OPERATION_H_

#include <bnio/async_io/linux/io_uring_context_base/operation_base.h>
#include <bnio/base/linux/submission_queue_entry.h>

#include <algorithm>
#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <cerrno>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::linux_native {

/** @cond BNIO_DETAIL */
namespace detail {

/** Translates a signed native result to a byte count for sockets and files. */
struct byte_result {
  /** Reports status with a count or a stopped completion. */
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  /** Maps a negative result to zero bytes. */
  template <class Receiver>
  static void set_value(Receiver&& receiver, std::error_code ec, int result,
                        unsigned) noexcept {
    bexec::set_value(std::forward<Receiver>(receiver), std::move(ec),
                     static_cast<std::size_t>(std::max(0, result)));
  }
};

}  // namespace detail
/** @endcond */

/**
 * Adapts one request to the io_uring worker interface.
 *
 * @tparam Request Supplies prepare(sqe) and optionally start_io(bool).
 * The derived operation handles admission and terminal delivery. Its request
 * stays at a stable address from SQE preparation through completion, including
 * any retries. Keep borrowed descriptors and buffers alive for that interval.
 */
template <class Request>
class io_uring_request_operation : public io_uring_io_operation_base {
 public:
  /** Prepares one SQE in place, rebinding request-owned storage on retry. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    request_.prepare(sqe);
  }

  /** Resubmits a transient would-block CQE through the worker I/O queue. */
  [[nodiscard]] bool rearm_on_eagain() const noexcept override { return true; }

 protected:
  /** Constructs the request in the operation. */
  template <class R>
  explicit io_uring_request_operation(R&& request) noexcept(
      std::is_nothrow_constructible_v<Request, R>)
      : request_(std::forward<R>(request)) {}

  /**
   * Runs required validation and, when @p eager is true, an optional probe.
   * Returns true for a terminal signed result. A missing probe or a
   * would-block result requests submission to the ring.
   */
  [[nodiscard]] bool try_complete(bool eager) noexcept {
    if constexpr (requires { request_.start_io(eager); }) {
      result = request_.start_io(eager);
      return result != -EAGAIN && result != -EWOULDBLOCK;
    }
    return false;
  }

  /** Owns all request data referenced by the SQE except borrowed buffers. */
  Request request_;
};

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_REQUEST_OPERATION_H_
