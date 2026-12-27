/**
 * @file io_request.h
 * @brief Internal sender and receiver adapter for kqueue requests.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_IO_REQUEST_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_IO_REQUEST_H_

#include <bnio/async_io/bsd/kqueue_context_base.h>
#include <bnio/async_io/bsd/kqueue_operations/request_operation.h>
#include <bnio/common/error_code.h>
#include <bnio/common/stop_requested.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <concepts>
#include <system_error>
#include <type_traits>
#include <utility>

/** @cond BNIO_DETAIL */
namespace bnio::async_io::bsd_native::detail {

/** Operation for a request whose native call is attempted before readiness.
 *
 * `stopped_` marks the stop channel (abort or start-time token cancel);
 * execute() arbitrates it to set_stopped or operation_canceled. A negative
 * `result` surfaces through set_value(ec, ...).
 */
template <class Request, class Receiver>
class kqueue_ready_io_operation : public kqueue_request_operation<Request> {
  using base = kqueue_request_operation<Request>;

 public:
  /** Creates the operation bound to the context, request, and receiver. */
  kqueue_ready_io_operation(kqueue_context& context, Request request,
                            Receiver receiver)
      : base(std::move(request)),
        context_(&context),
        receiver_(std::move(receiver)) {}

  /** Records the submission failure errno as the completion result. */
  void complete_submit_error(int result_code) noexcept override {
    this->result = result_code;
  }

  /** Selects the stop channel for an aborting io_context::stop(). */
  void complete_submit_stopped() noexcept override { stopped_ = true; }

  /** Starts: checks the stop token, tries an immediate nonblocking I/O step,
   *  and otherwise publishes for passive preparation. */
  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      stopped_ = true;
      (void)context_->post(*this);
      return;
    }

    if (this->try_complete(true)) {
      (void)context_->post(*this);
    } else {
      context_->publish_io(*this);
    }
  }

  /**
   * Delivers the completion: `stopped_` yields set_stopped or
   * set_value(operation_canceled, -1, 0), otherwise the real result.
   * -1, not 0, because accept forwards `result` verbatim as a descriptor.
   */
  void execute() noexcept override {
    if (stopped_) {
      if (bnio::detail::stop_requested(receiver_)) {
        bexec::set_stopped(std::move(receiver_));
      } else {
        this->request_.set_value(
            std::move(receiver_),
            std::make_error_code(std::errc::operation_canceled), -1, 0);
      }
      return;
    }
    std::error_code ec = bnio::detail::empty_error_code;
    if (this->result < 0) {
      ec = std::error_code(-this->result, std::generic_category());
    }
    this->request_.set_value(std::move(receiver_), ec, this->result,
                             this->flags);
  }

 private:
  kqueue_context* context_;

  /** Receiver completed by this operation. */
  std::remove_cvref_t<Receiver> receiver_;

  /** Marks the stop channel; execute() arbitrates the final signal. */
  bool stopped_ = false;
};

/** Sender for a readiness-backed nonblocking request. */
template <class Request>
class kqueue_ready_io_sender {
 public:
  /** Completion signatures forwarded from the request type. */
  using completion_signatures = typename Request::completion_signatures;

  /** Creates a sender bound to the context and request. */
  kqueue_ready_io_sender(kqueue_context& context, Request request) noexcept
      : context_(&context), request_(std::move(request)) {}

  /** Connects to a receiver, moving the request into the operation. */
  template <class Receiver>
  auto connect(Receiver receiver) && {
    return kqueue_ready_io_operation<Request, std::remove_cvref_t<Receiver>>(
        *context_, std::move(request_), std::move(receiver));
  }

  /** Connects to a receiver, copying the request into the operation. */
  template <class Receiver>
    requires std::copy_constructible<Request>
  auto connect(Receiver receiver) const& {
    return kqueue_ready_io_operation<Request, std::remove_cvref_t<Receiver>>(
        *context_, request_, std::move(receiver));
  }

 private:
  kqueue_context* context_;
  Request request_;
};

}  // namespace bnio::async_io::bsd_native::detail
/** @endcond */

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_DETAIL_IO_REQUEST_H_
