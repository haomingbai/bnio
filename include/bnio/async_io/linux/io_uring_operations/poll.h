/**
 * @file poll.h
 * @brief io_uring poll operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_POLL_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_POLL_H_

#include <bnio/async_io/descriptor_view.h>
#include <bnio/async_io/linux/detail/io_uring_receiver_operation.h>
#include <bnio/base/linux/submission_queue_entry.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::linux_native {

/**
 * Prepared io_uring poll request reusable by higher abstraction layers.
 */
class io_uring_poll_request {
 public:
  /**
   * Creates a poll request for a file descriptor and event mask.
   */
  io_uring_poll_request(descriptor_view descriptor, unsigned poll_mask) noexcept
      : descriptor_(descriptor), poll_mask_(poll_mask) {}

  /**
   * Prepares the poll SQE.
   *
   * @see io_uring_prep_poll_add
   */
  void prepare(bnio::base::submission_queue_entry& sqe) const noexcept {
    sqe.prep_poll_add(descriptor_.native_handle(), poll_mask_);
  }

 private:
  descriptor_view descriptor_;
  unsigned poll_mask_;
};

/**
 * Operation representing an io_uring poll request.
 */
template <class Receiver>
class io_uring_poll_operation
    : public detail::io_uring_receiver_operation<Receiver> {
 public:
  /**
   * Creates a poll operation for a file descriptor.
   */
  io_uring_poll_operation(
      io_uring_context& context, descriptor_view descriptor, unsigned poll_mask,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : detail::io_uring_receiver_operation<Receiver>(context,
                                                      std::move(receiver)),
        request_(descriptor, poll_mask) {}

  /**
   * Prepares the poll SQE.
   *
   * @see io_uring_prep_poll_add
   */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept override {
    request_.prepare(sqe);
  }

 private:
  io_uring_poll_request request_;
};

/**
 * Operation state used by the typed io_uring poll sender.
 */
template <class Receiver>
class io_uring_poll_sender_operation
    : public io_uring_poll_operation<
          async_io::detail::poll_receiver<Receiver>> {
 public:
  /** Uses the raw poll path and adapts its result to a ready mask. */
  io_uring_poll_sender_operation(
      io_uring_context& context, descriptor_view descriptor, unsigned poll_mask,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : io_uring_poll_operation<async_io::detail::poll_receiver<Receiver>>(
            context, descriptor, poll_mask, {std::move(receiver)}) {}
};

/**
 * Sender returned by io_uring_context poll APIs.
 */
class io_uring_poll_sender {
 public:
  /**
   * Completion signatures produced by a poll sender.
   *
   * set_value(ec, mask) is the universal exit (success, cancel,
   * recoverable failure); set_stopped only for a cancelled stop token.
   */
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, unsigned), bexec::set_stopped_t()>;

  /**
   * Creates a poll sender for a context, descriptor, and event mask.
   */
  io_uring_poll_sender(io_uring_context& context, descriptor_view descriptor,
                       unsigned poll_mask) noexcept
      : context_(&context), descriptor_(descriptor), poll_mask_(poll_mask) {}

  /**
   * Connects the poll sender to a receiver.
   */
  template <class Receiver>
  auto connect(Receiver receiver) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return io_uring_poll_sender_operation<std::remove_cvref_t<Receiver>>(
        *context_, descriptor_, poll_mask_, std::move(receiver));
  }

 private:
  io_uring_context* context_;
  descriptor_view descriptor_;
  unsigned poll_mask_;
};

/** @cond BNIO_DETAIL */

inline auto io_uring_context::async_poll(
    bnio::async_io::descriptor_view descriptor, unsigned poll_mask) {
  return io_uring_poll_sender(*this, descriptor, poll_mask);
}

/** @endcond */

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_POLL_H_
