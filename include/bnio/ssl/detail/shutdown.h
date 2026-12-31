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
#include <bnio/ssl/detail/coordinated_operation.h>

#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <bexec/scheduler.hpp>
#include <cstdint>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Scheduler, class NextLayer, class Receiver>
class shutdown_operation
    : private coordinated_operation_base<
          shutdown_operation<Scheduler, NextLayer, Receiver>, Scheduler,
          NextLayer, Receiver> {
  using base_type = coordinated_operation_base<
      shutdown_operation<Scheduler, NextLayer, Receiver>, Scheduler, NextLayer,
      Receiver>;
  friend base_type;

 public:
  using scheduler_type = typename base_type::scheduler_type;
  using receiver_type = typename base_type::receiver_type;

  class post_receiver {
   public:
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit post_receiver(shutdown_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code error) noexcept {
      // Completion is always staged; a schedule error never overwrites it.
      (void)error;
      operation_->deliver_terminal();
    }

    void set_stopped() noexcept {
      operation_->stopped_ = true;
      operation_->deliver_terminal();
    }

   private:
    shutdown_operation* operation_;
  };

  using post_sender_type =
      decltype(bexec::schedule(std::declval<scheduler_type&>()));
  using post_operation_type = decltype(bexec::connect(
      std::declval<post_sender_type>(), std::declval<post_receiver>()));

  static constexpr bool nothrow_connect = base_type::nothrow_base_move;

  shutdown_operation(Scheduler scheduler, bnio::ssl::stream<NextLayer>& stream,
                     Receiver&& receiver) noexcept(nothrow_connect)
      : base_type(std::move(scheduler), stream, std::move(receiver), false,
                  true) {}

  shutdown_operation(const shutdown_operation&) = delete;
  shutdown_operation& operator=(const shutdown_operation&) = delete;
  shutdown_operation(shutdown_operation&&) = delete;
  shutdown_operation& operator=(shutdown_operation&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(this->receiver_)) {
      stopped_ = true;
      submit_post();
      return;
    }
    if (!this->stream_->valid()) {
      ec_ = base::make_no_ssl_error();
      submit_post();
      return;
    }
    this->submit_write();
  }

 private:
  void step_ssl() noexcept {
    if (bnio::detail::stop_requested(this->receiver_)) {
      this->stopped = true;
      this->wait = op_wait::done;
      return;
    }
    auto& coord = this->stream_->coordinator();
    SSL* const ssl = coord.ssl();
    for (int attempt = 0; attempt < 2; ++attempt) {
      const std::uint64_t before = coord.tx_queued();
      coord.ensure_errors_cleared();
      const int result = SSL_shutdown(ssl);
      this->record_tx_target(coord, before);
      if (result == 1) {
        this->finish_or_flush(coord, base::empty_error_code);
        return;
      }
      if (result == 0) {
        // First call sent close_notify; call once more to wait for the peer's
        // close_notify while the coordinator flushes our queued record.
        continue;
      }
      this->handle_ssl_error(coord, ssl, result,
                             std::make_error_code(std::errc::connection_reset),
                             /*flush_on_zero_return=*/false,
                             /*flush_on_fatal=*/true);
      return;
    }
    // If OpenSSL returned 0 twice in a row, wait for inbound peer activity.
    this->wait = op_wait::wait_rx;
  }

  void deliver() noexcept {
    ec_ = this->ec;
    stopped_ = this->stopped;
    submit_post();
  }

  void submit_post() noexcept {
    if (!try_start_child(post_child_, [this] {
          return bexec::connect(bexec::schedule(this->scheduler_),
                                post_receiver(*this));
        })) {
      if (bnio::detail::stop_requested(this->receiver_)) stopped_ = true;
      deliver_terminal();
    }
  }

  void deliver_terminal() noexcept {
    if (stopped_) {
      bexec::set_stopped(std::move(this->receiver_));
    } else {
      bnio::detail::set_status_value(std::move(this->receiver_), ec_);
    }
  }

  std::error_code ec_ = base::empty_error_code;
  bool stopped_ = false;
  bnio::detail::manual_lifetime<post_operation_type> post_child_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_SHUTDOWN_H_
