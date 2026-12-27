#include <bnio/local.h>
#include <bnio/ssl/stream.h>
#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <concepts>
#include <memory>
#include <utility>

#include "../../support/io_context/context_available.h"
#include "../../support/io_context/ssl_test_support.h"

namespace {

using transport = bnio::local::stream_socket;
using inner_stream = bnio::ssl::stream<transport>;
using nested_stream = bnio::ssl::stream<inner_stream>;
static_assert(
    std::same_as<decltype(bnio::get_next_layer(std::declval<nested_stream&>())),
                 inner_stream&>);
static_assert(std::same_as<decltype(bnio::get_lowest_layer(
                               std::declval<const nested_stream&>())),
                           const transport&>);

template <class ClientSender, class ServerSender>
void run_pair(bnio::io_context& context, ClientSender client,
              ServerSender server) {
  auto state = std::make_shared<handshake_state>();
  auto left =
      bexec::connect(std::move(client), handshake_receiver{state, &context});
  auto right =
      bexec::connect(std::move(server), handshake_receiver{state, &context});
  bexec::start(left);
  bexec::start(right);
  ASSERT_FALSE(context.run());
  ASSERT_FALSE(state->error) << state->error.message();
  ASSERT_EQ(state->values, 2u);
  ASSERT_EQ(state->stopped, 0u);
}

template <class Stream>
void handshake(Stream& client, Stream& server) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  run_pair(
      context,
      client.async_handshake(scheduler, bnio::ssl::handshake_type::client),
      server.async_handshake(scheduler, bnio::ssl::handshake_type::server));
}

template <class Stream>
void shutdown_pair(Stream& client, Stream& server) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  run_pair(context, client.async_shutdown(scheduler),
           server.async_shutdown(scheduler));
}

void transfer(nested_stream& client, nested_stream& server) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  constexpr auto payload = std::to_array("TLS inside TLS");
  std::array<char, payload.size()> received{};
  unsigned completions = 0;
  auto read = std::make_shared<transfer_state>();
  auto write = std::make_shared<transfer_state>();
  auto reader =
      bexec::connect(server.async_read_some(scheduler, received),
                     transfer_receiver{read, &context, &completions, 2});
  auto writer =
      bexec::connect(client.async_write(scheduler, payload),
                     transfer_receiver{write, &context, &completions, 2});
  bexec::start(reader);
  bexec::start(writer);
  if (completions < 2) {
    ASSERT_FALSE(context.run());
  }
  ASSERT_EQ(completions, 2u);
  for (const auto& state : {read, write}) {
    ASSERT_EQ(state->values, 1u) << state->error.message();
    ASSERT_EQ(state->bytes, payload.size());
  }
  ASSERT_EQ(received, payload);
}

TEST(SslNestedStreamTest, handshake_transfer_and_shutdown_both_layers) {
  if (!context_available(bnio::io_context{})) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  test_certificate_files files;
  bnio::ssl::context server_context(bnio::ssl::context_method::tls_server);
  ASSERT_TRUE(server_context.valid());
  ASSERT_FALSE(server_context.use_certificate_chain_file(
      files.certificate.string().c_str()));
  ASSERT_FALSE(
      server_context.use_private_key_file(files.private_key.string().c_str()));
  ASSERT_FALSE(server_context.check_private_key());
  bnio::ssl::context client_context(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(client_context.valid());
  client_context.set_verify_mode(SSL_VERIFY_NONE);

  int sockets[2];
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  nested_stream client{inner_stream{transport(sockets[0]), client_context},
                       client_context};
  nested_stream server{inner_stream{transport(sockets[1]), server_context},
                       server_context};
  ASSERT_EQ(client.lowest_layer().native_handle(), sockets[0]);
  ASSERT_NE(client.native_handle(), client.next_layer().native_handle());

  ASSERT_NO_FATAL_FAILURE(handshake(client.next_layer(), server.next_layer()));
  ASSERT_NO_FATAL_FAILURE(handshake(client, server));
  ASSERT_NO_FATAL_FAILURE(transfer(client, server));
  ASSERT_NO_FATAL_FAILURE(transfer(server, client));
  ASSERT_NO_FATAL_FAILURE(shutdown_pair(client, server));
  ASSERT_NO_FATAL_FAILURE(
      shutdown_pair(client.next_layer(), server.next_layer()));
}
}  // namespace
