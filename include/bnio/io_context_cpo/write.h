/**
 * @file write.h
 * @brief Customization points for write operations.
 */

#pragma once
#ifndef BNIO_IO_CONTEXT_CPO_WRITE_H_
#define BNIO_IO_CONTEXT_CPO_WRITE_H_

#include <bnio/io_context_cpo/operation.h>

#include <utility>

namespace bnio {

/** Customization point for async_write. */
struct async_write_t : detail::buffer_operation<async_write_t> {
 private:
  friend struct detail::buffer_operation<async_write_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_write(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_write(
        std::forward<Args>(args)...);
  }
};

/** Customization point for async_write_some. */
struct async_write_some_t : detail::buffer_operation<async_write_some_t> {
 private:
  friend struct detail::buffer_operation<async_write_some_t>;

  template <class Target, class... Args>
  static constexpr auto call(Target&& target, Args&&... args)
      -> decltype(std::forward<Target>(target).async_write_some(
          std::forward<Args>(args)...)) {
    return std::forward<Target>(target).async_write_some(
        std::forward<Args>(args)...);
  }
};

}  // namespace bnio

#endif  // BNIO_IO_CONTEXT_CPO_WRITE_H_
