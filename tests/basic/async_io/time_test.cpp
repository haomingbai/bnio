#include <bnio/async_io/time.h>
#include <gtest/gtest.h>

#include <chrono>
#include <type_traits>

#include "../../../src/async_io/wait_deadline.h"

namespace {

TEST(TimeTest, final_fetch_distinguishes_contention_from_empty_heap) {
  using namespace bnio::async_io;
  using fetch = bool (*)(void*, time_point&, int*&);
  struct hooks {
    void* timeout_heap = nullptr;
    fetch fetch_before_wait = nullptr;
    fetch try_fetch_timeout_operations = [](void*, time_point&, int*&) {
      return false;
    };
  } state;
  int* ops = nullptr;
  EXPECT_LT(detail::wait_deadline(state, ops), time_point::max());
  state.fetch_before_wait = [](void*, time_point& deadline, int*&) {
    deadline = time_point::max();
    return true;
  };
  EXPECT_EQ(detail::wait_deadline(state, ops), time_point::max());
}

TEST(TimeTest, chrono_aliases) {
  static_assert(
      std::is_same_v<bnio::async_io::steady_clock, std::chrono::steady_clock>);
  static_assert(
      std::is_same_v<bnio::async_io::clock, bnio::async_io::steady_clock>);
  static_assert(
      std::is_same_v<bnio::async_io::system_clock, std::chrono::system_clock>);
  static_assert(std::is_same_v<bnio::async_io::duration,
                               bnio::async_io::clock::duration>);
  static_assert(std::is_same_v<bnio::async_io::time_point,
                               bnio::async_io::clock::time_point>);
  static_assert(std::is_same_v<bnio::async_io::system_time_point,
                               bnio::async_io::system_clock::time_point>);
}

}  // namespace
