/**
 * @file shutdown.h
 * @brief Coordinated SSL shutdown async operation.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_SHUTDOWN_H_
#define BNIO_SSL_DETAIL_SHUTDOWN_H_

#include <bnio/common/manual_storage.h>
#include <bnio/common/status_value.h>
#include <bnio/common/stop_requested.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/common.h>
#include <bnio/ssl/detail/stream_coordinator.h>

#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <bexec/scheduler.hpp>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Scheduler, class NextLayer, class Receiver>
class shutdown_operation : private slot_node {
 public:
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  using receiver_type = std::remove_cvref_t<Receiver>;

  template <bool Read>
  class child_receiver {
   public:
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(shutdown_operation& operation) noexcept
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
    shutdown_operation* operation_;
  };

  class post_receiver {
   public:
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit post_receiver(shutdown_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec) noexcept {
      // Completion is always staged; a schedule error never overwrites it.
      (void)ec;
      operation_->deliver_terminal();
    }

    void set_stopped() noexcept {
      operation_->stopped_ = true;
      operation_->deliver_terminal();
    }

   private:
    shutdown_operation* operation_;
  };

  using read_sender_type = decltype(make_transport_read_sender(
      std::declval<scheduler_type&>(),
      std::declval<bnio::ssl::stream<NextLayer>&>(),
      static_cast<void*>(nullptr), std::size_t{}));
  using write_sender_type = decltype(make_transport_write_sender(
      std::declval<scheduler_type&>(),
      std::declval<bnio::ssl::stream<NextLayer>&>(),
      static_cast<const void*>(nullptr), std::size_t{}));
  using post_sender_type =
      decltype(bexec::schedule(std::declval<scheduler_type&>()));
  using read_operation_type = decltype(bexec::connect(
      std::declval<read_sender_type>(), std::declval<child_receiver<true>>()));
  using write_operation_type =
      decltype(bexec::connect(std::declval<write_sender_type>(),
                              std::declval<child_receiver<false>>()));
  using post_operation_type = decltype(bexec::connect(
      std::declval<post_sender_type>(), std::declval<post_receiver>()));

  static constexpr bool nothrow_connect =
      std::is_nothrow_move_constructible_v<scheduler_type> &&
      std::is_nothrow_move_constructible_v<Receiver>;

  shutdown_operation(Scheduler scheduler, bnio::ssl::stream<NextLayer>& stream,
                     Receiver&& receiver) noexcept(nothrow_connect)
      : scheduler_(std::move(scheduler)),
        stream_(&stream),
        receiver_(std::move(receiver)) {
    this->ops = &k_ops;
    this->is_read = false;
    this->is_shutdown = true;
  }

  shutdown_operation(const shutdown_operation&) = delete;
  shutdown_operation& operator=(const shutdown_operation&) = delete;
  shutdown_operation(shutdown_operation&&) = delete;
  shutdown_operation& operator=(shutdown_operation&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      stopped_ = true;
      submit_post();
      return;
    }
    if (!stream_->valid()) {
      ec_ = base::make_no_ssl_error();
      submit_post();
      return;
    }
    stream_->coordinator().submit_write(this);
  }

 private:
  static shutdown_operation* from_node(slot_node* node) noexcept {
    return static_cast<shutdown_operation*>(node);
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
    for (int attempt = 0; attempt < 2; ++attempt) {
      const std::uint64_t before = coord.tx_queued();
      base::clear_errors();
      const int result = SSL_shutdown(ssl);
      coord.record_tx_target(*this, before);
      if (result == 1) {
        this->ec = base::empty_error_code;
        this->wait = (this->tx_target > coord.tx_sent())
                         ? op_wait::wait_tx_flush
                         : op_wait::done;
        return;
      }
      if (result == 0) {
        // First call sent close_notify; call once more to wait for the peer's
        // close_notify while the coordinator flushes our queued record.
        continue;
      }
      switch (SSL_get_error(ssl, result)) {
        case SSL_ERROR_WANT_READ:
          this->wait = op_wait::wait_rx;
          return;
        case SSL_ERROR_WANT_WRITE:
          this->wait = op_wait::wait_tx_space;
          return;
        case SSL_ERROR_ZERO_RETURN:
          this->ec = std::make_error_code(std::errc::connection_reset);
          this->wait = op_wait::done;
          return;
        default:
          this->ec = base::last_error();
          this->wait = (this->tx_target > coord.tx_sent())
                           ? op_wait::wait_tx_flush
                           : op_wait::done;
          return;
      }
    }
    // If OpenSSL returned 0 twice in a row, wait for inbound peer activity.
    this->wait = op_wait::wait_rx;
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
    ec_ = this->ec;
    stopped_ = this->stopped;
    submit_post();
  }

  void submit_post() noexcept {
    if (!try_start_child(post_child_, [this] {
          return bexec::connect(bexec::schedule(scheduler_),
                                post_receiver(*this));
        })) {
      if (bnio::detail::stop_requested(receiver_)) stopped_ = true;
      deliver_terminal();
    }
  }

  void deliver_terminal() noexcept {
    if (stopped_) {
      bexec::set_stopped(std::move(receiver_));
    } else {
      bnio::detail::set_status_value(std::move(receiver_), ec_);
    }
  }

  scheduler_type scheduler_;
  bnio::ssl::stream<NextLayer>* stream_;
  receiver_type receiver_;
  std::error_code ec_ = base::empty_error_code;
  bool stopped_ = false;
  bnio::detail::manual_lifetime<read_operation_type> rx_child_;
  bnio::detail::manual_lifetime<write_operation_type> tx_child_;
  bnio::detail::manual_lifetime<post_operation_type> post_child_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_SHUTDOWN_H_
