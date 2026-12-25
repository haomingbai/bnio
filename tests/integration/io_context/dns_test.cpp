#include <bnio/io_context.h>
#include <gtest/gtest.h>

#include <array>
#include <bexec/operation_state.hpp>
#include <bexec/sender.hpp>
#include <stop_token>
#include <system_error>
#include <utility>
#include <vector>

#include "../../support/io_context/io_context_runtime_test_support.h"

namespace {

struct resolve_state {
  unsigned calls = 0;
  signal_kind signal = signal_kind::none;
  std::size_t endpoint_count = 0;
  std::error_code error;
};

struct resolve_receiver {
  resolve_state* state = nullptr;
  bnio::io_context* context = nullptr;

  void set_value(std::error_code ec, std::size_t count) noexcept {
    if (state != nullptr) {
      ++state->calls;
      if (ec) {
        state->signal = signal_kind::error;
        state->error = ec;
      } else {
        state->signal = signal_kind::value;
        state->endpoint_count = count;
      }
    }
    if (context != nullptr) {
      (void)context->stop();
    }
  }

  void set_stopped() noexcept {
    if (state != nullptr) {
      ++state->calls;
      state->signal = signal_kind::stopped;
    }
    if (context != nullptr) {
      (void)context->stop();
    }
  }
};

struct cancelable_receiver : resolve_receiver {
  std::stop_token token;
  auto get_env() const noexcept { return *this; }
  auto query(bexec::get_stop_token_t) const noexcept { return token; }

  // An unrelated overload in the receiver's namespace must not replace the
  // environment query at either cancellation point.
  [[maybe_unused]] friend bool stop_requested(
      const cancelable_receiver&) noexcept {
    ADD_FAILURE() << "unexpected argument-dependent lookup";
    return false;
  }
};

void check_queued_cancellation(bool run_worker) {
  bnio::io_context ctx;
  if (run_worker && !context_available(ctx)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  std::stop_source source;
  resolve_state result;
  std::array<bnio::ip::endpoint, 4> endpoints;
  endpoints.fill(bnio::ip::endpoint::loopback_v6(1234));
  auto op =
      ctx.get_post_scheduler()
          .async_resolve("127.0.0.1", "80", bnio::dns_result_view(endpoints))
          .connect(cancelable_receiver{{&result, run_worker ? &ctx : nullptr},
                                       source.get_token()});
  op.start();
  EXPECT_EQ(result.calls, 0U);
  source.request_stop();
  if (run_worker) {
    EXPECT_FALSE(ctx.run());
  }
  ctx.stop();
  EXPECT_EQ(result.calls, 1U);
  EXPECT_EQ(result.signal, signal_kind::stopped);
  for (const auto& endpoint : endpoints) {
    EXPECT_EQ(endpoint.port(), 1234);
    EXPECT_TRUE(endpoint.address().is_v6());
  }
}

TEST(DnsTest, queued_token_cancellation_precedes_stop) {
  check_queued_cancellation(false);
}

TEST(DnsTest, queued_token_cancellation_precedes_resolution) {
  check_queued_cancellation(true);
}

TEST(DnsTest, sender_concepts) {
  bnio::io_context context;
  auto scheduler = context.get_post_scheduler();
  std::array<bnio::ip::endpoint, 4> results{};
  bnio::dns_result_view result_view(results);

  using query_sender = decltype(scheduler.async_resolve(
      bnio::dns_query("127.0.0.1", "80"), result_view));
  using string_sender =
      decltype(scheduler.async_resolve("127.0.0.1", "80", result_view));
  static_assert(bexec::sender<query_sender>);
  static_assert(bexec::sender<string_sender>);
  static_assert(
      bnio::resolves_dns<bnio::io_context::post_scheduler, bnio::dns_query>);

  auto sender =
      scheduler.async_resolve(bnio::dns_query("127.0.0.1", "80"), result_view);
  auto operation = bexec::connect(std::move(sender), resolve_receiver{});
  static_assert(bexec::operation_state<decltype(operation)>);
}

TEST(DnsTest, scheduler_resolves_numeric_address) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  auto scheduler = context.get_post_scheduler();
  bnio::dns_query query("127.0.0.1", "8080");
  query.set_address_version(bnio::ip::address::version::v4);
  std::array<bnio::ip::endpoint, 8> results{};

  resolve_receiver receiver;
  resolve_state state;
  receiver.state = &state;
  receiver.context = &context;

  auto sender = bnio::async_resolve(scheduler, std::move(query),
                                    bnio::dns_result_view(results));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state.signal, signal_kind::value);
  EXPECT_GT(state.endpoint_count, 0);
  EXPECT_EQ(results[0].port(), 8080);
  EXPECT_EQ(results[0].address().type(), bnio::ip::address::version::v4);
}

TEST(DnsTest, scheduler_resolves_host_service_strings) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  auto scheduler = context.get_post_scheduler();
  std::vector<bnio::ip::endpoint> results(8);
  resolve_receiver receiver;
  resolve_state state;
  receiver.state = &state;
  receiver.context = &context;

  auto sender = bnio::async_resolve(
      scheduler, "127.0.0.1", "8081",
      bnio::dns_result_view(results.data(), results.size()));
  auto operation = bexec::connect(std::move(sender), std::move(receiver));
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state.signal, signal_kind::value);
  EXPECT_GT(state.endpoint_count, 0);
  EXPECT_EQ(results[0].port(), 8081);
}

}  // namespace
