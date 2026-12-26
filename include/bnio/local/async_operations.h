/**
 * @file async_operations.h
 * @brief Local (AF_UNIX) async operation sender factories.
 */

#pragma once
#ifndef BNIO_LOCAL_ASYNC_OPERATIONS_H_
#define BNIO_LOCAL_ASYNC_OPERATIONS_H_

#include <bnio/buffer.h>
#include <bnio/detail/socket_sender.h>
#include <bnio/local/acceptor.h>
#include <bnio/local/socket.h>

#include <utility>

namespace bnio::local {

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto stream_socket::async_read(Scheduler scheduler, Buffer&& buffer,
                               int flags) {
  return detail::socket_read(std::move(scheduler), view(),
                             std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto stream_socket::async_read_some(Scheduler scheduler, Buffer&& buffer,
                                    int flags) {
  return detail::socket_read_some(std::move(scheduler), view(),
                                  std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto stream_socket::async_write(Scheduler scheduler, Buffer&& buffer,
                                int flags) {
  return detail::socket_write(std::move(scheduler), view(),
                              std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto stream_socket::async_write_some(Scheduler scheduler, Buffer&& buffer,
                                     int flags) {
  return detail::socket_write_some(std::move(scheduler), view(),
                                   std::forward<Buffer>(buffer), flags);
}

template <class Scheduler>
auto stream_socket::async_connect(Scheduler scheduler,
                                  const async_io::local::endpoint& endpoint) {
  return scheduler.async_connect(view(), endpoint);
}

template <class Scheduler>
auto stream_acceptor::async_accept(Scheduler scheduler, int flags) {
  return detail::socket_sender{
      detail::socket_accept<stream_socket, Scheduler, decltype(view())>{
          std::move(scheduler), view(), flags}};
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto datagram_socket::async_send(Scheduler scheduler, Buffer&& buffer,
                                 int flags) {
  return detail::socket_send(std::move(scheduler), view(),
                             std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto datagram_socket::async_receive(Scheduler scheduler, Buffer&& buffer,
                                    int flags) {
  return detail::socket_receive(std::move(scheduler), view(),
                                std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto datagram_socket::async_send_to(Scheduler scheduler, Buffer&& buffer,
                                    const async_io::local::endpoint& endpoint,
                                    int flags) {
  return detail::socket_send_to(std::move(scheduler), view(),
                                std::forward<Buffer>(buffer), endpoint, flags);
}

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto datagram_socket::async_receive_from(Scheduler scheduler, Buffer&& buffer,
                                         async_io::local::endpoint& endpoint,
                                         int flags) {
  return detail::socket_receive_from(std::move(scheduler), view(),
                                     std::forward<Buffer>(buffer), endpoint,
                                     flags);
}

}  // namespace bnio::local

#endif  // BNIO_LOCAL_ASYNC_OPERATIONS_H_
