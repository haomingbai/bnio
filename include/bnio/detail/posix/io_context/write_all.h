/**
 * @file write_all.h
 * @brief write-all composite async operation.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_WRITE_ALL_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_WRITE_ALL_H_

#include <bnio/detail/error_code.h>
#include <bnio/detail/status_value.h>

#include <bexec/repeat_until.hpp>
#include <bexec/then.hpp>
#include <type_traits>
#include <utility>

namespace bnio::detail {

template <io_context::schedule_kind Kind>
class socket_write_all_state {
 public:
  static constexpr bool zero_byte_is_error = true;

  socket_write_all_state(io_context& context,
                         async_io::stream_socket_view socket,
                         const_buffer buffer, int flags) noexcept
      : context(&context), socket(socket), buffer(buffer), flags(flags) {}

  [[nodiscard]] std::size_t remaining() const noexcept {
    return buffer.size() - transferred;
  }

  [[nodiscard]] bool empty() const noexcept { return buffer.size() == 0; }

  [[nodiscard]] const_buffer current_buffer() const noexcept {
    const auto* data = static_cast<const char*>(buffer.data());
    return const_buffer(data + transferred, remaining());
  }

  [[nodiscard]] auto make_sender() noexcept {
    return make_io_sender<Kind>(
        *context, make_stream_write_request(socket, current_buffer(), flags),
        transferred == 0);
  }

  void advance(std::size_t bytes) noexcept {
    transferred += bytes;
    if (transferred >= buffer.size()) {
      done = true;
    }
  }

  io_context* context;
  async_io::stream_socket_view socket;
  const_buffer buffer;
  int flags;
  std::size_t transferred = 0;
  bool done = false;
};

// Local (AF_UNIX) twin of socket_write_all_state: the step operation goes
// through the local write factory, so the socket type selects the model.
template <io_context::schedule_kind Kind>
class local_socket_write_all_state {
 public:
  static constexpr bool zero_byte_is_error = true;

  local_socket_write_all_state(io_context& context,
                               async_io::local::stream_socket_view socket,
                               const_buffer buffer, int flags) noexcept
      : context(&context), socket(socket), buffer(buffer), flags(flags) {}

  [[nodiscard]] std::size_t remaining() const noexcept {
    return buffer.size() - transferred;
  }

  [[nodiscard]] bool empty() const noexcept { return buffer.size() == 0; }

  [[nodiscard]] const_buffer current_buffer() const noexcept {
    const auto* data = static_cast<const char*>(buffer.data());
    return const_buffer(data + transferred, remaining());
  }

  [[nodiscard]] auto make_sender() noexcept {
    return make_io_sender<Kind>(
        *context,
        make_local_stream_write_request(socket, current_buffer(), flags),
        transferred == 0);
  }

  void advance(std::size_t bytes) noexcept {
    transferred += bytes;
    if (transferred >= buffer.size()) {
      done = true;
    }
  }

  io_context* context;
  async_io::local::stream_socket_view socket;
  const_buffer buffer;
  int flags;
  std::size_t transferred = 0;
  bool done = false;
};

}  // namespace bnio::detail

#include <bnio/detail/posix/io_context/random_access_write_all.h>
#include <bnio/detail/posix/io_context/stream_file_write_all.h>

namespace bnio::detail {

// Default: report the backend's errno unchanged.
template <class State>
[[nodiscard]] std::error_code normalize_step_error(
    const State&, std::error_code ec) noexcept {
  return ec;
}

// XNU/FreeBSD uipc_send checks SS_ISCONNECTED before SS_CANTSENDMORE, so an
// AF_UNIX send racing the peer's close can return ENOTCONN. Bytes already
// transferred prove the stream was connected: that is a lost peer and must
// read as EPIPE. At zero progress ENOTCONN still means "not connected" and
// passes through.
template <io_context::schedule_kind Kind>
[[nodiscard]] std::error_code normalize_step_error(
    const local_socket_write_all_state<Kind>& state,
    std::error_code ec) noexcept {
  if (ec == std::errc::not_connected && state.transferred > 0) {
    return std::make_error_code(std::errc::broken_pipe);
  }
  return ec;
}

// Only the status travels through the loop. The state owns the cumulative
// byte count, including partial progress before an error or EOF.
template <class State>
auto transfer_loop(State& state) noexcept {
  return bexec::repeat_until(
      [&state]() noexcept {
        return bexec::then(
            state.make_sender(),
            [&state](std::error_code ec, std::size_t bytes) noexcept {
              if (ec) {
                state.done = true;
                return normalize_step_error(state, ec);
              }
              if (bytes != 0) {
                state.advance(bytes);
              } else {
                state.done = true;
                if constexpr (State::zero_byte_is_error)
                  return std::make_error_code(std::errc::broken_pipe);
              }
              return bnio::detail::empty_error_code;
            });
      },
      [&state]() noexcept { return state.done; });
}

template <class State, class Receiver>
class write_all_operation {
 public:
  using receiver_type = std::remove_cvref_t<Receiver>;
  class repeat_receiver {
   public:
    // env_type is named so get_env's type is available while the operation
    // is incomplete; a deduced return would instantiate the body too early.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit repeat_receiver(write_all_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec) noexcept {
      operation_->complete_value(ec);
    }

    void set_stopped() noexcept {
      // set_stopped means the stop token was cancelled; io_context::stop()
      // instead completes with set_value(operation_canceled, transferred).
      operation_->complete_stopped();
    }

   private:
    write_all_operation* operation_;
  };

  using repeat_operation_type = decltype(bexec::connect(
      transfer_loop(std::declval<State&>()), std::declval<repeat_receiver>()));

  template <class S>
  write_all_operation(S&& state, Receiver&& receiver) noexcept(
      std::is_nothrow_constructible_v<State, S> &&
      std::is_nothrow_move_constructible_v<Receiver>)
      : state_(std::forward<S>(state)),
        receiver_(std::move(receiver)),
        repeat_operation_(
            bexec::connect(transfer_loop(state_), repeat_receiver(*this))) {}

  write_all_operation(const write_all_operation&) = delete;
  write_all_operation& operator=(const write_all_operation&) = delete;
  write_all_operation(write_all_operation&&) = delete;
  write_all_operation& operator=(write_all_operation&&) = delete;

  void start() noexcept {
    if (detail::stop_requested(receiver_)) {
      // Stop token already cancelled: set_stopped wins.
      complete_stopped();
      return;
    }
    if (state_.empty()) {
      // Empty buffer: succeed with 0 bytes
      complete_value(bnio::detail::empty_error_code);
      return;
    }

    bexec::start(repeat_operation_);
  }

 private:
  void complete_value(std::error_code ec) noexcept {
    bnio::detail::set_status_value(std::move(receiver_), ec,
                                   state_.transferred);
  }

  void complete_stopped() noexcept { bexec::set_stopped(std::move(receiver_)); }

  State state_;
  receiver_type receiver_;
  repeat_operation_type repeat_operation_;
};

template <class State>
class write_all_sender {
 public:
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  explicit write_all_sender(State state) noexcept : state_(std::move(state)) {}

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      std::is_nothrow_move_constructible_v<State> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return write_all_operation<State, Receiver>(std::move(state_),
                                                std::move(receiver));
  }

  template <class Receiver>
  auto connect(Receiver receiver) const& noexcept(
      std::is_nothrow_copy_constructible_v<State> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return write_all_operation<State, Receiver>(state_, std::move(receiver));
  }

 private:
  State state_;
};

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_WRITE_ALL_H_
