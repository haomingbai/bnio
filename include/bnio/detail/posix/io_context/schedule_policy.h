/**
 * @file schedule_policy.h
 * @brief Per-kind composition of the io_context publish primitives.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_SCHEDULE_POLICY_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_SCHEDULE_POLICY_H_

namespace bnio::detail {

// Only defer bypasses the worker-local queues. Dispatch decides whether
// to run a schedule() inline before reaching these publish primitives.
template <io_context::schedule_kind Kind>
struct schedule_policy {
  [[nodiscard]] static bool publish_io(
      io_context& context, io_context::operation_base& operation) noexcept {
    if constexpr (Kind == io_context::schedule_kind::defer)
      return context.publish_io_deferred(operation);
    return context.publish_io(operation);
  }

  [[nodiscard]] static bool publish_cpu(
      io_context& context, native_operation_base& operation) noexcept {
    if constexpr (Kind == io_context::schedule_kind::defer)
      return context.publish_cpu_deferred(operation);
    return context.publish_cpu(operation);
  }
};

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_SCHEDULE_POLICY_H_
