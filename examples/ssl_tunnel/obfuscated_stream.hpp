/**
 * @file obfuscated_stream.hpp
 * @brief Fixed-size cover frames for the nested TLS tunnel example.
 */

#pragma once
#ifndef BNIO_EXAMPLE_SSL_TUNNEL_OBFUSCATED_STREAM_H_
#define BNIO_EXAMPLE_SSL_TUNNEL_OBFUSCATED_STREAM_H_

#include <bnio/buffer.h>

#include <algorithm>
#include <array>
#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <system_error>
#include <type_traits>
#include <utility>

namespace ssl_tunnel {
/** @cond BNIO_DETAIL */
namespace detail {

inline constexpr std::size_t k_obfuscated_queue_capacity = 64 * 1024;
inline constexpr std::size_t k_cell_size = 256;
inline constexpr std::size_t k_cell_payload_size = k_cell_size - 2;

class byte_queue {
 public:
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] std::size_t remaining() const noexcept {
    return bytes_.size() - size_;
  }

  [[nodiscard]] bool append(const std::byte* source,
                            std::size_t size) noexcept {
    if (size > remaining()) return false;
    if (size == 0) return true;

    const std::size_t tail = (head_ + size_) % bytes_.size();
    const std::size_t first = std::min(size, bytes_.size() - tail);
    std::memcpy(bytes_.data() + tail, source, first);
    if (first < size) {
      std::memcpy(bytes_.data(), source + first, size - first);
    }
    size_ += size;
    return true;
  }

  [[nodiscard]] std::size_t take(std::byte* destination,
                                 std::size_t maximum) noexcept {
    const std::size_t size = std::min(maximum, size_);
    if (size == 0) return 0;

    const std::size_t first = std::min(size, bytes_.size() - head_);
    std::memcpy(destination, bytes_.data() + head_, first);
    if (first < size) {
      std::memcpy(destination + first, bytes_.data(), size - first);
    }
    head_ = (head_ + size) % bytes_.size();
    size_ -= size;
    return size;
  }

 private:
  std::array<std::byte, k_obfuscated_queue_capacity> bytes_{};
  std::size_t head_ = 0;
  std::size_t size_ = 0;
};

struct read_waiter {
  void* operation = nullptr;
  void (*complete)(void*) noexcept = nullptr;
};

struct obfuscated_stream_state {
  byte_queue send_queue;
  byte_queue receive_queue;
  read_waiter pending_read;
  std::error_code error;
  bool local_close = false;
  bool remote_close = false;
  bool close_sent = false;
  std::uint64_t sent_data = 0;
  std::uint64_t sent_padding = 0;
  std::uint64_t received_data = 0;
  std::uint64_t received_padding = 0;

  void clear_pending(void* operation) noexcept {
    if (pending_read.operation == operation) pending_read = {};
  }

  // Clears the waiter before invoking user code. Its receiver may destroy
  // the connected operation and every object that led to this completion.
  void notify_pending() noexcept {
    const read_waiter waiter = std::exchange(pending_read, {});
    if (waiter.complete != nullptr) waiter.complete(waiter.operation);
  }

  [[nodiscard]] std::pair<std::error_code, std::size_t> read_into(
      bnio::mutable_buffer buffer) noexcept {
    if (buffer.size() != 0 && buffer.data() == nullptr) {
      return {std::make_error_code(std::errc::invalid_argument), 0};
    }
    const std::size_t count = receive_queue.take(
        static_cast<std::byte*>(buffer.data()), buffer.size());
    if (count != 0) return {{}, count};
    if (error) return {error, 0};
    return {std::make_error_code(std::errc::resource_unavailable_try_again), 0};
  }

  void fail(std::error_code failure) noexcept {
    if (!failure) failure = std::make_error_code(std::errc::operation_canceled);
    if (!error) error = failure;
    notify_pending();
  }

  [[nodiscard]] std::error_code accept_cell(std::span<const std::byte> cell,
                                            std::size_t frame_size,
                                            std::size_t payload_size) noexcept {
    if (error) return error;
    if (cell.size() != frame_size) {
      const auto failure = std::make_error_code(std::errc::protocol_error);
      fail(failure);
      return failure;
    }

    const auto kind = std::to_integer<unsigned int>(cell[0]);
    const auto length = std::to_integer<std::size_t>(cell[1]);
    if (kind == 2 && length == 0) {
      remote_close = true;
      return {};
    }
    if (kind == 0 && length == 0) {
      ++received_padding;
      return {};
    }
    if (kind != 1 || length == 0 || length > payload_size) {
      const auto failure = std::make_error_code(std::errc::protocol_error);
      fail(failure);
      return failure;
    }

    ++received_data;
    if (!receive_queue.append(cell.data() + 2, length)) {
      const auto failure = std::make_error_code(std::errc::no_buffer_space);
      fail(failure);
      return failure;
    }
    notify_pending();
    return {};
  }
};

template <class Receiver>
class obfuscated_write_operation {
 public:
  obfuscated_write_operation(
      std::shared_ptr<obfuscated_stream_state> state, bnio::const_buffer buffer,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : state_(std::move(state)),
        buffer_(buffer),
        receiver_(std::move(receiver)) {}

  obfuscated_write_operation(const obfuscated_write_operation&) = delete;
  obfuscated_write_operation& operator=(const obfuscated_write_operation&) =
      delete;

  void start() noexcept {
    std::error_code error;
    std::size_t count = 0;
    if (!state_) {
      error = std::make_error_code(std::errc::not_connected);
    } else if (state_->error) {
      error = state_->error;
    } else if (buffer_.size() != 0 && buffer_.data() == nullptr) {
      error = std::make_error_code(std::errc::invalid_argument);
    } else if (buffer_.size() != 0) {
      count = std::min(buffer_.size(), k_cell_payload_size);
      if (!state_->send_queue.append(
              static_cast<const std::byte*>(buffer_.data()), count)) {
        count = 0;
        error = std::make_error_code(std::errc::no_buffer_space);
      }
    }

    auto receiver = std::move(receiver_);
    bexec::set_value(std::move(receiver), error, count);
  }

 private:
  std::shared_ptr<obfuscated_stream_state> state_;
  bnio::const_buffer buffer_;
  Receiver receiver_;
};

template <class Receiver>
class obfuscated_read_operation {
 public:
  obfuscated_read_operation(
      std::shared_ptr<obfuscated_stream_state> state,
      bnio::mutable_buffer buffer,
      Receiver
          receiver) noexcept(std::is_nothrow_move_constructible_v<Receiver>)
      : state_(std::move(state)),
        buffer_(buffer),
        receiver_(std::move(receiver)) {}

  obfuscated_read_operation(const obfuscated_read_operation&) = delete;
  obfuscated_read_operation& operator=(const obfuscated_read_operation&) =
      delete;

  ~obfuscated_read_operation() noexcept {
    if (state_) state_->clear_pending(this);
  }

  void start() noexcept {
    if (!state_) {
      complete(std::make_error_code(std::errc::not_connected), 0);
      return;
    }
    if (buffer_.size() == 0) {
      complete({}, 0);
      return;
    }
    if (buffer_.data() == nullptr) {
      complete(std::make_error_code(std::errc::invalid_argument), 0);
      return;
    }
    if (state_->receive_queue.size() != 0 || state_->error) {
      complete_from_state();
      return;
    }
    if (state_->pending_read.operation != nullptr) {
      complete(std::make_error_code(std::errc::operation_in_progress), 0);
      return;
    }

    state_->pending_read = {this, &complete_pending};
  }

 private:
  static void complete_pending(void* operation) noexcept {
    static_cast<obfuscated_read_operation*>(operation)->complete_from_state();
  }

  void complete_from_state() noexcept {
    const auto [error, count] = state_->read_into(buffer_);
    complete(error, count);
  }

  void complete(std::error_code error, std::size_t count) noexcept {
    auto receiver = std::move(receiver_);
    bexec::set_value(std::move(receiver), error, count);
  }

  std::shared_ptr<obfuscated_stream_state> state_;
  bnio::mutable_buffer buffer_;
  Receiver receiver_;
};

class obfuscated_write_sender {
 public:
  using completion_signatures = bexec::completion_signatures<bexec::set_value_t(
      std::error_code, std::size_t)>;

  obfuscated_write_sender(std::shared_ptr<obfuscated_stream_state> state,
                          bnio::const_buffer buffer) noexcept
      : state_(std::move(state)), buffer_(buffer) {}

  template <class Receiver>
  auto connect(Receiver receiver) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return obfuscated_write_operation<std::remove_cvref_t<Receiver>>(
        state_, buffer_, std::move(receiver));
  }

 private:
  std::shared_ptr<obfuscated_stream_state> state_;
  bnio::const_buffer buffer_;
};

class obfuscated_read_sender {
 public:
  using completion_signatures = bexec::completion_signatures<bexec::set_value_t(
      std::error_code, std::size_t)>;

  obfuscated_read_sender(std::shared_ptr<obfuscated_stream_state> state,
                         bnio::mutable_buffer buffer) noexcept
      : state_(std::move(state)), buffer_(buffer) {}

  template <class Receiver>
  auto connect(Receiver receiver) const
      noexcept(std::is_nothrow_move_constructible_v<Receiver>) {
    return obfuscated_read_operation<std::remove_cvref_t<Receiver>>(
        state_, buffer_, std::move(receiver));
  }

 private:
  std::shared_ptr<obfuscated_stream_state> state_;
  bnio::mutable_buffer buffer_;
};

}  // namespace detail
/** @endcond */

/**
 * Stream adapter that carries inner TLS bytes in fixed-size cells. Each cell
 * contains a one-byte kind, a one-byte payload length, and up to 254 bytes.
 * Empty cells are cover traffic. Cell counters count frames, not payload bytes.
 * The adapter is designed for a single io_context driver thread.
 */
class obfuscated_stream {
 public:
  /** Number of bytes in an encoded cell. */
  static constexpr std::size_t frame_size = detail::k_cell_size;
  /** Maximum payload carried by one encoded cell. */
  static constexpr std::size_t frame_payload_size = detail::k_cell_payload_size;
  /** Storage type for one encoded cell. */
  using cell_type = std::array<std::byte, frame_size>;

  /** Creates an empty obfuscated transport state. */
  obfuscated_stream()
      : state_(std::make_shared<detail::obfuscated_stream_state>()) {}

  obfuscated_stream(const obfuscated_stream&) = delete;
  obfuscated_stream& operator=(const obfuscated_stream&) = delete;
  /** Moves the transport state. */
  obfuscated_stream(obfuscated_stream&&) noexcept = default;
  /** Moves the transport state. */
  obfuscated_stream& operator=(obfuscated_stream&&) noexcept = default;

  /** Returns this transport as the next TLS layer. */
  [[nodiscard]] obfuscated_stream& next_layer() noexcept { return *this; }
  /** Returns this transport as the next TLS layer. */
  [[nodiscard]] const obfuscated_stream& next_layer() const noexcept {
    return *this;
  }
  /** Returns this transport as the lowest TLS layer. */
  [[nodiscard]] obfuscated_stream& lowest_layer() noexcept { return *this; }
  /** Returns this transport as the lowest TLS layer. */
  [[nodiscard]] const obfuscated_stream& lowest_layer() const noexcept {
    return *this;
  }

  /** Sends payload through the cell encoder. */
  template <class Scheduler>
  [[nodiscard]] auto async_write_some(Scheduler&&, bnio::const_buffer buffer,
                                      int = 0) {
    return detail::obfuscated_write_sender(state_, buffer);
  }

  /** Receives decoded payload from the cell stream. */
  template <class Scheduler>
  [[nodiscard]] auto async_read_some(Scheduler&&, bnio::mutable_buffer buffer,
                                     int = 0) {
    return detail::obfuscated_read_sender(state_, buffer);
  }

  /** Creates a data, close or cover-traffic cell. */
  [[nodiscard]] cell_type make_cell() noexcept {
    cell_type cell{};
    if (!state_) return cell;
    if (state_->local_close) {
      cell[0] = std::byte{2};
      state_->close_sent = true;
      return cell;
    }
    if (state_->error || state_->send_queue.size() == 0) {
      ++state_->sent_padding;
      return cell;
    }

    cell[0] = std::byte{1};
    const std::size_t count =
        state_->send_queue.take(cell.data() + 2, frame_payload_size);
    cell[1] = static_cast<std::byte>(count);
    ++state_->sent_data;
    return cell;
  }

  /** Decodes one complete cell received from the outer TLS stream. */
  [[nodiscard]] std::error_code accept_cell(
      std::span<const std::byte> cell) noexcept {
    if (!state_) return std::make_error_code(std::errc::not_connected);
    return state_->accept_cell(cell, frame_size, frame_payload_size);
  }

  /** Stores a terminal transport error and wakes a pending read. */
  void fail(std::error_code error) noexcept {
    if (state_) state_->fail(error);
  }

  /** Requests a close cell on the next write. */
  void request_close() noexcept {
    if (state_) state_->local_close = true;
  }

  /** Returns whether both sides have exchanged a close cell. */
  [[nodiscard]] bool close_complete() const noexcept {
    return state_ && state_->close_sent && state_->remote_close;
  }

  /** Returns bytes waiting to be encoded. */
  [[nodiscard]] std::size_t pending_bytes() const noexcept {
    return state_ ? state_->send_queue.size() : 0;
  }

  /** Returns the count of data cells sent. */
  [[nodiscard]] std::uint64_t sent_data() const noexcept {
    return state_ ? state_->sent_data : 0;
  }
  /** Returns the count of empty cover-traffic cells sent. */
  [[nodiscard]] std::uint64_t sent_padding() const noexcept {
    return state_ ? state_->sent_padding : 0;
  }
  /** Returns the count of data cells received. */
  [[nodiscard]] std::uint64_t received_data() const noexcept {
    return state_ ? state_->received_data : 0;
  }
  /** Returns the count of empty cover-traffic cells received. */
  [[nodiscard]] std::uint64_t received_padding() const noexcept {
    return state_ ? state_->received_padding : 0;
  }

 private:
  std::shared_ptr<detail::obfuscated_stream_state> state_;
};

}  // namespace ssl_tunnel

#endif  // BNIO_EXAMPLE_SSL_TUNNEL_OBFUSCATED_STREAM_H_
