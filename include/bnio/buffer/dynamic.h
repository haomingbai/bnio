/**
 * @file dynamic.h
 * @brief Dynamic buffers backed by caller-owned contiguous containers.
 */

#pragma once
#ifndef BNIO_BUFFER_DYNAMIC_H_
#define BNIO_BUFFER_DYNAMIC_H_

#include <bnio/buffer/basic.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace bnio {

namespace detail {

template <class Storage>
concept dynamic_buffer_container =
    buffer_container<Storage> && (!std::is_const_v<Storage>) &&
    (!std::is_reference_v<Storage>) &&
    (!std::is_const_v<buffer_element_t<Storage>>) &&
    (sizeof(buffer_element_t<Storage>) == 1) &&
    requires(Storage& storage, std::size_t n) {
      // A narrow resize parameter must not silently truncate the reservation.
      storage.resize({n});
    };

}  // namespace detail

/**
 * Borrows resizable byte storage. Copies share storage and copy the state
 * of the last reservation. Resize must preserve the prefix, leave storage
 * unchanged on failure and never throw when shrinking for an async commit.
 */
template <detail::dynamic_buffer_container Storage>
class basic_dynamic_buffer {
 public:
  /** Creates a non-owning adapter without resizing the container. */
  explicit basic_dynamic_buffer(Storage& storage) noexcept
      : storage_(std::addressof(storage)) {}

  /** Returns the current storage size, including any prepared region. */
  [[nodiscard]] std::size_t size() const
      noexcept(noexcept(static_cast<std::size_t>(storage_->size()))) {
    return static_cast<std::size_t>(storage_->size());
  }

  /** Returns a read-only view of the current storage. */
  [[nodiscard]] const_buffer data() const
      noexcept(noexcept(storage_->data()) && noexcept(size())) {
    return {storage_->data(), size()};
  }

  /** Appends a writable region. A failed resize keeps the last reservation. */
  [[nodiscard]] mutable_buffer prepare(std::size_t count) {
    const auto offset = size();
    if (count > std::numeric_limits<std::size_t>::max() - offset) {
      throw std::length_error("dynamic buffer size overflow");
    }
    storage_->resize(offset + count);
    prepared_size_ = count;
    auto* data = storage_->data();
    return {offset == 0 ? static_cast<void*>(data)
                        : static_cast<void*>(data + offset),
            count};
  }

  /** Keeps up to count bytes of the last region and releases its unused tail.
   */
  void commit(std::size_t count) {
    if (count < prepared_size_) {
      storage_->resize(size() - prepared_size_ + count);
    }
    prepared_size_ = 0;
  }

  /** Discards up to count leading bytes, preserving any remaining reservation.
   */
  void consume(std::size_t count) {
    const auto current = size();
    const auto remaining = current - std::min(current, count);
    if (remaining != 0) {
      auto* data = storage_->data();
      std::memmove(data, data + count, remaining);
    }
    storage_->resize(remaining);
    prepared_size_ = std::min(prepared_size_, remaining);
  }

 private:
  Storage* storage_;
  std::size_t prepared_size_ = 0;
};

/** Creates a dynamic buffer for a caller-owned resizable byte container. */
template <detail::dynamic_buffer_container Storage>
[[nodiscard]] basic_dynamic_buffer<Storage> dynamic_buffer(
    Storage& storage) noexcept {
  return basic_dynamic_buffer<Storage>(storage);
}

}  // namespace bnio

#endif  // BNIO_BUFFER_DYNAMIC_H_
