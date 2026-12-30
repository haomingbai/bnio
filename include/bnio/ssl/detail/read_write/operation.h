/**
 * @file operation.h
 * @brief Coordinated SSL read/write operation state.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
#define BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_

#include <bnio/common/manual_storage.h>
#include <bnio/common/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/common.h>
#include <bnio/ssl/detail/read_write/state.h>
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

template <class Scheduler, class NextLayer, class Holder, class Receiver,
          application_io Application, bool CompleteBuffer>
class io_operation : private slot_node {
 public:
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  using receiver_type = std::remove_cvref_t<Receiver>;

  static constexpr std::size_t k_coalesce_limit = 40 * 1024;

  template <bool Read>
  class child_receiver {
   public:
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(io_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      auto& coord = operation_->stream_->coordinator();
      if constexpr (Read) {
        coord.on_rx_complete(ec, bytes, false);
      } else {
        coord.on_tx_complete(ec, bytes, false);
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
    io_operation* operation_;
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

  static constexpr bool nothrow_connect =
      std::is_nothrow_move_constructible_v<scheduler_type> &&
      std::is_nothrow_move_constructible_v<Holder> &&
      std::is_nothrow_move_constructible_v<Receiver>;

  io_operation(Scheduler&& scheduler, bnio::ssl::stream<NextLayer>& stream,
               Holder&& buffer, Receiver&& receiver) noexcept(nothrow_connect)
      : scheduler_(std::move(scheduler)),
        stream_(&stream),
        buffer_(std::move(buffer)),
        receiver_(std::move(receiver)) {
    this->ops = &k_ops;
    this->is_read = (Application == application_io::read);
  }

  io_operation(const io_operation&) = delete;
  io_operation& operator=(const io_operation&) = delete;
  io_operation(io_operation&&) = delete;
  io_operation& operator=(io_operation&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      complete_stopped();
      return;
    }
    if (buffer_.size() == 0) {
      complete_value(base::empty_error_code, 0);
      return;
    }
    if (!stream_->valid()) {
      complete_value(base::make_no_ssl_error(), 0);
      return;
    }
    if constexpr (Application == application_io::read) {
      stream_->coordinator().submit_read(this);
    } else {
      stream_->coordinator().submit_write(this);
    }
  }

 private:
  static io_operation* from_node(slot_node* node) noexcept {
    return static_cast<io_operation*>(node);
  }

  static void step_ssl_thunk(slot_node* node) noexcept {
    from_node(node)->step_ssl();
  }

  static void start_rx_thunk(slot_node* node, void* data,
                             std::size_t size) noexcept {
    from_node(node)->start_rx(data, size);
  }

  static void start_tx_thunk(slot_node* node, const void* data,
                             std::size_t size) noexcept {
    from_node(node)->start_tx(data, size);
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

  void step_ssl() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      this->stopped = true;
      this->wait = op_wait::done;
      return;
    }
    auto& coord = stream_->coordinator();
    SSL* const ssl = coord.ssl();
    if constexpr (Application == application_io::read) {
      const std::uint64_t before = coord.tx_queued();
      base::clear_errors();
      const int result =
          SSL_read(ssl, buffer_.data(), bounded_int_size(buffer_.size()));
      coord.record_tx_target(*this, before);
      if (result > 0) {
        bytes_ = static_cast<std::size_t>(result);
        this->ec = base::empty_error_code;
        this->wait = (this->tx_target > coord.tx_sent())
                         ? op_wait::wait_tx_flush
                         : op_wait::done;
        return;
      }
      switch (SSL_get_error(ssl, result)) {
        case SSL_ERROR_WANT_READ:
          this->wait = op_wait::wait_rx;
          return;
        case SSL_ERROR_WANT_WRITE:
          this->wait = op_wait::wait_tx_space;
          return;
        case SSL_ERROR_ZERO_RETURN:
          this->ec = base::empty_error_code;
          this->wait = (this->tx_target > coord.tx_sent())
                           ? op_wait::wait_tx_flush
                           : op_wait::done;
          return;
        default:
          this->ec = base::last_error();
          this->wait = op_wait::done;
          return;
      }
    } else {
      const auto* data = static_cast<const char*>(buffer_.data());
      for (;;) {
        const std::size_t remaining = buffer_.size() - bytes_;
        const std::uint64_t before = coord.tx_queued();
        base::clear_errors();
        const int result =
            SSL_write(ssl, data + bytes_, bounded_int_size(remaining));
        coord.record_tx_target(*this, before);
        if (result > 0) {
          bytes_ += static_cast<std::size_t>(result);
          if constexpr (CompleteBuffer) {
            if (bytes_ < buffer_.size()) {
              if (BIO_ctrl_pending(coord.write_bio()) >= k_coalesce_limit) {
                this->wait = op_wait::wait_tx_space;
                return;
              }
              continue;
            }
          }
          this->ec = base::empty_error_code;
          this->wait = (this->tx_target > coord.tx_sent())
                           ? op_wait::wait_tx_flush
                           : op_wait::done;
          return;
        }
        switch (SSL_get_error(ssl, result)) {
          case SSL_ERROR_WANT_READ:
            this->wait = op_wait::wait_rx;
            return;
          case SSL_ERROR_WANT_WRITE:
            this->wait = op_wait::wait_tx_space;
            return;
          case SSL_ERROR_ZERO_RETURN:
            this->ec = std::make_error_code(std::errc::broken_pipe);
            this->wait = op_wait::done;
            return;
          default:
            this->ec = base::last_error();
            this->wait = op_wait::done;
            return;
        }
      }
    }
  }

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

  void deliver() noexcept {
    if (this->stopped) {
      complete_stopped();
    } else {
      complete_value(this->ec, bytes_);
    }
  }

  void complete_value(std::error_code ec, std::size_t bytes) noexcept {
    if constexpr (Application == application_io::read) {
      buffer_.commit(bytes);
    }
    bnio::detail::set_status_value(std::move(receiver_), ec, bytes);
  }

  void complete_stopped() noexcept {
    if constexpr (Application == application_io::read) {
      buffer_.commit(0);
    }
    bexec::set_stopped(std::move(receiver_));
  }

  scheduler_type scheduler_;
  bnio::ssl::stream<NextLayer>* stream_;
  Holder buffer_;
  receiver_type receiver_;
  std::size_t bytes_ = 0;
  bnio::detail::manual_lifetime<read_operation_type> rx_child_;
  bnio::detail::manual_lifetime<write_operation_type> tx_child_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
