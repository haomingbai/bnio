/**
 * @file state_machine.h
 * @brief SSL async operation state machine base.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_STATE_MACHINE_H_
#define BNIO_SSL_DETAIL_STATE_MACHINE_H_

#include <bnio/common/manual_storage.h>
#include <bnio/common/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/common.h>

#include <atomic>
#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <bexec/scheduler.hpp>
#include <bexec/sender.hpp>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Derived, class Scheduler, class NextLayer, class Receiver>
class operation_base {
 public:
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  using receiver_type = std::remove_cvref_t<Receiver>;

  static constexpr bool nothrow_move =
      std::is_nothrow_move_constructible_v<Scheduler> &&
      std::is_nothrow_move_constructible_v<Receiver>;
  operation_base(Scheduler scheduler, bnio::ssl::stream<NextLayer>& stream,
                 Receiver&& receiver) noexcept(nothrow_move)
      : scheduler_(std::move(scheduler)),
        stream_(&stream),
        receiver_(std::move(receiver)) {}

  operation_base(const operation_base&) = delete;
  operation_base& operator=(const operation_base&) = delete;
  operation_base(operation_base&&) = delete;
  operation_base& operator=(operation_base&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(receiver_)) {
      // Token canceled before start: deliver set_stopped. Context-stop aborts
      // take the value(operation_canceled) path via token arbitration.
      post_complete_stopped();
      return;
    }

    if (!stream_->valid()) {
      post_complete_value(base::make_no_ssl_error());
      return;
    }
    static_cast<Derived*>(this)->on_start();
  }

 protected:
  template <bool Read>
  class child_receiver {
   public:
    // Named explicitly so get_env's return type is available while the
    // operation class is incomplete.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit child_receiver(operation_base& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec, std::size_t bytes) noexcept {
      operation_->template handle_transport_complete<Read>(ec, bytes);
    }

    void set_stopped() noexcept { operation_->post_complete_stopped(); }

   private:
    operation_base* operation_;
  };

  class post_receiver {
   public:
    // Named explicitly so get_env's return type is available while the
    // operation class is incomplete.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit post_receiver(operation_base& operation) noexcept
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
      // Token cancellation wins over any staged completion: override it, then
      // deliver stopped.
      operation_->stopped_ = true;
      operation_->deliver_terminal();
    }

   private:
    operation_base* operation_;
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
  using child_operations_type =
      bnio::detail::manual_variant<read_operation_type, write_operation_type,
                                   post_operation_type>;

  // Only one child is outstanding. Its completion either acquires the
  // idle driver or publishes one action for the current driver to pick up
  // after start() returns. An inline child never replaces itself in start().
  void kick(resume_action action) noexcept {
    if (driver_.exchange(action, std::memory_order_acq_rel) !=
        resume_action::idle) {
      return;
    }
    for (;;) {
      if (action == resume_action::finish) {
        // Posting can destroy the operation inline.
        submit_post();
        return;
      }

      // No child can publish until this step starts one.
      driver_.store(resume_action::running, std::memory_order_relaxed);
      if (action == resume_action::flush_output) {
        flush_output();
      } else {
        static_cast<Derived*>(this)->resume(action);
      }

      action = resume_action::running;
      if (driver_.compare_exchange_strong(action, resume_action::idle,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
        // Releasing the driver must be the last access to the operation.
        return;
      }
    }
  }

  void post_complete_value(std::error_code ec) noexcept {
    ec_ = ec;
    kick(resume_action::finish);
  }

  void post_complete_stopped() noexcept {
    stopped_ = true;
    kick(resume_action::finish);
  }

  void flush_then(resume_action action) noexcept {
    after_flush_ = action;
    flush_output();
  }

  // Dispatches an already computed SSL_get_error() value.
  void handle_ssl_error_value(int error, resume_action action) noexcept {
    switch (error) {
      case SSL_ERROR_WANT_READ:
        after_read_ = action;
        flush_then(resume_action::transport_read);
        return;
      case SSL_ERROR_WANT_WRITE:
        flush_then(action);
        return;
      case SSL_ERROR_ZERO_RETURN:
        post_complete_value(std::make_error_code(std::errc::connection_reset));
        return;
      default:
        // Hard failure: the write BIO may hold a fatal alert (e.g. an ALPN
        // rejection), so flush it before completing; otherwise the peer hangs.
        // If the flush itself fails, the transport error is reported instead.
        ec_ = base::last_error();
        flush_then(resume_action::finish);
        return;
    }
  }

  scheduler_type scheduler_;
  bnio::ssl::stream<NextLayer>* stream_;
  receiver_type receiver_;

 private:
  void flush_output() noexcept {
    char* data = nullptr;
    const int available = BIO_nread0(write_bio(*stream_), &data);
    if (available <= 0) {
      if (after_flush_ == resume_action::transport_read) {
        submit_transport_read();
      } else {
        kick(after_flush_);
      }
      return;
    }
    transport_size_ = static_cast<std::size_t>(available);
    if (!try_start_child(child_operation_, [this, data] {
          return bexec::connect(
              make_transport_write_sender(scheduler_, *stream_, data,
                                          transport_size_),
              child_receiver<false>(*this));
        })) {
      post_complete_value(std::make_error_code(std::errc::protocol_error));
    }
  }

  void submit_transport_read() noexcept {
    char* data = nullptr;
    base::clear_errors();
    const int available = BIO_nwrite0(read_bio(*stream_), &data);
    if (available <= 0) {
      post_complete_value(base::last_error());
      return;
    }

    transport_size_ = static_cast<std::size_t>(available);
    if (!try_start_child(child_operation_, [this, data] {
          return bexec::connect(
              make_transport_read_sender(scheduler_, *stream_, data,
                                         transport_size_),
              child_receiver<true>(*this));
        })) {
      post_complete_value(std::make_error_code(std::errc::protocol_error));
    }
  }

  void submit_post() noexcept {
    if (!try_start_child(child_operation_, [this] {
          return bexec::connect(bexec::schedule(scheduler_),
                                post_receiver(*this));
        })) {
      // The result is already staged. A failed post cannot replace it.
      if (bnio::detail::stop_requested(receiver_)) stopped_ = true;
      deliver_terminal();
    }
  }

  template <bool Read>
  void handle_transport_complete(std::error_code ec,
                                 std::size_t result) noexcept {
    if (ec) {
      post_complete_value(ec);
      return;
    }
    if (result == 0) {
      // EOF (0 bytes, empty ec) is reported as connection_reset; otherwise the
      // state machine would treat 0 bytes as "keep looping" and hang forever.
      post_complete_value(std::make_error_code(std::errc::connection_reset));
      return;
    }

    if constexpr (Read) {
      ec = advance_bio<BIO_nwrite>(read_bio(*stream_), transport_size_, result);
    } else {
      ec = advance_bio<BIO_nread>(write_bio(*stream_), transport_size_, result);
    }
    if (ec) {
      post_complete_value(ec);
      return;
    }
    kick(Read ? after_read_ : resume_action::flush_output);
  }

  void deliver_terminal() noexcept {
    if (stopped_) {
      bexec::set_stopped(std::move(receiver_));
    } else {
      bnio::detail::set_status_value(std::move(receiver_), ec_);
    }
  }

  std::error_code ec_ = base::empty_error_code;
  std::size_t transport_size_ = 0;
  std::atomic<resume_action> driver_{resume_action::idle};
  resume_action after_read_ = resume_action::handshake;
  resume_action after_flush_ = resume_action::handshake;
  bool stopped_ = false;
  child_operations_type child_operation_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_STATE_MACHINE_H_
