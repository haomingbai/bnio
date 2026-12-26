/**
 * @file read.h
 * @brief Customization points for read operations.
 */

#pragma once
#ifndef BNIO_IO_CONTEXT_CPO_READ_H_
#define BNIO_IO_CONTEXT_CPO_READ_H_

#include <bnio/io_context_cpo/operation.h>

#include <utility>

namespace bnio {

/** Customization point for async_read. */
struct async_read_t : detail::buffer_operation<async_read_t> {
 private:
  friend struct detail::buffer_operation<async_read_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_read(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_read(std::forward<Args>(args)...);
  }
};

/** Customization point for async_read_some. */
struct async_read_some_t : detail::buffer_operation<async_read_some_t> {
 private:
  friend struct detail::buffer_operation<async_read_some_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_read_some(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_read_some(
        std::forward<Args>(args)...);
  }
};

}  // namespace bnio

#endif  // BNIO_IO_CONTEXT_CPO_READ_H_
