/**
 * @file timer_wait.h
 * @brief Timer wait async operation.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_WAIT_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/detail/status_value.h>
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_WAIT_H_

#include <bnio/detail/error_code.h>

#include <system_error>

namespace bnio::detail {

template <class Receiver>
class timer_wait_operation : public timer_operation_base {
 public:
  timer_wait_operation(steady_timer& timer, Receiver receiver)
      : timer_(&timer.timer_), receiver_(std::move(receiver)) {}

  void start() noexcept {
    // connect() borrows the object. This snapshot selects the mutex at
    // start(), then the owner checks admission again under that mutex.
    const bool token_stopped = detail::stop_requested(receiver_);
    io_context* context = timer_->owner();
    if (context && context->start_timer_wait(*this, *timer_, token_stopped)) {
      return;
    }

    // No drain owns this operation. Complete outside the timer lock.
    if (token_stopped) {
      bexec::set_stopped(std::move(receiver_));
      return;
    }
    bexec::set_value(std::move(receiver_),
                     std::make_error_code(std::errc::operation_canceled));
  }

  // stopped -> set_stopped (token); canceled -> set_value(operation_canceled)
  // (context stop or timer cancel); value -> normal completion.
  void execute() noexcept override {
    switch (this->timer_completion()) {
      case timer_completion_kind::stopped:
        bexec::set_stopped(std::move(receiver_));
        break;
      case timer_completion_kind::canceled:
        bexec::set_value(std::move(receiver_),
                         std::make_error_code(std::errc::operation_canceled));
        break;
      case timer_completion_kind::value:
        bnio::detail::set_status_value(std::move(receiver_),
                                       bnio::detail::empty_error_code);
        break;
    }
  }

 private:
  detail::timer_slot* timer_;
  std::remove_cvref_t<Receiver> receiver_;
};

class timer_wait_sender {
 public:
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(std::error_code),
                                   bexec::set_stopped_t()>;

  explicit timer_wait_sender(steady_timer& timer) noexcept : timer_(&timer) {}

  template <class Receiver>
  auto connect(Receiver receiver) && {
    return timer_wait_operation<std::remove_cvref_t<Receiver> >(
        *timer_, std::move(receiver));
  }

  template <class Receiver>
  auto connect(Receiver receiver) const& {
    return timer_wait_operation<std::remove_cvref_t<Receiver> >(
        *timer_, std::move(receiver));
  }

 private:
  steady_timer* timer_;
};

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_TIMER_WAIT_H_
