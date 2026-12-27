#include <bnio/ssl/stream.h>
#include <gtest/gtest.h>

#include <bexec/just.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <concepts>
#include <cstddef>
#include <system_error>
#include <utility>

#if defined(BNIO_TCP_H_) || defined(BNIO_TCP_SOCKET_H_) || \
    defined(BNIO_TCP_LAYERS_H_) || defined(BNIO_TCP_ASYNC_OPERATIONS_H_)
#error "The generic SSL stream must compile without the TCP implementation"
#endif

namespace {
struct scheduler {
  bool operator==(const scheduler&) const = default;
  auto schedule() const {
    return bexec::just(bnio::ssl::base::empty_error_code);
  }
};

// No descriptor, flags, or lowest_layer() member is required for TLS I/O.
struct two_argument_transport {
  unsigned reads = 0;
  std::size_t written = 0;

  auto async_read_some(scheduler&, bnio::mutable_buffer) {
    ++reads;
    return bexec::just(bnio::ssl::base::empty_error_code, std::size_t{0});
  }

  auto async_write_some(scheduler&, bnio::const_buffer buffer) {
    written += buffer.size();
    return bexec::just(bnio::ssl::base::empty_error_code, buffer.size());
  }
};

struct flag_transport : two_argument_transport {
  using two_argument_transport::async_write_some;
  int flags = -1;

  auto async_write_some(scheduler& sched, bnio::const_buffer buffer,
                        int value) {
    flags = value;
    return two_argument_transport::async_write_some(sched, buffer);
  }
};

using generic_stream = bnio::ssl::stream<two_argument_transport>;
static_assert(std::same_as<generic_stream,
                           bnio::ssl::tcp::stream<two_argument_transport>>);
static_assert(std::same_as<bnio::ssl::stream<>, bnio::ssl::tcp::stream<>>);

struct receiver {
  unsigned& calls;
  void set_value(std::error_code ec) noexcept {
    ++calls;
    EXPECT_EQ(ec, std::errc::connection_reset);
  }
  void set_stopped() noexcept { ADD_FAILURE(); }
};

// Flush a real ClientHello, then return transport EOF. This exercises
// sender construction, connection, and both inline child completions.
template <class Layer>
void run_client(bnio::ssl::stream<Layer>& stream) {
  ASSERT_TRUE(stream.valid());
  unsigned calls = 0;
  auto op = bexec::connect(
      stream.async_handshake(scheduler{}, bnio::ssl::handshake_type::client),
      receiver{calls});
  EXPECT_EQ(stream.next_layer().written, 0u);
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
  EXPECT_GT(stream.next_layer().written, 0u);
  EXPECT_EQ(stream.next_layer().reads, 1u);
}

TEST(SslTransportTest, two_argument_writes_are_sufficient) {
  bnio::ssl::context context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(context.valid());
  bnio::ssl::stream stream(two_argument_transport{}, context);
  static_assert(std::same_as<decltype(stream), generic_stream>);
  run_client(stream);
}

TEST(SslTransportTest, flag_aware_writes_suppress_sigpipe_when_available) {
  bnio::ssl::context context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(context.valid());
  bnio::ssl::tcp::stream stream(flag_transport{}, context);
  run_client(stream);
#if defined(MSG_NOSIGNAL)
  EXPECT_EQ(stream.next_layer().flags, MSG_NOSIGNAL);
#else
  EXPECT_EQ(stream.next_layer().flags, -1);
#endif
}
}  // namespace
