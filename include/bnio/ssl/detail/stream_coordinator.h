/**
 * @file stream_coordinator.h
 * @brief Lock-free event-word coordinator for full-duplex SSL stream BIOs.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_STREAM_COORDINATOR_H_
#define BNIO_SSL_DETAIL_STREAM_COORDINATOR_H_

#include <bnio/ssl/base/errors.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>

#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

enum class op_wait : std::uint8_t {
  none,
  need_step,
  wait_rx,
  wait_tx_space,
  wait_tx_flush,
  done,
};

struct slot_node;

struct slot_ops {
  void (*step_ssl)(slot_node*) noexcept;
  void (*start_rx)(slot_node*, void* data, std::size_t size) noexcept;
  void (*start_tx)(slot_node*, const void* data, std::size_t size) noexcept;
  void (*deliver)(slot_node*) noexcept;
};

struct slot_node {
  const slot_ops* ops = nullptr;
  bool is_read = false;
  bool is_shutdown = false;
  op_wait wait = op_wait::none;
  std::uint64_t tx_target = 0;
  std::uint64_t seen_rx_epoch = 0;
  std::error_code ec{};
  bool stopped = false;
};

/**
 * Coordinates at most one active read and one active write/shutdown on an
 * ssl::stream using a single atomic event word and disjoint payload slots.
 *
 * Uses no mutex, wait queue, or spin-wait. Only the thread holding k_running
 * accesses OpenSSL, the BIO pair, and the non-atomic coordinator state.
 * Completed operations are detached into stack locals and delivered strictly
 * after releasing k_running.
 */
class stream_coordinator {
 public:
  stream_coordinator() noexcept = default;
  ~stream_coordinator() noexcept = default;

  stream_coordinator(const stream_coordinator&) = delete;
  stream_coordinator& operator=(const stream_coordinator&) = delete;

  stream_coordinator(stream_coordinator&& other) noexcept
      : ssl_(std::exchange(other.ssl_, nullptr)),
        read_bio_(std::exchange(other.read_bio_, nullptr)),
        write_bio_(std::exchange(other.write_bio_, nullptr)),
        tx_sent_(std::exchange(other.tx_sent_, 0)),
        rx_epoch_(std::exchange(other.rx_epoch_, 0)) {
    other.reset_state();
  }

  stream_coordinator& operator=(stream_coordinator&& other) noexcept {
    if (this != &other) {
      ssl_ = std::exchange(other.ssl_, nullptr);
      read_bio_ = std::exchange(other.read_bio_, nullptr);
      write_bio_ = std::exchange(other.write_bio_, nullptr);
      tx_sent_ = std::exchange(other.tx_sent_, 0);
      rx_epoch_ = std::exchange(other.rx_epoch_, 0);
      reset_state();
      other.reset_state();
    }
    return *this;
  }

  void attach(SSL* ssl, BIO* read_bio, BIO* write_bio) noexcept {
    ssl_ = ssl;
    read_bio_ = read_bio;
    write_bio_ = write_bio;
    tx_sent_ = 0;
    rx_epoch_ = 0;
    reset_state();
  }

  void detach() noexcept {
    ssl_ = nullptr;
    read_bio_ = nullptr;
    write_bio_ = nullptr;
    tx_sent_ = 0;
    rx_epoch_ = 0;
    reset_state();
  }

  [[nodiscard]] SSL* ssl() const noexcept { return ssl_; }
  [[nodiscard]] BIO* read_bio() const noexcept { return read_bio_; }
  [[nodiscard]] BIO* write_bio() const noexcept { return write_bio_; }
  [[nodiscard]] std::uint64_t tx_sent() const noexcept { return tx_sent_; }

  [[nodiscard]] std::uint64_t tx_queued() const noexcept {
    if (write_bio_ == nullptr) return tx_sent_;
    return tx_sent_ + static_cast<std::uint64_t>(BIO_ctrl_pending(write_bio_));
  }

  void record_tx_target(slot_node& node, std::uint64_t before) const noexcept {
    const std::uint64_t after = tx_queued();
    if (after > before && after > node.tx_target) {
      node.tx_target = after;
    }
  }

  void submit_read(slot_node* op) noexcept {
    pending_read_ = op;
    publish(k_read_start);
  }

  void submit_write(slot_node* op) noexcept {
    pending_write_ = op;
    publish(k_write_start);
  }

  void on_rx_complete(std::error_code ec, std::size_t bytes,
                      bool stopped) noexcept {
    rx_result_ = transport_result{ec, bytes, stopped};
    publish(k_rx_done);
  }

  void on_tx_complete(std::error_code ec, std::size_t bytes,
                      bool stopped) noexcept {
    tx_result_ = transport_result{ec, bytes, stopped};
    publish(k_tx_done);
  }

  // Must be called only while k_running is held (inside start_rx / start_tx).
  void publish_local_rx_error(std::error_code ec) noexcept {
    on_rx_complete(ec, 0, false);
  }

  void publish_local_tx_error(std::error_code ec) noexcept {
    on_tx_complete(ec, 0, false);
  }

 private:
  struct transport_result {
    std::error_code ec{};
    std::size_t bytes = 0;
    bool stopped = false;
  };

  static constexpr std::uint32_t k_running = 1u << 0;
  static constexpr std::uint32_t k_read_start = 1u << 1;
  static constexpr std::uint32_t k_write_start = 1u << 2;
  static constexpr std::uint32_t k_rx_done = 1u << 3;
  static constexpr std::uint32_t k_tx_done = 1u << 4;

  void reset_state() noexcept {
    active_read_ = nullptr;
    active_write_ = nullptr;
    rx_owner_ = nullptr;
    rx_offered_ = 0;
    tx_owner_ = nullptr;
    tx_offered_ = 0;
    pending_read_ = nullptr;
    pending_write_ = nullptr;
    rx_result_ = {};
    tx_result_ = {};
    event_word_.store(0u, std::memory_order_relaxed);
  }

  void publish(std::uint32_t bit) noexcept {
    const std::uint32_t prev =
        event_word_.fetch_or(bit | k_running, std::memory_order_acq_rel);
    if ((prev & k_running) == 0u) {
      drive_loop();
    }
  }

  [[nodiscard]] bool needs_tx(const slot_node* op) const noexcept {
    if (op == nullptr || op->wait == op_wait::done) return false;
    return op->wait == op_wait::wait_tx_space ||
           op->wait == op_wait::wait_tx_flush || op->tx_target > tx_sent_;
  }

  [[nodiscard]] static bool needs_rx(const slot_node* op) noexcept {
    return op != nullptr && op->wait == op_wait::wait_rx;
  }

  [[nodiscard]] bool can_start_rx(const slot_node* op) const noexcept {
    return op != nullptr && op->wait == op_wait::wait_rx &&
           op->tx_target <= tx_sent_;
  }

  [[nodiscard]] slot_node* pick_rx_owner() const noexcept {
    if (can_start_rx(active_read_)) return active_read_;
    if (can_start_rx(active_write_)) return active_write_;
    return nullptr;
  }

  [[nodiscard]] slot_node* pick_tx_owner() const noexcept {
    if (needs_tx(active_write_)) return active_write_;
    if (needs_tx(active_read_)) return active_read_;
    return nullptr;
  }

  static void fail_if_wait_rx(slot_node* op, std::error_code ec) noexcept {
    if (needs_rx(op)) {
      op->ec = ec;
      op->wait = op_wait::done;
    }
  }

  void fail_if_needs_tx(slot_node* op, std::error_code ec) const noexcept {
    if (needs_tx(op)) {
      op->ec = ec;
      op->wait = op_wait::done;
    }
  }

  template <auto Advance>
  [[nodiscard]] static std::error_code advance_bio_checked(
      BIO* bio, std::size_t available, std::size_t transferred) noexcept {
    if (transferred > available) return base::make_no_ssl_error();
    const int n = static_cast<int>(transferred);
    char* data = nullptr;
    base::clear_errors();
    return Advance(bio, &data, n) == n ? base::empty_error_code
                                       : base::last_error();
  }

  void handle_rx_done(slot_node* owner, std::size_t offered,
                      const transport_result& res) noexcept {
    if (res.stopped) {
      if (owner != nullptr && owner->wait != op_wait::done) {
        owner->stopped = true;
        owner->wait = op_wait::done;
      }
      return;
    }
    if (res.ec) {
      fail_if_wait_rx(active_read_, res.ec);
      fail_if_wait_rx(active_write_, res.ec);
      return;
    }
    if (res.bytes == 0) {
      const auto eof_ec = std::make_error_code(std::errc::connection_reset);
      fail_if_wait_rx(active_read_, eof_ec);
      fail_if_wait_rx(active_write_, eof_ec);
      return;
    }
    const std::error_code bio_ec =
        advance_bio_checked<BIO_nwrite>(read_bio_, offered, res.bytes);
    if (bio_ec) {
      fail_if_wait_rx(active_read_, bio_ec);
      fail_if_wait_rx(active_write_, bio_ec);
      return;
    }
    ++rx_epoch_;
    if (can_start_rx(active_read_)) {
      active_read_->seen_rx_epoch = rx_epoch_;
      active_read_->wait = op_wait::need_step;
    }
    if (can_start_rx(active_write_)) {
      active_write_->seen_rx_epoch = rx_epoch_;
      active_write_->wait = op_wait::need_step;
    }
  }

  void handle_tx_done(slot_node* owner, std::size_t offered,
                      const transport_result& res) noexcept {
    if (res.stopped) {
      if (owner != nullptr && owner->wait != op_wait::done) {
        owner->stopped = true;
        owner->wait = op_wait::done;
      }
      return;
    }
    if (res.ec) {
      fail_if_needs_tx(active_read_, res.ec);
      fail_if_needs_tx(active_write_, res.ec);
      return;
    }
    if (res.bytes == 0) {
      const auto epipe = std::make_error_code(std::errc::broken_pipe);
      fail_if_needs_tx(active_read_, epipe);
      fail_if_needs_tx(active_write_, epipe);
      return;
    }
    const std::error_code bio_ec =
        advance_bio_checked<BIO_nread>(write_bio_, offered, res.bytes);
    if (bio_ec) {
      fail_if_needs_tx(active_read_, bio_ec);
      fail_if_needs_tx(active_write_, bio_ec);
      return;
    }
    tx_sent_ += res.bytes;
    update_after_tx_progress(active_write_);
    update_after_tx_progress(active_read_);
  }

  void update_after_tx_progress(slot_node* op) const noexcept {
    if (op == nullptr || op->wait == op_wait::done) return;
    if (op->wait == op_wait::wait_tx_space) {
      op->wait = op_wait::need_step;
    } else if (op->wait == op_wait::wait_tx_flush &&
               op->tx_target <= tx_sent_) {
      op->wait = op_wait::done;
    } else if (op->wait == op_wait::wait_rx && op->tx_target <= tx_sent_ &&
               op->seen_rx_epoch < rx_epoch_) {
      op->wait = op_wait::need_step;
    }
  }

  void install_slot(slot_node*& slot, slot_node* incoming) const noexcept {
    assert(slot == nullptr);
    incoming->wait = op_wait::need_step;
    incoming->tx_target = 0;
    incoming->seen_rx_epoch = rx_epoch_;
    incoming->ec = base::empty_error_code;
    incoming->stopped = false;
    slot = incoming;
  }

  void drive_loop() noexcept {
    slot_node* done_read = nullptr;
    slot_node* done_write = nullptr;

    for (;;) {
      const std::uint32_t events =
          event_word_.exchange(k_running, std::memory_order_acq_rel) &
          ~k_running;

      // 1. Copy out payloads for every published event bit.
      slot_node* new_read = nullptr;
      slot_node* new_write = nullptr;
      transport_result rx_res{};
      transport_result tx_res{};
      const bool has_rx_done = (events & k_rx_done) != 0u;
      const bool has_tx_done = (events & k_tx_done) != 0u;
      const bool has_read_start = (events & k_read_start) != 0u;
      const bool has_write_start = (events & k_write_start) != 0u;

      if (has_rx_done) rx_res = rx_result_;
      if (has_tx_done) tx_res = tx_result_;
      if (has_read_start) new_read = std::exchange(pending_read_, nullptr);
      if (has_write_start) new_write = std::exchange(pending_write_, nullptr);

      // 2. Process completions, then new submissions.
      if (has_rx_done) {
        slot_node* const owner = std::exchange(rx_owner_, nullptr);
        const std::size_t offered = std::exchange(rx_offered_, 0);
        handle_rx_done(owner, offered, rx_res);
      }
      if (has_tx_done) {
        slot_node* const owner = std::exchange(tx_owner_, nullptr);
        const std::size_t offered = std::exchange(tx_offered_, 0);
        handle_tx_done(owner, offered, tx_res);
      }
      if (new_read != nullptr) {
        install_slot(active_read_, new_read);
      }
      if (new_write != nullptr) {
        install_slot(active_write_, new_write);
      }

      // 3. Step SSL: non-shutdown write before read so partial SSL_write
      //    retries first; read before shutdown so SSL_read drains unread
      //    application data before SSL_shutdown inspects close_notify.
      if (active_write_ != nullptr && !active_write_->is_shutdown &&
          active_write_->wait == op_wait::need_step) {
        active_write_->seen_rx_epoch = rx_epoch_;
        active_write_->ops->step_ssl(active_write_);
      }
      if (active_read_ != nullptr && active_read_->wait == op_wait::need_step) {
        active_read_->seen_rx_epoch = rx_epoch_;
        active_read_->ops->step_ssl(active_read_);
      }
      if (active_write_ != nullptr && active_write_->is_shutdown &&
          active_write_->wait == op_wait::need_step) {
        active_write_->seen_rx_epoch = rx_epoch_;
        active_write_->ops->step_ssl(active_write_);
      }

      // 4. Select single in-flight RX and TX transport children.
      slot_node* rx_to_start = nullptr;
      void* rx_buf = nullptr;
      std::size_t rx_len = 0;
      if (rx_owner_ == nullptr &&
          (can_start_rx(active_read_) || can_start_rx(active_write_))) {
        char* data = nullptr;
        base::clear_errors();
        const int avail = BIO_nwrite0(read_bio_, &data);
        if (avail <= 0) {
          const std::error_code bio_ec = base::last_error();
          fail_if_wait_rx(active_read_, bio_ec);
          fail_if_wait_rx(active_write_, bio_ec);
        } else {
          rx_to_start = pick_rx_owner();
          rx_owner_ = rx_to_start;
          rx_offered_ = static_cast<std::size_t>(avail);
          rx_buf = data;
          rx_len = rx_offered_;
        }
      }

      slot_node* tx_to_start = nullptr;
      const void* tx_buf = nullptr;
      std::size_t tx_len = 0;
      if (tx_owner_ == nullptr &&
          (needs_tx(active_write_) || needs_tx(active_read_))) {
        char* data = nullptr;
        const int avail = BIO_nread0(write_bio_, &data);
        if (avail > 0) {
          tx_to_start = pick_tx_owner();
          tx_owner_ = tx_to_start;
          tx_offered_ = static_cast<std::size_t>(avail);
          tx_buf = data;
          tx_len = tx_offered_;
        }
      }

      // 5. Detach completed ops that no longer own an in-flight child.
      if (active_read_ != nullptr && active_read_->wait == op_wait::done &&
          rx_owner_ != active_read_ && tx_owner_ != active_read_) {
        assert(done_read == nullptr);
        done_read = std::exchange(active_read_, nullptr);
      }
      if (active_write_ != nullptr && active_write_->wait == op_wait::done &&
          rx_owner_ != active_write_ && tx_owner_ != active_write_) {
        assert(done_write == nullptr);
        done_write = std::exchange(active_write_, nullptr);
      }

      // 6. Start transport children with k_running still set so inline
      //    completions publish bits without recursing.
      if (rx_to_start != nullptr) {
        rx_to_start->ops->start_rx(rx_to_start, rx_buf, rx_len);
      }
      if (tx_to_start != nullptr) {
        tx_to_start->ops->start_tx(tx_to_start, tx_buf, tx_len);
      }

      // 7. Release k_running. On success, this is the final access to `this`.
      std::uint32_t expected = k_running;
      if (event_word_.compare_exchange_strong(expected, 0u,
                                              std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
        break;
      }
    }

    if (done_read != nullptr) {
      done_read->ops->deliver(done_read);
    }
    if (done_write != nullptr) {
      done_write->ops->deliver(done_write);
    }
  }

  SSL* ssl_ = nullptr;
  BIO* read_bio_ = nullptr;
  BIO* write_bio_ = nullptr;

  slot_node* active_read_ = nullptr;
  slot_node* active_write_ = nullptr;
  slot_node* rx_owner_ = nullptr;
  std::size_t rx_offered_ = 0;
  slot_node* tx_owner_ = nullptr;
  std::size_t tx_offered_ = 0;
  std::uint64_t tx_sent_ = 0;
  std::uint64_t rx_epoch_ = 0;

  // Disjoint payload slots, each guarded by its corresponding event bit.
  slot_node* pending_read_ = nullptr;
  slot_node* pending_write_ = nullptr;
  transport_result rx_result_{};
  transport_result tx_result_{};

  std::atomic<std::uint32_t> event_word_{0};
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_STREAM_COORDINATOR_H_
