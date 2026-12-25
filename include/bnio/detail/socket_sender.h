/**
 * @file socket_sender.h
 * @brief Adapts scheduler operations to the owning socket interfaces.
 */

#pragma once
#ifndef BNIO_DETAIL_SOCKET_SENDER_H_
#define BNIO_DETAIL_SOCKET_SENDER_H_

#include <bnio/buffer/holders.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <bexec/sender.hpp>
#include <cerrno>
#include <cstddef>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::detail {
/** @cond BNIO_DETAIL */

// Keep the scheduler, destination and buffer in their final storage before a
// child can borrow them. The child is connected once and destroyed first.
template <class Request>
struct socket_sender {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, typename Request::value_type),
      bexec::set_stopped_t()>;

  Request request;

  template <class Receiver>
  class operation {
    Request request_;
    Receiver receiver_;

    struct child_receiver {
      operation* owner;
      using env_type = decltype(bexec::get_env(std::declval<Receiver&>()));

      [[nodiscard]] env_type get_env() const noexcept {
        return bexec::get_env(owner->receiver_);
      }
      void set_value(std::error_code ec,
                     typename Request::result_type result) noexcept {
        auto value = owner->request_.finish(ec, result);
        bexec::set_value(std::move(owner->receiver_), std::move(ec),
                         std::move(value));
      }
      void set_stopped() noexcept {
        owner->request_.cancel();
        bexec::set_stopped(std::move(owner->receiver_));
      }
    };

    decltype(bexec::connect(std::declval<Request&>().make_sender(),
                            child_receiver{})) child_;

   public:
    operation(Request&& request, Receiver&& receiver) noexcept(
        std::is_nothrow_move_constructible_v<Request> &&
        std::is_nothrow_move_constructible_v<Receiver> &&
        noexcept(bexec::connect(request.make_sender(), child_receiver{})))
        : request_(std::move(request)),
          receiver_(std::move(receiver)),
          child_(bexec::connect(request_.make_sender(), child_receiver{this})) {
    }

    operation(const operation&) = delete;
    operation& operator=(const operation&) = delete;

    void start() noexcept { bexec::start(child_); }
  };

  template <class Receiver>
  auto connect(Receiver receiver) && noexcept(
      noexcept(operation<Receiver>(std::move(request), std::move(receiver)))) {
    return operation<Receiver>(std::move(request), std::move(receiver));
  }
};

template <class Socket, class Scheduler, class View>
struct socket_accept {
  using result_type = int;
  using value_type = Socket;
  Scheduler scheduler;
  View socket;
  int flags;

  decltype(auto) make_sender() noexcept(
      noexcept(scheduler.async_accept(socket, flags))) {
    return scheduler.async_accept(socket, flags);
  }
  Socket finish(std::error_code& ec, int fd) noexcept {
    // Native failures can carry a negative errno. A foreign scheduler may
    // even use zero for its error payload. Neither transfers ownership.
    Socket accepted;
    if (!ec) {
      accepted.assign(fd);
      if (!accepted.is_open()) {
        ec = {fd < 0 ? EBADF : errno, std::generic_category()};
      }
    }
    return accepted;
  }
  void cancel() noexcept {}
};

template <class Holder, class Factory>
struct socket_transfer {
  using result_type = std::size_t;
  using value_type = std::size_t;
  Holder holder;
  Factory factory;

  auto buffer() const noexcept {
    if constexpr (std::is_same_v<Holder, const_buffer_holder>) {
      return const_buffer(holder.data(), holder.size());
    } else {
      return bnio::buffer(holder.view());
    }
  }
  decltype(auto) make_sender() noexcept(noexcept(factory(buffer()))) {
    return factory(buffer());
  }
  void commit(std::size_t size) noexcept {
    if constexpr (requires { holder.commit(size); }) holder.commit(size);
  }
  std::size_t finish(std::error_code, std::size_t size) noexcept {
    commit(size);
    return size;
  }
  void cancel() noexcept { commit(0); }
};

template <class Scheduler, class View, class Buffer>
auto socket_read(Scheduler&& scheduler, View socket, Buffer&& buffer,
                 int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_read(socket, std::declval<mutable_buffer>(), flags));
  return socket_sender{socket_transfer{
      make_mutable_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket, flags](
          mutable_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_read(socket, std::move(bytes), flags);
      }}};
}

template <class Scheduler, class View, class Buffer>
auto socket_read_some(Scheduler&& scheduler, View socket, Buffer&& buffer,
                      int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_read_some(socket, std::declval<mutable_buffer>(), flags));
  return socket_sender{socket_transfer{
      make_mutable_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket, flags](
          mutable_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_read_some(socket, std::move(bytes), flags);
      }}};
}

template <class Scheduler, class View, class Buffer>
auto socket_write(Scheduler&& scheduler, View socket, Buffer&& buffer,
                  int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_write(socket, std::declval<const_buffer&>(), flags));
  return socket_sender{socket_transfer{
      make_const_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket,
       flags](const_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_write(socket, bytes, flags);
      }}};
}

template <class Scheduler, class View, class Buffer>
auto socket_write_some(Scheduler&& scheduler, View socket, Buffer&& buffer,
                       int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_write_some(socket, std::declval<const_buffer&>(), flags));
  return socket_sender{socket_transfer{
      make_const_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket,
       flags](const_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_write_some(socket, bytes, flags);
      }}};
}

template <class Scheduler, class View, class Buffer>
auto socket_receive(Scheduler&& scheduler, View socket, Buffer&& buffer,
                    int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_receive(socket, std::declval<mutable_buffer&>(), flags));
  return socket_sender{socket_transfer{
      make_mutable_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket, flags](
          mutable_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_receive(socket, bytes, flags);
      }}};
}

template <class Scheduler, class View, class Buffer>
auto socket_send(Scheduler&& scheduler, View socket, Buffer&& buffer,
                 int flags) {
  constexpr bool nothrow = noexcept(
      scheduler.async_send(socket, std::declval<const_buffer&>(), flags));
  return socket_sender{socket_transfer{
      make_const_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket,
       flags](const_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_send(socket, bytes, flags);
      }}};
}

template <class Scheduler, class View, class Buffer, class Endpoint>
auto socket_receive_from(Scheduler&& scheduler, View socket, Buffer&& buffer,
                         Endpoint& endpoint, int flags) {
  constexpr bool nothrow = noexcept(scheduler.async_receive_from(
      socket, std::declval<mutable_buffer&>(), endpoint, flags));
  return socket_sender{socket_transfer{
      make_mutable_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket, flags, &endpoint](
          mutable_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_receive_from(socket, bytes, endpoint, flags);
      }}};
}

template <class Scheduler, class View, class Buffer, class Endpoint>
auto socket_send_to(Scheduler&& scheduler, View socket, Buffer&& buffer,
                    const Endpoint& endpoint, int flags) {
  constexpr bool nothrow = noexcept(scheduler.async_send_to(
      socket, std::declval<const_buffer&>(), endpoint, flags));
  return socket_sender{socket_transfer{
      make_const_buffer_holder(std::forward<Buffer>(buffer)),
      [scheduler = std::move(scheduler), socket, flags, endpoint](
          const_buffer bytes) mutable noexcept(nothrow) -> decltype(auto) {
        return scheduler.async_send_to(socket, bytes, endpoint, flags);
      }}};
}

/** @endcond */
}  // namespace bnio::detail

#endif  // BNIO_DETAIL_SOCKET_SENDER_H_
