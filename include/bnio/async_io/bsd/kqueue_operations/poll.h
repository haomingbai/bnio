/**
 * @file poll.h
 * @brief kqueue poll operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_POLL_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_POLL_H_

#include <bnio/async_io/bsd/detail/kqueue_receiver_operation.h>
#include <bnio/async_io/descriptor_view.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::bsd_native {

/** Prepared kqueue poll request reusable by higher abstraction layers. */
class kqueue_poll_request {
 public:
  /** Creates a prepared poll request for the descriptor and event mask. */
  kqueue_poll_request(descriptor_view descriptor, unsigned poll_mask) noexcept
      : descriptor_(descriptor), poll_mask_(poll_mask) {}

  /** Stages the poll-add registration on the helper. */
  void prepare(kqueue_helper& helper) const noexcept {
    helper.prep_poll_add(descriptor_.native_handle(), poll_mask_);
  }

 private:
  descriptor_view descriptor_;
  unsigned poll_mask_;
};

/** Raw poll operation that reports result and native flags. */
template <class Receiver>
class kqueue_poll_operation
    : public detail::kqueue_receiver_operation<Receiver> {
 public:
  /** Binds the context, descriptor, mask, and receiver. */
  kqueue_poll_operation(
      kqueue_context& context, descriptor_view descriptor, unsigned poll_mask,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : detail::kqueue_receiver_operation<Receiver>(context,
                                                    std::move(receiver)),
        request_(descriptor, poll_mask) {}

  /** Prepares the underlying poll request. */
  void prepare(kqueue_helper& helper) noexcept override {
    request_.prepare(helper);
  }

 private:
  kqueue_poll_request request_;
};

/** Operation state used by the typed kqueue poll sender. */
template <class Receiver>
class kqueue_poll_sender_operation
    : public kqueue_poll_operation<async_io::detail::poll_receiver<Receiver>> {
 public:
  /** Uses the raw poll path and adapts its result to a ready mask. */
  kqueue_poll_sender_operation(
      kqueue_context& context, descriptor_view descriptor, unsigned poll_mask,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : kqueue_poll_operation<async_io::detail::poll_receiver<Receiver>>(
            context, descriptor, poll_mask, {std::move(receiver)}) {}
};

/** Sender returned by kqueue_context::async_poll. */
class kqueue_poll_sender {
 public:
  /**
   * set_value(ec, mask) is the universal exit, including an abort without
   * a canceled stop token; set_stopped fires when the token is canceled at
   * the completion point.
   */
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, unsigned), bexec::set_stopped_t()>;

  /** Creates a typed poll sender for the descriptor and event mask. */
  kqueue_poll_sender(kqueue_context& context, descriptor_view descriptor,
                     unsigned poll_mask) noexcept
      : context_(&context), descriptor_(descriptor), poll_mask_(poll_mask) {}

  /** Connects a receiver, creating the poll operation. */
  template <class Receiver>
  auto connect(Receiver receiver) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return kqueue_poll_sender_operation<std::remove_cvref_t<Receiver>>(
        *context_, descriptor_, poll_mask_, std::move(receiver));
  }

 private:
  kqueue_context* context_;
  descriptor_view descriptor_;
  unsigned poll_mask_;
};

/** @cond BNIO_DETAIL */

inline auto kqueue_context::async_poll(descriptor_view descriptor,
                                       unsigned poll_mask) {
  return kqueue_poll_sender(*this, descriptor, poll_mask);
}

/** @endcond */

}  // namespace bnio::async_io::bsd_native

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_POLL_H_
