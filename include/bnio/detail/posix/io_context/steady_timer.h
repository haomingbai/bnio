/**
 * @file steady_timer.h
 * @brief steady_timer sender type.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_STEADY_TIMER_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_STEADY_TIMER_H_

#include <bnio/async_io/time.h>
#include <bnio/detail/posix/io_context/timer_types.h>
#include <bnio/export.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace bnio {

/**
 * io_context-bound steady-clock timer.
 *
 * Concurrent operations that mutate the same timer must be externally
 * serialized. Keep the timer alive through wait registration in start(),
 * serializing moves, reassignment and destruction with registration.
 * Once Phase 2 begins, construction saves the expiry without registering.
 */
class BNIO_EXPORT steady_timer {
 public:
  /**
   * Clock used to measure timer deadlines.
   */
  using clock = async_io::clock;

  /**
   * Duration type used by timer expiry APIs.
   */
  using duration = async_io::duration;

  /**
   * Time point type used by timer expiry APIs.
   */
  using time_point = async_io::time_point;

  /**
   * Creates a timer bound to a context with an immediate default expiry.
   */
  explicit steady_timer(io_context& context) noexcept;

  /**
   * Creates a timer bound to a context and absolute expiry time.
   */
  steady_timer(io_context& context, time_point expiry) noexcept;

  /**
   * Creates a timer bound to a context and relative expiry duration.
   */
  template <class Rep, class Period>
  steady_timer(io_context& context,
               std::chrono::duration<Rep, Period> expiry_after) noexcept
      : steady_timer(context, relative_deadline(expiry_after)) {}

  /**
   * Cancels pending waits and unregisters the timer from its context.
   */
  ~steady_timer() noexcept;

  /**
   * Copy construction is disabled because timer waits are context-registered.
   */
  steady_timer(const steady_timer&) = delete;

  /**
   * Copy assignment is disabled because timer waits are context-registered.
   */
  steady_timer& operator=(const steady_timer&) = delete;

  /**
   * Transfers a live registration and cancels pending source waits.
   * An unregistered source leaves the new timer detached at the epoch.
   */
  steady_timer(steady_timer&& other) noexcept;

  /**
   * Replaces the registration and cancels pending waits on both objects.
   * An unregistered source leaves this timer detached with its saved expiry.
   * Self-assignment has no effect.
   */
  steady_timer& operator=(steady_timer&& other) noexcept;

  /**
   * Returns the owning context.
   *
   * @pre has_context(), i.e. the timer is registered. The caller must
   * ensure registration remains valid while obtaining the reference.
   */
  [[nodiscard]] io_context& context() noexcept { return *timer_.owner(); }

  /**
   * Const overload of context(); the same precondition applies.
   */
  [[nodiscard]] const io_context& context() const noexcept {
    return *timer_.owner();
  }

  /**
   * Whether the timer is registered with a context. A moved-from timer, or
   * one unregistered by io_context::stop(), reports false; cancel(),
   * expiry(), expires_at(), and async_wait() remain safe meanwhile.
   */
  [[nodiscard]] bool has_context() const noexcept {
    return timer_.owner() != nullptr;
  }

  /**
   * Returns the current absolute expiry time.
   */
  [[nodiscard]] time_point expiry() const noexcept;

  /**
   * Sets the absolute expiry and stops pending waits.
   */
  [[nodiscard]] std::size_t expires_at(time_point expiry) noexcept;

  /**
   * Sets the relative expiry and stops pending waits.
   */
  template <class Rep, class Period>
  [[nodiscard]] std::size_t expires_after(
      std::chrono::duration<Rep, Period> expiry_after) noexcept {
    return expires_at(relative_deadline(expiry_after));
  }

  /**
   * Stops pending waits without changing the expiry time.
   */
  [[nodiscard]] std::size_t cancel() noexcept;

  /**
   * Creates a sender that completes when the timer expires or is stopped.
   */
  [[nodiscard]] auto async_wait();

 private:
  friend class io_context;
  friend class detail::timer_operation_base;
  template <class Receiver>
  friend class detail::timer_wait_operation;

  // Widen before scaling. Even a representable delay can overflow when
  // added to the clock reading. Preserve duration_cast's truncation.
  template <class Rep, class Period>
  static time_point relative_deadline(
      std::chrono::duration<Rep, Period> delay) noexcept {
    const auto now = clock::now();
#if defined(__SIZEOF_INT128__)
    using wide = std::conditional_t<std::is_integral_v<Rep> && sizeof(Rep) <= 8,
                                    __int128_t, long double>;
#else
    using wide = long double;
#endif
    using ticks = std::chrono::duration<wide, duration::period>;
    auto delta = std::chrono::duration_cast<ticks>(delay).count();
    if constexpr (std::is_floating_point_v<wide>) {
      if (std::isnan(delta)) return now;
      delta = std::trunc(delta);
    }
    const wide expiry =
        static_cast<wide>(now.time_since_epoch().count()) + delta;
    if (expiry >= static_cast<wide>(duration::max().count()))
      return time_point::max();
    if (expiry <= static_cast<wide>(duration::min().count()))
      return time_point::min();
    return time_point{duration{static_cast<duration::rep>(expiry)}};
  }

  /** Moves other's expiry here and re-registers with the same context;
   *  shared by move construction and move assignment. */
  void transfer_from(steady_timer& other) noexcept;

  detail::timer_slot timer_;
};

}  // namespace bnio

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_STEADY_TIMER_H_
