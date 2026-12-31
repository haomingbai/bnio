/**
 * @file io_uring_context.cpp
 * @brief io_uring_context lifecycle, queue initialization, and fallback logic.
 */

#include <bnio/async_io/linux/io_uring_context.h>
#include <bnio/base/linux/params.h>
#include <bnio/base/linux/setup_flags.h>

#include <atomic>
#include <cerrno>

#include "io_uring_context_internal.h"

namespace bnio::async_io::linux_native {

namespace {

void apply_sqpoll_params(unsigned flags,
                         const io_uring_context_options& options,
                         bnio::base::params& queue_params) noexcept {
  if ((flags & IORING_SETUP_SQPOLL) != 0) {
    queue_params.set_sq_thread_cpu(options.sqpoll_thread_cpu);
    queue_params.set_sq_thread_idle(options.sqpoll_idle_ms);
  }
}

unsigned prepare_queue_params(const io_uring_context_options& options,
                              bnio::base::params& queue_params) noexcept {
  unsigned flags = options.setup_flags;
  if ((flags & bnio::base::io_uring_setup_single_issuer) != 0) {
    flags |= bnio::base::io_uring_setup_r_disabled;
  }
  if (options.enable_sqpoll) {
    flags |= IORING_SETUP_SQPOLL;
  }
  apply_sqpoll_params(flags, options, queue_params);
  if ((flags & IORING_SETUP_SQPOLL) != 0) {
    // DEFER_TASKRUN, COOP_TASKRUN, and TASKRUN_FLAG are incompatible with
    // kernel SQ polling.
    flags &= ~(bnio::base::io_uring_setup_defer_taskrun |
               bnio::base::io_uring_setup_coop_taskrun |
               bnio::base::io_uring_setup_taskrun_flag);
  } else if (options.enable_defer_taskrun &&
             (flags & bnio::base::io_uring_setup_single_issuer) != 0 &&
             bnio::base::io_uring_setup_defer_taskrun != 0) {
    flags = (flags & ~bnio::base::io_uring_setup_coop_taskrun) |
            bnio::base::io_uring_setup_defer_taskrun |
            bnio::base::io_uring_setup_taskrun_flag;
  } else if ((flags & bnio::base::io_uring_setup_defer_taskrun) != 0) {
    // Explicit DEFER_TASKRUN must not be combined with COOP_TASKRUN.
    flags = (flags & ~bnio::base::io_uring_setup_coop_taskrun) |
            bnio::base::io_uring_setup_taskrun_flag;
  }
  return flags;
}

}  // namespace

thread_local io_uring_context* io_uring_context::current_context_ = nullptr;

io_uring_context::io_uring_context() noexcept = default;

io_uring_context::io_uring_context(
    const io_uring_context_options& options) noexcept
    : io_uring_context() {
  (void)queue_init(options);
}

io_uring_context::~io_uring_context() noexcept { queue_exit(); }

void io_uring_context::apply_context_options(
    const io_uring_context_options& options) noexcept {
  options_ = options;
  if (options_.cqe_batch_window == 0) {
    options_.cqe_batch_window = 1;
  }
}

int io_uring_context::queue_init(
    const io_uring_context_options& options) noexcept {
  if (run_state_.queue_initialized) {
    return -EALREADY;
  }
  run_state_.run_active.store(false, std::memory_order_release);
  run_state_.queue_initialized = true;
  enter_run_error_ = 0;
  loop_error_ = 0;
  nowait_skip_ = 0;
  deferred_io_yield_skips_ = 0;
  deferred_io_yielded_ = false;
  apply_context_options(options);
  poll_state_.eventfd_poll_pending = false;
  poll_state_.local_eventfd_poll_pending = false;
  (void)local_state_.wake_channel_.open();

  bnio::base::params queue_params;
  const unsigned flags = prepare_queue_params(options_, queue_params);
  const int result = init_ring_params(options_.entries, flags, queue_params);

  if (result >= 0) {
    kernel_features_ = queue_params.features();
    run_state_.ring_disabled =
        (queue_params.flags() & bnio::base::io_uring_setup_r_disabled) != 0;
  } else {
    kernel_features_ = 0;
    run_state_.ring_disabled = false;
  }

  if (result < 0) {
    run_state_.state.store(context_state::finished, std::memory_order_release);
    return result;
  }

  run_state_.state.store(context_state::running, std::memory_order_release);
  return 0;
}

int io_uring_context::init_ring_params(
    unsigned entries, unsigned flags,
    bnio::base::params& queue_params) noexcept {
  const auto retry_with_flags = [&](unsigned candidate) noexcept {
    queue_params.reset();
    queue_params.set_flags(candidate);
    apply_sqpoll_params(candidate, options_, queue_params);
    return ring_.queue_init_params(entries, queue_params);
  };

  queue_params.set_flags(flags);
  int result = ring_.queue_init_params(entries, queue_params);
  if (result >= 0) {
    return result;
  }

  // Stage 1 fallback: DEFER_TASKRUN -> COOP_TASKRUN (keeping issuer handoff).
  if (result == -EINVAL &&
      (flags & bnio::base::io_uring_setup_defer_taskrun) != 0) {
    flags = (flags & ~bnio::base::io_uring_setup_defer_taskrun) |
            bnio::base::io_uring_setup_coop_taskrun;
    result = retry_with_flags(flags);
    if (result >= 0) {
      return result;
    }
  }

  // Stage 2 fallback: strip optional taskrun/issuer flags; SQPOLL stays
  // requested and permission/resource failures propagate.
  if (result == -EINVAL && flags != 0) {
    flags &= ~(bnio::base::io_uring_setup_defer_taskrun |
               bnio::base::io_uring_setup_coop_taskrun |
               bnio::base::io_uring_setup_taskrun_flag |
               bnio::base::io_uring_setup_single_issuer |
               bnio::base::io_uring_setup_r_disabled);
    result = retry_with_flags(flags);
  }

  return result;
}

void io_uring_context::queue_exit() noexcept {
  // Closing an unbound ring owes no callbacks. A finished worker may
  // still owe the group a stop transition, but must leave peers' queues alone.
  if (global_state_ && run_state_.state.load(std::memory_order_acquire) !=
                           context_state::finished) {
    finish();
  } else {
    complete_pending_stop();
  }
  ring_.queue_exit();
  run_state_.state.store(context_state::finished, std::memory_order_release);

  poll_state_.eventfd_poll_pending = false;
  poll_state_.local_eventfd_poll_pending = false;
  local_state_.wake_channel_.close();
  run_state_.ring_disabled = false;
  run_state_.queue_initialized = false;
}

bool io_uring_context::is_open() const noexcept { return ring_.is_open(); }

void io_uring_context::set_global_state(
    io_uring_task_queue_state* state) noexcept {
  global_state_ = state;
}

}  // namespace bnio::async_io::linux_native
