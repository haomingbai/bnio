#include <bnio/common/manual_storage.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace {

struct alignas(128) immovable {
  int value;
  int* destructions;
  void* owner = nullptr;
  void (*on_destroy)(void*) noexcept = nullptr;

  immovable(int value_in, int& destructions_in, void* owner_in = nullptr,
            void (*on_destroy_in)(void*) noexcept = nullptr) noexcept
      : value(value_in),
        destructions(&destructions_in),
        owner(owner_in),
        on_destroy(on_destroy_in) {}

  immovable(const immovable&) = delete;
  immovable& operator=(const immovable&) = delete;
  immovable(immovable&&) = delete;
  immovable& operator=(immovable&&) = delete;

  ~immovable() noexcept {
    ++*destructions;
    if (on_destroy != nullptr) on_destroy(owner);
  }
};

struct larger_immovable {
  int value;
  int* destructions;
  unsigned char padding[256]{};

  larger_immovable(int value_in, int& destructions_in) noexcept
      : value(value_in), destructions(&destructions_in) {}

  larger_immovable(const larger_immovable&) = delete;
  larger_immovable& operator=(const larger_immovable&) = delete;
  larger_immovable(larger_immovable&&) = delete;
  larger_immovable& operator=(larger_immovable&&) = delete;

  ~larger_immovable() noexcept { ++*destructions; }
};

using lifetime = bnio::detail::manual_lifetime<immovable>;
static_assert(!std::is_move_constructible_v<lifetime>);
static_assert(!std::is_copy_constructible_v<lifetime>);
static_assert(std::is_nothrow_destructible_v<lifetime>);
static_assert(noexcept(std::declval<lifetime&>().reset()));
static_assert(alignof(lifetime) >= alignof(immovable));
static_assert(sizeof(lifetime) >= sizeof(immovable));

void reset_lifetime(void* owner) noexcept {
  static_cast<lifetime*>(owner)->reset();
}

TEST(ManualLifetimeTest, stores_an_immovable_over_aligned_object_in_place) {
  int destructions = 0;
  lifetime slot;
  EXPECT_FALSE(slot.has_value());

  immovable& object =
      slot.emplace_from([&] { return immovable{17, destructions}; });
  EXPECT_EQ(object.value, 17);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&object) % alignof(immovable), 0u);
  EXPECT_EQ(slot->value, 17);
  EXPECT_TRUE(slot);

  slot.reset();
  EXPECT_FALSE(slot.has_value());
  EXPECT_EQ(destructions, 1);
  slot.reset();
  EXPECT_EQ(destructions, 1);
}

TEST(ManualLifetimeTest, replacement_destroys_the_old_object_first) {
  int destructions = 0;
  lifetime slot;
  slot.emplace_from([&] { return immovable{1, destructions}; });
  slot.emplace_from([&] {
    EXPECT_EQ(destructions, 1);
    return immovable{2, destructions};
  });
  EXPECT_EQ(destructions, 1);
  EXPECT_EQ((*slot).value, 2);
  slot.reset();
  EXPECT_EQ(destructions, 2);
}

TEST(ManualLifetimeTest, factory_failure_leaves_empty_storage) {
  int destructions = 0;
  lifetime slot;
  slot.emplace_from([&] { return immovable{1, destructions}; });

  EXPECT_THROW(slot.emplace_from([]() -> immovable {
    throw std::runtime_error("factory failed");
  }),
               std::runtime_error);
  EXPECT_FALSE(slot.has_value());
  EXPECT_EQ(destructions, 1);
}

TEST(ManualLifetimeTest, reset_is_safe_during_object_destruction) {
  int destructions = 0;
  lifetime slot;
  slot.emplace_from(
      [&] { return immovable{1, destructions, &slot, reset_lifetime}; });
  slot.reset();
  EXPECT_FALSE(slot.has_value());
  EXPECT_EQ(destructions, 1);
}

using variant = bnio::detail::manual_variant<immovable, larger_immovable>;
static_assert(!std::is_move_constructible_v<variant>);
static_assert(!std::is_copy_constructible_v<variant>);
static_assert(std::is_nothrow_destructible_v<variant>);
static_assert(noexcept(std::declval<variant&>().reset()));
static_assert(alignof(variant) >= alignof(immovable));
static_assert(sizeof(variant) >= sizeof(larger_immovable));

TEST(ManualVariantTest, changes_the_active_immovable_alternative_safely) {
  int small_destructions = 0;
  int large_destructions = 0;
  variant slot;
  auto& small = slot.emplace_from<immovable>(
      [&] { return immovable{3, small_destructions}; });
  EXPECT_EQ(small.value, 3);
  EXPECT_TRUE(slot.has_value());
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(&small) % alignof(immovable), 0u);

  auto& large = slot.emplace_from<larger_immovable>(
      [&] { return larger_immovable{4, large_destructions}; });
  EXPECT_EQ(large.value, 4);
  EXPECT_EQ(small_destructions, 1);
  EXPECT_TRUE(slot.has_value());

  slot.reset();
  EXPECT_FALSE(slot.has_value());
  EXPECT_EQ(large_destructions, 1);
}

TEST(ManualVariantTest, factory_failure_keeps_the_slot_empty) {
  int destructions = 0;
  variant slot;
  slot.emplace_from<immovable>([&] { return immovable{1, destructions}; });
  EXPECT_THROW(slot.emplace_from<larger_immovable>([]() -> larger_immovable {
    throw std::runtime_error("factory failed");
  }),
               std::runtime_error);
  EXPECT_FALSE(slot.has_value());
  EXPECT_EQ(destructions, 1);
}

TEST(ManualVariantTest, destruction_can_reset_the_same_slot_only_once) {
  int destructions = 0;
  {
    variant slot;
    slot.emplace_from<immovable>([&]() noexcept {
      return immovable{1, destructions, &slot, [](void* owner) noexcept {
                         static_cast<variant*>(owner)->reset();
                       }};
    });
  }
  EXPECT_EQ(destructions, 1);
}

}  // namespace
