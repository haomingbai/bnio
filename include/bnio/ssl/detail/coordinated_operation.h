/**
 * @file coordinated_operation.h
 * @brief Shared CRTP base for stream_coordinator-backed SSL operations.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_COORDINATED_OPERATION_H_
#define BNIO_SSL_DETAIL_COORDINATED_OPERATION_H_

#include <bnio/common/manual_storage.h>
#include <bnio/common/stop_requested.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/common.h>
#include <bnio/ssl/detail/stream_coordinator.h>

#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

/**
 * Shared plumbing for operations coordinated by detail::stream_coordinator.
 *
 * Centralizes the slot_ops vtable thunks, transport RX/TX child receivers and
 * inline storage, and common SSL error/flush transitions.
 */
template <class Derived, class Scheduler, class NextLayer, class Receiver>
class coordinated_operation_base : private slot_node {
 public:
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  using receiver_type = std::remove_cvref_t<Receiver>;

  static constexpr bool nothrow_base_move =
      std::is_nothrow_move_constructible_v<scheduler_type> &&
      std::is_nothrow_move_constructible_v<receiver_type>;

  coordinated_operation_base(const coordinated_operation_base&) = delete;
  coordinated_operation_base& operator=(const coordinated_operation_base&) =
      delete;
  coordinated_operation_base(coordinated_operation_base&&) = delete;
  coordinated_operation_base& operator=(coordinated_operation_base&&) = delete;

 protected:
  using slot_node::ec;
  using slot_node::stopped;
  using slot_node::tx_target;
  using slot_node::wait;

  template <bool Read>
  class child_receiver {
   public:
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(coordinated_operation_base& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code error, std::size_t bytes) noexcept {
      auto& coord = operation_->stream_->coordinator();
      if constexpr (Read) {
        coord.on_rx_complete(error, bytes, false);
      } else {
        coord.on_tx_complete(error, bytes, false);
      }
    }

    void set_stopped() noexcept {
      auto& coord = operation_->stream_->coordinator();
      if constexpr (Read) {
        coord.on_rx_complete({}, 0, true);
      } else {
        coord.on_tx_complete({}, 0, true);
      }
    }

   private:
    coordinated_operation_base* operation_;
  };

  using read_sender_type = decltype(make_transport_read_sender(
      std::declval<scheduler_type&>(),
      std::declval<bnio::ssl::stream<NextLayer>&>(),
      static_cast<void*>(nullptr), std::size_t{}));
  using write_sender_type = decltype(make_transport_write_sender(
      std::declval<scheduler_type&>(),
      std::declval<bnio::ssl::stream<NextLayer>&>(),
      static_cast<const void*>(nullptr), std::size_t{}));
  using read_operation_type = decltype(bexec::connect(
      std::declval<read_sender_type>(), std::declval<child_receiver<true>>()));
  using write_operation_type =
      decltype(bexec::connect(std::declval<write_sender_type>(),
                              std::declval<child_receiver<false>>()));

  coordinated_operation_base(Scheduler&& scheduler,
                             bnio::ssl::stream<NextLayer>& stream,
                             Receiver&& receiver, bool is_read,
                             bool is_shutdown) noexcept(nothrow_base_move)
      : scheduler_(std::move(scheduler)),
        stream_(&stream),
        receiver_(std::move(receiver)) {
    this->ops = &k_ops;
    this->is_read = is_read;
    this->is_shutdown = is_shutdown;
  }

  void submit_read() noexcept {
    stream_->coordinator().submit_read(static_cast<slot_node*>(this));
  }

  void submit_write() noexcept {
    stream_->coordinator().submit_write(static_cast<slot_node*>(this));
  }

  void record_tx_target(stream_coordinator& coord,
                        std::uint64_t before) noexcept {
    coord.record_tx_target(*static_cast<slot_node*>(this), before);
  }

  void finish_or_flush(stream_coordinator& coord,
                       std::error_code error) noexcept {
    this->ec = error;
    this->wait = (this->tx_target > coord.tx_sent()) ? op_wait::wait_tx_flush
                                                     : op_wait::done;
  }

  void handle_ssl_error(stream_coordinator& coord, SSL* ssl, int result,
                        std::error_code zero_return_ec,
                        bool flush_on_zero_return,
                        bool flush_on_fatal) noexcept {
    switch (SSL_get_error(ssl, result)) {
      case SSL_ERROR_WANT_READ:
        this->wait = op_wait::wait_rx;
        return;
      case SSL_ERROR_WANT_WRITE:
        this->wait = op_wait::wait_tx_space;
        return;
      case SSL_ERROR_ZERO_RETURN:
        if (flush_on_zero_return) {
          finish_or_flush(coord, zero_return_ec);
        } else {
          this->ec = zero_return_ec;
          this->wait = op_wait::done;
        }
        return;
      default: {
        const std::error_code error = base::last_error();
        if (flush_on_fatal) {
          finish_or_flush(coord, error);
        } else {
          this->ec = error;
          this->wait = op_wait::done;
        }
        return;
      }
    }
  }

  scheduler_type scheduler_;
  bnio::ssl::stream<NextLayer>* stream_;
  receiver_type receiver_;

 private:
  static Derived* from_node(slot_node* node) noexcept {
    return static_cast<Derived*>(
        static_cast<coordinated_operation_base*>(node));
  }

  static void step_ssl_thunk(slot_node* node) noexcept {
    from_node(node)->step_ssl();
  }

  static void start_rx_thunk(slot_node* node, void* data,
                             std::size_t size) noexcept {
    static_cast<coordinated_operation_base*>(node)->start_rx(data, size);
  }

  static void start_tx_thunk(slot_node* node, const void* data,
                             std::size_t size) noexcept {
    static_cast<coordinated_operation_base*>(node)->start_tx(data, size);
  }

  static void deliver_thunk(slot_node* node) noexcept {
    from_node(node)->deliver();
  }

  static constexpr slot_ops k_ops{
      &step_ssl_thunk,
      &start_rx_thunk,
      &start_tx_thunk,
      &deliver_thunk,
  };

  void start_rx(void* data, std::size_t size) noexcept {
    if (!try_start_child(rx_child_, [this, data, size] {
          return bexec::connect(
              make_transport_read_sender(scheduler_, *stream_, data, size),
              child_receiver<true>(*this));
        })) {
      stream_->coordinator().publish_local_rx_error(
          std::make_error_code(std::errc::protocol_error));
    }
  }

  void start_tx(const void* data, std::size_t size) noexcept {
    if (!try_start_child(tx_child_, [this, data, size] {
          return bexec::connect(
              make_transport_write_sender(scheduler_, *stream_, data, size),
              child_receiver<false>(*this));
        })) {
      stream_->coordinator().publish_local_tx_error(
          std::make_error_code(std::errc::protocol_error));
    }
  }

  bnio::detail::manual_lifetime<read_operation_type> rx_child_;
  bnio::detail::manual_lifetime<write_operation_type> tx_child_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_COORDINATED_OPERATION_H_
