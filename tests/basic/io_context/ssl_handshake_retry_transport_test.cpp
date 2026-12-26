/**
 * @file ssl_handshake_retry_transport_test.cpp
 * @brief Deterministic transport-plumbing coverage for the retry handshake.
 *
 * The retry operation drives transport pauses (SSL_ERROR_WANT_READ and
 * SSL_ERROR_WANT_WRITE) through operation_base: it flushes pending output,
 * performs the requested transport step, and retries the SSL attempt. These
 * tests use a synchronous fake next layer so every BIO flush/read and
 * transport completion runs inside start(), without an io_context. They cover
 * the paths that used to be exercised by the removed handshake wait helper:
 * short synchronous writes, an inline read completion carrying payload bytes,
 * a full read BIO, and an over-reported read completion.
 */

#include <bnio/ssl.h>
#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>

#include <array>
#include <bexec/completion_signatures.hpp>
#include <bexec/just.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using bnio::ssl::handshake_type;

// Completes schedule() synchronously: the retry operation's terminal post is
// delivered inside start().
struct inline_scheduler {
  bool operator==(const inline_scheduler&) const = default;

  [[nodiscard]] auto schedule() const { return bexec::just(std::error_code{}); }
};

// Transport read completing synchronously. The payload is copied into the
// staging buffer obtained from the read BIO; reported_extra breaks the
// transport contract on purpose to reach the BIO commit invariant.
struct fake_read_sender {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  bnio::mutable_buffer buffer;
  const char* data = nullptr;
  std::size_t size = 0;
  std::size_t reported_extra = 0;
  bool throw_on_connect = false;
  bool stopped = false;

  template <class Receiver>
  struct operation {
    Receiver receiver;
    bnio::mutable_buffer buffer;
    const char* data = nullptr;
    std::size_t size = 0;
    std::size_t reported_extra = 0;

    bool stopped = false;

    void start() noexcept {
      if (stopped) {
        bexec::set_stopped(std::move(receiver));
        return;
      }
      const std::size_t copied = size < buffer.size() ? size : buffer.size();
      if (copied != 0) {
        std::memcpy(buffer.data(), data, copied);
      }
      bexec::set_value(std::move(receiver), std::error_code{},
                       copied + reported_extra);
    }
  };

  template <class Receiver>
  operation<Receiver> connect(Receiver receiver) && {
    if (throw_on_connect) throw std::runtime_error("read connect");
    return operation<Receiver>{std::move(receiver), buffer, data, size,
                               reported_extra,      stopped};
  }
};

struct write_stats {
  std::size_t calls = 0;
  std::size_t depth = 0;
  std::size_t peak = 0;
  bool zero_progress = false;
};

// Transport write completing synchronously. chunk limits how many bytes one
// completion accepts, which drives the write-BIO drain through several rounds;
// reported_extra breaks the transport contract on purpose.
struct fake_write_sender {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  bnio::const_buffer buffer;
  std::string* captured = nullptr;
  std::size_t chunk = 0;
  std::size_t reported_extra = 0;
  write_stats* stats = nullptr;

  template <class Receiver>
  struct operation {
    Receiver receiver;
    bnio::const_buffer buffer;
    std::string* captured = nullptr;
    std::size_t chunk = 0;
    std::size_t reported_extra = 0;
    write_stats* stats = nullptr;

    void start() noexcept {
      // Only this external counter remains safe to access after delivery.
      auto& counts = *stats;
      ++counts.calls;
      if (++counts.depth > counts.peak) counts.peak = counts.depth;
      std::size_t accepted = counts.zero_progress ? 0 : buffer.size();
      if (chunk != 0 && chunk < accepted) {
        accepted = chunk;
      }
      if (accepted != 0) {
        captured->append(static_cast<const char*>(buffer.data()), accepted);
      }
      bexec::set_value(std::move(receiver), std::error_code{},
                       accepted + reported_extra);
      --counts.depth;
    }
  };

  template <class Receiver>
  operation<Receiver> connect(Receiver receiver) && {
    return operation<Receiver>{std::move(receiver), buffer, captured, chunk,
                               reported_extra,      stats};
  }
};

// Minimal synchronous next layer: every transport step completes from
// start(). fill_read_bio fills the transport-side read BIO during the first
// output write, which happens after the SSL attempt asked for input and before
// the internal transport read is staged.
struct sync_transport {
  std::string inbound;
  std::string captured;
  std::size_t write_chunk = 0;
  std::size_t read_reported_extra = 0;
  std::size_t write_reported_extra = 0;
  std::size_t read_calls = 0;
  write_stats writes;
  BIO* fill_read_bio = nullptr;
  bool throw_on_read_connect = false;
  bool stop_read = false;
  bool throw_on_write_factory = false;

  sync_transport& lowest_layer() noexcept { return *this; }
  const sync_transport& lowest_layer() const noexcept { return *this; }

  template <class Scheduler>
  auto async_read_some(Scheduler&, bnio::mutable_buffer buffer) {
    ++read_calls;
    return fake_read_sender{buffer,
                            inbound.data(),
                            inbound.size(),
                            read_reported_extra,
                            throw_on_read_connect,
                            stop_read};
  }

  template <class Scheduler>
  auto async_write_some(Scheduler&, bnio::const_buffer buffer, int) {
    if (throw_on_write_factory) throw std::runtime_error("write factory");
    if (fill_read_bio != nullptr) {
      fill_read_bio_once();
    }
    return fake_write_sender{buffer, &captured, write_chunk,
                             write_reported_extra, &writes};
  }

 private:
  void fill_read_bio_once() {
    BIO* const bio = fill_read_bio;
    fill_read_bio = nullptr;
    const std::string fill(bnio::ssl::base::bio_buffer_capacity, 'x');
    EXPECT_EQ(BIO_write(bio, fill.data(), static_cast<int>(fill.size())),
              static_cast<int>(fill.size()));
  }
};

using stream_type = bnio::ssl::tcp::stream<sync_transport>;

struct observation {
  unsigned values = 0;
  unsigned errors = 0;
  unsigned stopped = 0;
  std::error_code error;
};

struct sync_receiver {
  observation* out = nullptr;

  void set_value(std::error_code ec) noexcept {
    out->error = ec;
    if (ec) {
      ++out->errors;
    } else {
      ++out->values;
    }
  }

  void set_stopped() noexcept { ++out->stopped; }
};

// Runs the 2-argument handshake to completion on the synchronous fake
// transport. The default factory cannot resume a callback-driven pause, so
// these tests exercise transport pauses only.
void run_client_handshake(stream_type& stream, observation& observed) {
  auto sender =
      stream.async_handshake(inline_scheduler{}, handshake_type::client);
  auto operation = bexec::connect(std::move(sender), sync_receiver{&observed});
  bexec::start(operation);
}

TEST(SslHandshakeRetryTransportTest,
     throwing_transport_connect_finishes_handshake_once) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  stream_type stream{sync_transport{}, ssl};
  ASSERT_TRUE(stream.valid());
  stream.next_layer().throw_on_read_connect = true;
  observation observed;
  run_client_handshake(stream, observed);
  EXPECT_EQ(stream.next_layer().read_calls, 1u);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.error, std::errc::protocol_error);
}

TEST(SslHandshakeRetryTransportTest,
     throwing_transport_factory_releases_plaintext_window) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  stream_type stream{sync_transport{}, ssl};
  ASSERT_TRUE(stream.valid());
  SSL_set_connect_state(stream.native_handle().native_handle());
  stream.next_layer().throw_on_write_factory = true;
  struct result {
    unsigned& calls;
    std::string& input;
    void set_value(std::error_code ec, std::size_t size) noexcept {
      EXPECT_EQ(ec, std::errc::protocol_error);
      EXPECT_EQ(size, 0u);
      EXPECT_EQ(input, "prefix");
      ++calls;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  std::string input{"prefix"};
  unsigned calls = 0;
  auto sender =
      stream.async_read(inline_scheduler{}, bnio::dynamic_buffer(input));
  auto op = bexec::connect(std::move(sender), result{calls, input});
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
}

TEST(SslHandshakeRetryTransportTest,
     throwing_terminal_schedule_preserves_the_staged_status) {
  struct scheduler {
    auto schedule() const -> decltype(bexec::just(std::error_code{})) {
      throw std::runtime_error("post");
    }
  };
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  stream_type source{sync_transport{}, ssl};
  stream_type owner{std::move(source)};
  ASSERT_TRUE(owner.valid());
  observation observed;
  auto op = bexec::connect(source.async_shutdown(scheduler{}),
                           sync_receiver{&observed});
  bexec::start(op);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.error, bnio::ssl::make_no_ssl_error());
}

TEST(SslHandshakeRetryTransportTest,
     excess_transport_write_does_not_consume_the_bio) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  stream_type stream{sync_transport{}, ssl};
  ASSERT_TRUE(stream.valid());
  stream.next_layer().write_reported_extra = 1;
  observation observed;
  run_client_handshake(stream, observed);
  EXPECT_EQ(observed.error, bnio::ssl::make_no_ssl_error());
  EXPECT_GT(stream.next_layer().captured.size(), 0u);
  EXPECT_EQ(BIO_ctrl_pending(stream.native_write_bio()),
            stream.next_layer().captured.size());
}

TEST(SslHandshakeRetryTransportTest,
     short_synchronous_writes_drain_the_write_bio_without_stranding_output) {
  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(ssl_context.valid());
  ssl_context.set_verify_mode(SSL_VERIFY_NONE);

  sync_transport transport;
  // Each one-byte completion must return before the next write starts.
  transport.write_chunk = 1;
  stream_type stream{std::move(transport), ssl_context};
  ASSERT_TRUE(stream.valid());

  observation observed;
  run_client_handshake(stream, observed);

  const sync_transport& used = stream.next_layer();
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.values, 0u);
  EXPECT_EQ(observed.stopped, 0u);
  // The ClientHello was drained and the internal read then observed EOF.
  EXPECT_EQ(observed.error, std::make_error_code(std::errc::connection_reset));
  EXPECT_GT(used.captured.size(), std::size_t{1});
  EXPECT_EQ(used.writes.calls, used.captured.size());
  EXPECT_EQ(used.writes.peak, 1u);
  EXPECT_EQ(BIO_ctrl_pending(stream.native_write_bio()), std::size_t{0});
}

TEST(SslHandshakeRetryTransportTest,
     want_write_flushes_the_full_write_bio_before_retrying) {
  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(ssl_context.valid());
  ssl_context.set_verify_mode(SSL_VERIFY_NONE);

  sync_transport transport;
  stream_type stream{std::move(transport), ssl_context};
  ASSERT_TRUE(stream.valid());

  // Fill the SSL-side write half to capacity. The first attempt cannot queue
  // the ClientHello, so SSL_do_handshake reports SSL_ERROR_WANT_WRITE; the
  // retry operation must flush the pending output before resuming the
  // attempt.
  SSL* const ssl = stream.native_handle().native_handle();
  ASSERT_NE(ssl, nullptr);
  std::string filler(bnio::ssl::base::bio_buffer_capacity, 'z');
  ASSERT_EQ(BIO_write(SSL_get_wbio(ssl), filler.data(),
                      static_cast<int>(filler.size())),
            static_cast<int>(filler.size()));

  observation observed;
  run_client_handshake(stream, observed);

  const sync_transport& used = stream.next_layer();
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.values, 0u);
  EXPECT_EQ(observed.stopped, 0u);
  EXPECT_EQ(observed.error, std::make_error_code(std::errc::connection_reset));
  // The want_write flush drained the pre-filled output, and the retried
  // attempt then queued the ClientHello.
  EXPECT_GT(used.writes.calls, std::size_t{0});
  EXPECT_GT(used.captured.size(), filler.size());
  EXPECT_EQ(BIO_ctrl_pending(stream.native_write_bio()), std::size_t{0});
}

TEST(SslHandshakeRetryTransportTest,
     inline_read_completion_commits_payload_before_resuming) {
  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(ssl_context.valid());
  ssl_context.set_verify_mode(SSL_VERIFY_NONE);
  ASSERT_FALSE(ssl_context.set_max_proto_version(TLS1_2_VERSION));

  // A plaintext close_notify alert is accepted before the handshake keys are
  // established; the trailing bytes are not consumed by the alert and must
  // remain committed in the read BIO, proving the inline completion's whole
  // payload was committed before the attempt resumed.
  constexpr char close_notify[] = {0x15, 0x03, 0x03, 0x00, 0x02, 0x01, 0x00};
  constexpr std::string_view trailing = "retained";
  sync_transport transport;
  transport.inbound.assign(close_notify, sizeof(close_notify));
  transport.inbound.append(trailing.data(), trailing.size());
  stream_type stream{std::move(transport), ssl_context};
  ASSERT_TRUE(stream.valid());

  observation observed;
  run_client_handshake(stream, observed);

  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.values, 0u);
  EXPECT_EQ(observed.stopped, 0u);
  EXPECT_EQ(observed.error, std::make_error_code(std::errc::connection_reset));
  EXPECT_EQ(stream.next_layer().read_calls, 1u);

  SSL* const ssl = stream.native_handle().native_handle();
  ASSERT_NE(ssl, nullptr);
  BIO* const ssl_read = SSL_get_rbio(ssl);
  ASSERT_NE(ssl_read, nullptr);
  std::array<char, 16> received{};
  const int read =
      BIO_read(ssl_read, received.data(), static_cast<int>(received.size()));
  ASSERT_EQ(read, static_cast<int>(trailing.size()));
  EXPECT_EQ(std::string_view(received.data(), static_cast<std::size_t>(read)),
            trailing);
}

TEST(SslHandshakeRetryTransportTest,
     full_read_bio_reports_no_ssl_error_without_starting_transport) {
  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(ssl_context.valid());
  ssl_context.set_verify_mode(SSL_VERIFY_NONE);

  sync_transport transport;
  stream_type stream{std::move(transport), ssl_context};
  ASSERT_TRUE(stream.valid());
  // The fill happens while the ClientHello flush is starting: the SSL attempt
  // has already asked for input, so the following internal read finds no
  // staging space and must report the dedicated no-OpenSSL-error value
  // without starting a transport read.
  stream.next_layer().fill_read_bio = stream.native_read_bio();

  observation observed;
  run_client_handshake(stream, observed);

  EXPECT_EQ(observed.values, 0u);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.stopped, 0u);
  EXPECT_EQ(observed.error, bnio::ssl::make_no_ssl_error());
  EXPECT_GT(stream.next_layer().writes.calls, std::size_t{0});
  EXPECT_EQ(stream.next_layer().read_calls, 0u);
  EXPECT_EQ(BIO_ctrl_pending(stream.native_write_bio()), std::size_t{0});
}

TEST(SslHandshakeRetryTransportTest,
     over_reported_read_completion_reports_bio_commit_failure) {
  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(ssl_context.valid());
  ssl_context.set_verify_mode(SSL_VERIFY_NONE);

  sync_transport transport;
  // Fill the whole staging buffer and claim one byte more: the BIO commit
  // returns short of the reported count, so the operation must terminalize
  // through the value channel instead of resuming the handshake.
  transport.inbound.assign(bnio::ssl::base::bio_buffer_capacity, 'y');
  transport.read_reported_extra = 1;
  stream_type stream{std::move(transport), ssl_context};
  ASSERT_TRUE(stream.valid());

  observation observed;
  run_client_handshake(stream, observed);

  EXPECT_EQ(observed.values, 0u);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.stopped, 0u);
  EXPECT_EQ(observed.error, bnio::ssl::make_no_ssl_error());
  EXPECT_EQ(stream.next_layer().read_calls, 1u);
  EXPECT_EQ(
      BIO_ctrl_pending(SSL_get_rbio(stream.native_handle().native_handle())),
      0u);
}

struct layered_transport : sync_transport {
  sync_transport raw;
  sync_transport& lowest_layer() noexcept { return raw; }
};

TEST(SslHandshakeRetryTransportTest, encrypted_transport_uses_the_next_layer) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  bnio::ssl::tcp::stream<layered_transport> stream{layered_transport{}, ssl};
  ASSERT_TRUE(stream.valid());
  observation observed;
  auto op = bexec::connect(
      stream.async_handshake(inline_scheduler{}, handshake_type::client),
      sync_receiver{&observed});
  bexec::start(op);
  EXPECT_EQ(observed.error, std::errc::connection_reset);
  EXPECT_GT(stream.next_layer().writes.calls, 0u);
  EXPECT_EQ(stream.next_layer().read_calls, 1u);
  EXPECT_EQ(stream.lowest_layer().writes.calls, 0u);
  EXPECT_EQ(stream.lowest_layer().read_calls, 0u);
}

// A plaintext operation does not post its terminal completion. This scheduler
// deliberately has no schedule() member.
struct transport_only_scheduler {};

struct transfer_receiver {
  observation* out;

  void set_value(std::error_code ec, std::size_t n) noexcept {
    EXPECT_EQ(n, 0u);
    sync_receiver{out}.set_value(ec);
  }
  void set_stopped() noexcept { ++out->stopped; }
};

TEST(SslTransferTransportTest,
     failed_or_stopped_read_releases_the_reservation) {
  enum class outcome { stopped, connect_failure, eof, invalid_count, full_bio };
  bnio::ssl::context context(bnio::ssl::context_method::tls_client);
  for (auto test : {outcome::stopped, outcome::connect_failure, outcome::eof,
                    outcome::invalid_count, outcome::full_bio}) {
    SCOPED_TRACE(static_cast<int>(test));
    stream_type stream{sync_transport{}, context};
    ASSERT_TRUE(stream.valid());
    SSL_set_connect_state(stream.native_handle().native_handle());
    auto& transport = stream.next_layer();
    transport.stop_read = test == outcome::stopped;
    transport.throw_on_read_connect = test == outcome::connect_failure;
    if (test == outcome::invalid_count) {
      transport.read_reported_extra = bnio::ssl::base::bio_buffer_capacity + 1;
    }
    if (test == outcome::full_bio) {
      transport.fill_read_bio = stream.native_read_bio();
    }
    std::string bytes("prefix");
    observation observed;
    auto op =
        bexec::connect(stream.async_read_some(transport_only_scheduler{},
                                              bnio::dynamic_buffer(bytes)),
                       transfer_receiver{&observed});
    EXPECT_GT(bytes.size(), 6u);
    bexec::start(op);
    EXPECT_EQ(bytes, "prefix");
    EXPECT_EQ(observed.values, 0u);
    EXPECT_EQ(observed.errors + observed.stopped, 1u);
    EXPECT_EQ(transport.read_calls, test == outcome::full_bio ? 0u : 1u);
    if (test == outcome::stopped) {
      EXPECT_EQ(observed.stopped, 1u);
    } else if (test == outcome::connect_failure) {
      EXPECT_EQ(observed.error, std::errc::protocol_error);
    } else if (test == outcome::eof) {
      EXPECT_EQ(observed.error, std::errc::connection_reset);
    } else {
      EXPECT_EQ(observed.error, bnio::ssl::make_no_ssl_error());
    }
  }
}

TEST(SslTransferTransportTest, invalid_or_zero_write_does_not_advance_the_bio) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  for (bool zero : {true, false}) {
    stream_type stream{sync_transport{}, ssl};
    ASSERT_TRUE(stream.valid());
    SSL_set_connect_state(stream.native_handle().native_handle());
    auto& transport = stream.next_layer();
    transport.writes.zero_progress = zero;
    transport.write_reported_extra = zero ? 0u : 1u;
    const std::string_view payload("a");
    observation observed;
    auto op =
        bexec::connect(stream.async_write(transport_only_scheduler{}, payload),
                       transfer_receiver{&observed});
    bexec::start(op);
    EXPECT_EQ(transport.writes.calls, 1u);
    EXPECT_GT(BIO_ctrl_pending(stream.native_write_bio()), 0u);
    EXPECT_EQ(observed.errors, 1u);
    EXPECT_EQ(observed.error, zero
                                  ? std::make_error_code(std::errc::broken_pipe)
                                  : bnio::ssl::make_no_ssl_error());
  }
}

TEST(SslTransferTransportTest,
     full_output_is_flushed_before_retrying_the_read) {
  bnio::ssl::context ssl(bnio::ssl::context_method::tls_client);
  bnio::ssl::tcp::stream<layered_transport> stream{layered_transport{}, ssl};
  ASSERT_TRUE(stream.valid());
  SSL* const handle = stream.native_handle().native_handle();
  SSL_set_connect_state(handle);
  const std::string fill(bnio::ssl::base::bio_buffer_capacity, 'z');
  ASSERT_EQ(BIO_write(SSL_get_wbio(handle), fill.data(),
                      static_cast<int>(fill.size())),
            static_cast<int>(fill.size()));
  auto& transport = stream.next_layer();
  transport.write_chunk = 13;
  observation observed;
  std::array<char, 2> bytes{};
  auto op = bexec::connect(stream.async_read(transport_only_scheduler{}, bytes),
                           transfer_receiver{&observed});
  bexec::start(op);
  EXPECT_EQ(observed.error, std::errc::connection_reset);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(transport.writes.peak, 1u);
  EXPECT_EQ(transport.read_calls, 1u);
  EXPECT_GT(transport.captured.size(), fill.size());
  EXPECT_EQ(stream.lowest_layer().writes.calls, 0u);
  EXPECT_EQ(stream.lowest_layer().read_calls, 0u);
}

TEST(SslHandshakeRetryTransportTest, throwing_write_factory_posts_one_error) {
  bnio::ssl::context context(bnio::ssl::context_method::tls_client);
  stream_type stream{sync_transport{}, context};
  stream.next_layer().throw_on_write_factory = true;
  observation observed;
  run_client_handshake(stream, observed);
  EXPECT_EQ(observed.error, std::errc::protocol_error);
  EXPECT_EQ(observed.errors, 1u);
  EXPECT_EQ(observed.stopped, 0u);
}

}  // namespace
