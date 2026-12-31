/**
 * @file transfer_all.h
 * @brief Shared whole-buffer reads and writes.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_TRANSFER_ALL_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_TRANSFER_ALL_H_

#include <bnio/async_io/descriptor_view.h>
#include <bnio/async_io/random_access_file.h>
#include <bnio/buffer/basic.h>
#include <bnio/common/error_code.h>
#include <bnio/common/manual_storage.h>
#include <bnio/common/status_value.h>
#include <bnio/common/stop_requested.h>
#include <bnio/detail/posix/io_context/native_io_sender.h>

#include <bexec/operation_state.hpp>
#include <bexec/repeat_until.hpp>
#include <bexec/then.hpp>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <type_traits>
#include <utility>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

template <class Handle, bool Writing>
struct transfer_traits {
  /** Returns the native error for handle families without a specialization. */
  [[nodiscard]] static std::error_code normalize_error(std::error_code error,
                                                       std::size_t) noexcept {
    return error;
  }
};

// Read/write direction, handle family and request preparation are fixed
// when creating the sender. Only the first attempt may probe eagerly.
template <schedule_kind Kind, auto MakeRequest, class Handle, class Buffer>
struct transfer_state {
  using handle_type = Handle;
  static constexpr bool writing = std::same_as<Buffer, const_buffer>;

  io_context* context;
  Handle handle;
  std::conditional_t<std::same_as<Handle, async_io::random_access_file>,
                     std::uint64_t, int>
      flags_or_offset;
  Buffer buffer;
  std::size_t transferred = 0;
  bool done = false;

  [[nodiscard]] bool empty() const noexcept { return buffer.size() == 0; }
  [[nodiscard]] std::size_t remaining() const noexcept {
    return buffer.size() - transferred;
  }

  [[nodiscard]] auto make_sender() noexcept {
    using byte = std::conditional_t<writing, const char, char>;
    Buffer window(static_cast<byte*>(buffer.data()) + transferred, remaining());
    return make_io_sender<Kind>(*context, request(window), transferred == 0);
  }

 private:
  [[nodiscard]] auto request(Buffer window) const noexcept {
    if constexpr (std::same_as<Handle, async_io::descriptor_view>) {
      return MakeRequest(handle, window);
    } else if constexpr (std::same_as<Handle, async_io::random_access_file>) {
      return MakeRequest(handle, window, flags_or_offset + transferred);
    } else {
      return MakeRequest(handle, window, flags_or_offset);
    }
  }
};

template <class State>
[[nodiscard]] std::error_code finish_step(State& state, std::error_code ec,
                                          std::size_t bytes) noexcept {
  const auto remaining = state.remaining();
  if (bytes > remaining) {
    state.done = true;
    return std::make_error_code(std::errc::protocol_error);
  }
  state.transferred += bytes;
  state.done = ec || bytes == 0 || bytes == remaining;
  if constexpr (State::writing) {
    if (!ec && !bytes) return std::make_error_code(std::errc::broken_pipe);
  }
  return transfer_traits<typename State::handle_type,
                         State::writing>::normalize_error(ec,
                                                          state.transferred);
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
              return finish_step(state, ec, bytes);
            });
      },
      [&state]() noexcept { return state.done; });
}

template <class State, class Receiver>
class transfer_operation {
 public:
  using receiver_type = std::remove_cvref_t<Receiver>;
  class child_receiver {
   public:
    // env_type is named so get_env's type is available while the operation
    // is incomplete; a deduced return would instantiate the body too early.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(transfer_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      const std::error_code status = finish_step(operation_->state_, ec, bytes);
      if (operation_->state_.done) {
        operation_->child_.reset();
        operation_->complete_value(status);
        return;
      }
      operation_->start_step();
    }

    void set_stopped() noexcept {
      // set_stopped means the stop token was cancelled; io_context::stop()
      // instead completes with set_value(operation_canceled, transferred).
      operation_->child_.reset();
      operation_->complete_stopped();
    }

   private:
    transfer_operation* operation_;
  };

  using child_operation_type = decltype(bexec::connect(
      std::declval<State&>().make_sender(), std::declval<child_receiver>()));

  template <class S>
  transfer_operation(S&& state, Receiver&& receiver) noexcept(
      std::is_nothrow_constructible_v<State, S> &&
      std::is_nothrow_move_constructible_v<Receiver>)
      : state_(std::forward<S>(state)), receiver_(std::move(receiver)) {}

  transfer_operation(const transfer_operation&) = delete;
  transfer_operation& operator=(const transfer_operation&) = delete;
  transfer_operation(transfer_operation&&) = delete;
  transfer_operation& operator=(transfer_operation&&) = delete;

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

    start_step();
  }

 private:
  void start_step() noexcept {
    auto& child = child_.emplace_from([this]() noexcept {
      return bexec::connect(state_.make_sender(), child_receiver(*this));
    });
    bexec::start(child);
  }

  void complete_value(std::error_code ec) noexcept {
    bnio::detail::set_status_value(std::move(receiver_), ec,
                                   state_.transferred);
  }

  void complete_stopped() noexcept { bexec::set_stopped(std::move(receiver_)); }

  State state_;
  receiver_type receiver_;
  bnio::detail::manual_lifetime<child_operation_type> child_;
};

template <class State>
class transfer_sender {
 public:
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  explicit transfer_sender(State state) noexcept : state_(std::move(state)) {}

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      std::is_nothrow_move_constructible_v<State> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return transfer_operation<State, Receiver>(std::move(state_),
                                               std::move(receiver));
  }

  template <class Receiver>
  auto connect(Receiver receiver) const& noexcept(
      std::is_nothrow_copy_constructible_v<State> &&
      std::is_nothrow_move_constructible_v<Receiver>) {
    return transfer_operation<State, Receiver>(state_, std::move(receiver));
  }

 private:
  State state_;
};

template <schedule_kind Kind, auto MakeRequest, class Handle, class Buffer,
          class Option = int>
[[nodiscard]] auto make_transfer(io_context& context, Handle handle,
                                 Buffer buffer,
                                 Option flags_or_offset = {}) noexcept {
  using state = transfer_state<Kind, MakeRequest, Handle, Buffer>;
  return transfer_sender<state>(
      state{&context, handle, flags_or_offset, buffer});
}

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_TRANSFER_ALL_H_
