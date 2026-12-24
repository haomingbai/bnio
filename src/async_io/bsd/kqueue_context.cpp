/**
 * @file kqueue_context.cpp
 * @brief kqueue_context lifecycle and queue initialization.
 */

#include <bnio/async_io/bsd/kqueue_context.h>

#include <cassert>
#include <cerrno>
#include <cstddef>
#include <limits>
#include <new>
#include <utility>

#include "kqueue_context_internal.h"

namespace bnio::async_io::bsd_native {

thread_local kqueue_context* kqueue_context::current_context_ = nullptr;

kqueue_context::kqueue_context() noexcept = default;

kqueue_context::kqueue_context(const kqueue_context_options& options) noexcept {
  (void)queue_init(options);
}

kqueue_context::~kqueue_context() noexcept { queue_exit(); }

void kqueue_context::apply_context_options(
    const kqueue_context_options& options) noexcept {
  options_ = options;
  if (options_.entries == 0) {
    options_.entries = 1;
  }
  if (options_.event_batch_window == 0) {
    options_.event_batch_window = 1;
  }
}

int kqueue_context::queue_init(const kqueue_context_options& options) noexcept {
  if (run_state_.queue_initialized) {
    return -EALREADY;
  }

  // kevent takes an int count. Reject an unrepresentable batch before
  // allocating and initializing its events, including on 32-bit systems.
  constexpr auto max_events =
      std::numeric_limits<std::ptrdiff_t>::max() / sizeof(bnio::base::event);
  if (!std::in_range<int>(options.event_batch_window) ||
      options.event_batch_window > max_events) {
    return -EINVAL;
  }

  apply_context_options(options);
  auto events = std::unique_ptr<bnio::base::event[]>(
      new (std::nothrow) bnio::base::event[options_.event_batch_window]);
  if (!events) {
    return -ENOMEM;
  }

  const int open_result = queue_.open();
  if (open_result < 0) {
    return open_result;
  }

  const int wake_result = local_state_.wake_channel_.open();
  if (wake_result < 0) {
    // Keep the context closed and retryable. No work belongs to us yet.
    queue_.close();
    return wake_result;
  }

  (void)local_state_.pop_cpu_all();
  scheduling_state_.next_registration_sequence = 0;
  event_buffer_ = std::move(events);
  run_state_.run_active.store(false, std::memory_order_release);
  run_state_.waiting.store(false, std::memory_order_release);
  enter_run_error_ = 0;
  loop_error_ = 0;
  run_state_.queue_initialized = true;
  run_state_.state.store(context_state::running, std::memory_order_release);
  return 0;
}

void kqueue_context::queue_exit() noexcept {
  // Stage aborted timers before draining, even if run() was never called.
  // The binding survives queue_exit(). The destructor checks it again
  // unless the owner explicitly unbinds after teardown.
  complete_pending_stop();

  // Only an unclean teardown (never run, fatal error, forced close) still owes
  // terminal calls; a finished context must not touch sibling workers' queues.
  if (run_state_.state.load(std::memory_order_acquire) !=
      context_state::finished) {
    // Mark finishing (not finished) so delivery sees a coherent state; I/O
    // published from set_stopped() is aborted and delivered below.
    run_state_.state.store(context_state::finishing, std::memory_order_release);
    abort_inflight_io();
    drain_local_cpu_tasks();
    while (consume_io_tasks()) {
      abort_inflight_io();
      drain_local_cpu_tasks();
    }
    run_state_.state.store(context_state::finished, std::memory_order_release);
  }

  scheduling_state_.next_registration_sequence = 0;

  local_state_.wake_channel_.close();
  event_buffer_.reset();
  queue_.close();
  run_state_.queue_initialized = false;
}

bool kqueue_context::is_open() const noexcept { return queue_.is_open(); }

void kqueue_context::set_global_state(kqueue_task_queue_state* state) noexcept {
  assert(!run_state_.run_active.load(std::memory_order_acquire));
  global_state_ = state;
}

void kqueue_context::assert_running() const noexcept {
#ifndef NDEBUG
  const context_state s = run_state_.state.load(std::memory_order_acquire);
  // The winning thread may legitimately observe finishing if stop() was
  // requested before run() on this native context (see io_context::run()).
  assert(s == context_state::running || s == context_state::finishing);
#endif
}

}  // namespace bnio::async_io::bsd_native
