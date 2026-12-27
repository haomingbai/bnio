/**
 * @file senders.h
 * @brief SSL async operation sender types.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_SENDERS_H_
#define BNIO_SSL_DETAIL_SENDERS_H_

#include <bnio/ssl/context.h>
#include <bnio/ssl/detail/handshake_retry.h>
#include <bnio/ssl/detail/read_write.h>
#include <bnio/ssl/detail/shutdown.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/just.hpp>
#include <concepts>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

/**
 * Factory used by the 2-argument async_handshake.
 *
 * The retry operation drives transport pauses itself, so this factory sees
 * only callback-driven pauses. Completing with operation_not_supported
 * terminates a handshake the caller has no way to resume.
 */
struct handshake_default_factory {
  [[nodiscard]] auto operator()(const std::error_code&) const {
    return bexec::just(
        std::make_error_code(std::errc::operation_not_supported));
  }
};

/**
 * Sender for the 2-argument async_handshake: the retry sender with a factory
 * that completes callback-driven pauses with operation_not_supported.
 */
template <class Scheduler, class NextLayer>
using handshake_sender =
    handshake_retry_sender<Scheduler, NextLayer, handshake_default_factory>;

/** Plaintext reads and writes share their connection and storage. */
template <class Scheduler, class NextLayer, class Holder,
          application_io Application, bool CompleteBuffer>
struct io_sender {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  Scheduler scheduler;
  bnio::ssl::stream<NextLayer>* stream;
  Holder buffer;

  template <class Receiver>
  using operation = io_operation<Scheduler, NextLayer, Holder, Receiver,
                                 Application, CompleteBuffer>;

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(noexcept(operation<Receiver>(
      std::move(scheduler), *stream, std::move(buffer), std::move(receiver)))) {
    return operation<Receiver>(std::move(scheduler), *stream, std::move(buffer),
                               std::move(receiver));
  }
};

template <application_io Application, bool CompleteBuffer, class Scheduler,
          class NextLayer, class Holder>
auto make_io_sender(Scheduler&& scheduler, bnio::ssl::stream<NextLayer>& stream,
                    Holder holder) {
  return io_sender<Scheduler, NextLayer, Holder, Application, CompleteBuffer>{
      std::move(scheduler), &stream, std::move(holder)};
}

/** Sender for the SSL shutdown operation. */
template <class Scheduler, class NextLayer>
class shutdown_sender {
 public:
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(std::error_code),
                                   bexec::set_stopped_t()>;

  shutdown_sender(Scheduler scheduler, bnio::ssl::stream<NextLayer>& stream)
      : scheduler_(std::move(scheduler)), stream_(&stream) {}

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      noexcept(shutdown_operation<Scheduler, NextLayer, Receiver>(
          std::move(scheduler_), *stream_, std::move(receiver)))) {
    return shutdown_operation<Scheduler, NextLayer, Receiver>(
        std::move(scheduler_), *stream_, std::move(receiver));
  }

  template <class Receiver>
    requires std::copy_constructible<Scheduler>
  auto connect(Receiver receiver) const& noexcept(
      noexcept(shutdown_operation<Scheduler, NextLayer, Receiver>(
          scheduler_, *stream_, std::move(receiver)))) {
    return shutdown_operation<Scheduler, NextLayer, Receiver>(
        scheduler_, *stream_, std::move(receiver));
  }

 private:
  Scheduler scheduler_;
  bnio::ssl::stream<NextLayer>* stream_;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_SENDERS_H_
