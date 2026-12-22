/**
 * @file native_io.h
 * @brief Native I/O operation sender factories.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_

#if defined(BNIO_HAS_IO_CONTEXT_POSIX)
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/detail/linux/io_context_native_io/factories.h>
#elif defined(BNIO_HAS_IO_CONTEXT_BSD)
#include <bnio/detail/bsd/io_context_native_io/factories.h>
#else
#error "bnio::detail::native_io: POSIX platform requires Linux or BSD backend."
#endif
#else
#error "bnio::detail::native_io requires a POSIX platform."
#endif

#include <bnio/detail/posix/io_context/read_all.h>
#include <bnio/detail/posix/io_context/timer_wait.h>
#include <bnio/detail/posix/io_context/write_all.h>

namespace bnio::detail {

template <io_context::schedule_kind Kind, class Receiver>
class resolve_operation : public native_operation_base {
 public:
  resolve_operation(io_context& context, async_io::dns_query query,
                    async_io::dns_result_view result, Receiver receiver)
      : context_(&context),
        query_(std::move(query)),
        result_(result),
        receiver_(std::move(receiver)) {}

  void start() noexcept {
    // Token check at the start observation point: a cancel here is marked
    // and execute() delivers set_stopped for it.
    canceled_ = stop_requested(receiver_);
    if (!schedule_policy<Kind>::publish_cpu(*context_, *this)) {
      // Context already stopping: complete inline instead of stranding.
      execute();
    }
  }

  void execute() noexcept override {
    if (canceled_ || stop_requested(receiver_)) {
      // Honor either observation before touching the result buffer.
      bexec::set_stopped(std::move(receiver_));
      return;
    }

    if (context_->is_stopped()) {
      // Context aborted before resolve ran: skip DNS and deliver
      // set_value(operation_canceled, 0).
      bexec::set_value(std::move(receiver_),
                       std::make_error_code(std::errc::operation_canceled),
                       std::size_t{0});
      return;
    }

    std::size_t count = 0;
    const std::error_code ec = async_io::resolve_dns(query_, result_, count);
    // Success or resolver error both exit through set_value(ec, count); a
    // stop after the is_stopped() check above is not observed here.
    bexec::set_value(std::move(receiver_), ec, count);
  }

 private:
  io_context* context_;
  async_io::dns_query query_;
  async_io::dns_result_view result_;
  std::remove_cvref_t<Receiver> receiver_;
  bool canceled_ = false;
};

template <io_context::schedule_kind Kind = io_context::schedule_kind::post>
class resolve_sender {
 public:
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  resolve_sender(io_context& context, async_io::dns_query query,
                 async_io::dns_result_view result)
      : context_(&context), query_(std::move(query)), result_(result) {}

  template <class Receiver>
  auto connect(Receiver receiver) && {
    return resolve_operation<Kind, std::remove_cvref_t<Receiver> >(
        *context_, std::move(query_), result_, std::move(receiver));
  }

  template <class Receiver>
  auto connect(Receiver receiver) const& {
    return resolve_operation<Kind, std::remove_cvref_t<Receiver> >(
        *context_, query_, result_, std::move(receiver));
  }

 private:
  io_context* context_;
  async_io::dns_query query_;
  async_io::dns_result_view result_;
};

}  // namespace bnio::detail

namespace bnio {

// The schedule kind lets start() honor the defer policy: defer publishes
// only through the shared queue, never the worker-local one. Default: post.

template <io_context::schedule_kind Kind>
inline auto io_context::async_read(async_io::stream_socket_view socket,
                                   mutable_buffer buffer, int flags) {
  return detail::write_all_sender<detail::socket_read_all_state<Kind> >(
      detail::socket_read_all_state<Kind>(*this, socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read_some(async_io::stream_socket_view socket,
                                        mutable_buffer buffer, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_stream_read_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write(async_io::stream_socket_view socket,
                                    const_buffer buffer, int flags) {
  return detail::write_all_sender<detail::socket_write_all_state<Kind> >(
      detail::socket_write_all_state<Kind>(*this, socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write_some(async_io::stream_socket_view socket,
                                         const_buffer buffer, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_stream_write_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive(async_io::datagram_socket_view socket,
                                      mutable_buffer buffer, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_receive_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send(async_io::datagram_socket_view socket,
                                   const_buffer buffer, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_send_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive_from(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    ip::endpoint& endpoint, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_datagram_receive_from_request(socket, buffer,
                                                        endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send_to(async_io::datagram_socket_view socket,
                                      const_buffer buffer,
                                      const ip::endpoint& endpoint, int flags) {
  return detail::make_io_sender<Kind>(
      *this,
      detail::make_datagram_send_to_request(socket, buffer, endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read(async_io::local::stream_socket_view socket,
                                   mutable_buffer buffer, int flags) {
  return detail::write_all_sender<detail::local_socket_read_all_state<Kind> >(
      detail::local_socket_read_all_state<Kind>(*this, socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_read_some(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_stream_read_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write(async_io::local::stream_socket_view socket,
                                    const_buffer buffer, int flags) {
  return detail::write_all_sender<detail::local_socket_write_all_state<Kind> >(
      detail::local_socket_write_all_state<Kind>(*this, socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_write_some(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_stream_write_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    int flags) {
  return detail::make_io_sender<Kind>(
      *this,
      detail::make_local_datagram_receive_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send(async_io::local::datagram_socket_view socket,
                                   const_buffer buffer, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_send_request(socket, buffer, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_receive_from(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    async_io::local::endpoint& endpoint, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_receive_from_request(socket, buffer,
                                                              endpoint, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_send_to(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    const async_io::local::endpoint& endpoint, int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_datagram_send_to_request(socket, buffer,
                                                         endpoint, flags));
}

}  // namespace bnio

#include <bnio/detail/posix/io_context/random_access_file_io.h>
#include <bnio/detail/posix/io_context/stream_file_io.h>

namespace bnio {

template <io_context::schedule_kind Kind>
inline auto io_context::async_accept(async_io::stream_socket_view socket,
                                     int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_accept_request(socket, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_connect(async_io::stream_socket_view socket,
                                      const ip::endpoint& endpoint) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_connect_request(socket, endpoint));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_accept(async_io::local::stream_socket_view socket,
                                     int flags) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_accept_request(socket, flags));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_connect(
    async_io::local::stream_socket_view socket,
    const async_io::local::endpoint& endpoint) {
  return detail::make_io_sender<Kind>(
      *this, detail::make_local_connect_request(socket, endpoint));
}

template <io_context::schedule_kind Kind>
inline auto io_context::async_poll(async_io::descriptor_view descriptor,
                                   unsigned poll_mask) {
  return detail::make_poll_sender<Kind>(*this, descriptor, poll_mask);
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
    int flags) const {
  return context_->async_read<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read_some(
    async_io::stream_socket_view socket, mutable_buffer buffer,
    int flags) const {
  return context_->async_read_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write(
    async_io::stream_socket_view socket, const_buffer buffer, int flags) const {
  return context_->async_write<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write_some(
    async_io::stream_socket_view socket, const_buffer buffer, int flags) const {
  return context_->async_write_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    int flags) const {
  return context_->async_receive<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send(
    async_io::datagram_socket_view socket, const_buffer buffer,
    int flags) const {
  return context_->async_send<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive_from(
    async_io::datagram_socket_view socket, mutable_buffer buffer,
    ip::endpoint& endpoint, int flags) const {
  return context_->async_receive_from<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send_to(
    async_io::datagram_socket_view socket, const_buffer buffer,
    const ip::endpoint& endpoint, int flags) const {
  return context_->async_send_to<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) const {
  return context_->async_read<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_read_some(
    async_io::local::stream_socket_view socket, mutable_buffer buffer,
    int flags) const {
  return context_->async_read_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) const {
  return context_->async_write<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_write_some(
    async_io::local::stream_socket_view socket, const_buffer buffer,
    int flags) const {
  return context_->async_write_some<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    int flags) const {
  return context_->async_receive<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    int flags) const {
  return context_->async_send<Kind>(socket, buffer, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_receive_from(
    async_io::local::datagram_socket_view socket, mutable_buffer buffer,
    async_io::local::endpoint& endpoint, int flags) const {
  return context_->async_receive_from<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_send_to(
    async_io::local::datagram_socket_view socket, const_buffer buffer,
    const async_io::local::endpoint& endpoint, int flags) const {
  return context_->async_send_to<Kind>(socket, buffer, endpoint, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_accept(
    async_io::stream_socket_view socket, int flags) const {
  return context_->async_accept<Kind>(socket, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_connect(
    async_io::stream_socket_view socket, const ip::endpoint& endpoint) const {
  return context_->async_connect<Kind>(socket, endpoint);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_accept(
    async_io::local::stream_socket_view socket, int flags) const {
  return context_->async_accept<Kind>(socket, flags);
}

template <io_context::schedule_kind Kind>
auto io_context::basic_scheduler<Kind>::async_connect(
    async_io::local::stream_socket_view socket,
    const async_io::local::endpoint& endpoint) const {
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

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_NATIVE_IO_H_
