/**
 * @file io_uring_request_operation.h
 * @brief SQE preparation and optional nonblocking completion of one request.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_REQUEST_OPERATION_H_
#define BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_REQUEST_OPERATION_H_

#include <bnio/async_io/linux/io_uring_context_base/operation_base.h>
#include <bnio/base/linux/submission_queue_entry.h>

#include <algorithm>
#include <bexec/receiver.hpp>
#include <cerrno>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::linux_native::detail {

// Socket and file requests both translate a signed native byte count.
struct byte_result {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  template <class Receiver>
  static void set_value(Receiver&& receiver, std::error_code ec, int result,
                        unsigned) noexcept {
    bexec::set_value(std::forward<Receiver>(receiver), std::move(ec),
                     static_cast<std::size_t>(std::max(0, result)));
  }
};

template <class Request>
class io_uring_request_operation : public io_uring_io_operation_base {
 public:
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    request_.prepare(sqe);
  }

  [[nodiscard]] bool rearm_on_eagain() const noexcept override { return true; }

 protected:
  template <class R>
  explicit io_uring_request_operation(R&& request) noexcept(
      std::is_nothrow_constructible_v<Request, R>)
      : request_(std::forward<R>(request)) {}

  [[nodiscard]] bool try_complete(bool eager) noexcept {
    if constexpr (requires { request_.start_io(eager); }) {
      result = request_.start_io(eager);
      return result != -EAGAIN && result != -EWOULDBLOCK;
    }
    return false;
  }

  Request request_;
};

}  // namespace bnio::async_io::linux_native::detail

#endif  // BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_REQUEST_OPERATION_H_
