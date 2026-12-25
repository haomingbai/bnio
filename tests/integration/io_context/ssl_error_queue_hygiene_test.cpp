#include <gtest/gtest.h>
#include <openssl/err.h>

#include <latch>
#include <thread>

#include "../../support/io_context/ssl_test_support.h"

namespace {

// The value bnio reports when a failure path completed without any OpenSSL
// call recording an error: -1 in the OpenSSL error category. Real OpenSSL
// error codes are non-negative (ERR_get_error() returns 0 only for an empty
// queue), so -1 can never collide with a genuine error code.
constexpr int k_no_ssl_error_value = -1;

// The invalid-stream handshake never reaches OpenSSL. Its reported ec must
// therefore not depend on the calling thread's thread-local OpenSSL error
// queue: a stale entry seeded by earlier work must not leak into the result,
// and an empty queue must not be papered over with a fabricated
// protocol_error. Both are reported as the dedicated no-OpenSSL-error value.
TEST(SslErrorQueueHygieneTest,
     stale_err_queue_entry_does_not_leak_into_ssl_failure) {
  bnio::io_context context;
  if (!context.is_open()) {
    return;
  }
  auto scheduler = context.get_post_scheduler();

  bnio::ssl::context ssl_context(bnio::ssl::context_method::tls_client);
  test_require(ssl_context.valid());
  bnio::ssl::tcp::stream source{bnio::tcp_socket(-1), ssl_context};
  bnio::ssl::tcp::stream owner{std::move(source)};
  EXPECT_FALSE(source.valid());
  EXPECT_TRUE(owner.valid());

  ERR_clear_error();
  ERR_put_error(ERR_LIB_USER, 0, 1234, "bnio_test.c", 1);
  const unsigned long seeded = ERR_peek_error();
  test_require(seeded != 0);
  const std::error_code stale = bnio::ssl::make_openssl_error(seeded);

  auto state = std::make_shared<handshake_state>();
  auto sender =
      source.async_handshake(scheduler, bnio::ssl::handshake_type::client);
  auto operation =
      bexec::connect(std::move(sender), handshake_receiver{state, &context});
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->values, 0);
  EXPECT_EQ(state->errors, 1);
  EXPECT_EQ(state->stopped, 0);
  // Neither the stale seeded entry ...
  EXPECT_NE(state->error, stale);
  // ... nor a fabricated protocol_error impersonating a TLS failure ...
  EXPECT_FALSE(state->error == std::errc::protocol_error);
  // ... but the dedicated no-OpenSSL-error value.
  EXPECT_EQ(state->error, std::error_code(k_no_ssl_error_value,
                                          bnio::ssl::openssl_error_category()));
}

// The same SSL failure must report the same ec regardless of which worker
// thread runs it. Each fresh thread runs the identical invalid-stream
// handshake against its own io_context (no shared objects); one thread seeds
// a stale entry into its error queue first, the other clears its queue.
// Before the fix the seeding thread surfaced the stale entry while the
// cleared thread surfaced a fabricated protocol_error, so the same failure
// produced two different error codes depending on thread-local history.
TEST(SslErrorQueueHygieneTest,
     same_ssl_failure_reports_same_ec_on_fresh_threads) {
  // Isolate OpenSSL's process-wide first use from the two error queues.
  // Each fresh worker still creates its own stream and runs the handshake.
  bnio::ssl::context first(bnio::ssl::context_method::tls_client);
  bnio::ssl::context second(bnio::ssl::context_method::tls_client);
  ASSERT_TRUE(first.valid());
  ASSERT_TRUE(second.valid());
  std::latch delivered(2);
  struct result_receiver {
    bnio::io_context& context;
    std::latch& delivered;
    std::error_code& result;
    unsigned& calls;
    void set_value(std::error_code ec) noexcept {
      result = ec;
      if (++calls == 1) delivered.arrive_and_wait();
      context.stop();
    }
    void set_stopped() noexcept {
      ADD_FAILURE() << "unexpected stop";
      set_value({});
    }
  };
  auto run_failure = [&](bnio::ssl::context ssl_context, bool seed,
                         std::error_code* out) {
    bnio::io_context context;
    if (!context.is_open()) {
      delivered.count_down();
      FAIL() << "io_context unavailable";
    }
    auto scheduler = context.get_post_scheduler();

    bnio::ssl::tcp::stream source{bnio::tcp_socket(-1), ssl_context};
    bnio::ssl::tcp::stream owner{std::move(source)};

    if (seed) {
      ERR_put_error(ERR_LIB_USER, 0, 1234, "bnio_test.c", 1);
    } else {
      ERR_clear_error();
    }

    const auto original = ERR_peek_error();
    EXPECT_EQ(original != 0, seed);
    unsigned calls = 0;
    auto sender =
        source.async_handshake(scheduler, bnio::ssl::handshake_type::client);
    auto operation = bexec::connect(
        std::move(sender), result_receiver{context, delivered, *out, calls});
    bexec::start(operation);
    // Exercise both thread-local queues while both workers are still live.
    // A failed native open must also drain its queued completion.
    if (const auto ec = context.run()) {
      context.stop();
      ADD_FAILURE() << ec.message();
    }
    EXPECT_EQ(calls, 1u);
    EXPECT_EQ(ERR_peek_error(), original);
    ERR_clear_error();
  };

  std::error_code error_a;
  std::error_code error_b;
  std::thread thread_a(run_failure, std::move(first), true, &error_a);
  std::thread thread_b(run_failure, std::move(second), false, &error_b);
  thread_a.join();
  thread_b.join();

  EXPECT_EQ(error_a, error_b);
  EXPECT_EQ(error_a, std::error_code(k_no_ssl_error_value,
                                     bnio::ssl::openssl_error_category()));
}

}  // namespace
