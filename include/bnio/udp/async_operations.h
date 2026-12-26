/**
 * @file async_operations.h
 * @brief UDP async operation sender factories.
 */

#pragma once
#ifndef BNIO_UDP_ASYNC_OPERATIONS_H_
#define BNIO_UDP_ASYNC_OPERATIONS_H_

#include <bnio/detail/socket_sender.h>
#include <bnio/udp/socket.h>

#include <utility>

namespace bnio::udp {

/** Sends one datagram to the default peer (see socket::async_send). */
template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto socket::async_send(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_send(std::move(scheduler), view(),
                             std::forward<Buffer>(buffer), flags);
}

/** Receives one datagram from the default peer (see socket::async_receive). */
template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto socket::async_receive(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_receive(std::move(scheduler), view(),
                                std::forward<Buffer>(buffer), flags);
}

/**
 * Sends one datagram to @p endpoint without a connected socket
 * (see socket::async_send_to).
 */
template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto socket::async_send_to(Scheduler scheduler, Buffer&& buffer,
                           const ip::endpoint& endpoint, int flags) {
  return detail::socket_send_to(std::move(scheduler), view(),
                                std::forward<Buffer>(buffer), endpoint, flags);
}

/**
 * Receives one datagram and stores its source in @p endpoint
 * (see socket::async_receive_from).
 */
template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto socket::async_receive_from(Scheduler scheduler, Buffer&& buffer,
                                ip::endpoint& endpoint, int flags) {
  return detail::socket_receive_from(std::move(scheduler), view(),
                                     std::forward<Buffer>(buffer), endpoint,
                                     flags);
}

}  // namespace bnio::udp

#endif  // BNIO_UDP_ASYNC_OPERATIONS_H_
