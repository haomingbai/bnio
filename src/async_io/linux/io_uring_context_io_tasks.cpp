/**
 * @file io_uring_context_io_tasks.cpp
 * @brief I/O task submission: batch prepare, SQ-full retry slot, and error
 * handling.
 */

#include <bnio/async_io/linux/io_uring_context.h>
#include <bnio/base/linux/submission_queue_entry.h>

#include <cassert>
#include <cerrno>
#include <utility>

#include "../io_batch.h"
#include "io_uring_context_internal.h"

namespace bnio::async_io::linux_native {

namespace {

/**
 * @brief Whether a submit error is plausibly transient.
 *
 * True when @p error leaves the ring usable (EINTR/EAGAIN/EBUSY/ENOMEM);
 * other errors would busy-spin the run loop if retried.
 */
[[nodiscard]] bool is_transient_submit_error(int error) noexcept {
  switch (error) {
    case -EINTR:
    case -EAGAIN:
    case -EBUSY:
    case -ENOMEM:
      return true;
    default:
      return false;
  }
}

}  // namespace

bool io_uring_context::consume_io_tasks() noexcept {
  // A phase-1 request observed here must drive phase 2: a receiver that keeps
  // republishing ready I/O would otherwise never reach should_finish(), so
  // stopping would never be published and the loop would spin forever.
  complete_pending_stop();

  if (stop_requested() || global_state_->closing_requested()) {
    return drain_queued_io();
  }

  unsigned prepared = 0;
  io_uring_io_operation_base* remaining = nullptr;
  bool found_work = false;

  // Only a nonempty batch needs a new stop check. Short-circuit before
  // popping the next source, leaving its ownership unchanged.
  const auto prepare_and_continue = [&](auto* batch) noexcept {
    if (!batch) return true;
    found_work = true;
    remaining = prepare_io_batch(batch, prepared);
    if (remaining) return false;
    return async_io::detail::can_take_next_io_batch(stop_requested(),
                                                    *global_state_);
  };
  if (prepare_and_continue(std::exchange(pending_io_retry_, nullptr)) &&
      prepare_and_continue(local_state_.pop_io_all())) {
    bool yielded = false;
    const auto* skip_deferrer =
        deferred_io_yield_skips_ <
                async_io::detail::k_max_deferred_io_yield_skips
            ? &local_state_
            : nullptr;
    if (auto* shared =
            global_state_->pop_io_all_or_yield(skip_deferrer, yielded)) {
      if (skip_deferrer == nullptr) {
        global_state_->clear_last_io_deferrer(&local_state_);
      }
      deferred_io_yield_skips_ = 0;
      deferred_io_yielded_ = false;
      found_work = true;
      remaining = prepare_io_batch(shared, prepared);
    } else if (yielded) {
      ++deferred_io_yield_skips_;
      deferred_io_yielded_ = true;
    } else {
      deferred_io_yield_skips_ = 0;
      deferred_io_yielded_ = false;
    }
  }
  if (!found_work) {
    return false;
  }

  // Even when stop interrupted collection, resolve all SQEs we prepared.
  if (prepared != 0) {
    const int error = submit_prepared(prepared, /*retry=*/true);
    if (error < 0) {
      // liburing may already have published the tail. A later submit on this
      // ring could otherwise replay a request after its terminal delivery.
      run_state_.state.store(context_state::finishing,
                             std::memory_order_release);
      loop_error_ = error;
      retire_ring(prepared, error);
      // An unprepared request never participated in a transient failure.
      complete_io_list(remaining, is_transient_submit_error(error) ? 0 : error);
      return true;
    }
  }
  // SQ-full remainder (nullptr when fully consumed): retried first on
  // the next run-loop pass.
  pending_io_retry_ = remaining;
  return true;
}

io_uring_io_operation_base* io_uring_context::prepare_io_batch(
    io_uring_io_operation_base* operations, unsigned& prepared) noexcept {
  // Prepare into SQEs; on EAGAIN return the rest so the caller submits what
  // is prepared and stashes the remainder. Other prepare errors fail inline.
  while (operations != nullptr) {
    io_uring_io_operation_base* operation = operations;
    const int prepare_result = prepare_io(*operation);
    if (prepare_result == -EAGAIN) {
      // SQ full: return this operation and the rest for the retry slot
      // instead of retrying inline.
      return operations;
    }

    operations = static_cast<io_uring_io_operation_base*>(operation->next);
    operation->next = nullptr;
    if (prepare_result < 0) {
      operation->complete_submit_error(prepare_result);
      local_state_.push_cpu(*operation);
    } else {
      // Newest first: a short submit accepts the oldest SQEs, leaving
      // exactly the unconfirmed suffix at the head of this list.
      add_inflight(*operation);
      ++prepared;
    }
  }
  return nullptr;
}

int io_uring_context::submit_prepared(unsigned& pending, bool retry) noexcept {
  for (;;) {
    const int result = ring_.submit();
    if (result >= 0) {
      const auto accepted = static_cast<unsigned>(result);
      // SQPOLL consumes asynchronously. Its return count is only a hint.
      if (accepted >= pending || sqpoll_enabled()) {
        return 0;
      }
      if (accepted != 0) {
        pending -= accepted;
        retry = true;
        continue;
      }
    }
    // Retry the existing SQ once per stall. Preparing the operations
    // again would duplicate SQEs, and waiting could strand the suffix.
    const int error = result == 0 ? -EAGAIN : result;
    if (!retry || !is_transient_submit_error(error)) return error;
    retry = false;
  }
}

int io_uring_context::prepare_io(
    io_uring_io_operation_base& operation) noexcept {
  if (!ring_.is_open()) {
    return -EINVAL;
  }

  bnio::base::submission_queue_entry sqe = ring_.get_sqe();
  if (sqe.raw() == nullptr) {
    return -EAGAIN;
  }

  operation.prepare(sqe);
  sqe.set_data(static_cast<io_uring_operation_base*>(&operation));
  return 0;
}

int io_uring_context::enable_ring() noexcept {
  if (!ring_.is_open()) {
    return -EINVAL;
  }
  if (!run_state_.ring_disabled) {
    return 0;
  }

  const int result = ring_.enable();
  if (result >= 0) {
    run_state_.ring_disabled = false;
  }
  return result;
}

void io_uring_context::add_inflight(
    io_uring_io_operation_base& operation) noexcept {
  if (operation.io_prev != nullptr || inflight_io_head_ == &operation) {
    return;
  }
  operation.io_prev = nullptr;
  operation.io_next = inflight_io_head_;
  if (inflight_io_head_ != nullptr) {
    inflight_io_head_->io_prev = &operation;
  }
  inflight_io_head_ = &operation;
}

void io_uring_context::remove_inflight(
    io_uring_io_operation_base& operation) noexcept {
  if (operation.io_prev == nullptr && inflight_io_head_ != &operation) {
    return;
  }
  if (operation.io_prev != nullptr) {
    operation.io_prev->io_next = operation.io_next;
  } else {
    inflight_io_head_ = operation.io_next;
  }
  if (operation.io_next != nullptr) {
    operation.io_next->io_prev = operation.io_prev;
  }
  operation.io_next = nullptr;
  operation.io_prev = nullptr;
}

void io_uring_context::complete_unfinished_io(io_uring_io_operation_base& op,
                                              int error) noexcept {
  if (error) {
    op.complete_submit_error(error);
  } else {
    op.result = -ECANCELED;
    op.complete_submit_stopped();
  }
  local_state_.push_cpu(op);
}

bool io_uring_context::drain_queued_io() noexcept {
  auto* retry = std::exchange(pending_io_retry_, nullptr);
  complete_io_list(retry);
  auto* local = local_state_.pop_io_all();
  complete_io_list(local);
  auto* shared = global_state_->pop_io_all();
  complete_io_list(shared);
  return retry || local || shared;
}

void io_uring_context::complete_io_list(io_uring_io_operation_base* head,
                                        int error) noexcept {
  while (head != nullptr) {
    io_uring_io_operation_base* next =
        static_cast<io_uring_io_operation_base*>(head->next);
    head->next = nullptr;
    complete_unfinished_io(*head, error);
    head = next;
  }
}

}  // namespace bnio::async_io::linux_native
