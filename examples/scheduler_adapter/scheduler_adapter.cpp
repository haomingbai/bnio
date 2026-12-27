// The application decides which schedule results allow the next step to run.
#include <bnio/io_context.h>

#include <bexec/counting_scope.hpp>
#include <bexec/just.hpp>
#include <bexec/on.hpp>
#include <bexec/receiver.hpp>
#if defined(__cpp_exceptions)
#include <bexec/sync_wait.hpp>
#endif
#include <bexec/then.hpp>
#include <cstdio>
#include <exception>
#include <system_error>
#include <type_traits>
#include <utility>

namespace {

// Both policies below are stateless. The base identifies the execution context.
template <class Base, class Policy>
struct scheduler_adapter {
  Base base;
  [[no_unique_address]] Policy policy;

  auto schedule() const noexcept(noexcept(base.schedule() | policy)) {
    return base.schedule() | policy;
  }
  bool operator==(const scheduler_adapter& other) const noexcept {
    return base == other.base;
  }
};

// Policy A wraps just the receiver. The original bnio operation stays in place.
template <class Receiver>
struct checked_receiver {
  Receiver out;

  auto get_env() const noexcept { return bexec::get_env(out); }
  void set_stopped() noexcept { bexec::set_stopped(std::move(out)); }
  void set_value(std::error_code ec) noexcept {
    if (ec) {
      bexec::set_error(std::move(out), std::move(ec));
    } else {
      bexec::set_value(std::move(out));
    }
  }
};

template <class Sender>
struct checked_sender {
  Sender source;
  using completion_signatures =
      bexec::completion_signatures<bexec::set_value_t(),
                                   bexec::set_error_t(std::error_code),
                                   bexec::set_stopped_t()>;

  template <class Receiver>
    requires bexec::receiver_of<Receiver, completion_signatures>
  auto connect(Receiver out) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return bexec::connect(source, checked_receiver{std::move(out)});
  }
};

struct as_error {};

template <bnio::io_context::schedule_kind Kind>
auto operator|(bnio::io_context::schedule_sender<Kind> source,
               as_error) noexcept {
  return checked_sender{source};
}

enum class outcome { pending, returned, canceled, unexpected };

// Both on and a deferred join obtain their return scheduler from get_env().
struct return_to {
  bnio::io_context& caller;
  outcome& result;

  auto get_env() const noexcept {
    return bexec::env_with_scheduler{
        scheduler_adapter{caller.get_post_scheduler(), as_error{}}};
  }
  void finish(outcome value) noexcept {
    result = value;
    caller.stop();
  }
  void set_value() noexcept {
    finish(caller.is_in_context() ? outcome::returned : outcome::unexpected);
  }
  void set_error(std::error_code ec) noexcept {
    finish(ec == std::errc::operation_canceled ? outcome::canceled
                                               : outcome::unexpected);
  }
  void set_error(std::exception_ptr) noexcept { finish(outcome::unexpected); }
  void set_stopped() noexcept { finish(outcome::unexpected); }
};

bool rejected_start() {
  bnio::io_context target;
  target.stop();
  auto scheduler = scheduler_adapter{target.get_post_scheduler(), as_error{}};
  static_assert(bexec::scheduler<decltype(scheduler)>);
  bool ran = false;
  auto child = bexec::just() | bexec::then([&]() noexcept { ran = true; });
  auto work = bexec::starts_on(scheduler, std::move(child));
  outcome result = outcome::pending;
  auto op = bexec::connect(std::move(work), return_to{target, result});
  bexec::start(op);
  return !ran && result == outcome::canceled;
}

bool deferred_join() {
  bnio::io_context caller;
  bexec::simple_counting_scope scope;
  auto active = scope.get_token().try_associate();
  outcome result = outcome::pending;
  auto op = bexec::connect(scope.join(), return_to{caller, result});
  bexec::start(op);
  caller.stop();
  const bool waiting = result == outcome::pending;
  active = {};  // Releasing the last association schedules the join.
  return waiting && result == outcome::canceled;
}

#if defined(__cpp_exceptions)
// Drive the two queues in order on one thread. The child runs on the target
// even if the caller stops accepting work before the return step.
bool round_trip(bool stop_return) {
  bnio::io_context caller, target;
  auto scheduler = scheduler_adapter{target.get_defer_scheduler(), as_error{}};
  bool ran_on_target = false;
  auto child = bexec::then(bexec::just(), [&]() noexcept {
    ran_on_target = target.is_in_context();
    if (stop_return) caller.stop();
    target.stop();
  });
  outcome result = outcome::pending;
  auto op = bexec::connect(bexec::on(scheduler, std::move(child)),
                           return_to{caller, result});
  bexec::start(op);
  if (auto ec = target.run()) {
    std::fprintf(stderr, "target.run() failed (%s)\n", ec.message().c_str());
    target.stop();
    caller.stop();
    return false;
  }
  if (stop_return) return ran_on_target && result == outcome::canceled;
  if (result != outcome::pending) return false;
  if (auto ec = caller.run()) {
    std::fprintf(stderr, "caller.run() failed (%s)\n", ec.message().c_str());
    caller.stop();
    return false;
  }
  return ran_on_target && result == outcome::returned;
}

// Policy B lets then capture a system_error for sync_wait to rethrow.
bool throwing_start() {
  bnio::io_context target;
  target.stop();
  auto as_exception = bexec::then([](std::error_code ec) {
    if (ec) throw std::system_error(ec);
  });
  auto scheduler = scheduler_adapter{target.get_post_scheduler(), as_exception};
  bool ran = false;
  auto child = bexec::just() | bexec::then([&]() noexcept { ran = true; });
  try {
    (void)bexec::this_thread::sync_wait(
        bexec::starts_on(scheduler, std::move(child)));
  } catch (const std::system_error& error) {
    return !ran && error.code() == std::errc::operation_canceled;
  }
  return false;
}
#endif

}  // namespace

int main() {
  if (!rejected_start() || !deferred_join()) return 1;
  std::puts(
      "starts_on skipped the child. Deferred join reported "
      "operation_canceled.");
#if defined(__cpp_exceptions)
  if (!round_trip(false) || !round_trip(true)) return 2;
  std::puts("on returned to the caller. A stopped caller rejected the return.");
  if (!throwing_start()) return 3;
  std::puts("sync_wait rethrew system_error for the stopped target.");
#endif
}
