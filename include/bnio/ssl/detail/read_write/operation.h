/**
 * @file operation.h
 * @brief SSL read/write operation state.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
#define BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_

#include <bnio/detail/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/read_write/step.h>

#include <bexec/receiver.hpp>
#include <bexec/repeat_until.hpp>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Scheduler, class NextLayer, class Holder, class Receiver,
          application_io Application, bool CompleteBuffer>
class io_operation {
 public:
  using state_type =
      io_state<Scheduler, NextLayer, Holder, Application, CompleteBuffer>;
  using receiver_type = std::remove_cvref_t<Receiver>;
  using factory_type = step_factory<state_type>;
  using predicate_type = done_predicate<state_type>;
  using repeat_sender_type = decltype(bexec::repeat_until(
      std::declval<factory_type>(), std::declval<predicate_type>()));

  class repeat_receiver {
   public:
    // Named explicitly so get_env's return type is available while the
    // operation class is incomplete.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit repeat_receiver(io_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      operation_->complete_value(ec, bytes);
    }

    void set_stopped() noexcept {
      // set_stopped means the stop token was observed canceled;
      // io_context::stop() aborts deliver value(operation_canceled, bytes).
      operation_->complete_stopped();
    }

   private:
    io_operation* operation_;
  };

  using repeat_operation_type = decltype(bexec::connect(
      std::declval<repeat_sender_type>(), std::declval<repeat_receiver>()));

  static constexpr bool nothrow_connect =
      std::is_nothrow_constructible_v<state_type, Scheduler&&,
                                      tcp::stream<NextLayer>&, Holder&&> &&
      std::is_nothrow_move_constructible_v<Receiver> &&
      noexcept(bexec::connect(std::declval<repeat_sender_type>(),
                              std::declval<repeat_receiver>()));

  io_operation(Scheduler&& scheduler, tcp::stream<NextLayer>& stream,
               Holder&& buffer, Receiver&& receiver) noexcept(nothrow_connect)
      : state_(std::move(scheduler), stream, std::move(buffer)),
        receiver_(std::move(receiver)),
        repeat_operation_(bexec::connect(
            bexec::repeat_until(factory_type(&state_), predicate_type(&state_)),
            repeat_receiver(*this))) {}

  io_operation(const io_operation&) = delete;
  io_operation& operator=(const io_operation&) = delete;
  io_operation(io_operation&&) = delete;
  io_operation& operator=(io_operation&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      // Token canceled before start: deliver set_stopped (unified contract).
      complete_stopped();
      return;
    }
    if (state_.buffer.size() == 0) {
      complete_value(base::empty_error_code, 0);
      return;
    }

    if (!state_.stream->valid()) {
      complete_value(base::make_no_ssl_error(), 0);
      return;
    }
    bexec::start(repeat_operation_);
  }

 private:
  void complete_value(std::error_code ec, std::size_t bytes) noexcept {
    if constexpr (Application == application_io::read) {
      state_.buffer.commit(bytes);
      bnio::detail::set_status_value(std::move(receiver_), ec, bytes);
    } else {
      bnio::detail::set_status_value(std::move(receiver_), ec, state_.bytes);
    }
  }

  void complete_stopped() noexcept {
    if constexpr (Application == application_io::read) state_.buffer.commit(0);
    bexec::set_stopped(std::move(receiver_));
  }

  state_type state_;
  receiver_type receiver_;
  repeat_operation_type repeat_operation_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
