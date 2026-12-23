#include <bnio/io_context.h>
#include <gtest/gtest.h>

#include <array>
#include <stop_token>
#include <system_error>

namespace {

struct result {
  unsigned canceled = 0;
  unsigned stopped = 0;
  unsigned queries = 0;
};

struct receiver {
  std::stop_token token;
  result& calls;

  auto get_env() const noexcept { return *this; }
  auto query(bexec::get_stop_token_t) const noexcept {
    ++calls.queries;
    return token;
  }
  void set_value(std::error_code ec, std::size_t n) noexcept {
    EXPECT_EQ(ec, std::errc::operation_canceled);
    EXPECT_EQ(n, 0U);
    ++calls.canceled;
  }
  void set_stopped() noexcept { ++calls.stopped; }
};

TEST(DnsCancellationTest, rejected_query_completes_inline) {
  bnio::io_context ctx;
  ctx.stop();
  std::array<bnio::ip::endpoint, 1> endpoints{};
  const auto query = ctx.get_defer_scheduler().async_resolve(
      "127.0.0.1", "80", bnio::dns_result_view(endpoints));

  result calls;
  std::stop_source source;
  auto op = query.connect(receiver{source.get_token(), calls});
  op.start();
  EXPECT_EQ(calls.canceled, 1U);
  EXPECT_EQ(calls.stopped, 0U);
  EXPECT_EQ(calls.queries, 2U);
}

TEST(DnsCancellationTest,
     cancellation_at_start_survives_queueing_or_rejection) {
  for (bool rejected : {false, true}) {
    SCOPED_TRACE(rejected);
    bnio::io_context ctx;
    if (rejected) ctx.stop();
    std::array<bnio::ip::endpoint, 1> endpoints{};
    std::stop_source source;
    source.request_stop();
    result calls;
    auto op =
        ctx.get_defer_scheduler()
            .async_resolve("127.0.0.1", "80", bnio::dns_result_view(endpoints))
            .connect(receiver{source.get_token(), calls});
    op.start();
    EXPECT_EQ(calls.stopped, rejected ? 1U : 0U);
    ctx.stop();
    EXPECT_EQ(calls.stopped, 1U);
    EXPECT_EQ(calls.canceled, 0U);
    // The first observation is conclusive even if execution is deferred.
    EXPECT_EQ(calls.queries, 1U);
  }
}

}  // namespace
