/**
 * @file io_uring_receiver_operation.h
 * @brief Internal io_uring receiver operation state.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_RECEIVER_OPERATION_H_
#define BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_RECEIVER_OPERATION_H_

#include <bnio/async_io/detail/receiver_operation.h>
#include <bnio/async_io/linux/io_uring_context_base.h>

namespace bnio::async_io::linux_native::detail {

/** Adds the io_uring opt-in for rearming transient would-block CQEs. */
template <class Receiver>
class io_uring_receiver_operation
    : public async_io::detail::receiver_operation<
          io_uring_context, io_uring_io_operation_base, Receiver> {
  using base = async_io::detail::receiver_operation<
      io_uring_context, io_uring_io_operation_base, Receiver>;

 public:
  /** Whether a would-block completion may be submitted again. */
  [[nodiscard]] bool rearm_on_eagain() const noexcept override {
    return rearm_on_eagain_;
  }

 protected:
  using base::base;

  /** Enables retries for socket and file operations. */
  void enable_eagain_rearm() noexcept { rearm_on_eagain_ = true; }

 private:
  bool rearm_on_eagain_ = false;
};

}  // namespace bnio::async_io::linux_native::detail

#endif  // BNIO_ASYNC_IO_LINUX_DETAIL_IO_URING_RECEIVER_OPERATION_H_
