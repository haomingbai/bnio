#include BNIO_HEADER_TEST_FILE

#include <gtest/gtest.h>

#include <type_traits>

TEST(HeaderSelfContainedTest, compiles) { SUCCEED(); }

#if defined(BNIO_HEADER_TEST_IO_CONTEXT)
static_assert(
    std::is_same_v<decltype(bnio::async_read), const bnio::async_read_t>);
static_assert(
    std::is_same_v<decltype(bnio::async_write), const bnio::async_write_t>);
static_assert(
    std::is_same_v<decltype(bnio::async_poll), const bnio::async_poll_t>);
static_assert(
    std::is_same_v<decltype(bnio::async_resolve), const bnio::async_resolve_t>);
#endif
