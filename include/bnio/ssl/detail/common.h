/**
 * @file common.h
 * @brief Common SSL async operation support.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_COMMON_H_
#define BNIO_SSL_DETAIL_COMMON_H_

#include <bnio/buffer.h>
#include <bnio/common/stop_requested.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/stream_class.h>
#include <openssl/ssl.h>
#if __has_include(<sys/socket.h>)
#include <sys/socket.h>
#endif

#include <bexec/operation_state.hpp>
#include <cstddef>
#include <limits>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class NextLayer>
[[nodiscard]] BIO* read_bio(bnio::ssl::stream<NextLayer>& stream) noexcept {
  return stream.native_read_bio();
}

template <class NextLayer>
[[nodiscard]] BIO* write_bio(bnio::ssl::stream<NextLayer>& stream) noexcept {
  return stream.native_write_bio();
}

/**
 * Returns the native SSL handle behind a stream's non-owning view.
 */
template <class NextLayer>
[[nodiscard]] SSL* native_ssl(
    const bnio::ssl::stream<NextLayer>& stream) noexcept {
  return stream.native_handle().native_handle();
}

enum class resume_action {
  idle,
  running,
  flush_output,
  // Resume another SSL attempt after an internal transport step.
  handshake,
  shutdown,
  transport_read,
  finish,
  // Delivered after the output flush of a callback-driven handshake pause:
  // the retry operation invokes its factory for the staged pause.
  pause,
};

[[nodiscard]] inline int bounded_int_size(std::size_t size) noexcept {
  constexpr auto max_int =
      static_cast<std::size_t>(std::numeric_limits<int>::max());
  return static_cast<int>(size > max_int ? max_int : size);
}

// Only preparation can throw. Once start publishes the child the receiver
// can destroy all of the storage, including on the calling thread.
template <class Storage, class Connect>
[[nodiscard]] bool try_start_child(Storage& storage,
                                   Connect&& connect) noexcept {
  try {
    if constexpr (requires {
                    storage.emplace_from(std::forward<Connect>(connect));
                  }) {
      bexec::start(storage.emplace_from(std::forward<Connect>(connect)));
    } else {
      using child_type = std::invoke_result_t<Connect>;
      bexec::start(storage.template emplace_from<child_type>(
          std::forward<Connect>(connect)));
    }
    return true;
  } catch (...) {
    return false;
  }
}

// BIO_nread0 and BIO_nwrite0 returned a positive int for the offered window.
// Check the count before narrowing or changing the BIO's cursor.
template <auto Advance>
[[nodiscard]] std::error_code advance_bio(BIO* bio, std::size_t available,
                                          std::size_t transferred) noexcept {
  if (transferred > available) return base::make_no_ssl_error();
  const int n = static_cast<int>(transferred);
  char* data = nullptr;
  base::clear_errors();
  return Advance(bio, &data, n) == n ? base::empty_error_code
                                     : base::last_error();
}

template <class Scheduler, class NextLayer>
decltype(auto) make_transport_read_sender(Scheduler& scheduler,
                                          bnio::ssl::stream<NextLayer>& stream,
                                          void* data, std::size_t size) {
  auto buffer = bnio::buffer(data, size);
  return stream.next_layer().async_read_some(scheduler, buffer);
}

template <class Scheduler, class NextLayer>
decltype(auto) make_transport_write_sender(Scheduler& scheduler,
                                           bnio::ssl::stream<NextLayer>& stream,
                                           const void* data, std::size_t size) {
  auto buffer = bnio::buffer(data, size);
  auto& next_layer = stream.next_layer();
#if defined(MSG_NOSIGNAL)
  // Preserve SIGPIPE suppression for sockets without requiring flags from
  // other transports. Each TLS layer writes only to its immediate peer.
  if constexpr (requires {
                  next_layer.async_write_some(scheduler, buffer, 0);
                }) {
    return next_layer.async_write_some(scheduler, buffer, MSG_NOSIGNAL);
  } else
#endif
  {
    return next_layer.async_write_some(scheduler, buffer);
  }
}

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_COMMON_H_
