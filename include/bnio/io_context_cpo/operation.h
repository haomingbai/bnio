/**
 * @file operation.h
 * @brief Common forwarding for stream and datagram operations.
 */

#pragma once
#ifndef BNIO_IO_CONTEXT_CPO_OPERATION_H_
#define BNIO_IO_CONTEXT_CPO_OPERATION_H_

#include <utility>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

// Try the owner's member first so it can retain its buffer adapter. Native
// views use the provider's member. Forward flags and offsets unchanged.
template <class Op, unsigned Extra = 0>
struct buffer_operation {
  template <class Provider, class Socket, class Buffer, class... Args>
    requires (sizeof...(Args) == Extra || sizeof...(Args) == Extra + 1) &&
      (requires { Op::call(std::declval<Socket>(), std::declval<Provider>(),
                           std::declval<Buffer>(), std::declval<Args>()...); } ||
       requires { Op::call(std::declval<Provider>(), std::declval<Socket>(),
                           std::declval<Buffer>(), std::declval<Args>()...); })
  constexpr decltype(auto) operator()(Provider&& provider, Socket&& socket,
                                      Buffer&& buffer, Args&&... args) const {
    if constexpr (requires {
                    Op::call(std::forward<Socket>(socket),
                             std::forward<Provider>(provider),
                             std::forward<Buffer>(buffer),
                             std::forward<Args>(args)...);
                  }) {
      return Op::call(
          std::forward<Socket>(socket), std::forward<Provider>(provider),
          std::forward<Buffer>(buffer), std::forward<Args>(args)...);
    } else {
      return Op::call(
          std::forward<Provider>(provider), std::forward<Socket>(socket),
          std::forward<Buffer>(buffer), std::forward<Args>(args)...);
    }
  }
};

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_IO_CONTEXT_CPO_OPERATION_H_
