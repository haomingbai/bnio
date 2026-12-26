/**
 * @file stream_operations.h
 * @brief SSL stream async operation sender factories.
 */

#pragma once
#ifndef BNIO_SSL_TCP_STREAM_OPERATIONS_H_
#define BNIO_SSL_TCP_STREAM_OPERATIONS_H_

#include <bnio/buffer/holders.h>
#include <bnio/ssl/detail/async_operations.h>
#include <bnio/ssl/tcp/stream_class.h>

#include <type_traits>
#include <utility>

namespace bnio::ssl::tcp {

template <class NextLayer>
template <class Scheduler>
auto stream<NextLayer>::async_handshake(Scheduler scheduler,
                                        bnio::ssl::handshake_type type) {
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  return detail::handshake_sender<scheduler_type, NextLayer>(
      std::move(scheduler), *this, type, detail::handshake_default_factory{});
}

template <class NextLayer>
template <class Scheduler, class Factory>
  requires detail::handshake_retry_factory<Factory>
auto stream<NextLayer>::async_handshake(Scheduler scheduler,
                                        bnio::ssl::handshake_type type,
                                        Factory&& factory) {
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  using factory_type = std::remove_cvref_t<Factory>;
  return detail::handshake_retry_sender<scheduler_type, NextLayer,
                                        factory_type>(
      std::move(scheduler), *this, type, std::forward<Factory>(factory));
}

template <class NextLayer>
template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto stream<NextLayer>::async_read(Scheduler scheduler, Buffer&& buffer, int) {
  return detail::make_io_sender<detail::application_io::read, false>(
      std::move(scheduler), *this,
      bnio::detail::make_mutable_buffer_holder(std::forward<Buffer>(buffer)));
}

template <class NextLayer>
template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto stream<NextLayer>::async_read_some(Scheduler scheduler, Buffer&& buffer,
                                        int flags) {
  return async_read(std::move(scheduler), std::forward<Buffer>(buffer), flags);
}

template <class NextLayer>
template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto stream<NextLayer>::async_write(Scheduler scheduler, Buffer&& buffer, int) {
  return detail::make_io_sender<detail::application_io::write, true>(
      std::move(scheduler), *this,
      bnio::detail::make_const_buffer_holder(std::forward<Buffer>(buffer)));
}

template <class NextLayer>
template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto stream<NextLayer>::async_write_some(Scheduler scheduler, Buffer&& buffer,
                                         int) {
  return detail::make_io_sender<detail::application_io::write, false>(
      std::move(scheduler), *this,
      bnio::detail::make_const_buffer_holder(std::forward<Buffer>(buffer)));
}

template <class NextLayer>
template <class Scheduler>
auto stream<NextLayer>::async_shutdown(Scheduler scheduler) {
  using scheduler_type = std::remove_cvref_t<Scheduler>;
  return detail::shutdown_sender<scheduler_type, NextLayer>(
      std::move(scheduler), *this);
}

}  // namespace bnio::ssl::tcp

#endif  // BNIO_SSL_TCP_STREAM_OPERATIONS_H_
