/**
 * @file native_io.h
 * @brief Native I/O operation sender factories.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_

#include <bnio/async_io/local/socket_view.h>
#include <bnio/detail/posix/io_context/class.h>

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/detail/linux/io_context_native_io/factories.h>
#elif defined(BNIO_HAS_IO_CONTEXT_BSD)
#include <bnio/detail/bsd/io_context_native_io/factories.h>
#else
#error "bnio::detail::native_io: POSIX platform requires Linux or BSD backend."
#endif

#include <bnio/detail/posix/io_context/native_io_sender.h>
#include <bnio/detail/posix/io_context/random_access_file_io.h>
#include <bnio/detail/posix/io_context/resolve.h>
#include <bnio/detail/posix/io_context/stream_file_io.h>
#include <bnio/detail/posix/io_context/timer_wait.h>
#include <bnio/detail/posix/io_context/transfer_all.h>

#include <cstddef>
#include <system_error>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

template <>
struct transfer_traits<async_io::local::stream_socket_view, true> {
  [[nodiscard]] static std::error_code normalize_error(
      std::error_code error, std::size_t transferred) noexcept {
    // Preserve startup errors. Once bytes were written, peer loss is a
    // broken pipe for the whole-buffer local stream operation.
    if (!error || transferred == 0) return error;
    if (error == std::errc::not_connected ||
        error == std::errc::connection_reset) {
      return std::make_error_code(std::errc::broken_pipe);
    }
    return error;
  }
};

}  // namespace bnio::detail
/** @endcond */

namespace bnio {

// The schedule kind lets start() honor the defer policy: defer publishes
// only through the shared queue, never the worker-local one. Default: post.

template <io_context::schedule_kind Kind>
inline auto io_context::async_read(async_io::stream_socket_view socket,
                                   mutable_buffer buffer, int flags) noexcept {
  return detail::make_transfer<Kind, detail::make_stream_read_request>(
      *this, socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read_some(async_io::stream_socket_view socket,
                                        mutable_buffer buffer,
                                        int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_stream_read_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write(async_io::stream_socket_view socket,
                                    const_buffer buffer, int flags) noexcept {
  return detail::make_transfer<Kind, detail::make_stream_write_request>(
      *this, socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write_some(async_io::stream_socket_view socket,
                                         const_buffer buffer,
                                         int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_stream_write_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive(async_io::datagram_socket_view socket,
                                      mutable_buffer buffer,
                                      int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_receive_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send(async_io::datagram_socket_view socket,
                                   const_buffer buffer, int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_send_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive_from(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    ip::endpoint& endpoint, int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_receive_from_request(socket, buffer,
                                                        endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send_to(async_io::datagram_socket_view socket,
                                      const_buffer buffer,
                                      const ip::endpoint& endpoint,
                                      int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this,
      detail::make_datagram_send_to_request(socket, buffer, endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read(async_io::local::stream_socket_view socket,
                                   mutable_buffer buffer, int flags) noexcept {
  return detail::make_transfer<Kind, detail::make_local_stream_read_request>(
      *this, socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read_some(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_stream_read_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write(async_io::local::stream_socket_view socket,
                                    const_buffer buffer, int flags) noexcept {
  return detail::make_transfer<Kind, detail::make_local_stream_write_request>(
      *this, socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write_some(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_stream_write_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this,
      detail::make_local_datagram_receive_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send(async_io::local::datagram_socket_view socket,
                                   const_buffer buffer, int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_send_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive_from(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    async_io::local::endpoint& endpoint, int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_receive_from_request(socket, buffer,
                                                              endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send_to(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    const async_io::local::endpoint& endpoint, int flags) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_send_to_request(socket, buffer,
                                                         endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_accept(async_io::stream_socket_view socket,
                                     int flags) noexcept {
  // Deferred accept skips the eager probe so kqueue enters
  // publish_io_deferred() and participates in peer handoff (matching io_uring).
  return detail::make_io_sender<Kind>(
      *this, detail::make_accept_request(socket, flags),
      Kind != schedule_kind::defer);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_connect(async_io::stream_socket_view socket,
                                      const ip::endpoint& endpoint) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_connect_request(socket, endpoint));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_accept(async_io::local::stream_socket_view socket,
                                     int flags) noexcept {
  // Deferred accept skips the eager probe so kqueue enters
  // publish_io_deferred() and participates in peer handoff (matching io_uring).
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_accept_request(socket, flags),
      Kind != schedule_kind::defer);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_connect(
    async_io::local::stream_socket_view socket,
    const async_io::local::endpoint& endpoint) noexcept {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_connect_request(socket, endpoint));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_poll(async_io::descriptor_view descriptor,
                                   unsigned poll_mask) {
  return detail::make_io_sender<Kind>(
      *this, detail::poll_request(descriptor, poll_mask));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_resolve(async_io::dns_query query,
                                      async_io::dns_result_view result) {
  return detail::resolve_sender<Kind>(*this, std::move(query), result);
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_resolve(std::string_view host,
                                      std::string_view service,
                                      async_io::dns_result_view result) {
  return async_resolve<Kind>(async_io::dns_query(host, service), result);
}

inline auto steady_timer::async_wait() {
  return detail::timer_wait_sender(*this);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read(
    async_io::stream_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_read<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read_some(
    async_io::stream_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_read_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write(
    async_io::stream_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_write<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write_some(
    async_io::stream_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_write_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_receive<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send(
    async_io::datagram_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_send<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive_from(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    ip::endpoint& endpoint, int flags) const noexcept {
  return context_->async_receive_from<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send_to(
    async_io::datagram_socket_view socket, const_buffer buffer,
    const ip::endpoint& endpoint, int flags) const noexcept {
  return context_->async_send_to<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_read<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read_some(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_read_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_write<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write_some(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_write_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    int flags) const noexcept {
  return context_->async_receive<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    int flags) const noexcept {
  return context_->async_send<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive_from(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    async_io::local::endpoint& endpoint, int flags) const noexcept {
  return context_->async_receive_from<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send_to(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    const async_io::local::endpoint& endpoint, int flags) const noexcept {
  return context_->async_send_to<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_accept(
    async_io::stream_socket_view socket, int flags) const noexcept {
  return context_->async_accept<Kind>(socket, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_connect(
    async_io::stream_socket_view socket,
    const ip::endpoint& endpoint) const noexcept {
  return context_->async_connect<Kind>(socket, endpoint);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_accept(
    async_io::local::stream_socket_view socket, int flags) const noexcept {
  return context_->async_accept<Kind>(socket, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_connect(
    async_io::local::stream_socket_view socket,
    const async_io::local::endpoint& endpoint) const noexcept {
  return context_->async_connect<Kind>(socket, endpoint);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_poll(
    async_io::descriptor_view descriptor, unsigned poll_mask) const {
  return context_->async_poll<Kind>(descriptor, poll_mask);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_resolve(
    async_io::dns_query query, async_io::dns_result_view result) const {
  return context_->async_resolve<Kind>(std::move(query), result);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_resolve(
    std::string_view host, std::string_view service,
    async_io::dns_result_view result) const {
  return context_->async_resolve<Kind>(host, service, result);
}

}  // namespace bnio

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_
