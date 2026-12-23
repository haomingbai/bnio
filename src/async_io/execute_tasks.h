#pragma once

#include <utility>

namespace bnio::async_io::detail {

// The caller owns the detached CPU batch. Save the successor and clear the
// link before execute() can destroy the operation or reuse its storage.
template <class Operation>
bool execute_tasks(Operation* tasks) noexcept {
  if (tasks == nullptr) return false;
  do {
    Operation* current = tasks;
    tasks = std::exchange(current->next, nullptr);
    current->execute();
  } while (tasks != nullptr);
  return true;
}

}  // namespace bnio::async_io::detail
