// Stream lifecycle for the local (AF_UNIX) family through the owner types:
// open -> bind -> listen -> async_accept -> async_connect over a filesystem
// path and over an abstract address, full-duplex echo, and shutdown/close
// semantics (docs/design/architecture/local-socket-split.md §7.3).
// Each phase stops only once all senders in the phase have completed.

#include <bnio/io_context.h>
#include <bnio/local.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <bexec/when_all.hpp>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "../../support/io_context/io_context_runtime_test_support.h"

#if defined(BNIO_HAS_ASYNC_IO_LINUX)
#include <sys/un.h>
#endif

namespace {

using bnio::async_io::local::endpoint;
using bnio::async_io::local::endpoint_kind;

void unlink_quietly(const char* path) { (void)::unlink(path); }

template <class Check>
struct phase_receiver {
  bnio::io_context& context;
  Check check;

  [[nodiscard]] stop_env get_env() const noexcept { return {}; }

  template <class... Values>
  void set_value(Values&&... values) noexcept {
    check(std::forward<Values>(values)...);
    (void)context.stop();
  }

  void set_error(std::exception_ptr) noexcept {
    ADD_FAILURE() << "phase failed to connect";
    (void)context.stop();
  }

  void set_stopped() noexcept {
    ADD_FAILURE() << "phase stopped early";
    (void)context.stop();
  }
};

template <class Sender, class Check>
void run_phase(bnio::io_context& context, Sender sender, Check check) {
  ASSERT_FALSE(context.is_stopped());
  auto operation = bexec::connect(std::move(sender),
                                  phase_receiver{context, std::move(check)});
  bexec::start(operation);
  EXPECT_FALSE(context.run());
}

void connect_pair(bnio::io_context& context,
                  bnio::local::stream_acceptor& acceptor,
                  bnio::local::stream_socket& client,
                  bnio::local::stream_socket& accepted, const endpoint& address,
                  int flags = 0) {
  auto scheduler = context.get_post_scheduler();
  run_phase(context,
            bexec::when_all(client.async_connect(scheduler, address),
                            acceptor.async_accept(scheduler, flags)),
            [&](std::error_code connected, std::error_code ec,
                bnio::local::stream_socket socket) {
              ASSERT_FALSE(connected) << connected.message();
              ASSERT_FALSE(ec) << ec.message();
              accepted = std::move(socket);
            });
}

TEST(LocalStreamLifecycleTest, open_bind_listen_accept_connect_over_path) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  const char* socket_path = "/tmp/bnio-lifecycle-path.sock";
  unlink_quietly(socket_path);

  bnio::local::stream_acceptor acceptor;
  ASSERT_FALSE(acceptor.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(acceptor.bind(endpoint(socket_path)));
  ASSERT_FALSE(acceptor.listen(4));

  bnio::local::stream_socket client;
  ASSERT_FALSE(client.open(bnio::async_io::local::stream_protocol{}));

  bnio::local::stream_socket accepted;

  ASSERT_NO_FATAL_FAILURE(connect_pair(context, acceptor, client, accepted,
                                       endpoint(socket_path), SOCK_CLOEXEC));

  // The accepted descriptor is a live socket, nonblocking like every owner.
  ASSERT_TRUE(accepted.is_open());
  EXPECT_TRUE((::fcntl(accepted.native_handle(), F_GETFL, 0) & O_NONBLOCK) !=
              0);

  // The client's peer is the acceptor's bound path: the sockaddr_un
  // roundtrip through a real connection decodes as a path-name endpoint.
  endpoint peer;
  ASSERT_FALSE(client.remote_endpoint(peer));
  EXPECT_EQ(peer.kind(), endpoint_kind::path_name);
  EXPECT_EQ(peer.path(), socket_path);

  // The bound socket file exists while the acceptor is open.
  EXPECT_EQ(::access(socket_path, F_OK), 0);

  (void)acceptor.close();
  unlink_quietly(socket_path);
}

#if defined(BNIO_HAS_ASYNC_IO_LINUX)
TEST(LocalStreamLifecycleTest, open_bind_listen_accept_connect_over_abstract) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  const char* abstract_name = "bnio-lifecycle-abstract";

  bnio::local::stream_acceptor acceptor;
  ASSERT_FALSE(acceptor.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(acceptor.bind(endpoint::abstract(abstract_name)));
  ASSERT_FALSE(acceptor.listen(4));

  bnio::local::stream_socket client;
  ASSERT_FALSE(client.open(bnio::async_io::local::stream_protocol{}));

  bnio::local::stream_socket accepted;

  ASSERT_NO_FATAL_FAILURE(connect_pair(context, acceptor, client, accepted,
                                       endpoint::abstract(abstract_name)));

  endpoint peer;
  ASSERT_FALSE(client.remote_endpoint(peer));
  EXPECT_EQ(peer.kind(), endpoint_kind::abstract);
  EXPECT_EQ(peer.path(), abstract_name);
}
#endif

TEST(LocalStreamLifecycleTest, bind_and_local_endpoint) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  const std::filesystem::path directory =
      std::filesystem::temp_directory_path();
  const std::string suffix = std::to_string(::getpid());
  const std::string socket_path =
      (directory / ("bnio-local-endpoint-" + suffix + ".sock")).string();
  const std::string acceptor_path =
      (directory / ("bnio-local-acceptor-" + suffix + ".sock")).string();
  unlink_quietly(socket_path.c_str());
  unlink_quietly(acceptor_path.c_str());

  // A bound stream socket reports the bound path as its local endpoint.
  bnio::local::stream_socket client;
  ASSERT_FALSE(client.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(client.bind(endpoint(socket_path)));
  endpoint client_local;
  ASSERT_FALSE(client.local_endpoint(client_local));
  EXPECT_EQ(client_local.kind(), endpoint_kind::path_name);
  EXPECT_EQ(client_local.path(), socket_path);
  EXPECT_FALSE(client.close());
  unlink_quietly(socket_path.c_str());

  // The acceptor reports the same path it bound to.
  bnio::local::stream_acceptor acceptor;
  ASSERT_FALSE(acceptor.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(acceptor.bind(endpoint(acceptor_path)));
  ASSERT_FALSE(acceptor.listen(4));
  endpoint acceptor_local;
  ASSERT_FALSE(acceptor.local_endpoint(acceptor_local));
  EXPECT_EQ(acceptor_local.kind(), endpoint_kind::path_name);
  EXPECT_EQ(acceptor_local.path(), acceptor_path);

  // A completed connect/accept pair leaves the acceptor endpoint unchanged.
  bnio::local::stream_socket connected_client;
  ASSERT_FALSE(connected_client.open(bnio::async_io::local::stream_protocol{}));
  bnio::local::stream_socket accepted;

  ASSERT_NO_FATAL_FAILURE(connect_pair(context, acceptor, connected_client,
                                       accepted, endpoint(acceptor_path)));
  ASSERT_TRUE(accepted.is_open());

  endpoint acceptor_after;
  ASSERT_FALSE(acceptor.local_endpoint(acceptor_after));
  EXPECT_EQ(acceptor_after.kind(), endpoint_kind::path_name);
  EXPECT_EQ(acceptor_after.path(), acceptor_path);

  EXPECT_FALSE(acceptor.close());
  unlink_quietly(acceptor_path.c_str());
}

// A context is terminal after stop(). Drive each direction on a fresh
// context and wait for both sides, including the deferred I/O path.
void transfer(bnio::local::stream_socket& writer,
              bnio::local::stream_socket& reader, std::string_view payload,
              std::array<char, 64>& buffer, bool eager) {
  bnio::io_context context(
      bnio::io_context_options{.enable_immediate_io = eager});
  auto scheduler = context.get_post_scheduler();
  run_phase(
      context,
      bexec::when_all(
          writer.async_write(scheduler, bnio::buffer(payload), MSG_NOSIGNAL),
          reader.async_read_some(scheduler, bnio::buffer(buffer))),
      [&](std::error_code write_ec, std::size_t written,
          std::error_code read_ec, std::size_t read) {
        ASSERT_FALSE(write_ec) << write_ec.message();
        ASSERT_FALSE(read_ec) << read_ec.message();
        EXPECT_EQ(written, payload.size());
        ASSERT_EQ(read, payload.size());
        EXPECT_EQ(std::string_view(buffer.data(), read), payload);
      });
}

TEST(LocalStreamLifecycleTest, full_duplex_echo) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  const char* socket_path = "/tmp/bnio-lifecycle-echo.sock";
  unlink_quietly(socket_path);

  bnio::local::stream_acceptor acceptor;
  ASSERT_FALSE(acceptor.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(acceptor.bind(endpoint(socket_path)));
  ASSERT_FALSE(acceptor.listen(4));

  bnio::local::stream_socket client;
  ASSERT_FALSE(client.open(bnio::async_io::local::stream_protocol{}));

  bnio::local::stream_socket accepted;

  // Phase 1: establish the connection.
  ASSERT_NO_FATAL_FAILURE(
      connect_pair(context, acceptor, client, accepted, endpoint(socket_path)));

  constexpr std::string_view payload = "duplex echo payload";
  for (bool eager : {true, false}) {
    SCOPED_TRACE(eager);
    std::array<char, 64> server_buffer{};
    std::array<char, 64> client_buffer{};
    ASSERT_NO_FATAL_FAILURE(
        transfer(client, accepted, payload, server_buffer, eager));
    ASSERT_NO_FATAL_FAILURE(
        transfer(accepted, client,
                 std::string_view(server_buffer.data(), payload.size()),
                 client_buffer, eager));
    EXPECT_EQ(std::string_view(client_buffer.data(), payload.size()), payload);
  }

  unlink_quietly(socket_path);
}

TEST(LocalStreamLifecycleTest, shutdown_and_close_semantics) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  const char* socket_path = "/tmp/bnio-lifecycle-shutdown.sock";
  unlink_quietly(socket_path);

  bnio::local::stream_acceptor acceptor;
  ASSERT_FALSE(acceptor.open(bnio::async_io::local::stream_protocol{}));
  ASSERT_FALSE(acceptor.bind(endpoint(socket_path)));
  ASSERT_FALSE(acceptor.listen(4));

  bnio::local::stream_socket client;
  ASSERT_FALSE(client.open(bnio::async_io::local::stream_protocol{}));
  bnio::local::stream_socket accepted;

  ASSERT_NO_FATAL_FAILURE(
      connect_pair(context, acceptor, client, accepted, endpoint(socket_path)));

  // Shutdown the write side: the peer observes a zero-byte read (EOF).
  EXPECT_FALSE(client.shutdown(SHUT_WR));

  for (bool eager : {true, false}) {
    SCOPED_TRACE(eager);
    bnio::io_context eof_context(
        bnio::io_context_options{.enable_immediate_io = eager});
    std::array<char, 16> eof_buffer{};
    run_phase(eof_context,
              accepted.async_read(eof_context.get_post_scheduler(),
                                  bnio::buffer(eof_buffer)),
              [](std::error_code ec, std::size_t count) {
                EXPECT_FALSE(ec) << ec.message();
                EXPECT_EQ(count, 0U);
              });
  }

  // close() releases the descriptor; a second close reports nothing.
  EXPECT_FALSE(client.close());
  EXPECT_FALSE(client.is_open());
  EXPECT_FALSE(client.close());

  // The destructor also closes: the accepted socket closes at scope exit,
  // so only the fd bookkeeping is pinned here.
  const int accepted_fd = accepted.native_handle();
  ASSERT_GE(accepted_fd, 0);
  EXPECT_FALSE(accepted.close());

  unlink_quietly(socket_path);
}

}  // namespace
