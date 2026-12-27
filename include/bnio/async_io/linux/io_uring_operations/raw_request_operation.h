/**
 * @file raw_request_operation.h
 * @brief Passive io_uring request adapter for raw CQE receivers.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RAW_REQUEST_OPERATION_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RAW_REQUEST_OPERATION_H_

#include <bnio/async_io/detail/receiver_operation.h>
#include <bnio/async_io/linux/io_uring_context_base.h>
#include <bnio/async_io/linux/io_uring_operations/request_operation.h>

#include <utility>

namespace bnio::async_io::linux_native {

/**
 * Adapts a request to passive submission and raw CQE delivery.
 *
 * Inherits SQE preparation and would-block retry from
 * io_uring_request_operation. The shared receiver base handles stop tokens,
 * publication and submission failures. Raw delivery bypasses the request's
 * typed set_value conversion.
 *
 * @tparam Request Provides prepare(sqe) and optionally start_io(false) for
 *                 validation without probing the descriptor.
 * @tparam Receiver Accepts a raw (error_code, int, unsigned) value or stop.
 * @tparam AbortResult Payload for a context abort without a requested token.
 *                     Accept uses -1 because zero is a valid descriptor.
 */
template <class Request, class Receiver, int AbortResult = 0>
class io_uring_raw_request_operation
    : public async_io::detail::receiver_operation<
          io_uring_context, io_uring_request_operation<Request>, Receiver> {
  using base = async_io::detail::receiver_operation<
      io_uring_context, io_uring_request_operation<Request>, Receiver>;

 public:
  /** Moves the request and receiver into stable storage bound to @p context. */
  io_uring_raw_request_operation(io_uring_context& context, Request request,
                                 Receiver&& receiver)
      : base(context, std::move(receiver), std::move(request)) {}

  /** Checks the stop token and validates arguments without probing the fd. */
  void start() noexcept {
    this->start_or_post([this]() noexcept {
      const bool ready = this->try_complete(/*eager=*/false);
      this->flags = 0;
      // -EAGAIN requests submission. Only a CQE or submission error supplies
      // the signed result of a pending operation.
      if (!ready) this->result = 0;
      return ready;
    });
  }

  /** Delivers the signed result and flags, preserving native error values. */
  void execute() noexcept override { this->deliver(AbortResult); }
};

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RAW_REQUEST_OPERATION_H_
