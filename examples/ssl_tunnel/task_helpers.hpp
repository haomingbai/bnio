#pragma once

#include <bexec/bexec.hpp>
#include <cstddef>
#include <system_error>
#include <utility>

namespace ssl_tunnel {

/** Result of an asynchronous byte transfer in the tunnel example. */
struct io_result {
  /** Error reported by the sender. */
  std::error_code error;
  /** Number of bytes transferred. */
  std::size_t size = 0;
};

/** Result of an asynchronous poll in the tunnel example. */
struct poll_result {
  /** Error reported by the sender. */
  std::error_code error;
  /** Readiness flags returned by the sender. */
  unsigned events = 0;
};

/** Awaits a sender that returns an error code and byte count. */
template <class Sender>
bexec::task<io_result> await_io(Sender sender) {
  co_return co_await bexec::then(std::move(sender),
                                 [](std::error_code error, std::size_t size) {
                                   return io_result{error, size};
                                 });
}

/** Awaits a sender that returns an error code and readiness flags. */
template <class Sender>
bexec::task<poll_result> await_poll(Sender sender) {
  co_return co_await bexec::then(std::move(sender),
                                 [](std::error_code error, unsigned events) {
                                   return poll_result{error, events};
                                 });
}

}  // namespace ssl_tunnel
