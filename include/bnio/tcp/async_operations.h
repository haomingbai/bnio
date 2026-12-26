/**
 * @file async_operations.h
 * @brief TCP async operation sender factories.
 */

#pragma once
#ifndef BNIO_TCP_ASYNC_OPERATIONS_H_
#define BNIO_TCP_ASYNC_OPERATIONS_H_

#include <bnio/buffer.h>
#include <bnio/detail/socket_sender.h>
#include <bnio/tcp/acceptor.h>
#include <bnio/tcp/socket.h>

#include <utility>

namespace bnio::tcp {

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto socket::async_read(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_read(std::move(scheduler), view(),
                             std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::mutable_buffer_argument Buffer>
auto socket::async_read_some(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_read_some(std::move(scheduler), view(),
                                  std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto socket::async_write(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_write(std::move(scheduler), view(),
                              std::forward<Buffer>(buffer), flags);
}

template <class Scheduler, bnio::detail::const_buffer_argument Buffer>
auto socket::async_write_some(Scheduler scheduler, Buffer&& buffer, int flags) {
  return detail::socket_write_some(std::move(scheduler), view(),
                                   std::forward<Buffer>(buffer), flags);
}

template <class Scheduler>
auto socket::async_connect(Scheduler scheduler, const ip::endpoint& endpoint) {
  return scheduler.async_connect(view(), endpoint);
}

template <class Scheduler>
auto acceptor::async_accept(Scheduler scheduler, int flags) {
  return detail::socket_sender{
      detail::socket_accept<socket, Scheduler, decltype(view())>{
          std::move(scheduler), view(), flags}};
}

}  // namespace bnio::tcp

#endif  // BNIO_TCP_ASYNC_OPERATIONS_H_
