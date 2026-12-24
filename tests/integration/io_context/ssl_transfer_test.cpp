#include <bnio/local.h>
#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <bexec/when_all.hpp>
#include <chrono>
#include <thread>

#include "../../support/io_context/ssl_test_support.h"

namespace {

struct invalid_stream_result {
  unsigned& calls;
  void set_value(std::error_code ec, std::size_t n = 0) noexcept {
    EXPECT_EQ(ec, bnio::ssl::make_no_ssl_error());
    EXPECT_EQ(n, 0u);
    ++calls;
  }
  void set_stopped() noexcept { ADD_FAILURE(); }
};

class InvalidSslStreamTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(owner.valid());
    ASSERT_FALSE(source.valid());
    context.stop();
  }

  void check(auto sender) {
    unsigned calls = 0;
    auto op = bexec::connect(std::move(sender), invalid_stream_result{calls});
    bexec::start(op);
    EXPECT_EQ(calls, 1u);
  }

  bnio::io_context context;
  bnio::io_context::post_scheduler scheduler = context.get_post_scheduler();
  bnio::ssl::context ssl{bnio::ssl::context_method::tls_client};
  using stream = bnio::ssl::tcp::stream<bnio::local::stream_socket>;
  stream source{bnio::local::stream_socket{}, ssl};
  stream owner{std::move(source)};
};

TEST_F(InvalidSslStreamTest, read_releases_the_unused_reservation) {
  std::string bytes("prefix");
  check(source.async_read(scheduler, bnio::dynamic_buffer(bytes)));
  EXPECT_EQ(bytes, "prefix");
}

TEST_F(InvalidSslStreamTest, write_reports_zero_progress) {
  check(source.async_write(scheduler, std::string_view("hello")));
}

TEST_F(InvalidSslStreamTest, shutdown_uses_the_handshake_error_contract) {
  check(source.async_shutdown(scheduler));
}

TEST_F(InvalidSslStreamTest, tls_owners_compose_in_an_empty_environment) {
  auto compose = [](auto sender) {
    unsigned calls = 0;
    invalid_stream_result result{calls};
    struct throwing_receiver : invalid_stream_result {
      explicit throwing_receiver(unsigned& n) noexcept
          : invalid_stream_result{n} {}
      throwing_receiver(throwing_receiver&& other) noexcept(false)
          : invalid_stream_result{other.calls} {}
    };
    static_assert(
        !noexcept(bexec::connect(std::move(sender), throwing_receiver{calls})));
    if constexpr (noexcept(bexec::connect(std::move(sender), result))) {
      auto op = bexec::connect(bexec::when_all(std::move(sender)), result);
      bexec::start(op);
      EXPECT_EQ(calls, 1u);
    } else {
      ADD_FAILURE() << "TLS connect must be noexcept with io_context";
    }
  };
  std::array<char, 1> bytes{};
  compose(source.async_handshake(scheduler, bnio::ssl::handshake_type::client));
  compose(source.async_read_some(scheduler, bytes));
  compose(source.async_write_some(scheduler, bytes));
  compose(source.async_shutdown(scheduler));
}

TEST(SslTransferTest, socketpair_read_write_transfers_plaintext) {
  test_certificate_files files;

  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  test_require(server_context.valid());
  test_require(!server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  test_require(
      !server_context.use_private_key_file(files.private_key.string().c_str()));
  test_require(!server_context.check_private_key());

  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  test_require(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2] = {-1, -1};
  test_require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) ==
               0);

  bnio::ssl::tcp::stream client{bnio::local::stream_socket(sockets[0]),
                                client_context};
  bnio::ssl::tcp::stream server{bnio::local::stream_socket(sockets[1]),
                                server_context};

  {
    bnio::io_context context;
    if (!context.is_open()) {
      return;
    }
    auto scheduler = context.get_post_scheduler();

    auto state = std::make_shared<handshake_state>();
    handshake_receiver client_receiver{state, &context};
    handshake_receiver server_receiver{state, &context};

    auto client_sender =
        client.async_handshake(scheduler, bnio::ssl::handshake_type::client);
    auto server_sender =
        server.async_handshake(scheduler, bnio::ssl::handshake_type::server);

    auto client_operation =
        bexec::connect(std::move(client_sender), std::move(client_receiver));
    auto server_operation =
        bexec::connect(std::move(server_sender), std::move(server_receiver));

    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();

    EXPECT_EQ(state->values, 2);
    EXPECT_EQ(state->errors, 0);
    EXPECT_EQ(state->stopped, 0);
  }

  constexpr std::size_t payload_size = 8 * 1024;
  std::vector<unsigned char> payload(payload_size);
  for (std::size_t index = 0; index < payload.size(); ++index) {
    payload[index] = static_cast<unsigned char>((index * 17U + 29U) & 0xffU);
  }
  std::vector<unsigned char> received(payload.size());

  std::size_t sent = 0;
  std::size_t received_size = 0;
  while (received_size < payload.size()) {
    bnio::io_context context;
    if (!context.is_open()) {
      return;
    }
    auto scheduler = context.get_post_scheduler();

    unsigned completions = 0;
    auto read_state = std::make_shared<transfer_state>();
    auto write_state = std::make_shared<transfer_state>();
    const unsigned target = sent < payload.size() ? 2U : 1U;
    transfer_receiver read_receiver{read_state, &context, &completions, target};
    transfer_receiver write_receiver{write_state, &context, &completions,
                                     target};

    auto read_buffer = bnio::buffer(received.data() + received_size,
                                    received.size() - received_size);
    auto read_sender = server.async_read(scheduler, read_buffer);

    if (sent < payload.size()) {
      auto write_buffer =
          bnio::buffer(payload.data() + sent, payload.size() - sent);
      auto write_sender =
          client.async_write(scheduler, write_buffer, MSG_NOSIGNAL);

      auto read_operation =
          bexec::connect(std::move(read_sender), std::move(read_receiver));
      auto write_operation =
          bexec::connect(std::move(write_sender), std::move(write_receiver));

      bexec::start(read_operation);
      bexec::start(write_operation);
      if (completions != target) {
        context.run();
      }

      EXPECT_EQ(write_state->values, 1);
      EXPECT_EQ(write_state->errors, 0);
      EXPECT_EQ(write_state->stopped, 0);
      EXPECT_EQ(write_state->bytes, payload.size() - sent);
      sent += write_state->bytes;
    } else {
      auto read_operation =
          bexec::connect(std::move(read_sender), std::move(read_receiver));

      bexec::start(read_operation);
      if (completions != target) {
        context.run();
      }
    }

    EXPECT_EQ(completions, target);
    EXPECT_EQ(read_state->values, 1);
    EXPECT_EQ(read_state->errors, 0);
    EXPECT_EQ(read_state->stopped, 0);
    EXPECT_NE(read_state->bytes, 0);

    received_size += read_state->bytes;
  }

  EXPECT_EQ(sent, payload.size());
  EXPECT_EQ(received_size, payload.size());
  EXPECT_TRUE(std::memcmp(received.data(), payload.data(), payload.size()) ==
              0);

  test_require(!client.lowest_layer().close());
  bnio::io_context error_context;
  if (!error_context.is_open()) {
    return;
  }
  auto error_scheduler = error_context.get_post_scheduler();
  std::array<unsigned char, 1> trailing_byte{};
  unsigned completions = 0;
  auto error_state = std::make_shared<transfer_state>();
  auto read_operation = bexec::connect(
      server.async_read(error_scheduler, trailing_byte),
      transfer_receiver{error_state, &error_context, &completions, 1});
  bexec::start(read_operation);
  error_context.run();

  EXPECT_EQ(completions, 1);
  EXPECT_EQ(error_state->values, 0);
  EXPECT_EQ(error_state->errors, 1);
  EXPECT_EQ(error_state->stopped, 0);
  EXPECT_TRUE(error_state->error == std::errc::connection_reset);
}

// Contract coverage for io_context::stop() aborting an inflight SSL read:
// the completion must be set_value(operation_canceled, ...) on the
// downstream receiver, not set_stopped. The peer never writes, so the SSL
// read parks on EVFILT_READ via the transport layer; context.stop() aborts
// the inflight I/O and the SSL read-all loop reports
// set_value(operation_canceled, transferred) to the transfer_receiver.
TEST(SslTransferTest, inflight_ssl_read_aborted_by_io_context_stop) {
  test_certificate_files files;

  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  test_require(server_context.valid());
  test_require(!server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  test_require(
      !server_context.use_private_key_file(files.private_key.string().c_str()));
  test_require(!server_context.check_private_key());

  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  test_require(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2] = {-1, -1};
  test_require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) ==
               0);

  bnio::ssl::tcp::stream client{bnio::local::stream_socket(sockets[0]),
                                client_context};
  bnio::ssl::tcp::stream server{bnio::local::stream_socket(sockets[1]),
                                server_context};

  // Handshake in a separate io_context (same pattern as the transfer test).
  {
    bnio::io_context context;
    if (!context.is_open()) {
      GTEST_SKIP() << "native I/O context is unavailable";
    }
    auto scheduler = context.get_post_scheduler();

    auto state = std::make_shared<handshake_state>();
    handshake_receiver client_receiver{state, &context};
    handshake_receiver server_receiver{state, &context};

    auto client_sender =
        client.async_handshake(scheduler, bnio::ssl::handshake_type::client);
    auto server_sender =
        server.async_handshake(scheduler, bnio::ssl::handshake_type::server);

    auto client_operation =
        bexec::connect(std::move(client_sender), std::move(client_receiver));
    auto server_operation =
        bexec::connect(std::move(server_sender), std::move(server_receiver));

    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();

    EXPECT_EQ(state->values, 2);
    EXPECT_EQ(state->errors, 0);
    EXPECT_EQ(state->stopped, 0);
  }

  // New io_context: SSL read blocks because the peer never writes.
  bnio::io_context context;
  if (!context.is_open()) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  auto scheduler = context.get_post_scheduler();

  std::array<char, 16> bytes{};
  auto state = std::make_shared<transfer_state>();
  // context=nullptr, completions=nullptr: receiver does NOT self-stop;
  // the main thread calls context.stop() to interrupt the inflight read.
  transfer_receiver receiver{state, nullptr, nullptr, 0};

  auto sender = server.async_read(scheduler, bnio::buffer(bytes));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);

  // Schedule a task to confirm the worker is active before calling stop().
  std::atomic<bool> worker_active{false};
  struct active_receiver {
    std::atomic<bool>* flag;
    void set_value(std::error_code) noexcept {
      flag->store(true, std::memory_order_release);
    }
    void set_stopped() noexcept {
      flag->store(true, std::memory_order_release);
    }
  };
  auto schedule_sender = context.get_post_scheduler().schedule();
  auto schedule_op =
      bexec::connect(schedule_sender, active_receiver{&worker_active});
  bexec::start(schedule_op);

  std::thread worker([&context] { context.run(); });

  {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!worker_active.load(std::memory_order_acquire)) {
      if (std::chrono::steady_clock::now() >= deadline) {
        (void)context.stop();
        worker.join();
        FAIL() << "Timed out waiting for worker to become active";
      }
      std::this_thread::yield();
    }
    // Margin: let the SSL read park on EVFILT_READ before stop().
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }

  EXPECT_GE(context.stop(), 0);
  worker.join();

  // Contract: context stop aborting inflight I/O completes via
  // set_value(operation_canceled), not set_stopped.
  EXPECT_EQ(state->stopped, 0u);
  EXPECT_EQ(state->values, 0u);
  EXPECT_EQ(state->errors, 1u);
  EXPECT_TRUE(state->error ==
              std::make_error_code(std::errc::operation_canceled));
}

// Contract coverage for the stop-token early check in
// ssl_io_operation::start(): when the receiver's stop token is already
// requested before start(), the operation observes it and completes via
// set_stopped without entering the repeat_until loop.
TEST(SslTransferTest, pre_stopped_ssl_read_stops) {
  test_certificate_files files;

  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  test_require(server_context.valid());
  test_require(!server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  test_require(
      !server_context.use_private_key_file(files.private_key.string().c_str()));
  test_require(!server_context.check_private_key());

  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  test_require(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2] = {-1, -1};
  test_require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) ==
               0);

  bnio::ssl::tcp::stream client{bnio::local::stream_socket(sockets[0]),
                                client_context};
  bnio::ssl::tcp::stream server{bnio::local::stream_socket(sockets[1]),
                                server_context};

  // Handshake first.
  {
    bnio::io_context context;
    if (!context.is_open()) {
      GTEST_SKIP() << "native I/O context is unavailable";
    }
    auto scheduler = context.get_post_scheduler();

    auto hs_state = std::make_shared<handshake_state>();
    handshake_receiver client_receiver{hs_state, &context};
    handshake_receiver server_receiver{hs_state, &context};

    auto client_sender =
        client.async_handshake(scheduler, bnio::ssl::handshake_type::client);
    auto server_sender =
        server.async_handshake(scheduler, bnio::ssl::handshake_type::server);

    auto client_operation =
        bexec::connect(std::move(client_sender), std::move(client_receiver));
    auto server_operation =
        bexec::connect(std::move(server_sender), std::move(server_receiver));

    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();

    EXPECT_EQ(hs_state->values, 2);
    EXPECT_EQ(hs_state->errors, 0);
    EXPECT_EQ(hs_state->stopped, 0);
  }

  // New io_context with stop already requested.
  bnio::io_context context;
  if (!context.is_open()) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  auto scheduler = context.get_post_scheduler();

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());

  std::array<char, 16> bytes{};
  auto state = std::make_shared<transfer_state>();
  unsigned completions = 0;
  ssl_stopped_transfer_receiver receiver;
  receiver.state = state;
  receiver.context = &context;
  receiver.completions = &completions;
  receiver.target = 1;
  receiver.env = stop_env{source.get_token()};

  auto sender = server.async_read(scheduler, bnio::buffer(bytes));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  // Contract: a stop token already canceled at start() is observed by the
  // SSL read and completes via set_stopped (not set_value(operation_canceled)).
  EXPECT_EQ(state->errors, 0u);
  EXPECT_EQ(state->values, 0u);
  EXPECT_EQ(state->stopped, 1u);
}

// Covers ssl_io_operation::start() empty-buffer early return
// (operation.h:99-101): a zero-size buffer must complete synchronously with
// set_value(ec={}, 0) without entering the repeat_until loop.
TEST(SslTransferTest, empty_buffer_ssl_read_reports_success) {
  test_certificate_files files;

  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  test_require(server_context.valid());
  test_require(!server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  test_require(
      !server_context.use_private_key_file(files.private_key.string().c_str()));
  test_require(!server_context.check_private_key());

  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  test_require(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2] = {-1, -1};
  test_require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) ==
               0);

  bnio::ssl::tcp::stream client{bnio::local::stream_socket(sockets[0]),
                                client_context};
  bnio::ssl::tcp::stream server{bnio::local::stream_socket(sockets[1]),
                                server_context};

  // Handshake first.
  {
    bnio::io_context context;
    if (!context.is_open()) {
      GTEST_SKIP() << "native I/O context is unavailable";
    }
    auto scheduler = context.get_post_scheduler();

    auto hs_state = std::make_shared<handshake_state>();
    handshake_receiver client_receiver{hs_state, &context};
    handshake_receiver server_receiver{hs_state, &context};

    auto client_sender =
        client.async_handshake(scheduler, bnio::ssl::handshake_type::client);
    auto server_sender =
        server.async_handshake(scheduler, bnio::ssl::handshake_type::server);

    auto client_operation =
        bexec::connect(std::move(client_sender), std::move(client_receiver));
    auto server_operation =
        bexec::connect(std::move(server_sender), std::move(server_receiver));

    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();

    EXPECT_EQ(hs_state->values, 2);
    EXPECT_EQ(hs_state->errors, 0);
    EXPECT_EQ(hs_state->stopped, 0);
  }

  // New io_context: SSL read with a zero-size buffer.
  bnio::io_context context;
  if (!context.is_open()) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  auto scheduler = context.get_post_scheduler();

  std::array<char, 16> bytes{};
  auto state = std::make_shared<transfer_state>();
  unsigned completions = 0;
  transfer_receiver receiver{state, &context, &completions, 1};

  auto sender = server.async_read(scheduler, bnio::buffer(bytes.data(), 0));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->values, 1u);
  EXPECT_EQ(state->bytes, 0u);
  EXPECT_EQ(state->errors, 0u);
  EXPECT_EQ(state->stopped, 0u);
}

// Contract coverage for the TLS orderly-close encoding: after both peers
// have exchanged close_notify, an SSL read observes SSL_ERROR_ZERO_RETURN
// and must complete successfully with set_value({}, 0) — the same EOF
// encoding as a zero-byte read on a plain descriptor or TCP socket
// (docs/usage/index.md, TLS EOF and close encodings). Before the fix it
// completed with set_value(connection_reset, bytes).
TEST(SslTransferTest, zero_return_read_completes_with_empty_ec) {
  test_certificate_files files;

  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  test_require(server_context.valid());
  test_require(!server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  test_require(
      !server_context.use_private_key_file(files.private_key.string().c_str()));
  test_require(!server_context.check_private_key());

  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  test_require(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2] = {-1, -1};
  test_require(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) ==
               0);
  bnio::ssl::tcp::stream client{bnio::local::stream_socket(sockets[0]),
                                client_context};
  bnio::ssl::tcp::stream server{bnio::local::stream_socket(sockets[1]),
                                server_context};

  // Handshake both directions first.
  {
    bnio::io_context context;
    if (!context.is_open()) {
      return;
    }
    auto scheduler = context.get_post_scheduler();
    auto state = std::make_shared<handshake_state>();
    auto client_operation = bexec::connect(
        client.async_handshake(scheduler, bnio::ssl::handshake_type::client),
        handshake_receiver{state, &context});
    auto server_operation = bexec::connect(
        server.async_handshake(scheduler, bnio::ssl::handshake_type::server),
        handshake_receiver{state, &context});
    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();
    EXPECT_EQ(state->values, 2);
    EXPECT_EQ(state->errors, 0);
    EXPECT_EQ(state->stopped, 0);
  }

  // Both sides exchange close_notify (socketpair_shutdown_exchanges_
  // close_notify pattern): afterwards the server stream has observed the
  // peer's orderly TLS close.
  {
    bnio::io_context context;
    if (!context.is_open()) {
      return;
    }
    auto scheduler = context.get_post_scheduler();
    auto state = std::make_shared<handshake_state>();
    auto client_operation = bexec::connect(client.async_shutdown(scheduler),
                                           handshake_receiver{state, &context});
    auto server_operation = bexec::connect(server.async_shutdown(scheduler),
                                           handshake_receiver{state, &context});
    bexec::start(client_operation);
    bexec::start(server_operation);
    context.run();
    EXPECT_EQ(state->values, 2);
    EXPECT_EQ(state->errors, 0);
    EXPECT_EQ(state->stopped, 0);
  }

  // A read on the orderly-closed stream must succeed with 0 bytes (EOF),
  // not fail with connection_reset.
  bnio::io_context context;
  if (!context.is_open()) {
    return;
  }
  auto scheduler = context.get_post_scheduler();

  std::array<char, 16> bytes{};
  auto state = std::make_shared<transfer_state>();
  unsigned completions = 0;
  transfer_receiver receiver{state, &context, &completions, 1};

  auto sender = server.async_read(scheduler, bnio::buffer(bytes));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->values, 1u);
  EXPECT_EQ(state->bytes, 0u);
  EXPECT_EQ(state->errors, 0u);
  EXPECT_EQ(state->stopped, 0u);
}

}  // namespace
