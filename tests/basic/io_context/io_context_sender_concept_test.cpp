#include <bnio/bnio.h>
#include <gtest/gtest.h>

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/async_io/linux/io_uring_operations/core.h>
#else
#include <bnio/async_io/bsd/kqueue_operations/core.h>
#endif

#include <concepts>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>

#include "../../support/io_context/io_context_test_support.h"

namespace {

// A value signature T permits a receiver whose only overload takes T&&.
// Also reject implicit conversions such as int -> unsigned on cancellation.
template <class... Payload>
struct status_receiver {
  unsigned& calls;
  template <class... Args>
  void set_value(Args&&...) && noexcept {
    static_assert(std::same_as<std::tuple<Args...>,
                               std::tuple<std::error_code, Payload...>>);
    ++calls;
  }
  void set_stopped() && noexcept { ADD_FAILURE() << "unexpected token stop"; }
};

template <class... Payload, class Sender>
void check_inline(Sender sender) {
  using receiver = status_receiver<Payload...>;
  static_assert(
      bexec::receiver_of<receiver, typename Sender::completion_signatures>);
  unsigned calls = 0;
  auto op = bexec::connect(std::move(sender), receiver{calls});
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
}

TEST(IoContextSenderConceptTest, deliver_exact_value_signatures) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  bnio::steady_timer timer(context);
  context.stop();

  std::array<char, 1> bytes{};
  std::array<bnio::ip::endpoint, 1> endpoints{};
  bnio::tcp_socket socket;
  bnio::local::stream_socket local;
  bnio::tcp_acceptor listener;
  bnio::udp::socket datagram;
  check_inline(bexec::schedule(scheduler));
  check_inline(timer.async_wait());
  check_inline<std::size_t>(scheduler.async_resolve(
      "127.0.0.1", "80", bnio::dns_result_view(endpoints)));
  check_inline<std::size_t>(
      scheduler.async_read(socket.view(), bnio::buffer(bytes)));
  check_inline<std::size_t>(
      socket.async_read_some(scheduler, bnio::buffer(bytes)));
  check_inline<std::size_t>(local.async_write(scheduler, bnio::buffer(bytes)));
  check_inline<std::size_t>(
      datagram.async_receive(scheduler, bnio::buffer(bytes)));
  check_inline<bnio::tcp_socket>(listener.async_accept(scheduler));
  check_inline<unsigned>(
      scheduler.async_poll(bnio::async_io::descriptor_view{}, POLLIN));

#if defined(BNIO_HAS_SSL)
  bnio::ssl::context tls(bnio::ssl::context_method::tls_client);
  bnio::ssl::tcp::stream<bnio::tcp_socket> stream(bnio::tcp_socket{}, tls);
  check_inline<std::size_t>(
      stream.async_read(scheduler, bnio::mutable_buffer{}));
#endif
}

TEST(IoContextSenderConceptTest, native_completion_values_and_flags) {
  bnio::detail::native_context context;
  unsigned calls = 0;
  status_receiver<int, unsigned> raw{calls};
#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
  bnio::async_io::linux_native::io_uring_nop_operation nop(context, raw);
#else
  bnio::async_io::bsd_native::kqueue_nop_operation nop(context, raw);
#endif
  nop.complete_submit_stopped();
  nop.execute();
  auto poll = bexec::connect(
      context.async_poll(bnio::async_io::descriptor_view{}, POLLIN),
      status_receiver<unsigned>{calls});
  poll.complete_submit_error(-EBADF);
  poll.execute();
  EXPECT_EQ(calls, 2u);
}

TEST(IoContextSenderConceptTest, sender_concepts) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  bnio::tcp_socket socket;
  std::array<char, 8> bytes{};
  constexpr std::string_view text = "abc";

  using stream_read_sender =
      decltype(socket.async_read(scheduler, bnio::buffer(bytes)));
  using stream_read_some_sender =
      decltype(socket.async_read_some(scheduler, bnio::buffer(bytes)));
  using low_read_sender =
      decltype(scheduler.async_read(socket.view(), bnio::buffer(bytes)));
  using low_read_some_sender =
      decltype(scheduler.async_read_some(socket.view(), bnio::buffer(bytes)));
  using low_write_sender =
      decltype(scheduler.async_write(socket.view(), bnio::buffer(text)));
  using low_write_some_sender =
      decltype(scheduler.async_write_some(socket.view(), bnio::buffer(text)));
  using stream_write_sender = decltype(socket.async_write(scheduler, text));
  using stream_write_some_sender =
      decltype(socket.async_write_some(scheduler, text));
  using accept_sender =
      decltype(std::declval<bnio::tcp_acceptor&>().async_accept(scheduler));
  using connect_sender =
      decltype(std::declval<bnio::tcp_socket&>().async_connect(
          scheduler, std::declval<const bnio::ip::endpoint&>()));
  using descriptor_read_sender = decltype(scheduler.async_read(
      bnio::async_io::descriptor_view(3), bnio::buffer(bytes)));
  using descriptor_read_some_sender = decltype(scheduler.async_read_some(
      bnio::async_io::descriptor_view(3), bnio::buffer(bytes)));
  using descriptor_write_sender = decltype(scheduler.async_write(
      bnio::async_io::descriptor_view(3), bnio::buffer(text)));
  using descriptor_write_some_sender = decltype(scheduler.async_write_some(
      bnio::async_io::descriptor_view(3), bnio::buffer(text)));
  using poll_sender = decltype(scheduler.async_poll(
      bnio::async_io::descriptor_view(3), static_cast<unsigned>(POLLIN)));
  using schedule_sender = decltype(bexec::schedule(scheduler));
  using timer_wait_sender =
      decltype(std::declval<bnio::steady_timer&>().async_wait());
  static_assert(bexec::sender<stream_read_sender>);
  static_assert(bexec::sender<stream_read_some_sender>);
  static_assert(bexec::sender<low_read_sender>);
  static_assert(bexec::sender<low_read_some_sender>);
  static_assert(bexec::sender<low_write_sender>);
  static_assert(bexec::sender<low_write_some_sender>);
  static_assert(bexec::sender<stream_write_sender>);
  static_assert(bexec::sender<stream_write_some_sender>);
  static_assert(bexec::sender<accept_sender>);
  static_assert(bexec::sender<connect_sender>);
  static_assert(bexec::sender<descriptor_read_sender>);
  static_assert(bexec::sender<descriptor_read_some_sender>);
  static_assert(bexec::sender<descriptor_write_sender>);
  static_assert(bexec::sender<descriptor_write_some_sender>);
  static_assert(bexec::sender<poll_sender>);
  static_assert(bexec::sender<schedule_sender>);
  static_assert(bexec::sender<timer_wait_sender>);
  static_assert(bexec::scheduler<bnio::io_context::dispatch_scheduler>);
  static_assert(bexec::scheduler<bnio::io_context::post_scheduler>);
  static_assert(
      !scheduler_can_read_stream<bnio::io_context::post_scheduler,
                                 bnio::tcp_socket, bnio::mutable_buffer>);
  static_assert(
      !scheduler_can_write_stream<bnio::io_context::post_scheduler,
                                  bnio::tcp_socket, bnio::const_buffer>);
  static_assert(bnio::reads_bytes<bnio::io_context::post_scheduler,
                                  bnio::tcp_socket, bnio::mutable_buffer>);
  static_assert(bnio::reads_bytes<bnio::io_context::dispatch_scheduler,
                                  bnio::tcp_socket, bnio::mutable_buffer>);
  static_assert(bnio::writes_bytes<bnio::io_context::post_scheduler,
                                   bnio::tcp_socket, bnio::const_buffer>);
  static_assert(bnio::writes_bytes<bnio::io_context::dispatch_scheduler,
                                   bnio::tcp_socket, bnio::const_buffer>);
  static_assert(bnio::accepts_connections<bnio::io_context::post_scheduler,
                                          bnio::tcp_acceptor>);
  static_assert(
      bnio::connects_stream<bnio::io_context::post_scheduler, bnio::tcp_socket,
                            const bnio::ip::endpoint&>);
  static_assert(
      bnio::reads_bytes<bnio::io_context::post_scheduler,
                        bnio::async_io::descriptor_view, bnio::mutable_buffer>);
  static_assert(
      bnio::writes_bytes<bnio::io_context::post_scheduler,
                         bnio::async_io::descriptor_view, bnio::const_buffer>);
  static_assert(bnio::polls_descriptor<bnio::io_context::post_scheduler,
                                       bnio::async_io::descriptor_view>);

  byte_receiver receiver;
  auto sender = socket.async_read(scheduler, bnio::buffer(bytes));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  static_assert(bexec::operation_state<decltype(operation)>);
}

using post_scheduler = bnio::io_context::post_scheduler;

static_assert(std::same_as<bnio::local::stream_protocol::socket,
                           bnio::local::stream_socket>);
static_assert(std::same_as<bnio::local::stream_protocol::acceptor,
                           bnio::local::stream_acceptor>);
static_assert(std::same_as<bnio::local::datagram_protocol::socket,
                           bnio::local::datagram_socket>);
static_assert(std::same_as<bnio::local::stream_protocol::endpoint,
                           bnio::local::endpoint>);

template <class Stream>
concept borrows_stream_buffers =
    bnio::reads_bytes<post_scheduler, Stream, std::span<char>> &&
    bnio::reads_bytes<post_scheduler, Stream, std::string&> &&
    bnio::writes_bytes<post_scheduler, Stream, std::string_view> &&
    !bnio::reads_bytes<post_scheduler, Stream, const std::string&> &&
    !bnio::reads_bytes<post_scheduler, Stream, std::string> &&
    !bnio::writes_bytes<post_scheduler, Stream, std::string>;

static_assert(borrows_stream_buffers<bnio::tcp_socket>);
static_assert(borrows_stream_buffers<bnio::local::stream_socket>);
#if defined(BNIO_HAS_SSL)
static_assert(borrows_stream_buffers<bnio::ssl::tcp::stream<bnio::tcp_socket>>);
#endif

template <class Socket, class Buffer>
concept sends_datagram =
    requires(Socket& socket, post_scheduler scheduler, Buffer&& buffer) {
      bnio::async_send(scheduler, socket, std::forward<Buffer>(buffer));
    };

template <class Socket, class Buffer>
concept receives_datagram =
    requires(Socket& socket, post_scheduler scheduler, Buffer&& buffer) {
      bnio::async_receive(scheduler, socket, std::forward<Buffer>(buffer));
    };

static_assert(sends_datagram<bnio::udp::socket, std::string_view>);
static_assert(!sends_datagram<bnio::udp::socket, std::string>);
static_assert(receives_datagram<bnio::udp::socket, std::span<char>>);
static_assert(!receives_datagram<bnio::udp::socket, std::string>);
static_assert(
    !receives_datagram<bnio::local::datagram_socket, std::string_view>);
static_assert(!sends_datagram<bnio::local::datagram_socket, std::string>);

TEST(IoContextSenderConceptTest, datagram_cpos_accept_owners_and_views) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  context.stop();
  std::array<char, 8> bytes{};
  const auto in = bnio::buffer(bytes);
  const auto out = bnio::buffer(std::as_const(bytes));
  const auto check = [&](auto& socket, auto& endpoint) {
    check_inline<std::size_t>(bnio::async_send(scheduler, socket, out));
    check_inline<std::size_t>(
        bnio::async_receive(scheduler, socket, in, MSG_PEEK));
    check_inline<std::size_t>(
        bnio::async_send_to(scheduler, socket, out, endpoint, 0));
    check_inline<std::size_t>(
        bnio::async_receive_from(scheduler, socket, in, endpoint));
    check_inline<std::size_t>(
        bnio::async_send(scheduler, socket.view(), out, 0));
    check_inline<std::size_t>(
        bnio::async_receive(scheduler, socket.view(), in));
    check_inline<std::size_t>(
        bnio::async_send_to(scheduler, socket.view(), out, endpoint));
    check_inline<std::size_t>(bnio::async_receive_from(scheduler, socket.view(),
                                                       in, endpoint, MSG_PEEK));
  };
  bnio::udp::socket udp;
  bnio::ip::endpoint remote;
  check(udp, remote);
  bnio::local::datagram_socket local;
  bnio::local::endpoint peer;
  check(local, peer);
}

struct mode_provider {
  template <class Mode>
  auto async_read(int, int, Mode mode) {
    return mode;
  }
  template <class Mode>
  auto async_read_some(int, int, Mode mode) {
    return mode;
  }
  template <class Mode>
  auto async_write(int, int, Mode mode) {
    return mode;
  }
  template <class Mode>
  auto async_write_some(int, int, Mode mode) {
    return mode;
  }
};

TEST(IoContextSenderConceptTest, provider_receives_exact_flags_or_offset) {
  mode_provider provider;
  auto check = [&](auto operation) {
    constexpr int flags = -1;
    constexpr std::uint64_t offset = 1ULL << 45;
    const auto forwarded = operation(provider, 1, 2, flags);
    EXPECT_TRUE((std::same_as<decltype(forwarded), const int>));
    EXPECT_EQ(forwarded, flags);
    EXPECT_EQ(operation(provider, 1, 2, offset), offset);
  };
  check(bnio::async_read);
  check(bnio::async_read_some);
  check(bnio::async_write);
  check(bnio::async_write_some);
}

}  // namespace
