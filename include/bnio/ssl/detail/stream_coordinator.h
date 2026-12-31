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

// BIO_nread0 and BIO_nwrite0 returned a positive int for the offered window.
// Check the count before narrowing or changing the BIO's cursor.
template <auto Advance>
[[nodiscard]] std::error_code advance_bio(BIO* bio, std::size_t available,
                                          std::size_t transferred,
                                          bool clear_queue = true) noexcept {
  if (transferred > available) return base::make_no_ssl_error();
  const int n = static_cast<int>(transferred);
  char* data = nullptr;
  if (clear_queue) base::clear_errors();
  return Advance(bio, &data, n) == n ? base::empty_error_code
                                     : base::last_error();
}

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

  void ensure_errors_cleared() noexcept {
    if (!err_cleared_) {
      base::clear_errors();
      err_cleared_ = true;
    }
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

  struct rx_launch {
    slot_node* op = nullptr;
    void* buf = nullptr;
    std::size_t len = 0;
  };

  struct tx_launch {
    slot_node* op = nullptr;
    const void* buf = nullptr;
    std::size_t len = 0;
  };

  static void mark_owner_stopped(slot_node* owner) noexcept {
    if (owner != nullptr && owner->wait != op_wait::done) {
      owner->stopped = true;
      owner->wait = op_wait::done;
    }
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

  void fail_rx_waiters(std::error_code ec) noexcept {
    fail_if_wait_rx(active_read_, ec);
    fail_if_wait_rx(active_write_, ec);
  }

  void fail_tx_waiters(std::error_code ec) const noexcept {
    fail_if_needs_tx(active_read_, ec);
    fail_if_needs_tx(active_write_, ec);
  }

  void wake_rx_if_ready(slot_node* op) const noexcept {
    if (can_start_rx(op)) {
      op->seen_rx_epoch = rx_epoch_;
      op->wait = op_wait::need_step;
    }
  }

  void handle_rx_done(slot_node* owner, std::size_t offered,
                      const transport_result& res) noexcept {
    if (res.stopped) {
      mark_owner_stopped(owner);
      return;
    }
    if (res.ec) {
      fail_rx_waiters(res.ec);
      return;
    }
    if (res.bytes == 0) {
      fail_rx_waiters(std::make_error_code(std::errc::connection_reset));
      return;
    }
    if (res.bytes <= offered) ensure_errors_cleared();
    if (const std::error_code bio_ec =
            advance_bio<BIO_nwrite>(read_bio_, offered, res.bytes, false)) {
      fail_rx_waiters(bio_ec);
      return;
    }
    ++rx_epoch_;
    wake_rx_if_ready(active_read_);
    wake_rx_if_ready(active_write_);
  }

  void handle_tx_done(slot_node* owner, std::size_t offered,
                      const transport_result& res) noexcept {
    if (res.stopped) {
      mark_owner_stopped(owner);
      return;
    }
    if (res.ec) {
      fail_tx_waiters(res.ec);
      return;
    }
    if (res.bytes == 0) {
      fail_tx_waiters(std::make_error_code(std::errc::broken_pipe));
      return;
    }
    if (res.bytes <= offered) ensure_errors_cleared();
    if (const std::error_code bio_ec =
            advance_bio<BIO_nread>(write_bio_, offered, res.bytes, false)) {
      fail_tx_waiters(bio_ec);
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

  void consume_events(std::uint32_t events) noexcept {
    const bool has_rx_done = (events & k_rx_done) != 0u;
    const bool has_tx_done = (events & k_tx_done) != 0u;
    const bool has_read_start = (events & k_read_start) != 0u;
    const bool has_write_start = (events & k_write_start) != 0u;

    const transport_result rx_res =
        has_rx_done ? rx_result_ : transport_result{};
    const transport_result tx_res =
        has_tx_done ? tx_result_ : transport_result{};
    slot_node* const new_read =
        has_read_start ? std::exchange(pending_read_, nullptr) : nullptr;
    slot_node* const new_write =
        has_write_start ? std::exchange(pending_write_, nullptr) : nullptr;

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
    if (new_read != nullptr) install_slot(active_read_, new_read);
    if (new_write != nullptr) install_slot(active_write_, new_write);
  }

  void step_slot(slot_node* op) noexcept {
    op->seen_rx_epoch = rx_epoch_;
    op->ops->step_ssl(op);
  }

  // Non-shutdown write runs before read so partial SSL_write retries first;
  // read runs before shutdown so SSL_read drains unread application data
  // before SSL_shutdown inspects close_notify.
  void step_ready_ops() noexcept {
    if (active_write_ != nullptr && !active_write_->is_shutdown &&
        active_write_->wait == op_wait::need_step) {
      step_slot(active_write_);
    }
    if (active_read_ != nullptr && active_read_->wait == op_wait::need_step) {
      step_slot(active_read_);
    }
    if (active_write_ != nullptr && active_write_->is_shutdown &&
        active_write_->wait == op_wait::need_step) {
      step_slot(active_write_);
    }
  }

  [[nodiscard]] rx_launch prepare_rx() noexcept {
    if (rx_owner_ != nullptr ||
        (!can_start_rx(active_read_) && !can_start_rx(active_write_))) {
      return {};
    }
    char* data = nullptr;
    ensure_errors_cleared();
    const int avail = BIO_nwrite0(read_bio_, &data);
    if (avail <= 0) {
      fail_rx_waiters(base::last_error());
      return {};
    }
    rx_owner_ = pick_rx_owner();
    rx_offered_ = static_cast<std::size_t>(avail);
    return rx_launch{rx_owner_, data, rx_offered_};
  }

  [[nodiscard]] tx_launch prepare_tx() noexcept {
    if (tx_owner_ != nullptr ||
        (!needs_tx(active_write_) && !needs_tx(active_read_))) {
      return {};
    }
    char* data = nullptr;
    const int avail = BIO_nread0(write_bio_, &data);
    if (avail <= 0) return {};
    tx_owner_ = pick_tx_owner();
    tx_offered_ = static_cast<std::size_t>(avail);
    return tx_launch{tx_owner_, data, tx_offered_};
  }

  void detach_done(slot_node*& slot, slot_node*& out) const noexcept {
    if (slot != nullptr && slot->wait == op_wait::done && rx_owner_ != slot &&
        tx_owner_ != slot) {
      assert(out == nullptr);
      out = std::exchange(slot, nullptr);
    }
  }

  static void launch_transport(const rx_launch& rx,
                               const tx_launch& tx) noexcept {
    if (rx.op != nullptr) rx.op->ops->start_rx(rx.op, rx.buf, rx.len);
    if (tx.op != nullptr) tx.op->ops->start_tx(tx.op, tx.buf, tx.len);
  }

  static void deliver_done(slot_node* done_read,
                           slot_node* done_write) noexcept {
    if (done_read != nullptr) done_read->ops->deliver(done_read);
    if (done_write != nullptr) done_write->ops->deliver(done_write);
  }

  void drive_loop() noexcept {
    slot_node* done_read = nullptr;
    slot_node* done_write = nullptr;

    for (;;) {
      // A previous iteration's launch_transport() may have invoked a nested TLS
      // layer or custom transport, so clear lazily at most once per pass.
      err_cleared_ = false;
      const std::uint32_t events =
          event_word_.exchange(k_running, std::memory_order_acq_rel) &
          ~k_running;
      consume_events(events);
      step_ready_ops();
      const rx_launch rx = prepare_rx();
      const tx_launch tx = prepare_tx();
      detach_done(active_read_, done_read);
      detach_done(active_write_, done_write);
      // Start children with k_running held so inline completions only publish.
      launch_transport(rx, tx);

      // Release k_running. On success, this is the final access to `this`.
      std::uint32_t expected = k_running;
      if (event_word_.compare_exchange_strong(expected, 0u,
                                              std::memory_order_acq_rel,
                                              std::memory_order_acquire)) {
        break;
      }
    }

    deliver_done(done_read, done_write);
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
  bool err_cleared_ = false;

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
