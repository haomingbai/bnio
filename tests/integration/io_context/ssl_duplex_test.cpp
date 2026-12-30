/**
 * @file ssl_duplex_test.cpp
 * @brief Regression tests for concurrent full-duplex SSL BIO coordination.
 */

#include <bnio/local.h>
#include <bnio/ssl.h>
#include <gtest/gtest.h>
#include <openssl/bio.h>
#include <openssl/ssl.h>
#include <sys/socket.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bexec/completion_signatures.hpp>
#include <bexec/just.hpp>
#include <bexec/operation_state.hpp>
#include <bexec/query.hpp>
#include <bexec/receiver.hpp>
#include <bexec/sender.hpp>
#include <bexec/stop_token.hpp>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "../../support/io_context/context_available.h"
#include "../../support/io_context/ssl_test_support.h"

namespace {

constexpr std::size_t k_max_pump_steps = 512;

struct inline_scheduler {
  bool operator==(const inline_scheduler&) const = default;

  [[nodiscard]] auto schedule() const { return bexec::just(std::error_code{}); }
};

struct pending_entry {
  bool active = false;
  void* op = nullptr;
  void (*complete)(void*, std::error_code, std::size_t) noexcept = nullptr;
  void (*cancel)(void*) noexcept = nullptr;
  bnio::mutable_buffer read_buffer{};
  bnio::const_buffer write_buffer{};
};

struct transport_state {
  std::deque<std::shared_ptr<pending_entry>> reads;
  std::deque<std::shared_ptr<pending_entry>> writes;
  std::deque<char> inbound;
  std::vector<std::string> submitted_writes;
  std::string delivered_writes;

  std::size_t current_inflight_reads = 0;
  std::size_t max_inflight_reads = 0;
  std::size_t current_inflight_writes = 0;
  std::size_t max_inflight_writes = 0;
  std::size_t total_read_submissions = 0;
  std::size_t total_write_submissions = 0;

  void reset_stats() noexcept {
    submitted_writes.clear();
    delivered_writes.clear();
    max_inflight_reads = current_inflight_reads;
    max_inflight_writes = current_inflight_writes;
    total_read_submissions = 0;
    total_write_submissions = 0;
  }

  void push_inbound(std::string_view bytes) {
    inbound.insert(inbound.end(), bytes.begin(), bytes.end());
  }

  [[nodiscard]] bool has_active_read() const noexcept {
    for (const auto& entry : reads) {
      if (entry->active) return true;
    }
    return false;
  }

  [[nodiscard]] bool has_active_write() const noexcept {
    for (const auto& entry : writes) {
      if (entry->active) return true;
    }
    return false;
  }

  [[nodiscard]] std::size_t active_write_count() const noexcept {
    std::size_t count = 0;
    for (const auto& entry : writes) {
      if (entry->active) ++count;
    }
    return count;
  }

  [[nodiscard]] std::shared_ptr<pending_entry> pop_active(
      std::deque<std::shared_ptr<pending_entry>>& queue) {
    while (!queue.empty()) {
      auto entry = std::move(queue.front());
      queue.pop_front();
      if (entry->active) {
        return entry;
      }
    }
    return nullptr;
  }

  [[nodiscard]] bool complete_next_write(std::size_t max_bytes = 0,
                                         std::error_code ec = {}) {
    auto entry = pop_active(writes);
    if (!entry) return false;
    entry->active = false;
    --current_inflight_writes;
    std::size_t accepted = entry->write_buffer.size();
    if (max_bytes != 0 && max_bytes < accepted) {
      accepted = max_bytes;
    }
    if (!ec && accepted != 0) {
      delivered_writes.append(
          static_cast<const char*>(entry->write_buffer.data()), accepted);
    } else if (ec) {
      accepted = 0;
    }
    auto* op = entry->op;
    auto fn = entry->complete;
    fn(op, ec, accepted);
    return true;
  }

  [[nodiscard]] bool complete_next_read(std::size_t max_bytes = 0,
                                        std::error_code ec = {}) {
    if (!ec && inbound.empty()) return false;
    auto entry = pop_active(reads);
    if (!entry) return false;
    entry->active = false;
    --current_inflight_reads;
    std::size_t copied = 0;
    if (!ec) {
      copied = std::min(entry->read_buffer.size(), inbound.size());
      if (max_bytes != 0 && max_bytes < copied) {
        copied = max_bytes;
      }
      auto* dst = static_cast<char*>(entry->read_buffer.data());
      for (std::size_t i = 0; i < copied; ++i) {
        dst[i] = inbound.front();
        inbound.pop_front();
      }
    }
    auto* op = entry->op;
    auto fn = entry->complete;
    fn(op, ec, copied);
    return true;
  }
};

template <bool Read, class Receiver>
struct queued_operation {
  using receiver_type = std::remove_cvref_t<Receiver>;
  using env_type = decltype(bexec::get_env(std::declval<receiver_type&>()));
  using token_type = decltype(bexec::get_stop_token(std::declval<env_type&>()));

  struct on_stop {
    std::shared_ptr<transport_state> state;
    std::shared_ptr<pending_entry> entry;

    void operator()() const noexcept {
      if (!entry->active) return;
      entry->active = false;
      if constexpr (Read) {
        --state->current_inflight_reads;
      } else {
        --state->current_inflight_writes;
      }
      auto* op = entry->op;
      auto fn = entry->cancel;
      fn(op);
    }
  };

  using callback_type = typename token_type::template callback_type<on_stop>;

  queued_operation(std::shared_ptr<transport_state> state,
                   bnio::mutable_buffer read_buf, bnio::const_buffer write_buf,
                   Receiver receiver)
      : state_(std::move(state)),
        read_buffer_(read_buf),
        write_buffer_(write_buf),
        receiver_(std::move(receiver)) {}

  ~queued_operation() noexcept {
    if (entry_ && entry_->active) {
      entry_->active = false;
      if constexpr (Read) {
        --state_->current_inflight_reads;
      } else {
        --state_->current_inflight_writes;
      }
    }
  }

  queued_operation(const queued_operation&) = delete;
  queued_operation& operator=(const queued_operation&) = delete;
  queued_operation(queued_operation&&) = delete;
  queued_operation& operator=(queued_operation&&) = delete;

  void start() noexcept {
    auto token = bexec::get_stop_token(bexec::get_env(receiver_));
    if (token.stop_requested()) {
      auto local = std::move(receiver_);
      bexec::set_stopped(std::move(local));
      return;
    }

    auto entry = std::make_shared<pending_entry>();
    entry->active = true;
    entry->op = this;
    entry->complete = &queued_operation::deliver_value;
    entry->cancel = &queued_operation::deliver_stopped;
    entry->read_buffer = read_buffer_;
    entry->write_buffer = write_buffer_;
    entry_ = entry;

    if constexpr (Read) {
      ++state_->total_read_submissions;
      ++state_->current_inflight_reads;
      state_->max_inflight_reads =
          std::max(state_->max_inflight_reads, state_->current_inflight_reads);
      state_->reads.push_back(entry);
    } else {
      ++state_->total_write_submissions;
      ++state_->current_inflight_writes;
      state_->max_inflight_writes = std::max(state_->max_inflight_writes,
                                             state_->current_inflight_writes);
      state_->submitted_writes.emplace_back(
          static_cast<const char*>(write_buffer_.data()), write_buffer_.size());
      state_->writes.push_back(entry);
    }

    auto local_state = state_;
    stop_cb_.emplace(token, on_stop{std::move(local_state), std::move(entry)});
  }

 private:
  static void deliver_value(void* ptr, std::error_code ec,
                            std::size_t bytes) noexcept {
    auto* self = static_cast<queued_operation*>(ptr);
    self->stop_cb_.reset();
    auto local = std::move(self->receiver_);
    bexec::set_value(std::move(local), ec, bytes);
  }

  static void deliver_stopped(void* ptr) noexcept {
    auto* self = static_cast<queued_operation*>(ptr);
    // Keep stop_cb_ alive while inside its own callback; entry_->active is
    // already false so any later destruction is a no-op.
    auto local = std::move(self->receiver_);
    bexec::set_stopped(std::move(local));
  }

  std::shared_ptr<transport_state> state_;
  bnio::mutable_buffer read_buffer_{};
  bnio::const_buffer write_buffer_{};
  Receiver receiver_;
  std::shared_ptr<pending_entry> entry_;
  std::optional<callback_type> stop_cb_;
};

template <bool Read>
struct queued_sender {
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  std::shared_ptr<transport_state> state;
  bnio::mutable_buffer read_buffer{};
  bnio::const_buffer write_buffer{};

  template <class Receiver>
  queued_operation<Read, std::remove_cvref_t<Receiver>> connect(
      Receiver receiver) && {
    return queued_operation<Read, std::remove_cvref_t<Receiver>>(
        std::move(state), read_buffer, write_buffer, std::move(receiver));
  }
};

struct recording_transport {
  std::shared_ptr<transport_state> state;

  recording_transport() : state(std::make_shared<transport_state>()) {}
  explicit recording_transport(std::shared_ptr<transport_state> s) noexcept
      : state(std::move(s)) {}

  recording_transport(recording_transport&&) noexcept = default;
  recording_transport& operator=(recording_transport&&) noexcept = default;
  recording_transport(const recording_transport&) = delete;
  recording_transport& operator=(const recording_transport&) = delete;

  recording_transport& lowest_layer() noexcept { return *this; }
  const recording_transport& lowest_layer() const noexcept { return *this; }

  template <class Scheduler>
  auto async_read_some(Scheduler&, bnio::mutable_buffer buffer) {
    return queued_sender<true>{state, buffer, {}};
  }

  template <class Scheduler>
  auto async_write_some(Scheduler&, bnio::const_buffer buffer) {
    return queued_sender<false>{state, {}, buffer};
  }
};

struct op_result {
  unsigned values = 0;
  unsigned errors = 0;
  unsigned stopped = 0;
  std::size_t bytes = 0;
  std::error_code error;

  [[nodiscard]] bool done() const noexcept {
    return (values + errors + stopped) != 0;
  }
};

struct result_receiver {
  std::shared_ptr<op_result> out;

  void set_value(std::error_code ec, std::size_t n = 0) noexcept {
    out->error = ec;
    out->bytes = n;
    if (ec) {
      ++out->errors;
    } else {
      ++out->values;
    }
  }

  void set_stopped() noexcept { ++out->stopped; }
};

struct stop_result_receiver {
  std::shared_ptr<op_result> out;
  stop_env env;

  [[nodiscard]] stop_env get_env() const noexcept { return env; }

  void set_value(std::error_code ec, std::size_t n = 0) noexcept {
    out->error = ec;
    out->bytes = n;
    if (ec) {
      ++out->errors;
    } else {
      ++out->values;
    }
  }

  void set_stopped() noexcept { ++out->stopped; }
};

void forward_writes(transport_state& from, transport_state& to) {
  if (!from.delivered_writes.empty()) {
    to.push_inbound(from.delivered_writes);
    from.delivered_writes.clear();
  }
}

void pump_pair(transport_state& client, transport_state& server,
               const std::function<bool()>& done, std::size_t write_chunk = 0) {
  for (std::size_t step = 0; step < k_max_pump_steps; ++step) {
    if (done()) return;
    bool progressed = false;
    if (client.complete_next_write(write_chunk)) {
      forward_writes(client, server);
      progressed = true;
    }
    if (server.complete_next_write(write_chunk)) {
      forward_writes(server, client);
      progressed = true;
    }
    if (client.complete_next_read()) {
      progressed = true;
    }
    if (server.complete_next_read()) {
      progressed = true;
    }
    if (!progressed) {
      if (!done()) {
        ADD_FAILURE() << "pump_pair stalled before completion";
      }
      return;
    }
  }
  ADD_FAILURE() << "pump_pair exceeded step limit";
}

void drain_writes_to_peer(transport_state& from, transport_state& to,
                          std::size_t write_chunk = 0) {
  for (std::size_t step = 0; step < k_max_pump_steps; ++step) {
    if (!from.complete_next_write(write_chunk)) {
      return;
    }
    forward_writes(from, to);
  }
  ADD_FAILURE() << "drain_writes_to_peer exceeded step limit";
}

struct ssl_pair_contexts {
  test_certificate_files files;
  bnio::ssl::context server;
  bnio::ssl::context client;

  explicit ssl_pair_contexts(bool force_tls13 = false)
      : server(bnio::ssl::context_method::tls_server),
        client(bnio::ssl::context_method::tls_client) {
    test_require(server.valid());
    test_require(client.valid());
    test_require(
        !server.use_certificate_chain_file(files.certificate.string().c_str()));
    test_require(
        !server.use_private_key_file(files.private_key.string().c_str()));
    test_require(!server.check_private_key());
    client.set_verify_mode(SSL_VERIFY_NONE);
    if (force_tls13) {
      test_require(SSL_CTX_set_min_proto_version(server.native_handle(),
                                                 TLS1_3_VERSION) == 1);
      test_require(SSL_CTX_set_max_proto_version(server.native_handle(),
                                                 TLS1_3_VERSION) == 1);
      test_require(SSL_CTX_set_min_proto_version(client.native_handle(),
                                                 TLS1_3_VERSION) == 1);
      test_require(SSL_CTX_set_max_proto_version(client.native_handle(),
                                                 TLS1_3_VERSION) == 1);
    }
  }
};

using mock_stream = bnio::ssl::stream<recording_transport>;

void handshake_mock_pair(inline_scheduler scheduler, mock_stream& client,
                         transport_state& client_state, mock_stream& server,
                         transport_state& server_state) {
  auto client_hs = std::make_shared<op_result>();
  auto server_hs = std::make_shared<op_result>();
  auto client_op = bexec::connect(
      client.async_handshake(scheduler, bnio::ssl::handshake_type::client),
      result_receiver{client_hs});
  auto server_op = bexec::connect(
      server.async_handshake(scheduler, bnio::ssl::handshake_type::server),
      result_receiver{server_hs});
  bexec::start(client_op);
  bexec::start(server_op);
  pump_pair(client_state, server_state,
            [&] { return client_hs->done() && server_hs->done(); });
  ASSERT_EQ(client_hs->values, 1u) << client_hs->error.message();
  ASSERT_EQ(server_hs->values, 1u) << server_hs->error.message();
  ASSERT_EQ(client_hs->stopped, 0u);
  ASSERT_EQ(server_hs->stopped, 0u);
}

void exchange_mock_message(inline_scheduler scheduler, mock_stream& sender,
                           transport_state& sender_state, mock_stream& receiver,
                           transport_state& receiver_state,
                           std::string_view message) {
  std::string received(message.size(), '\0');
  auto write_res = std::make_shared<op_result>();
  auto read_res = std::make_shared<op_result>();
  auto write_op = bexec::connect(
      sender.async_write(scheduler,
                         bnio::buffer(message.data(), message.size())),
      result_receiver{write_res});
  auto read_op = bexec::connect(
      receiver.async_read_some(scheduler,
                               bnio::buffer(received.data(), received.size())),
      result_receiver{read_res});
  bexec::start(write_op);
  bexec::start(read_op);
  pump_pair(sender_state, receiver_state,
            [&] { return write_res->done() && read_res->done(); });
  EXPECT_EQ(write_res->values, 1u) << write_res->error.message();
  EXPECT_EQ(write_res->bytes, message.size());
  EXPECT_EQ(read_res->values, 1u) << read_res->error.message();
  EXPECT_EQ(read_res->bytes, message.size());
  EXPECT_EQ(received, message);
}

std::vector<unsigned char> make_pattern(std::size_t size, std::uint32_t seed) {
  std::vector<unsigned char> data(size);
  std::uint32_t x = seed;
  for (std::size_t i = 0; i < size; ++i) {
    x ^= x << 13U;
    x ^= x >> 17U;
    x ^= x << 5U;
    data[i] = static_cast<unsigned char>(x & 0xffU);
  }
  return data;
}

template <class Stream>
void handshake_socket_pair(Stream& client, Stream& server) {
  bnio::io_context context;
  ASSERT_TRUE(context.is_open());
  auto scheduler = context.get_post_scheduler();
  auto state = std::make_shared<handshake_state>();
  auto client_op = bexec::connect(
      client.async_handshake(scheduler, bnio::ssl::handshake_type::client),
      handshake_receiver{state, &context});
  auto server_op = bexec::connect(
      server.async_handshake(scheduler, bnio::ssl::handshake_type::server),
      handshake_receiver{state, &context});
  bexec::start(client_op);
  bexec::start(server_op);
  context.run();
  ASSERT_EQ(state->values, 2u) << state->error.message();
  ASSERT_EQ(state->errors, 0u);
  ASSERT_EQ(state->stopped, 0u);
}

// Manages a full-duplex transfer loop over a real socketpair stream without
// destroying an active operation state inside its own completion callback.
class duplex_runner {
 public:
  using socket_stream = bnio::ssl::tcp::stream<bnio::local::stream_socket>;

  duplex_runner(bnio::io_context& context, socket_stream& stream,
                std::vector<unsigned char> tx, std::size_t rx_total,
                std::size_t chunk_size, std::atomic<unsigned>& remaining,
                std::atomic<bool>& stop_issued)
      : context_(context),
        scheduler_(context.get_post_scheduler()),
        stream_(stream),
        tx_(std::move(tx)),
        rx_(rx_total),
        chunk_size_(chunk_size),
        remaining_(remaining),
        stop_issued_(stop_issued) {}

  void start() {
    start_write();
    start_read();
  }

  [[nodiscard]] const std::vector<unsigned char>& received() const noexcept {
    return rx_;
  }
  [[nodiscard]] std::size_t tx_offset() const noexcept {
    return tx_offset_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::size_t rx_offset() const noexcept {
    return rx_offset_.load(std::memory_order_acquire);
  }
  [[nodiscard]] std::error_code first_error() const {
    std::lock_guard<std::mutex> lock(mu_);
    return first_error_;
  }
  [[nodiscard]] unsigned stopped_count() const noexcept {
    return stopped_.load(std::memory_order_acquire);
  }

 private:
  struct op_node {
    virtual ~op_node() = default;
  };

  struct write_receiver {
    duplex_runner* self;
    void set_value(std::error_code ec, std::size_t n) noexcept {
      self->on_write_complete(ec, n, false);
    }
    void set_stopped() noexcept { self->on_write_complete({}, 0, true); }
  };

  struct read_receiver {
    duplex_runner* self;
    void set_value(std::error_code ec, std::size_t n) noexcept {
      self->on_read_complete(ec, n, false);
    }
    void set_stopped() noexcept { self->on_read_complete({}, 0, true); }
  };

  template <class Sender, class Receiver>
  struct concrete_node final : op_node {
    using op_type = decltype(bexec::connect(std::declval<Sender>(),
                                            std::declval<Receiver>()));
    op_type op;
    concrete_node(Sender sender, Receiver receiver)
        : op(bexec::connect(std::move(sender), std::move(receiver))) {}
    void start() noexcept { bexec::start(op); }
  };

  void retire(std::shared_ptr<op_node> node) {
    std::lock_guard<std::mutex> lock(mu_);
    graveyard_.push_back(std::move(node));
  }

  void record_error(std::error_code ec) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!first_error_) first_error_ = ec;
    }
    request_stop_once();
  }

  void request_stop_once() {
    if (!stop_issued_.exchange(true, std::memory_order_acq_rel)) {
      (void)context_.stop();
    }
  }

  void finish_direction() {
    if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      request_stop_once();
    }
  }

  void start_write() {
    if (stop_issued_.load(std::memory_order_acquire)) {
      finish_direction();
      return;
    }
    const std::size_t offset = tx_offset_.load(std::memory_order_acquire);
    if (offset >= tx_.size()) {
      finish_direction();
      return;
    }
    const std::size_t len = std::min(chunk_size_, tx_.size() - offset);
    auto sender = stream_.async_write(
        scheduler_, bnio::buffer(tx_.data() + offset, len), MSG_NOSIGNAL);
    auto node =
        std::make_shared<concrete_node<decltype(sender), write_receiver>>(
            std::move(sender), write_receiver{this});
    {
      std::lock_guard<std::mutex> lock(mu_);
      current_write_ = node;
    }
    node->start();
  }

  void start_read() {
    if (stop_issued_.load(std::memory_order_acquire)) {
      finish_direction();
      return;
    }
    const std::size_t offset = rx_offset_.load(std::memory_order_acquire);
    if (offset >= rx_.size()) {
      finish_direction();
      return;
    }
    const std::size_t len = std::min(chunk_size_, rx_.size() - offset);
    auto sender = stream_.async_read_some(
        scheduler_, bnio::buffer(rx_.data() + offset, len));
    auto node =
        std::make_shared<concrete_node<decltype(sender), read_receiver>>(
            std::move(sender), read_receiver{this});
    {
      std::lock_guard<std::mutex> lock(mu_);
      current_read_ = node;
    }
    node->start();
  }

  void on_write_complete(std::error_code ec, std::size_t n,
                         bool was_stopped) noexcept {
    std::shared_ptr<op_node> finished;
    {
      std::lock_guard<std::mutex> lock(mu_);
      finished = std::move(current_write_);
    }
    if (finished) {
      retire(std::move(finished));
    }
    if (was_stopped) {
      stopped_.fetch_add(1, std::memory_order_relaxed);
      request_stop_once();
      finish_direction();
      return;
    }
    if (ec) {
      record_error(ec);
      finish_direction();
      return;
    }
    tx_offset_.fetch_add(n, std::memory_order_acq_rel);
    start_write();
  }

  void on_read_complete(std::error_code ec, std::size_t n,
                        bool was_stopped) noexcept {
    std::shared_ptr<op_node> finished;
    {
      std::lock_guard<std::mutex> lock(mu_);
      finished = std::move(current_read_);
    }
    if (finished) {
      retire(std::move(finished));
    }
    if (was_stopped) {
      stopped_.fetch_add(1, std::memory_order_relaxed);
      request_stop_once();
      finish_direction();
      return;
    }
    if (ec) {
      record_error(ec);
      finish_direction();
      return;
    }
    if (n == 0) {
      record_error(std::make_error_code(std::errc::connection_reset));
      finish_direction();
      return;
    }
    rx_offset_.fetch_add(n, std::memory_order_acq_rel);
    start_read();
  }

  bnio::io_context& context_;
  bnio::io_context::post_scheduler scheduler_;
  socket_stream& stream_;
  std::vector<unsigned char> tx_;
  std::vector<unsigned char> rx_;
  std::size_t chunk_size_;
  std::atomic<std::size_t> tx_offset_{0};
  std::atomic<std::size_t> rx_offset_{0};
  std::atomic<unsigned>& remaining_;
  std::atomic<bool>& stop_issued_;
  std::atomic<unsigned> stopped_{0};

  mutable std::mutex mu_;
  std::error_code first_error_;
  std::shared_ptr<op_node> current_write_;
  std::shared_ptr<op_node> current_read_;
  std::vector<std::shared_ptr<op_node>> graveyard_;
};

void run_socketpair_duplex(std::size_t worker_count, std::size_t total_bytes,
                           std::size_t chunk_size) {
  if (!context_available(bnio::io_context{})) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  ssl_pair_contexts contexts;
  int sockets[2] = {-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);

  using socket_stream = bnio::ssl::tcp::stream<bnio::local::stream_socket>;
  socket_stream client{bnio::local::stream_socket(sockets[0]), contexts.client};
  socket_stream server{bnio::local::stream_socket(sockets[1]), contexts.server};
  ASSERT_NO_FATAL_FAILURE(handshake_socket_pair(client, server));

  const auto c2s = make_pattern(total_bytes, 0x12345678U);
  const auto s2c = make_pattern(total_bytes, 0x87654321U);

  bnio::io_context context;
  ASSERT_TRUE(context.is_open());

  std::atomic<unsigned> remaining{4};
  std::atomic<bool> stop_issued{false};
  std::atomic<bool> timed_out{false};
  std::atomic<bool> finished{false};
  std::mutex watch_mu;
  std::condition_variable watch_cv;

  duplex_runner client_runner(context, client, c2s, total_bytes, chunk_size,
                              remaining, stop_issued);
  duplex_runner server_runner(context, server, s2c, total_bytes, chunk_size,
                              remaining, stop_issued);

  std::thread watchdog([&] {
    std::unique_lock<std::mutex> lock(watch_mu);
    if (!watch_cv.wait_for(lock, std::chrono::seconds(10), [&] {
          return finished.load(std::memory_order_acquire);
        })) {
      timed_out.store(true, std::memory_order_release);
      if (!stop_issued.exchange(true, std::memory_order_acq_rel)) {
        (void)context.stop();
      }
    }
  });

  client_runner.start();
  server_runner.start();

  if (worker_count <= 1) {
    context.run();
  } else {
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    for (std::size_t i = 0; i < worker_count; ++i) {
      workers.emplace_back([&context] { context.run(); });
    }
    for (auto& worker : workers) {
      worker.join();
    }
  }

  {
    std::lock_guard<std::mutex> lock(watch_mu);
    finished.store(true, std::memory_order_release);
  }
  watch_cv.notify_one();
  watchdog.join();

  EXPECT_FALSE(timed_out.load(std::memory_order_acquire))
      << "duplex transfer timed out (client tx=" << client_runner.tx_offset()
      << " rx=" << client_runner.rx_offset()
      << ", server tx=" << server_runner.tx_offset()
      << " rx=" << server_runner.rx_offset() << ")";
  EXPECT_FALSE(client_runner.first_error())
      << client_runner.first_error().message();
  EXPECT_FALSE(server_runner.first_error())
      << server_runner.first_error().message();
  EXPECT_EQ(client_runner.stopped_count(), 0u);
  EXPECT_EQ(server_runner.stopped_count(), 0u);
  EXPECT_EQ(client_runner.tx_offset(), total_bytes);
  EXPECT_EQ(client_runner.rx_offset(), total_bytes);
  EXPECT_EQ(server_runner.tx_offset(), total_bytes);
  EXPECT_EQ(server_runner.rx_offset(), total_bytes);
  EXPECT_EQ(server_runner.received(), c2s);
  EXPECT_EQ(client_runner.received(), s2c);
}

TEST(SslDuplexTest, deterministic_single_thread_no_duplicate_write_bio_send) {
  ssl_pair_contexts contexts;
  auto client_state = std::make_shared<transport_state>();
  auto server_state = std::make_shared<transport_state>();
  mock_stream client{recording_transport{client_state}, contexts.client};
  mock_stream server{recording_transport{server_state}, contexts.server};
  inline_scheduler scheduler;

  ASSERT_NO_FATAL_FAILURE(handshake_mock_pair(scheduler, client, *client_state,
                                              server, *server_state));
  client_state->reset_stats();
  server_state->reset_stats();

  constexpr std::string_view payload = "hello full duplex";
  constexpr std::string_view reply = "world reply";
  std::string client_recv(reply.size(), '\0');

  auto write_res = std::make_shared<op_result>();
  auto read_res = std::make_shared<op_result>();

  auto write_op = bexec::connect(
      client.async_write(scheduler,
                         bnio::buffer(payload.data(), payload.size())),
      result_receiver{write_res});
  bexec::start(write_op);

  ASSERT_EQ(client_state->current_inflight_writes, 1u);
  ASSERT_EQ(client_state->max_inflight_writes, 1u);
  ASSERT_FALSE(write_res->done());

  auto read_op = bexec::connect(
      client.async_read_some(
          scheduler, bnio::buffer(client_recv.data(), client_recv.size())),
      result_receiver{read_res});
  bexec::start(read_op);

  // Starting a concurrent read while a write is in flight must not submit a
  // second overlapping write from the same write BIO range.
  EXPECT_EQ(client_state->max_inflight_writes, 1u);
  EXPECT_EQ(client_state->current_inflight_writes, 1u);
  EXPECT_EQ(client_state->submitted_writes.size(), 1u);
  if (client_state->current_inflight_writes != 1u) {
    return;
  }

  ASSERT_TRUE(client_state->complete_next_write());
  forward_writes(*client_state, *server_state);
  EXPECT_EQ(write_res->values, 1u) << write_res->error.message();
  EXPECT_EQ(write_res->bytes, payload.size());
  EXPECT_FALSE(read_res->done());

  std::string server_recv(payload.size(), '\0');
  auto server_read_res = std::make_shared<op_result>();
  auto server_read_op = bexec::connect(
      server.async_read_some(
          scheduler, bnio::buffer(server_recv.data(), server_recv.size())),
      result_receiver{server_read_res});
  bexec::start(server_read_op);
  pump_pair(*client_state, *server_state,
            [&] { return server_read_res->done(); });
  ASSERT_EQ(server_read_res->values, 1u) << server_read_res->error.message();
  ASSERT_EQ(server_read_res->bytes, payload.size());
  EXPECT_EQ(server_recv, payload);

  auto server_write_res = std::make_shared<op_result>();
  auto server_write_op = bexec::connect(
      server.async_write(scheduler, bnio::buffer(reply.data(), reply.size())),
      result_receiver{server_write_res});
  bexec::start(server_write_op);
  pump_pair(*client_state, *server_state,
            [&] { return server_write_res->done() && read_res->done(); });
  EXPECT_EQ(server_write_res->values, 1u) << server_write_res->error.message();
  EXPECT_EQ(server_write_res->bytes, reply.size());
  EXPECT_EQ(read_res->values, 1u) << read_res->error.message();
  EXPECT_EQ(read_res->bytes, reply.size());
  EXPECT_EQ(client_recv, reply);
}

TEST(SslDuplexTest, single_thread_full_duplex_socketpair_transfer) {
  run_socketpair_duplex(/*worker_count=*/1, /*total_bytes=*/256 * 1024,
                        /*chunk_size=*/4 * 1024);
}

TEST(SslDuplexTest, single_thread_key_update_during_inflight_write) {
  ssl_pair_contexts contexts(/*force_tls13=*/true);
  auto client_state = std::make_shared<transport_state>();
  auto server_state = std::make_shared<transport_state>();
  mock_stream client{recording_transport{client_state}, contexts.client};
  mock_stream server{recording_transport{server_state}, contexts.server};
  inline_scheduler scheduler;

  ASSERT_NO_FATAL_FAILURE(handshake_mock_pair(scheduler, client, *client_state,
                                              server, *server_state));
  client_state->reset_stats();
  server_state->reset_stats();

  constexpr std::string_view client_msg1 = "client message during key update";
  constexpr std::string_view server_msg1 = "server message with key update";
  std::string client_recv(server_msg1.size(), '\0');

  auto client_write_res = std::make_shared<op_result>();
  auto client_write_op = bexec::connect(
      client.async_write(scheduler,
                         bnio::buffer(client_msg1.data(), client_msg1.size())),
      result_receiver{client_write_res});
  bexec::start(client_write_op);
  ASSERT_EQ(client_state->current_inflight_writes, 1u);

  // Server requests a TLS 1.3 KeyUpdate and sends a record.
  ASSERT_EQ(SSL_key_update(server.native_handle().native_handle(),
                           SSL_KEY_UPDATE_REQUESTED),
            1);
  auto server_write_res = std::make_shared<op_result>();
  auto server_write_op = bexec::connect(
      server.async_write(scheduler,
                         bnio::buffer(server_msg1.data(), server_msg1.size())),
      result_receiver{server_write_res});
  bexec::start(server_write_op);
  drain_writes_to_peer(*server_state, *client_state);
  ASSERT_EQ(server_write_res->values, 1u) << server_write_res->error.message();

  // Client starts async_read_some while its write is still in flight; reading
  // the KeyUpdate appends a KeyUpdate response to client's write BIO.
  auto client_read_res = std::make_shared<op_result>();
  auto client_read_op = bexec::connect(
      client.async_read_some(
          scheduler, bnio::buffer(client_recv.data(), client_recv.size())),
      result_receiver{client_read_res});
  bexec::start(client_read_op);

  for (std::size_t step = 0; step < k_max_pump_steps; ++step) {
    if (client_read_res->done() || !client_state->complete_next_read()) {
      break;
    }
  }

  EXPECT_LE(client_state->max_inflight_writes, 1u);
  if (client_state->max_inflight_writes > 1u) {
    return;
  }

  // Drain all remaining client writes and reads until both operations finish.
  pump_pair(*client_state, *server_state, [&] {
    return client_write_res->done() && client_read_res->done();
  });
  EXPECT_LE(client_state->max_inflight_writes, 1u);
  EXPECT_EQ(client_write_res->values, 1u) << client_write_res->error.message();
  EXPECT_EQ(client_write_res->bytes, client_msg1.size());
  EXPECT_EQ(client_read_res->values, 1u) << client_read_res->error.message();
  EXPECT_EQ(client_read_res->bytes, server_msg1.size());
  EXPECT_EQ(client_recv, server_msg1);

  std::string server_recv(client_msg1.size(), '\0');
  auto server_read_res = std::make_shared<op_result>();
  auto server_read_op = bexec::connect(
      server.async_read_some(
          scheduler, bnio::buffer(server_recv.data(), server_recv.size())),
      result_receiver{server_read_res});
  bexec::start(server_read_op);
  pump_pair(*client_state, *server_state,
            [&] { return server_read_res->done(); });
  EXPECT_EQ(server_read_res->values, 1u) << server_read_res->error.message();
  EXPECT_EQ(server_read_res->bytes, client_msg1.size());
  EXPECT_EQ(server_recv, client_msg1);

  // Post-KeyUpdate traffic must decrypt cleanly in both directions.
  exchange_mock_message(scheduler, client, *client_state, server, *server_state,
                        "post-key-update client->server");
  exchange_mock_message(scheduler, server, *server_state, client, *client_state,
                        "post-key-update server->client");
}

TEST(SslDuplexTest, partial_transport_writes_respect_tx_target_ordering) {
  constexpr std::size_t partial_chunk = 17;
  ssl_pair_contexts contexts(/*force_tls13=*/true);
  auto client_state = std::make_shared<transport_state>();
  auto server_state = std::make_shared<transport_state>();
  mock_stream client{recording_transport{client_state}, contexts.client};
  mock_stream server{recording_transport{server_state}, contexts.server};
  inline_scheduler scheduler;

  ASSERT_NO_FATAL_FAILURE(handshake_mock_pair(scheduler, client, *client_state,
                                              server, *server_state));
  client_state->reset_stats();
  server_state->reset_stats();

  const auto raw_payload = make_pattern(2048, 0xCAFEBABEU);
  std::string payload(reinterpret_cast<const char*>(raw_payload.data()),
                      raw_payload.size());
  constexpr std::string_view server_msg = "mid-flush key update record";

  auto client_write_res = std::make_shared<op_result>();
  auto client_write_op = bexec::connect(
      client.async_write(scheduler,
                         bnio::buffer(payload.data(), payload.size())),
      result_receiver{client_write_res});
  bexec::start(client_write_op);
  ASSERT_EQ(client_state->current_inflight_writes, 1u);

  // Deliver only 17 bytes; write must remain incomplete.
  ASSERT_TRUE(client_state->complete_next_write(partial_chunk));
  forward_writes(*client_state, *server_state);
  EXPECT_FALSE(client_write_res->done());

  // Queue a KeyUpdate + message from server mid-flush.
  ASSERT_EQ(SSL_key_update(server.native_handle().native_handle(),
                           SSL_KEY_UPDATE_REQUESTED),
            1);
  auto server_write_res = std::make_shared<op_result>();
  auto server_write_op = bexec::connect(
      server.async_write(scheduler,
                         bnio::buffer(server_msg.data(), server_msg.size())),
      result_receiver{server_write_res});
  bexec::start(server_write_op);
  drain_writes_to_peer(*server_state, *client_state);
  ASSERT_EQ(server_write_res->values, 1u) << server_write_res->error.message();

  std::string client_recv(server_msg.size(), '\0');
  auto client_read_res = std::make_shared<op_result>();
  auto client_read_op = bexec::connect(
      client.async_read_some(
          scheduler, bnio::buffer(client_recv.data(), client_recv.size())),
      result_receiver{client_read_res});
  bexec::start(client_read_op);

  EXPECT_LE(client_state->max_inflight_writes, 1u);
  if (client_state->max_inflight_writes > 1u) {
    return;
  }

  pump_pair(
      *client_state, *server_state,
      [&] { return client_write_res->done() && client_read_res->done(); },
      partial_chunk);
  EXPECT_LE(client_state->max_inflight_writes, 1u);
  EXPECT_EQ(client_write_res->values, 1u) << client_write_res->error.message();
  EXPECT_EQ(client_write_res->bytes, payload.size());
  EXPECT_EQ(client_read_res->values, 1u) << client_read_res->error.message();
  EXPECT_EQ(client_read_res->bytes, server_msg.size());
  EXPECT_EQ(client_recv, server_msg);

  std::string server_recv;
  server_recv.reserve(payload.size());
  for (std::size_t step = 0; step < k_max_pump_steps; ++step) {
    if (server_recv.size() >= payload.size()) break;
    std::array<char, 512> chunk{};
    auto r = std::make_shared<op_result>();
    auto op =
        bexec::connect(server.async_read_some(scheduler, bnio::buffer(chunk)),
                       result_receiver{r});
    bexec::start(op);
    pump_pair(
        *client_state, *server_state, [&] { return r->done(); }, partial_chunk);
    ASSERT_EQ(r->values, 1u) << r->error.message();
    server_recv.append(chunk.data(), r->bytes);
  }
  EXPECT_EQ(server_recv, payload);

  exchange_mock_message(scheduler, client, *client_state, server, *server_state,
                        "after partial flush c2s");
  exchange_mock_message(scheduler, server, *server_state, client, *client_state,
                        "after partial flush s2c");
}

TEST(SslDuplexTest, multi_worker_full_duplex_concurrent_read_write) {
  run_socketpair_duplex(/*worker_count=*/4, /*total_bytes=*/512 * 1024,
                        /*chunk_size=*/4 * 1024);
}

TEST(SslDuplexTest, concurrent_stop_token_and_context_stop_cancellation) {
  // Part (a): stop_token cancels only async_read_some over recording_transport.
  {
    ssl_pair_contexts contexts;
    auto client_state = std::make_shared<transport_state>();
    auto server_state = std::make_shared<transport_state>();
    mock_stream client{recording_transport{client_state}, contexts.client};
    mock_stream server{recording_transport{server_state}, contexts.server};
    inline_scheduler scheduler;

    ASSERT_NO_FATAL_FAILURE(handshake_mock_pair(
        scheduler, client, *client_state, server, *server_state));
    client_state->reset_stats();
    server_state->reset_stats();

    bexec::inplace_stop_source read_stop;
    std::array<char, 64> recv_buf{};
    constexpr std::string_view payload = "write survives read stop";

    auto read_res = std::make_shared<op_result>();
    auto write_res = std::make_shared<op_result>();

    stop_result_receiver read_receiver{read_res,
                                       stop_env{read_stop.get_token()}};
    auto read_op = bexec::connect(
        client.async_read_some(scheduler, bnio::buffer(recv_buf)),
        std::move(read_receiver));
    bexec::start(read_op);
    ASSERT_EQ(client_state->current_inflight_reads, 1u);

    auto write_op = bexec::connect(
        client.async_write(scheduler,
                           bnio::buffer(payload.data(), payload.size())),
        result_receiver{write_res});
    bexec::start(write_op);
    ASSERT_EQ(client_state->current_inflight_writes, 1u);
    EXPECT_LE(client_state->max_inflight_writes, 1u);
    EXPECT_LE(client_state->max_inflight_reads, 1u);

    EXPECT_TRUE(read_stop.request_stop());
    EXPECT_EQ(read_res->stopped, 1u);
    EXPECT_EQ(read_res->values, 0u);
    EXPECT_EQ(read_res->errors, 0u);
    EXPECT_FALSE(write_res->done());

    ASSERT_TRUE(client_state->complete_next_write());
    EXPECT_EQ(write_res->values, 1u) << write_res->error.message();
    EXPECT_EQ(write_res->bytes, payload.size());
    EXPECT_EQ(write_res->stopped, 0u);
  }

  // Part (b): context.stop() cancels concurrent read + write on 4 workers.
  if (!context_available(bnio::io_context{})) {
    GTEST_SKIP() << "native I/O context is unavailable";
  }

  ssl_pair_contexts contexts;
  int sockets[2] = {-1, -1};
  ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
  const int sndbuf = 4096;
  (void)::setsockopt(sockets[0], SOL_SOCKET, SO_SNDBUF, &sndbuf,
                     sizeof(sndbuf));
  const int rcvbuf = 4096;
  (void)::setsockopt(sockets[1], SOL_SOCKET, SO_RCVBUF, &rcvbuf,
                     sizeof(rcvbuf));

  using socket_stream = bnio::ssl::tcp::stream<bnio::local::stream_socket>;
  socket_stream client{bnio::local::stream_socket(sockets[0]), contexts.client};
  socket_stream server{bnio::local::stream_socket(sockets[1]), contexts.server};
  ASSERT_NO_FATAL_FAILURE(handshake_socket_pair(client, server));

  bnio::io_context context;
  ASSERT_TRUE(context.is_open());
  auto scheduler = context.get_post_scheduler();

  std::array<char, 64> read_buf{};
  std::vector<unsigned char> big_payload = make_pattern(4 * 1024 * 1024, 99U);

  auto read_state = std::make_shared<transfer_state>();
  auto write_state = std::make_shared<transfer_state>();

  auto read_op =
      bexec::connect(client.async_read_some(scheduler, bnio::buffer(read_buf)),
                     transfer_receiver{read_state, nullptr, nullptr, 0});
  auto write_op = bexec::connect(
      client.async_write(scheduler, bnio::buffer(big_payload), MSG_NOSIGNAL),
      transfer_receiver{write_state, nullptr, nullptr, 0});

  bexec::start(read_op);
  bexec::start(write_op);

  std::atomic<bool> worker_active{false};
  struct ping_receiver {
    std::atomic<bool>* active;
    void set_value(std::error_code) noexcept {
      active->store(true, std::memory_order_release);
    }
    void set_stopped() noexcept {
      active->store(true, std::memory_order_release);
    }
  };
  auto ping_op =
      bexec::connect(scheduler.schedule(), ping_receiver{&worker_active});
  bexec::start(ping_op);

  std::vector<std::thread> workers;
  workers.reserve(4);
  for (std::size_t i = 0; i < 4; ++i) {
    workers.emplace_back([&context] { context.run(); });
  }

  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!worker_active.load(std::memory_order_acquire)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      break;
    }
    std::this_thread::yield();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  EXPECT_GE(context.stop(), 0);
  for (auto& worker : workers) {
    worker.join();
  }

  EXPECT_EQ(read_state->stopped, 0u);
  EXPECT_EQ(read_state->values, 0u);
  EXPECT_EQ(read_state->errors, 1u);
  EXPECT_EQ(read_state->error,
            std::make_error_code(std::errc::operation_canceled));

  EXPECT_EQ(write_state->stopped, 0u);
  EXPECT_EQ(write_state->values + write_state->errors, 1u);
  if (write_state->errors == 1u) {
    EXPECT_EQ(write_state->error,
              std::make_error_code(std::errc::operation_canceled));
  }
}

TEST(SslDuplexTest, concurrent_read_and_shutdown_half_close) {
  ssl_pair_contexts contexts;
  auto client_state = std::make_shared<transport_state>();
  auto server_state = std::make_shared<transport_state>();
  mock_stream client{recording_transport{client_state}, contexts.client};
  mock_stream server{recording_transport{server_state}, contexts.server};
  inline_scheduler scheduler;

  ASSERT_NO_FATAL_FAILURE(handshake_mock_pair(scheduler, client, *client_state,
                                              server, *server_state));
  client_state->reset_stats();
  server_state->reset_stats();

  constexpr std::string_view final_msg = "final message before close";
  std::string server_recv(final_msg.size(), '\0');

  // Start server.async_shutdown first so its close_notify write is in flight.
  auto server_shutdown_res = std::make_shared<op_result>();
  auto server_shutdown_op = bexec::connect(
      server.async_shutdown(scheduler), result_receiver{server_shutdown_res});
  bexec::start(server_shutdown_op);
  ASSERT_EQ(server_state->current_inflight_writes, 1u);

  // Start server.async_read_some concurrently while close_notify is in flight.
  auto server_read_res = std::make_shared<op_result>();
  auto server_read_op = bexec::connect(
      server.async_read_some(
          scheduler, bnio::buffer(server_recv.data(), server_recv.size())),
      result_receiver{server_read_res});
  bexec::start(server_read_op);

  EXPECT_LE(server_state->max_inflight_writes, 1u);
  if (server_state->max_inflight_writes > 1u) {
    return;
  }

  // Client sends final plaintext then close_notify.
  auto client_write_res = std::make_shared<op_result>();
  auto client_write_op = bexec::connect(
      client.async_write(scheduler,
                         bnio::buffer(final_msg.data(), final_msg.size())),
      result_receiver{client_write_res});
  bexec::start(client_write_op);
  drain_writes_to_peer(*client_state, *server_state);
  ASSERT_EQ(client_write_res->values, 1u) << client_write_res->error.message();

  auto client_shutdown_res = std::make_shared<op_result>();
  auto client_shutdown_op = bexec::connect(
      client.async_shutdown(scheduler), result_receiver{client_shutdown_res});
  bexec::start(client_shutdown_op);

  pump_pair(*client_state, *server_state, [&] {
    return server_shutdown_res->done() && server_read_res->done() &&
           client_shutdown_res->done();
  });

  EXPECT_LE(server_state->max_inflight_writes, 1u);
  EXPECT_LE(client_state->max_inflight_writes, 1u);
  EXPECT_EQ(server_shutdown_res->values, 1u)
      << server_shutdown_res->error.message();
  EXPECT_EQ(client_shutdown_res->values, 1u)
      << client_shutdown_res->error.message();
  EXPECT_EQ(server_read_res->values, 1u) << server_read_res->error.message();
  if (server_read_res->bytes > 0) {
    EXPECT_EQ(server_recv.substr(0, server_read_res->bytes),
              final_msg.substr(0, server_read_res->bytes));
  }
}

}  // namespace
