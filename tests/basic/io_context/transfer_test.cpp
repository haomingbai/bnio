#include <bnio/io_context.h>
#include <gtest/gtest.h>

#include <bexec/just.hpp>
#include <bexec/sync_wait.hpp>
#include <cstddef>
#include <system_error>
#include <tuple>

namespace {

// The first step succeeds. The second can report both progress and an
// error, or a count outside the offered window.
template <class Handle, bool Write>
struct scripted_transfer {
  using handle_type = Handle;
  static constexpr bool writing = Write;
  std::error_code error;
  std::size_t count;
  std::size_t transferred = 0;
  bool done = false;

  auto make_sender() noexcept {
    return bexec::just(transferred ? error : bnio::detail::empty_error_code,
                       transferred ? count : std::size_t{2});
  }
  std::size_t remaining() const noexcept { return 4 - transferred; }
};

using local = bnio::async_io::local::stream_socket_view;
using ip = bnio::async_io::stream_socket_view;

template <class Handle, bool Write>
void check_step(std::error_code ec, std::size_t bytes, std::error_code expected,
                std::size_t total) {
  scripted_transfer<Handle, Write> state{ec, bytes};
  auto result =
      bexec::this_thread::sync_wait(bnio::detail::transfer_loop(state));
  ASSERT_TRUE(result);
  EXPECT_EQ(std::get<0>(*result), expected);
  EXPECT_EQ(state.transferred, total);
  EXPECT_TRUE(state.done);
}

TEST(TransferTest, step_progress_is_bounded_and_survives_an_error) {
  auto ec = std::make_error_code(std::errc::io_error);
  check_step<ip, true>(ec, 1, ec, 3);
  check_step<ip, false>(ec, 1, ec, 3);
  check_step<ip, false>({}, 3, std::make_error_code(std::errc::protocol_error),
                        2);
}

TEST(TransferTest, peer_loss_after_progress_is_specific_to_local_writes) {
  for (auto ec : {std::make_error_code(std::errc::connection_reset),
                  std::make_error_code(std::errc::not_connected)}) {
    scripted_transfer<local, true> first{ec, 0};
    EXPECT_EQ(bnio::detail::finish_step(first, ec, 0), ec);
    EXPECT_EQ(first.transferred, 0u);
    EXPECT_TRUE(first.done);
    scripted_transfer<local, true> partial{ec, 1};
    EXPECT_EQ(bnio::detail::finish_step(partial, ec, 1),
              std::errc::broken_pipe);
    EXPECT_EQ(partial.transferred, 1u);
    EXPECT_TRUE(partial.done);
    check_step<local, true>(ec, 0, std::make_error_code(std::errc::broken_pipe),
                            2);
    check_step<local, false>(ec, 0, ec, 2);
    check_step<ip, true>(ec, 0, ec, 2);
  }
}

TEST(TransferTest, zero_length_steps_and_unrelated_errors_keep_their_meaning) {
  const auto error = std::make_error_code(std::errc::permission_denied);
  check_step<local, true>(error, 1, error, 3);
  check_step<local, true>({}, 0, std::make_error_code(std::errc::broken_pipe),
                          2);
  check_step<local, false>({}, 0, {}, 2);
  check_step<local, true>({}, 2, {}, 4);
}

}  // namespace
