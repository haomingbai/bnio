/**
 * @file request_operation.h
 * @brief Native kqueue request initiation and readiness retry.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_REQUEST_OPERATION_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_REQUEST_OPERATION_H_

#include <bnio/async_io/bsd/kqueue_helper.h>

#include <cerrno>
#include <concepts>
#include <type_traits>
#include <utility>

namespace bnio::async_io::bsd_native {

/** @cond BNIO_DETAIL */
namespace detail {

/** Returns whether the result is a transient would-block (-EAGAIN or
 *  -EWOULDBLOCK) requiring another readiness round. */
[[nodiscard]] inline bool should_wait(int result) noexcept {
  return result == -EAGAIN || result == -EWOULDBLOCK;
}

/** Returns whether the operation must wait after @p result, preferring the
 *  request's own should_wait() when it provides one. */
template <class Request>
[[nodiscard]] bool should_wait(Request& request, int result) noexcept {
  if constexpr (requires { request.should_wait(result); }) {
    return request.should_wait(result);
  } else {
    return should_wait(result);
  }
}

/** Concept that detects whether a request can perform an immediate nonblocking
 *  I/O call before registering with kqueue for readiness. */
template <class Request>
concept has_start_io = requires(Request& req) {
  { req.start_io() } -> std::convertible_to<int>;
};

/** Concept that detects whether a request can skip its first native I/O call
 *  and park on readiness instead. */
template <class Request>
concept has_start_deferred = requires(Request& req) {
  { req.start_deferred() } -> std::convertible_to<int>;
};

}  // namespace detail
/** @endcond */

/**
 * Adapts a request to kevent registration and the post-readiness syscall.
 *
 * @tparam Request Supplies prepare(helper). Data requests also supply
 * start_io() and perform_io(), optionally start_deferred() and should_wait().
 * A poll only registers its mask. The derived operation owns admission and
 * delivery and must retain the request and its borrowed resources until then.
 */
template <class Request>
class kqueue_request_operation : public kqueue_io_operation_base {
 public:
  /** Describes the filters needed for this request. */
  void prepare(kqueue_helper& helper) noexcept override {
    request_.prepare(helper);
  }

  /** Reports whether the request performs a syscall after readiness. */
  [[nodiscard]] bool owns_io_step() const noexcept override {
    return detail::has_start_io<Request>;
  }

  /** Retries a data request after readiness. A plain poll returns zero. */
  [[nodiscard]] int perform_io() noexcept override {
    if constexpr (detail::has_start_io<Request>) return request_.perform_io();
    return 0;
  }

 protected:
  /** Constructs the request in the operation. */
  template <class R>
  explicit kqueue_request_operation(R&& request) noexcept(
      std::is_nothrow_constructible_v<Request, R>)
      : request_(std::forward<R>(request)) {}

  /**
   * Returns true if the initial result is terminal. When @p eager is false
   * only requests with start_deferred() may skip their first syscall.
   * Connect and positioned files still start on the submitting thread.
   */
  [[nodiscard]] bool try_complete(bool eager) noexcept {
    if constexpr (detail::has_start_io<Request>) {
      if constexpr (detail::has_start_deferred<Request>) {
        result = eager ? request_.start_io() : request_.start_deferred();
      } else {
        result = request_.start_io();
      }
      return !detail::should_wait(request_, result);
    }
    return false;
  }

  /** Retains the native request across readiness notifications. */
  Request request_;
};

}  // namespace bnio::async_io::bsd_native

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_REQUEST_OPERATION_H_
