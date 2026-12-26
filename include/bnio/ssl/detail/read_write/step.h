/**
 * @file step.h
 * @brief SSL read/write operation state machine steps.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_READ_WRITE_STEP_H_
#define BNIO_SSL_DETAIL_READ_WRITE_STEP_H_

#include <bnio/common/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/read_write/state.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/detail/manual_variant.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class State>
class step_sender {
 public:
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  explicit step_sender(State* state) noexcept : state_(state) {}

  template <class Receiver>
  auto connect(Receiver receiver) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return step_operation<State, std::remove_cvref_t<Receiver>>(
        state_, std::move(receiver));
  }

 private:
  State* state_;
};

template <class State>
class step_factory {
 public:
  explicit step_factory(State* state) noexcept : state_(state) {}

  [[nodiscard]] auto operator()() const noexcept {
    return step_sender<State>(state_);
  }

 private:
  State* state_;
};

template <class State>
class done_predicate {
 public:
  explicit done_predicate(State* state) noexcept : state_(state) {}

  // repeat_until invokes this only after acquiring the step completion.
  [[nodiscard]] bool operator()() const noexcept {
    return state_->phase == io_phase::done;
  }

 private:
  State* state_;
};

template <class State, class Receiver>
class step_operation {
 public:
  using receiver_type = std::remove_cvref_t<Receiver>;

  template <bool Read>
  class child_receiver {
   public:
    // Named explicitly so get_env's return type is available while the
    // operation class is incomplete.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(step_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      operation_->template handle_transport_complete<Read>(ec, bytes);
    }

    void set_stopped() noexcept { operation_->complete_stopped(); }

   private:
    step_operation* operation_;
  };

  using read_sender_type = decltype(make_transport_read_sender(
      std::declval<typename State::scheduler_type&>(),
      std::declval<tcp::stream<typename State::next_layer_type>&>(),
      static_cast<void*>(nullptr), std::size_t{}));
  using write_sender_type = decltype(make_transport_write_sender(
      std::declval<typename State::scheduler_type&>(),
      std::declval<tcp::stream<typename State::next_layer_type>&>(),
      static_cast<const void*>(nullptr), std::size_t{}));
  using read_operation_type = decltype(bexec::connect(
      std::declval<read_sender_type>(), std::declval<child_receiver<true>>()));
  using write_operation_type =
      decltype(bexec::connect(std::declval<write_sender_type>(),
                              std::declval<child_receiver<false>>()));
  using child_operations_type = bexec::detail::manual_variant<
      bexec::type_list<read_operation_type, write_operation_type>>;

  step_operation(State* state, Receiver&& receiver) noexcept(
      std::is_nothrow_move_constructible_v<Receiver>)
      : state_(state), receiver_(std::move(receiver)) {}

  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      // Token canceled at start: deliver set_stopped. Context-stop aborts
      // surface as value(operation_canceled, bytes) from transport arbitration.
      complete_stopped();
      return;
    }

    if (state_->phase == io_phase::application) {
      run_application();
    } else {
      flush_output();
    }
  }

 private:
  void run_application() noexcept {
    base::clear_errors();
    if constexpr (State::application == application_io::read) {
      void* data = state_->buffer.data();
      const int result = SSL_read(native_ssl(*state_->stream), data,
                                  bounded_int_size(state_->buffer.size()));
      handle_application_result(result);
    } else {
      const auto* data = static_cast<const char*>(state_->buffer.data());
      const std::size_t remaining = state_->buffer.size() - state_->bytes;
      const int result =
          SSL_write(native_ssl(*state_->stream), data + state_->bytes,
                    bounded_int_size(remaining));
      handle_application_result(result);
    }
  }

  void handle_application_result(int result) noexcept {
    if (result > 0) {
      // SSL_read and SSL_write never exceed the supplied window. A read
      // completes after the first positive result, even for async_read.
      state_->bytes += static_cast<std::size_t>(result);
      if constexpr (State::application == application_io::write &&
                    State::complete_buffer) {
        if (state_->bytes < state_->buffer.size()) {
          flush_then(flush_action::application);
          return;
        }
      }
      flush_then(flush_action::finish);
      return;
    }

    switch (SSL_get_error(native_ssl(*state_->stream), result)) {
      case SSL_ERROR_WANT_READ:
        flush_then(flush_action::transport_read);
        return;
      case SSL_ERROR_WANT_WRITE:
        flush_then(flush_action::application);
        return;
      case SSL_ERROR_ZERO_RETURN:
        // close_notify is EOF for a reader, but cannot finish a pending write.
        if constexpr (State::application == application_io::read) {
          finish(base::empty_error_code);
        } else {
          finish(std::make_error_code(std::errc::broken_pipe));
        }
        return;
      default:
        finish(base::last_error());
        return;
    }
  }

  void flush_then(flush_action action) noexcept {
    state_->after_flush = action;
    resume(io_phase::flush_output);
  }

  void flush_output() noexcept {
    char* data = nullptr;
    const int available = BIO_nread0(write_bio(*state_->stream), &data);
    if (available > 0) {
      transport_size_ = static_cast<std::size_t>(available);
      if (!try_start_child(child_operation_, [this, data] {
            return bexec::connect(
                make_transport_write_sender(state_->scheduler, *state_->stream,
                                            data, transport_size_),
                child_receiver<false>(*this));
          })) {
        finish(std::make_error_code(std::errc::protocol_error));
      }
      return;
    }

    switch (state_->after_flush) {
      case flush_action::transport_read:
        submit_transport_read();
        return;
      case flush_action::finish:
        finish(base::empty_error_code);
        return;
      case flush_action::application:
        resume(io_phase::application);
        return;
    }
  }

  void submit_transport_read() noexcept {
    char* data = nullptr;
    base::clear_errors();
    const int available = BIO_nwrite0(read_bio(*state_->stream), &data);
    if (available <= 0) {
      finish(base::last_error());
      return;
    }

    transport_size_ = static_cast<std::size_t>(available);
    if (!try_start_child(child_operation_, [this, data] {
          return bexec::connect(
              make_transport_read_sender(state_->scheduler, *state_->stream,
                                         data, transport_size_),
              child_receiver<true>(*this));
        })) {
      finish(std::make_error_code(std::errc::protocol_error));
    }
  }

  template <bool Read>
  void handle_transport_complete(std::error_code ec,
                                 std::size_t bytes) noexcept {
    if (ec) {
      finish(ec);
      return;
    }
    if (bytes == 0) {
      // A read without close_notify is truncated. A zero-byte write cannot
      // drain the BIO. Retrying either would spin forever.
      finish(std::make_error_code(Read ? std::errc::connection_reset
                                       : std::errc::broken_pipe));
      return;
    }
    if constexpr (Read) {
      ec = advance_bio<BIO_nwrite>(read_bio(*state_->stream), transport_size_,
                                   bytes);
    } else {
      ec = advance_bio<BIO_nread>(write_bio(*state_->stream), transport_size_,
                                  bytes);
    }
    if (ec) {
      finish(ec);
      return;
    }
    resume(Read ? io_phase::application : io_phase::flush_output);
  }

  void resume(io_phase phase) noexcept {
    state_->phase = phase;
    bnio::detail::set_status_value(std::move(receiver_), base::empty_error_code,
                                   std::size_t{0});
  }

  void finish(std::error_code ec) noexcept {
    state_->phase = io_phase::done;
    bnio::detail::set_status_value(std::move(receiver_), ec, state_->bytes);
  }

  void complete_stopped() noexcept { bexec::set_stopped(std::move(receiver_)); }

  State* state_;
  receiver_type receiver_;
  std::size_t transport_size_ = 0;
  child_operations_type child_operation_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_READ_WRITE_STEP_H_
