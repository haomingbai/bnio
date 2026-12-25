#include <bnio/local.h>
#include <bnio/udp.h>
#include <gtest/gtest.h>

#include <array>
#include <bexec/bexec.hpp>
#include <concepts>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>

#include "../../support/io_context/io_context_runtime_test_support.h"

namespace {

TEST(IoContextSchedulerTest, runtime_check_matches_worker_startup) {
  bnio::io_context context;
  ASSERT_TRUE(context.is_open());
  const bool available = context_available(context);
  void_receiver receiver;
  receiver.context = &context;
  auto state = receiver.state;
  auto op = bexec::connect(context.get_post_scheduler().schedule(),
                           std::move(receiver));
  bexec::start(op);
  const auto error = context.run();
  EXPECT_EQ(available, !error) << error.message();
  if (error) {
    // A failed open leaves the queued operation for a retry or stop.
    EXPECT_EQ(state->signal, signal_kind::none);
    context.stop();
    EXPECT_EQ(state->error, std::errc::operation_canceled);
  } else {
    EXPECT_EQ(state->signal, signal_kind::value);
  }
}

struct scheduled_result {
  bnio::io_context& caller;
  int& deliveries;
  std::error_code& error;
  auto get_env() const noexcept {
    return bexec::env_with_scheduler{caller.get_post_scheduler()};
  }
  void set_value(int n) noexcept {
    EXPECT_TRUE(caller.is_in_context());
    EXPECT_EQ(n, 42);
    ++deliveries;
    caller.stop();
  }
  void set_stopped() noexcept {
    ADD_FAILURE() << "unexpected token cancellation";
    caller.stop();
  }
  void set_error(std::error_code ec) noexcept {
    error = ec;
    ++deliveries;
    caller.stop();
  }
  void set_error(std::exception_ptr) noexcept {
    ADD_FAILURE() << "unexpected scheduling exception";
    caller.stop();
  }
};

TEST(IoContextSchedulerTest,
     native_poll_and_schedule_compose_in_an_empty_environment) {
  struct result {
    unsigned& calls;
    void set_value(std::error_code poll, unsigned mask,
                   std::error_code schedule) noexcept {
      EXPECT_EQ(poll, std::errc::operation_canceled);
      EXPECT_EQ(mask, 0u);
      EXPECT_EQ(schedule, std::errc::operation_canceled);
      ++calls;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  bnio::io_context ctx;
  auto scheduler = ctx.get_post_scheduler();
  ctx.stop();
  unsigned calls = 0;
  auto op = bexec::connect(
      bexec::when_all(
          scheduler.async_poll(bnio::async_io::descriptor_view{}, POLLIN),
          scheduler.schedule()),
      result{calls});
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
}

TEST(IoContextSchedulerTest, composed_operations_keep_status_only_delivery) {
  struct result {
    unsigned& calls;
    void set_value(std::error_code read, std::size_t bytes_read,
                   std::error_code write, std::size_t bytes_written,
                   std::error_code timer, std::error_code dns,
                   std::size_t count) noexcept {
      for (auto ec : {read, write, timer, dns}) {
        EXPECT_EQ(ec, std::errc::operation_canceled);
      }
      EXPECT_EQ(bytes_read, 0u);
      EXPECT_EQ(bytes_written, 0u);
      EXPECT_EQ(count, 0u);
      ++calls;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  bnio::io_context ctx;
  auto scheduler = ctx.get_post_scheduler();
  bnio::steady_timer timer(ctx);
  std::array<bnio::ip::endpoint, 1> endpoints{};
  std::array<char, 8> input{};
  const std::array<char, 8> output{};
  const auto fd = bnio::async_io::descriptor_view{};
  const auto resolve = scheduler.async_resolve(
      "127.0.0.1", "80", bnio::dns_result_view(endpoints));
  const auto read = scheduler.async_read(fd, bnio::buffer(input));
  struct accepts_result {
    void set_value(std::error_code, std::size_t) noexcept {}
    void set_stopped() noexcept {}
  };
  static_assert(noexcept(bexec::connect(resolve, accepts_result{})));
  static_assert(noexcept(bexec::connect(read, accepts_result{})));
  struct throwing_receiver : accepts_result {
    throwing_receiver(throwing_receiver&&) noexcept(false) {}
  };
  static_assert(
      !noexcept(bexec::connect(read, std::declval<throwing_receiver>())));
  static_assert(
      !noexcept(bexec::connect(resolve, std::declval<throwing_receiver>())));

  ctx.stop();
  unsigned calls = 0;
  auto work =
      bexec::when_all(read, scheduler.async_write(fd, bnio::buffer(output)),
                      timer.async_wait(), resolve, ctx.join());
  static_assert(std::same_as<bexec::error_types_of_t<decltype(work)>,
                             bexec::type_list<>>);
  auto op = bexec::connect(std::move(work), result{calls});
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
}

struct cancelled_socket_result {
  unsigned& calls;
  void set_value(std::error_code ec, std::size_t n) noexcept {
    EXPECT_EQ(ec, std::errc::operation_canceled);
    EXPECT_EQ(n, 0u);
    ++calls;
  }
  template <class Socket>
  void set_value(std::error_code ec, Socket socket) noexcept {
    EXPECT_EQ(ec, std::errc::operation_canceled);
    EXPECT_EQ(socket.native_handle(), -1);
    ++calls;
  }
  void set_stopped() noexcept { ADD_FAILURE(); }
};

TEST(IoContextSchedulerTest,
     socket_owners_compose_without_an_exception_channel) {
  bnio::io_context ctx;
  auto scheduler = ctx.get_post_scheduler();
  ctx.stop();
  bnio::tcp::socket tcp;
  bnio::local::stream_socket stream;
  bnio::tcp::acceptor listener;
  bnio::local::stream_acceptor local_listener;
  bnio::udp::socket udp;
  bnio::local::datagram_socket datagram;
  bnio::ip::endpoint address;
  bnio::async_io::local::endpoint path;
  std::array<char, 4> bytes{};
  std::string input("a");
  auto check = [](auto sender) {
    unsigned calls = 0;
    auto result = cancelled_socket_result{calls};
    if constexpr (noexcept(bexec::connect(std::move(sender), result))) {
      auto work = bexec::when_all(std::move(sender));
      static_assert(std::same_as<bexec::error_types_of_t<decltype(work)>,
                                 bexec::type_list<>>);
      auto op = bexec::connect(std::move(work), result);
      bexec::start(op);
      EXPECT_EQ(calls, 1u);
    } else {
      ADD_FAILURE() << "socket connect must be noexcept with io_context";
    }
  };
  check(tcp.async_read(scheduler, bnio::dynamic_buffer(input)));
  EXPECT_EQ(input, "a");
  check(tcp.async_write_some(scheduler, bytes));
  check(stream.async_read_some(scheduler, bytes));
  check(stream.async_write(scheduler, bytes));
  check(listener.async_accept(scheduler));
  check(local_listener.async_accept(scheduler));
  check(udp.async_receive_from(scheduler, bytes, address));
  check(udp.async_send(scheduler, bytes));
  check(datagram.async_receive(scheduler, bytes));
  check(datagram.async_send_to(scheduler, bytes, path));
}

TEST(IoContextSchedulerTest,
     failed_accept_and_invalid_success_return_no_owner) {
  struct accept_result {
    std::error_code status;
    int payload;
    auto async_accept(bnio::async_io::stream_socket_view, int) {
      return bexec::just(status, payload);
    }
  };
  struct receiver {
    int& fd;
    void set_value(std::error_code ec, bnio::tcp::socket socket) noexcept {
      EXPECT_EQ(ec, std::errc::bad_file_descriptor);
      fd = socket.release();
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  bnio::tcp::acceptor listener;
  const auto error = std::make_error_code(std::errc::bad_file_descriptor);
  for (auto status : {error, std::error_code{}}) {
    for (int payload : {-EBADF, std::numeric_limits<int>::max()}) {
      int fd = 1;
      auto op = bexec::connect(
          listener.async_accept(accept_result{status, payload}), receiver{fd});
      bexec::start(op);
      EXPECT_EQ(fd, -1);
    }
  }
}

TEST(IoContextSchedulerTest,
     socket_connect_preserves_borrowed_child_and_destination) {
  using immediate = decltype(bexec::just(std::error_code{}, std::size_t{}));
  struct counted_sender : immediate {
    unsigned& copies;
    explicit counted_sender(unsigned& count)
        : immediate(std::make_error_code(std::errc::operation_canceled),
                    std::size_t{}),
          copies(count) {}
    counted_sender(const counted_sender& other)
        : immediate(other), copies(other.copies) {
      ++copies;
    }
  };
  struct scheduler {
    const counted_sender& child;
    const counted_sender& async_send_to(bnio::async_io::datagram_socket_view,
                                        bnio::const_buffer,
                                        const bnio::ip::endpoint& destination,
                                        int flags) noexcept {
      EXPECT_EQ(destination.port(), 8123);
      EXPECT_EQ(flags, 42);
      return child;
    }
  };
  unsigned copies = 0;
  counted_sender child(copies);
  bnio::udp::socket socket;
  auto endpoint = bnio::ip::endpoint::loopback_v4(8123);
  std::array<char, 1> bytes{};
  auto sender = socket.async_send_to(scheduler{child}, bytes, endpoint, 42);
  endpoint.reset();
  unsigned calls = 0;
  auto op = bexec::connect(std::move(sender), cancelled_socket_result{calls});
  bexec::start(op);
  EXPECT_EQ(calls, 1u);
  EXPECT_EQ(copies, 0u);
}

TEST(IoContextSchedulerTest, external_socket_factory_can_throw_during_connect) {
  struct throwing_scheduler {
    unsigned& calls;
    auto async_read(bnio::async_io::stream_socket_view,
                    bnio::mutable_buffer bytes, int flags) {
      ++calls;
      EXPECT_EQ(flags, MSG_PEEK);
      if (bytes.size()) throw std::runtime_error("read");
      return bexec::just(std::error_code{}, std::size_t{});
    }
  };
  bnio::tcp::socket socket;
  unsigned calls = 0;
  std::string bytes("a");
  auto sender = socket.async_read(throwing_scheduler{calls},
                                  bnio::dynamic_buffer(bytes), MSG_PEEK);
  EXPECT_EQ(calls, 0u);
  static_assert(!noexcept(
      bexec::connect(std::move(sender), cancelled_socket_result{calls})));
  EXPECT_THROW(
      (void)bexec::connect(std::move(sender), cancelled_socket_result{calls}),
      std::runtime_error);
  EXPECT_EQ(calls, 1u);
  EXPECT_EQ(bytes, "a");
}

TEST(IoContextSchedulerTest, deferred_scope_join_observes_scheduler_shutdown) {
  struct result : scheduled_result {
    void set_value() noexcept { ADD_FAILURE() << "shutdown was ignored"; }
  };
  bnio::io_context caller;
  bexec::simple_counting_scope scope;
  using errors =
      bexec::error_types_of_t<decltype(scope.join()),
                              decltype(std::declval<result>().get_env())>;
  static_assert(
      std::same_as<errors, std::variant<std::exception_ptr, std::error_code>>);
  auto active = scope.get_token().try_associate();
  int deliveries = 0;
  std::error_code error;
  auto op = bexec::connect(scope.join(), result{{caller, deliveries, error}});
  bexec::start(op);
  caller.stop();
  EXPECT_EQ(deliveries, 0);
  active = {};
  EXPECT_EQ(deliveries, 1);
  EXPECT_EQ(error, std::errc::operation_canceled);
}

TEST(IoContextSchedulerTest, bexec_wait_recovers_a_rejected_scheduling_step) {
  bnio::io_context target;
  target.stop();
  auto work = bexec::starts_on(target.get_post_scheduler(), bexec::just(42)) |
              bexec::upon_error([](auto error) noexcept {
                if constexpr (std::same_as<decltype(error), std::error_code>) {
                  if (error == std::errc::operation_canceled) return 7;
                }
                return -1;
              });
  auto result = bexec::this_thread::sync_wait(
      bexec::when_all(std::move(work), bexec::just(3)));
  ASSERT_TRUE(result);
  EXPECT_EQ(*result, std::make_tuple(7, 3));
}

TEST(IoContextSchedulerTest, bexec_on_returns_through_the_callers_queue) {
  bnio::io_context target, caller;
  if (!context_available(target) || !context_available(caller)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }
  int deliveries = 0;
  std::error_code error;
  auto work = bexec::on(target.get_defer_scheduler(),
                        bexec::just() | bexec::then([&]() noexcept {
                          EXPECT_TRUE(target.is_in_context());
                          target.stop();
                          return 42;
                        }));
  auto op = bexec::connect(std::move(work),
                           scheduled_result{caller, deliveries, error});
  bexec::start(op);
  EXPECT_FALSE(target.run());
  EXPECT_EQ(deliveries, 0);
  EXPECT_FALSE(caller.run());
  EXPECT_EQ(deliveries, 1);
  EXPECT_FALSE(error);
}

TEST(IoContextSchedulerTest, bexec_starts_on_does_not_run_after_context_stop) {
  bnio::io_context target, caller;
  target.stop();
  int deliveries = 0;
  std::error_code error;
  bool ran = false;
  auto work = bexec::starts_on(target.get_dispatch_scheduler(),
                               bexec::just() | bexec::then([&]() noexcept {
                                 ran = true;
                                 return 42;
                               }));
  auto op = bexec::connect(std::move(work),
                           scheduled_result{caller, deliveries, error});
  bexec::start(op);
  EXPECT_FALSE(ran);
  EXPECT_EQ(deliveries, 1);
  EXPECT_EQ(error, std::errc::operation_canceled);
}

TEST(IoContextSchedulerTest, bexec_on_propagates_return_context_failure) {
  bnio::io_context caller;
  caller.stop();
  bexec::run_loop target;
  int deliveries = 0;
  std::error_code error;
  auto op = bexec::connect(bexec::on(target.get_scheduler(), bexec::just(42)),
                           scheduled_result{caller, deliveries, error});
  bexec::start(op);
  target.finish();
  target.run();
  EXPECT_EQ(deliveries, 1);
  EXPECT_EQ(error, std::errc::operation_canceled);
}

TEST(IoContextSchedulerTest,
     dispatch_scheduler_schedule_posts_outside_context) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  auto scheduler = context.get_dispatch_scheduler();
  auto state = std::make_shared<schedule_state>();
  state->order.reserve(1);

  schedule_receiver receiver;
  receiver.state = state;
  receiver.context = &context;
  receiver.value = 7;

  auto operation =
      bexec::connect(bexec::schedule(scheduler), std::move(receiver));
  bexec::start(operation);

  EXPECT_EQ(state->signal, signal_kind::none);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->order.size(), 1);
  EXPECT_EQ(state->order[0], 7);
}

TEST(IoContextSchedulerTest,
     dispatch_scheduler_schedule_runs_inline_in_context) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  auto state = std::make_shared<schedule_state>();
  state->order.reserve(1);

  auto operation =
      bexec::connect(bexec::schedule(context.get_post_scheduler()),
                     dispatch_inline_outer_receiver{state, &context});
  bexec::start(operation);
  context.run();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_TRUE(state->completed_during_start);
  EXPECT_EQ(state->order.size(), 1);
  EXPECT_EQ(state->order[0], 42);
}

TEST(IoContextSchedulerTest, scheduler_schedule_pre_stopped_token_stops) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  bexec::inplace_stop_source source;
  EXPECT_TRUE(source.request_stop());

  auto state = std::make_shared<schedule_state>();
  stopped_schedule_receiver receiver;
  receiver.state = state;
  receiver.context = &context;
  receiver.env = stop_env{source.get_token()};

  auto operation = bexec::connect(bexec::schedule(context.get_post_scheduler()),
                                  std::move(receiver));
  bexec::start(operation);
  context.run();

  // Contract: a stop token already canceled at start() is observed by the
  // schedule operation and completes via set_stopped.
  EXPECT_EQ(state->signal, signal_kind::stopped);
}

TEST(IoContextSchedulerTest, default_context_runs_on_a_different_thread) {
  bnio::io_context context;
  if (!context_available(context)) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  auto state = std::make_shared<schedule_state>();
  schedule_receiver receiver;
  receiver.state = state;
  receiver.context = &context;
  receiver.value = 99;

  auto operation = bexec::connect(bexec::schedule(context.get_post_scheduler()),
                                  std::move(receiver));
  bexec::start(operation);

  std::thread runner([&context] { context.run(); });
  runner.join();

  EXPECT_EQ(state->signal, signal_kind::value);
  EXPECT_EQ(state->order.size(), 1);
  EXPECT_EQ(state->order[0], 99);
}

void check_cpu_chain(bool periodic) {
  struct marker {
    int& turns;
    int& observed;
    void set_value(std::error_code ec, unsigned mask = POLLIN) noexcept {
      observed = !ec && (mask & POLLIN) ? turns : -2;
    }
    void set_stopped() noexcept { ADD_FAILURE(); }
  };
  struct end {
    bnio::io_context& ctx;
    void set_value(std::error_code) noexcept { ctx.stop(); }
    void set_error(std::exception_ptr) noexcept {
      ctx.stop();
      ADD_FAILURE();
    }
    void set_stopped() noexcept {
      ctx.stop();
      ADD_FAILURE();
    }
  };
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ASSERT_EQ(::write(fds[1], "x", 1), 1);
  bnio::io_context_options options;
  options.enable_immediate_io = false;
  constexpr unsigned interval = 8;
  if (periodic) options.platform.cpu_batch_interval = interval;
  bnio::io_context ctx(options);
  auto post = ctx.get_post_scheduler();
  int turns = 0, shared = -1, timer = -1, readable = -1;
  constexpr int limit = 10000;
  bnio::steady_timer due(ctx);
  auto wait = due.async_wait().connect(marker{turns, timer});
  auto deferred =
      ctx.get_defer_scheduler().schedule().connect(marker{turns, shared});
  auto poll = bnio::async_poll(post, bnio::async_io::descriptor_view(fds[0]),
                               unsigned(POLLIN))
                  .connect(marker{turns, readable});
  auto chain = bexec::connect(
      bexec::repeat_until([&] { return post.schedule(); },
                          [&] {
                            if (++turns == 1) deferred.start();
                            return turns == limit ||
                                   (shared >= 0 && timer >= 0 && readable >= 0);
                          }),
      end{ctx});
  wait.start();
  poll.start();
  bexec::start(chain);
  EXPECT_FALSE(ctx.run());
  ctx.stop();
  ::close(fds[0]);
  ::close(fds[1]);
  if (!periodic) {
    EXPECT_EQ(turns, limit);
    EXPECT_EQ(shared, -2);
    EXPECT_EQ(timer, limit);
    EXPECT_EQ(readable, -2);
    return;
  }
  // The chain starts in the shared queue, then posts locally. The first
  // callback defers the marker until the first periodic shared fetch.
  EXPECT_EQ(shared, static_cast<int>(interval));
  EXPECT_GE(timer, 0);
  EXPECT_GE(readable, 0);
  EXPECT_LT(turns, limit);
}

TEST(IoContextSchedulerTest, periodic_checks_progress_during_cpu_chain) {
  check_cpu_chain(true);
}

TEST(IoContextSchedulerTest, default_keeps_cpu_priority) {
  check_cpu_chain(false);
}

}  // namespace
