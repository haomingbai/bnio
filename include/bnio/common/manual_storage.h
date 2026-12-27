/**
 * @file manual_storage.h
 * @brief Inline storage for non-movable operation states.
 */

#pragma once
#ifndef BNIO_COMMON_MANUAL_STORAGE_H_
#define BNIO_COMMON_MANUAL_STORAGE_H_

#include <algorithm>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

/**
 * Stores one object in aligned inline memory and controls its lifetime.
 *
 * The stored object can be immovable. emplace_from constructs directly from a
 * factory result, and reset destroys the active object at most once.
 */
template <class T>
class manual_lifetime {
 public:
  manual_lifetime() noexcept = default;
  manual_lifetime(const manual_lifetime&) = delete;
  manual_lifetime& operator=(const manual_lifetime&) = delete;
  manual_lifetime(manual_lifetime&&) = delete;
  manual_lifetime& operator=(manual_lifetime&&) = delete;

  ~manual_lifetime() noexcept { reset(); }

  [[nodiscard]] bool has_value() const noexcept { return engaged_; }
  explicit operator bool() const noexcept { return has_value(); }

  template <class Factory>
  T& emplace_from(Factory&& factory) noexcept(
      noexcept(T(std::forward<Factory>(factory)()))) {
    reset();
    T* const object = ::new (static_cast<void*>(storage_))
        T(std::forward<Factory>(factory)());
    engaged_ = true;
    return *std::launder(object);
  }

  void reset() noexcept {
    if (!engaged_) return;
    // A destructor that reenters reset() must see an empty slot.
    engaged_ = false;
    get()->~T();
  }

  T& operator*() noexcept { return *get(); }
  const T& operator*() const noexcept { return *get(); }
  T* operator->() noexcept { return get(); }
  const T* operator->() const noexcept { return get(); }

 private:
  [[nodiscard]] T* get() noexcept {
    return std::launder(reinterpret_cast<T*>(storage_));
  }
  [[nodiscard]] const T* get() const noexcept {
    return std::launder(reinterpret_cast<const T*>(storage_));
  }

  alignas(T) std::byte storage_[sizeof(T)];
  bool engaged_ = false;
};

/**
 * Stores one of several immovable alternatives in the same inline buffer.
 *
 * A typed destructor identifies the live alternative. A null destructor
 * marks empty storage, including when the new factory throws.
 */
template <class... Types>
class manual_variant {
  static_assert(sizeof...(Types) > 0);
  using destroy_function = void (*)(void*) noexcept;
  static constexpr std::size_t storage_size = std::max({sizeof(Types)...});
  static constexpr std::size_t storage_alignment =
      std::max({alignof(Types)...});

 public:
  manual_variant() noexcept = default;
  manual_variant(const manual_variant&) = delete;
  manual_variant& operator=(const manual_variant&) = delete;
  manual_variant(manual_variant&&) = delete;
  manual_variant& operator=(manual_variant&&) = delete;

  ~manual_variant() noexcept { reset(); }

  [[nodiscard]] bool has_value() const noexcept { return destroy_ != nullptr; }
  explicit operator bool() const noexcept { return has_value(); }

  template <class T, class Factory>
    requires(std::is_same_v<T, Types> || ...)
  T& emplace_from(Factory&& factory) noexcept(
      noexcept(T(std::forward<Factory>(factory)()))) {
    reset();
    auto* object = ::new (static_cast<void*>(storage_))
        T(std::forward<Factory>(factory)());
    // Publish only after construction. The child can be immovable.
    destroy_ = [](void* storage) noexcept {
      std::launder(static_cast<T*>(storage))->~T();
    };
    return *std::launder(object);
  }

  void reset() noexcept {
    if (auto destroy = std::exchange(destroy_, nullptr)) destroy(storage_);
  }

 private:
  alignas(storage_alignment) std::byte storage_[storage_size];
  destroy_function destroy_ = nullptr;
};

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_COMMON_MANUAL_STORAGE_H_
