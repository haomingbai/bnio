/**
 * @file handshake_retry.h
 * @brief Factory-driven SSL handshake retry operation and sender.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_HANDSHAKE_RETRY_H_
#define BNIO_SSL_DETAIL_HANDSHAKE_RETRY_H_

#include <bnio/detail/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/context.h>
#include <bnio/ssl/detail/common.h>
#include <bnio/ssl/detail/handshake_concepts.h>
#include <bnio/ssl/detail/handshake_pause_table.h>
#include <bnio/ssl/detail/state_machine.h>
#include <bnio/ssl/handshake_pause.h>

#include <atomic>
#include <bexec/completion_signatures.hpp>
#include <bexec/detail/manual_lifetime.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/receiver.hpp>
#include <bexec/sender.hpp>
#include <cassert>
#include <optional>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

/**
 * Whole-operation driver for async_handshake(scheduler, type, factory).
 *
 * Transport pauses run through operation_base; the factory handles only
 * callback-driven pauses. Completes with set_value(std::error_code) or
 * set_stopped(); a factory-returned pause becomes protocol_error.
 */
template <class Scheduler, class NextLayer, class Receiver, class Factory>
class handshake_retry_operation
    : public operation_base<
          handshake_retry_operation<Scheduler, NextLayer, Receiver, Factory>,
          Scheduler, NextLayer, Receiver> {
 public:
  using base = operation_base<
      handshake_retry_operation<Scheduler, NextLayer, Receiver, Factory>,
      Scheduler, NextLayer, Receiver>;
  using receiver_type = std::remove_cvref_t<Receiver>;
  using factory_type = Factory;

  using retry_sender_type = std::remove_cvref_t<
      std::invoke_result_t<factory_type&, const std::error_code&>>;

  /**
   * Receiver handed to the factory's sender.
   *
   * get_env forwards the downstream environment so the stop token reaches the
   * user's work. Its completion stages either another attempt or a
   * terminal post. Accepts only
   * set_value(std::error_code) and set_stopped().
   */
  class retry_receiver {
   public:
    // Named explicitly so get_env's return type is available while the
    // operation class is still incomplete.
    using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));

    explicit retry_receiver(handshake_retry_operation& operation) noexcept
        : operation_(&operation) {}

    [[nodiscard]] env_type get_env() const noexcept {
      return bexec::get_env(operation_->receiver_);
    }

    void set_value(std::error_code ec) noexcept {
      if (!ec) {
        operation_->kick(driver_action::ssl_attempt);
        return;
      }
      // Returning a pause would expose an internal status or loop forever.
      operation_->post_complete_value(
          is_handshake_pause(ec)
              ? std::make_error_code(std::errc::protocol_error)
              : ec);
    }

    void set_stopped() noexcept { operation_->post_complete_stopped(); }

   private:
    handshake_retry_operation* operation_;
  };

  using retry_operation_type = decltype(bexec::connect(
      std::declval<retry_sender_type>(), std::declval<retry_receiver>()));

  // The factory returns by value and connects directly in child storage.
  static constexpr bool retry_nothrow = noexcept(bexec::connect(
      std::declval<factory_type&>()(std::declval<const std::error_code&>()),
      std::declval<retry_receiver>()));

  static constexpr bool nothrow_connect =
      base::nothrow_move && std::is_nothrow_move_constructible_v<Factory>;

  handshake_retry_operation(Scheduler scheduler, tcp::stream<NextLayer>& stream,
                            handshake_type type, Factory factory,
                            Receiver&& receiver) noexcept(nothrow_connect)
      : base(std::move(scheduler), stream, std::move(receiver)),
        type_(type),
        factory_(std::move(factory)) {}

  handshake_retry_operation(const handshake_retry_operation&) = delete;
  handshake_retry_operation& operator=(const handshake_retry_operation&) =
      delete;
  handshake_retry_operation(handshake_retry_operation&&) = delete;
  handshake_retry_operation& operator=(handshake_retry_operation&&) = delete;

  /** Runs the first SSL attempt after the shared stream check. */
  void on_start() noexcept {
    if (type_ == handshake_type::client) {
      SSL_set_connect_state(native_ssl(*this->stream_));
    } else {
      SSL_set_accept_state(native_ssl(*this->stream_));
    }
    kick(driver_action::ssl_attempt);
  }

  /**
   * Receives the staged action once the pending output flush finished.
   *
   * operation_base forwards handshake, finish, fail, and pause here. The action
   * is staged, never executed here: an inline flush completion must not nest
   * another driver frame.
   */
  void resume(resume_action action) noexcept {
    switch (action) {
      case resume_action::handshake:
        // An internal transport step (WANT_READ/WANT_WRITE) made progress:
        // run another SSL attempt.
        kick(driver_action::ssl_attempt);
        return;
      case resume_action::finish:
        this->post_complete_value(bnio::ssl::base::empty_error_code);
        return;
      case resume_action::fail:
        this->post_complete_error(this->pending_error_);
        return;
      case resume_action::pause:
        kick(driver_action::wait);
        return;
      default:
        // Defensive: operation_base never forwards transport_read here.
        // Report a protocol violation rather than re-running the attempt.
        this->post_complete_value(
            std::make_error_code(std::errc::protocol_error));
        return;
    }
  }

  /**
   * Receives a terminal completion staged by operation_base.
   *
   * Only queues it: driver_action::complete posts it as the driver loop's last
   * action, because the schedule post may destroy *this inline.
   */
  void on_terminal_staged() noexcept { kick(driver_action::complete); }

  void deliver_value(std::error_code ec) noexcept {
    bnio::detail::set_status_value(std::move(this->receiver_), ec);
  }

 private:
  enum class driver_action { idle, running, ssl_attempt, wait, complete };

  // One child is outstanding at a time. Its only completion either takes
  // the idle driver or publishes the next action for the active driver.
  // In particular, an inline callback cannot replace its own child during
  // start(). A failed release means there is already another action to run.
  void kick(driver_action action) noexcept {
    if (driver_.exchange(action, std::memory_order_acq_rel) !=
        driver_action::idle) {
      return;
    }

    for (;;) {
      if (action == driver_action::complete) {
        // The receiver can destroy this operation inside the post.
        this->submit_staged_completion();
        return;
      }
      // No new child can publish until this action starts it.
      driver_.store(driver_action::running, std::memory_order_relaxed);
      if (action == driver_action::ssl_attempt) {
        run_ssl_attempt();
      } else {
        assert(action == driver_action::wait);
        start_wait_round();
      }

      action = driver_action::running;
      if (driver_.compare_exchange_strong(action, driver_action::idle,
                                          std::memory_order_acq_rel,
                                          std::memory_order_acquire)) {
        // Do not recheck the slot: another thread can already have deleted it.
        return;
      }
    }
  }

  void run_ssl_attempt() noexcept {
    bnio::ssl::base::clear_errors();
    const int result = SSL_do_handshake(native_ssl(*this->stream_));
    if (result == 1) {
      // Success: flush whatever the handshake queued, then finish.
      this->flush_then(resume_action::finish);
      return;
    }

    const int error = SSL_get_error(native_ssl(*this->stream_), result);
    if (error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) {
      // Transport progress: flush pending output and perform the requested
      // read or write; resume(handshake) then runs another attempt.
      this->handle_ssl_error_value(error, resume_action::handshake);
      return;
    }
    if (const std::optional<handshake_pause_reason> reason =
            lookup_handshake_pause(error)) {
      // A pause is not an error: do not read the OpenSSL error queue.
      last_pause_ = make_handshake_pause_error(*reason);
      this->flush_then(resume_action::pause);
      return;
    }

    if (error == SSL_ERROR_ZERO_RETURN) {
      // Orderly close: terminal, no flush (like a transport EOF).
      this->post_complete_value(
          std::make_error_code(std::errc::connection_reset));
      return;
    }

    // Hard failure: the write BIO may hold a fatal alert (e.g. an ALPN
    // rejection), so flush before reporting the error.
    this->pending_error_ = bnio::ssl::base::last_error();
    this->flush_then(resume_action::fail);
  }

  void start_wait_round() noexcept {
    auto connect_child = [this]() noexcept(retry_nothrow) {
      return bexec::connect(factory_(std::as_const(last_pause_)),
                            retry_receiver(*this));
    };
    if constexpr (retry_nothrow) {
      child_operation_.emplace_from(connect_child);
    } else {
      try {
        child_operation_.emplace_from(connect_child);
      } catch (...) {
        this->post_complete_value(
            std::make_error_code(std::errc::protocol_error));
        return;
      }
    }
    bexec::start(*child_operation_);
  }

  handshake_type type_;
  factory_type factory_;
  std::error_code last_pause_ = bnio::ssl::base::empty_error_code;
  std::atomic<driver_action> driver_{driver_action::idle};

  // Declared last: it owns the factory child operation, which refers back to
  // this operation state.
  bexec::detail::manual_lifetime<retry_operation_type> child_operation_;
};

/**
 * Sender for async_handshake(scheduler, type, factory); completes with
 * set_value(std::error_code) or set_stopped() only. State is inline, so
 * connect does not allocate.
 */
template <class Scheduler, class NextLayer, class Factory>
  requires handshake_retry_factory<Factory>
class handshake_retry_sender {
 public:
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(std::error_code),
                                   bexec::set_stopped_t()>;
  using factory_type = std::remove_cvref_t<Factory>;

  static_assert(
      completion_signatures::template count_of<bexec::set_value_t>() == 1,
      "the retry sender must advertise exactly one value signature");
  static_assert(
      completion_signatures::template count_of<bexec::set_stopped_t>() == 1,
      "the retry sender must advertise exactly one stopped signature");
  static_assert(
      completion_signatures::template count_of<bexec::set_error_t>() == 0,
      "the retry sender must not advertise an error signature");

  handshake_retry_sender(Scheduler scheduler, tcp::stream<NextLayer>& stream,
                         handshake_type type, factory_type factory)
      : scheduler_(std::move(scheduler)),
        stream_(&stream),
        type_(type),
        factory_(std::move(factory)) {}

  template <class Receiver>
  using operation =
      handshake_retry_operation<Scheduler, NextLayer, Receiver, factory_type>;

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      noexcept(operation<Receiver>(std::move(scheduler_), *stream_, type_,
                                   std::move(factory_), std::move(receiver)))) {
    return operation<Receiver>(std::move(scheduler_), *stream_, type_,
                               std::move(factory_), std::move(receiver));
  }

  template <class Receiver>
    requires(std::copy_constructible<Scheduler> &&
             std::copy_constructible<factory_type>)
  auto connect(Receiver receiver) const& noexcept(noexcept(operation<Receiver>(
      scheduler_, *stream_, type_, factory_, std::move(receiver)))) {
    return operation<Receiver>(scheduler_, *stream_, type_, factory_,
                               std::move(receiver));
  }

 private:
  Scheduler scheduler_;
  tcp::stream<NextLayer>* stream_;
  handshake_type type_;
  factory_type factory_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_HANDSHAKE_RETRY_H_
