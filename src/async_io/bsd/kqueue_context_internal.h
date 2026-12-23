#pragma once
#ifndef BNIO_SRC_ASYNC_IO_BSD_KQUEUE_CONTEXT_INTERNAL_H_
#define BNIO_SRC_ASYNC_IO_BSD_KQUEUE_CONTEXT_INTERNAL_H_

#include <bnio/async_io/bsd/kqueue_context.h>

#include "../execute_tasks.h"

namespace bnio::async_io::bsd_native {

// A finite kevent timeout is relative. Reusing it after EINTR would add
// time already spent asleep. Let the run loop take a new timer snapshot.
[[nodiscard]] constexpr bool retry_interrupted_wait(const timespec* timeout,
                                                    bool finishing) noexcept {
  return timeout == nullptr && !finishing;
}

inline void kqueue_context::operation_queue::push(
    kqueue_operation_base& operation) noexcept {
  operation.next = head;
  head = &operation;
}

inline void kqueue_context::operation_queue::push(
    kqueue_operation_base* operations) noexcept {
  while (operations != nullptr) {
    kqueue_operation_base* operation = operations;
    operations = operations->next;
    operation->next = nullptr;
    push(*operation);
  }
}

inline kqueue_operation_base*
kqueue_context::operation_queue::pop_all() noexcept {
  kqueue_operation_base* operations = head;
  head = nullptr;
  return operations;
}

using async_io::detail::execute_tasks;

}  // namespace bnio::async_io::bsd_native

#endif  // BNIO_SRC_ASYNC_IO_BSD_KQUEUE_CONTEXT_INTERNAL_H_
