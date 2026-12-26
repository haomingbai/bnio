#pragma once

#include <bexec/bexec.hpp>
#include <cstddef>
#include <system_error>
#include <utility>

namespace ssl_tunnel {

struct io_result {
  std::error_code error;
  std::size_t size = 0;
};

struct poll_result {
  std::error_code error;
  unsigned events = 0;
};

template <class Sender>
bexec::task<io_result> await_io(Sender sender) {
  co_return co_await bexec::then(std::move(sender),
                                 [](std::error_code error, std::size_t size) {
                                   return io_result{error, size};
                                 });
}

template <class Sender>
bexec::task<poll_result> await_poll(Sender sender) {
  co_return co_await bexec::then(std::move(sender),
                                 [](std::error_code error, unsigned events) {
                                   return poll_result{error, events};
                                 });
}

}  // namespace ssl_tunnel
