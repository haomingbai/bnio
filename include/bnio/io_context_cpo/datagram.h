/**
 * @file datagram.h
 * @brief Customization points for datagram operations.
 */

#pragma once
#ifndef BNIO_IO_CONTEXT_CPO_DATAGRAM_H_
#define BNIO_IO_CONTEXT_CPO_DATAGRAM_H_

#include <bnio/io_context_cpo/operation.h>

#include <utility>

namespace bnio {

/** Customization point for async_send. */
struct async_send_t : detail::buffer_operation<async_send_t> {
 private:
  friend struct detail::buffer_operation<async_send_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_send(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_send(std::forward<Args>(args)...);
  }
};

/** Customization point for async_receive. */
struct async_receive_t : detail::buffer_operation<async_receive_t> {
 private:
  friend struct detail::buffer_operation<async_receive_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_receive(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_receive(
        std::forward<Args>(args)...);
  }
};

/** Customization point for async_send_to. */
struct async_send_to_t : detail::buffer_operation<async_send_to_t, 1> {
 private:
  friend struct detail::buffer_operation<async_send_to_t, 1>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_send_to(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_send_to(
        std::forward<Args>(args)...);
  }
};

/** Customization point for async_receive_from. */
struct async_receive_from_t
    : detail::buffer_operation<async_receive_from_t, 1> {
 private:
  friend struct detail::buffer_operation<async_receive_from_t, 1>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_receive_from(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_receive_from(
        std::forward<Args>(args)...);
  }
};

}  // namespace bnio

#endif  // BNIO_IO_CONTEXT_CPO_DATAGRAM_H_
