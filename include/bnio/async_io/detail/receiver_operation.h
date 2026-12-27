/**
 * @file receiver_operation.h
 * @brief Shared startup and delivery for native result/flags operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_DETAIL_RECEIVER_OPERATION_H_
#define BNIO_ASYNC_IO_DETAIL_RECEIVER_OPERATION_H_

#include <bnio/common/error_code.h>
#include <bnio/common/status_value.h>
#include <bnio/common/stop_requested.h>

#include <bexec/receiver.hpp>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::detail {

/** Owns the raw receiver. The platform base supplies the intrusive links,
 *  signed result and flags for the current attempt. */
template <class Context, class Base, class Receiver>
class receiver_operation : public Base {
 public:
  /** Posts a pre-cancelled request or publishes it for native preparation. */
  void start() noexcept { start_io(0); }

  /** Discards the previous attempt’s result and flags on a failed retry. */
  void complete_submit_error(int error) noexcept override {
    this->result = error;
    this->flags = 0;
  }

  /** Marks an abort for stop-token arbitration at delivery. */
  void complete_submit_stopped() noexcept override { stopped_ = true; }

  /** Delivers the raw result, or zero on a non-descriptor abort. */
  void execute() noexcept override { deliver(0); }

 protected:
  /** Moves the receiver into its final storage before publication. */
  receiver_operation(Context& context, Receiver&& receiver) noexcept(
      std::is_nothrow_move_constructible_v<Receiver>)
      : context_(&context), receiver_(std::move(receiver)) {}

  /** Initializes the platform base with a request before publication. */
  template <class Request>
  receiver_operation(Context& context, Receiver&& receiver, Request&& request)
      : Base(std::forward<Request>(request)),
        context_(&context),
        receiver_(std::move(receiver)) {}

  /** Posts a validation error after checking the receiver's stop token. */
  void start_io(int error) noexcept {
    start_or_post([this, error]() noexcept {
      if (!error) return false;
      complete_submit_error(error);
      return true;
    });
  }

  /** Runs validation only for live requests. A ready result goes to the CPU
   *  queue. Neither publication path may touch the operation afterwards. */
  template <class Ready>
  void start_or_post(Ready ready) noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      stopped_ = true;
    } else if (!ready()) {
      context_->publish_io(*this);
      return;
    }
    (void)context_->post(*this);
  }

  /** A native error, including ECANCELED, remains a value. Only an explicit
   *  abort can select stopped. Accept must use an invalid descriptor. */
  void deliver(int abort_result) noexcept {
    if (stopped_) {
      if (bnio::detail::stop_requested(receiver_)) {
        bexec::set_stopped(std::move(receiver_));
      } else {
        bnio::detail::set_status_value(
            std::move(receiver_),
            std::make_error_code(std::errc::operation_canceled), abort_result,
            0U);
      }
      return;
    }
    const auto ec = this->result < 0 ? std::error_code(-this->result,
                                                       std::generic_category())
                                     : bnio::detail::empty_error_code;
    bnio::detail::set_status_value(std::move(receiver_), ec, this->result,
                                   this->flags);
  }

  /** Whether an endpoint can be read from a completed native request. */
  [[nodiscard]] bool succeeded() const noexcept {
    return !stopped_ && this->result >= 0;
  }

 private:
  Context* context_;
  std::remove_cvref_t<Receiver> receiver_;
  bool stopped_ = false;
};

/** Adapts a raw poll completion to the typed mask sender. */
template <class Receiver>
struct poll_receiver {
  /** Receiver expecting a zero mask on every error. */
  Receiver receiver;

  /** Exposes the downstream stop token to the raw operation. */
  [[nodiscard]] auto get_env() const noexcept {
    return bexec::get_env(receiver);
  }

  /** A negative result must never wrap into a successful ready mask. */
  void set_value(std::error_code ec, int result, unsigned) noexcept {
    bnio::detail::set_status_value(std::move(receiver), ec,
                                   ec ? 0u : static_cast<unsigned>(result));
  }

  /** Forwards cooperative cancellation without a mask. */
  void set_stopped() noexcept { bexec::set_stopped(std::move(receiver)); }
};

}  // namespace bnio::async_io::detail

#endif  // BNIO_ASYNC_IO_DETAIL_RECEIVER_OPERATION_H_
