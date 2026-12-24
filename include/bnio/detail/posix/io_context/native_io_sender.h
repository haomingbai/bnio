/**
 * @file native_io_sender.h
 * @brief Shared io_context admission, queue routing and terminal delivery.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_SENDER_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_SENDER_H_

#include <bnio/detail/error_code.h>
#include <bnio/detail/posix/io_context/native_context.h>
#include <bnio/detail/posix/io_context/schedule_policy.h>

#include <bexec/receiver.hpp>
#include <concepts>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::detail {

struct poll_request : native_poll_request {
  using native_poll_request::native_poll_request;
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, unsigned), bexec::set_stopped_t()>;

  template <class Receiver>
  void set_value(Receiver&& receiver, std::error_code ec, int result,
                 unsigned) noexcept {
    bexec::set_value(std::forward<Receiver>(receiver), std::move(ec),
                     result < 0 ? 0u : static_cast<unsigned>(result));
  }
};

template <schedule_kind Kind, class Request, class Receiver>
class native_io_operation final : public native_request_operation<Request> {
  using policy = schedule_policy<Kind>;

 public:
  template <class R>
  native_io_operation(
      io_context& context, R&& request, bool eager,
      Receiver&&
          receiver) noexcept(std::is_nothrow_constructible_v<Request, R> &&
                             std::is_nothrow_move_constructible_v<Receiver>)
      : native_request_operation<Request>(std::forward<R>(request)),
        context_(&context),
        receiver_(std::move(receiver)),
        eager_(eager) {}

  void complete_submit_error(int error) noexcept override {
    this->result = error;
    this->flags = 0;
  }

  void complete_submit_stopped() noexcept override { stopped_ = true; }

  void start() noexcept {
    // A native probe can have irreversible side effects. Check stop before
    // the probe, even for requests that cannot defer their first syscall.
    // Phase one still accepts a queued cancellation. Phase two can reject it.
    if (detail::stop_requested(receiver_) || context_->is_stopped()) {
      stopped_ = true;
    } else if (!this->try_complete(eager_)) {
      if (policy::publish_io(*context_, *this)) return;
      stopped_ = true;
      execute();
      return;
    }

    // Once published the receiver may already have destroyed this operation.
    if (!policy::publish_cpu(*context_, *this)) execute();
  }

  void execute() noexcept override {
    if (stopped_) {
      if (detail::stop_requested(receiver_)) {
        bexec::set_stopped(std::move(receiver_));
      } else {
        // A cancelled accept must never yield a valid descriptor.
        this->request_.set_value(
            std::move(receiver_),
            std::make_error_code(std::errc::operation_canceled), -1, 0);
      }
      return;
    }
    // Eager, registration and kernel results use the same signed result.
    // A real result, including -ECANCELED, survives a later token request.
    const auto ec = this->result < 0 ? std::error_code(-this->result,
                                                       std::generic_category())
                                     : empty_error_code;
    this->request_.set_value(std::move(receiver_), ec, this->result,
                             this->flags);
  }

 private:
  io_context* context_;
  Receiver receiver_;
  bool eager_;
  bool stopped_ = false;
};

template <schedule_kind Kind, class Request>
class native_io_sender {
 public:
  using completion_signatures = typename Request::completion_signatures;

  native_io_sender(io_context& context, Request&& request, bool eager) noexcept(
      std::is_nothrow_move_constructible_v<Request>)
      : context_(&context), request_(std::move(request)), eager_(eager) {}

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      std::is_nothrow_move_constructible_v<Request> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return native_io_operation<Kind, Request, Receiver>(
        *context_, std::move(request_), eager_, std::move(receiver));
  }

  template <class Receiver>
    requires std::copy_constructible<Request>
  auto connect(Receiver receiver) const& noexcept(
      std::is_nothrow_copy_constructible_v<Request> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return native_io_operation<Kind, Request, Receiver>(
        *context_, request_, eager_, std::move(receiver));
  }

 private:
  io_context* context_;
  Request request_;
  bool eager_;
};

template <schedule_kind Kind, class Request>
[[nodiscard]] auto make_io_sender(
    io_context& context, Request request,
    bool eager = true) noexcept(std::is_nothrow_move_constructible_v<Request>) {
  // The context option is immutable. Composed transfers opt in on their
  // first step only.
  return native_io_sender<Kind, Request>(
      context, std::move(request), eager && context.enable_immediate_io());
}

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_SENDER_H_
