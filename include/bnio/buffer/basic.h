/**
 * @file basic.h
 * @brief Non-owning mutable and constant buffer views.
 */

#pragma once
#ifndef BNIO_BUFFER_BASIC_H_
#define BNIO_BUFFER_BASIC_H_

#include <bnio/async_io/buffer_view.h>

#include <concepts>
#include <cstddef>
#include <ranges>
#include <type_traits>
#include <utility>

namespace bnio {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Storage>
using buffer_element_t =
    std::remove_pointer_t<decltype(std::declval<Storage&>().data())>;

// data() must cover size() consecutive elements in range order. Custom
// iterators need not advertise contiguous_iterator to make this guarantee.
template <class Storage>
concept buffer_container =
    std::ranges::random_access_range<Storage> && requires(Storage& storage) {
      { storage.size() } -> std::convertible_to<std::size_t>;
      requires std::is_pointer_v<decltype(storage.data())>;
      requires std::same_as<std::remove_cv_t<buffer_element_t<Storage>>,
                            std::ranges::range_value_t<Storage>>;
      requires(!std::is_volatile_v<buffer_element_t<Storage>>);
      requires std::is_trivially_copyable_v<buffer_element_t<Storage>>;
    };

}  // namespace detail
/** @endcond */

/**
 * Non-owning view over mutable contiguous bytes; copying or moving captures
 * only the pointer and size, and the caller owns the storage.
 */
class mutable_buffer {
 public:
  /**
   * Creates an empty mutable buffer view.
   */
  constexpr mutable_buffer() noexcept = default;

  /**
   * Creates a mutable buffer view over a contiguous byte range.
   */
  constexpr mutable_buffer(void* data, std::size_t size) noexcept
      : data_(data), size_(size) {}

  /**
   * Copies a mutable buffer view without taking ownership.
   */
  constexpr mutable_buffer(const mutable_buffer&) noexcept = default;

  /**
   * Copies a mutable buffer view without taking ownership.
   */
  constexpr mutable_buffer& operator=(const mutable_buffer&) noexcept = default;

  /**
   * Moves a mutable buffer view by copying the pointer and size.
   */
  constexpr mutable_buffer(mutable_buffer&&) noexcept = default;

  /**
   * Moves a mutable buffer view by copying the pointer and size.
   */
  constexpr mutable_buffer& operator=(mutable_buffer&&) noexcept = default;

  /**
   * Destroys the view without releasing storage.
   */
  ~mutable_buffer() noexcept = default;

  /**
   * Returns the first byte in the referenced range.
   */
  [[nodiscard]] constexpr void* data() const noexcept { return data_; }

  /**
   * Returns the number of bytes in the referenced range.
   */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

  /**
   * Converts this buffer to the async_io non-owning buffer view.
   */
  [[nodiscard]] constexpr async_io::buffer_view view() const noexcept {
    return {data_, size_};
  }

 private:
  void* data_ = nullptr;
  std::size_t size_ = 0;
};

/**
 * Non-owning view over immutable contiguous bytes; copying or moving captures
 * only the pointer and size, and the caller owns the storage.
 */
class const_buffer {
 public:
  /**
   * Creates an empty immutable buffer view.
   */
  constexpr const_buffer() noexcept = default;

  /**
   * Creates an immutable buffer view over a contiguous byte range.
   */
  constexpr const_buffer(const void* data, std::size_t size) noexcept
      : data_(data), size_(size) {}

  /**
   * Copies an immutable buffer view without taking ownership.
   */
  constexpr const_buffer(const const_buffer&) noexcept = default;

  /**
   * Copies an immutable buffer view without taking ownership.
   */
  constexpr const_buffer& operator=(const const_buffer&) noexcept = default;

  /**
   * Moves an immutable buffer view by copying the pointer and size.
   */
  constexpr const_buffer(const_buffer&&) noexcept = default;

  /**
   * Moves an immutable buffer view by copying the pointer and size.
   */
  constexpr const_buffer& operator=(const_buffer&&) noexcept = default;

  /**
   * Destroys the view without releasing storage.
   */
  ~const_buffer() noexcept = default;

  /**
   * Returns the first byte in the referenced range.
   */
  [[nodiscard]] constexpr const void* data() const noexcept { return data_; }

  /**
   * Returns the number of bytes in the referenced range.
   */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

 private:
  const void* data_ = nullptr;
  std::size_t size_ = 0;
};

/**
 * Creates a mutable buffer view from a pointer and byte count.
 */
[[nodiscard]] constexpr mutable_buffer buffer(void* data,
                                              std::size_t size) noexcept {
  return {data, size};
}

/**
 * Creates an immutable buffer view from a pointer and byte count.
 */
[[nodiscard]] constexpr const_buffer buffer(const void* data,
                                            std::size_t size) noexcept {
  return {data, size};
}

/**
 * Creates a mutable buffer view from an async_io buffer view.
 */
[[nodiscard]] constexpr mutable_buffer buffer(
    async_io::buffer_view view) noexcept {
  return {view.data, view.size};
}

/**
 * Borrows the bytes of contiguous, trivially copyable elements. The pointer
 * returned by data() determines writability, including for span and
 * string_view. An owning container must outlive the view and any asynchronous
 * operation.
 */
template <detail::buffer_container Storage>
  requires std::ranges::borrowed_range<Storage>
[[nodiscard]] constexpr auto buffer(Storage&& storage) noexcept(
    noexcept(storage.data()) &&
    noexcept(static_cast<std::size_t>(storage.size()))) {
  using element = detail::buffer_element_t<Storage>;
  using view = std::conditional_t<std::is_const_v<element>, const_buffer,
                                  mutable_buffer>;
  return view{storage.data(),
              sizeof(element) * static_cast<std::size_t>(storage.size())};
}

}  // namespace bnio

#endif  // BNIO_BUFFER_BASIC_H_
