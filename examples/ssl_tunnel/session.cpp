#include "session.hpp"

#include <bnio/buffer.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <bexec/bexec.hpp>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

#include "task_helpers.hpp"
#include "tls.hpp"

namespace ssl_tunnel {
namespace {

constexpr auto k_cell_period = std::chrono::milliseconds(10);
constexpr auto k_chat_period = std::chrono::milliseconds(25);
constexpr std::size_t k_chat_payload_size = 253;
constexpr std::size_t k_max_pending_input = 1024 * 1024;

enum class chat_kind : std::uint8_t {
  padding = 0,
  data = 1,
  goodbye = 2,
};

void set_kind(std::array<std::byte, 256>& record, chat_kind kind,
              std::size_t size) noexcept {
  record[0] = static_cast<std::byte>(kind);
  record[1] = static_cast<std::byte>((size >> 8U) & 0xffU);
  record[2] = static_cast<std::byte>(size & 0xffU);
}

[[nodiscard]] std::size_t record_size(
    const std::array<std::byte, 256>& record) noexcept {
  return (std::to_integer<std::size_t>(record[1]) << 8U) |
         std::to_integer<std::size_t>(record[2]);
}

[[nodiscard]] std::string exception_message(
    const std::exception_ptr& error) noexcept {
  if (!error) return "unknown exception";
  try {
    std::rethrow_exception(error);
  } catch (const std::exception& exception) {
    return exception.what();
  } catch (...) {
    return "unknown exception";
  }
}

}  // namespace

class chat_session::task_receiver {
 public:
  task_receiver(chat_session& owner, std::string_view stage) noexcept
      : owner_(&owner), stage_(stage) {}

  void set_value() noexcept {}

  void set_stopped() noexcept {
    if (!owner_->finishing_ && !owner_->succeeded_) {
      owner_->fail(stage_, std::make_error_code(std::errc::operation_canceled));
    }
  }

  void set_error(std::exception_ptr error) noexcept {
    if (!owner_->finishing_) {
      std::cerr << "ssl tunnel " << stage_ << ": " << exception_message(error)
                << '\n';
      owner_->fail(stage_, std::make_error_code(std::errc::io_error));
    }
  }

 private:
  chat_session* owner_;
  std::string_view stage_;
};

chat_session::chat_session(bnio::io_context& context, options config,
                           bnio::tcp_socket socket,
                           bnio::ssl::context& outer_context,
                           bnio::ssl::context& inner_context)
    : context_(context),
      config_(std::move(config)),
      outer_(std::move(socket), outer_context),
      inner_(obfuscated_stream{}, inner_context),
      cell_timer_(context),
      chat_timer_(context),
      finish_timer_(context) {}

void chat_session::start() noexcept {
  if (!outer_.valid() || !inner_.valid()) {
    fail("stream creation", bnio::ssl::base::make_no_ssl_error());
    return;
  }

  std::error_code error =
      configure_peer(outer_.native_handle().native_handle(), config_, false);
  if (!error) {
    error =
        configure_peer(inner_.native_handle().native_handle(), config_, true);
  }
  if (error) {
    fail("peer setup", error);
    return;
  }

  operations_.start(outer_handshake_task(), task_receiver{*this, "outer TLS"});
}

void chat_session::fail(std::string_view stage,
                        std::error_code error) noexcept {
  if (finishing_ || succeeded_) return;
  finishing_ = true;
  std::cerr << "ssl tunnel " << stage << " failed: " << error.message() << '\n';
  inner_.next_layer().fail(error);
  (void)outer_.next_layer().close();
  (void)context_.stop();
}

void chat_session::finish_when_drained() {
  operations_.start(finish_task(), task_receiver{*this, "finish"});
}

void chat_session::stdin_data(const char* data, std::size_t size) {
  constexpr std::size_t kMaxPendingInput = k_max_pending_input;
  const std::size_t pending = pending_input_.size() - input_offset_;
  if (size > kMaxPendingInput - std::min(pending, kMaxPendingInput)) {
    throw std::length_error("more than 1 MiB of chat input is queued");
  }
  if (input_offset_ != 0 && input_offset_ * 2 >= pending_input_.size()) {
    pending_input_.erase(0, input_offset_);
    input_offset_ = 0;
  }
  pending_input_.append(data, size);
}

std::array<std::byte, 256> chat_session::make_chat_record() {
  std::array<std::byte, 256> record{};
  record.fill(std::byte{0x6d});

  const std::size_t available = pending_input_.size() - input_offset_;
  if (available != 0) {
    const std::size_t size = std::min(available, k_chat_payload_size);
    set_kind(record, chat_kind::data, size);
    std::memcpy(record.data() + 3, pending_input_.data() + input_offset_, size);
    input_offset_ += size;
    if (input_offset_ == pending_input_.size()) {
      pending_input_.clear();
      input_offset_ = 0;
    }
    ++sent_chat_data_;
  } else if (stdin_eof_) {
    set_kind(record, chat_kind::goodbye, 0);
  } else {
    set_kind(record, chat_kind::padding, 0);
    ++sent_chat_padding_;
  }
  return record;
}

void chat_session::read_chat_record(const std::array<std::byte, 256>& record) {
  const auto kind =
      static_cast<chat_kind>(std::to_integer<std::uint8_t>(record[0]));
  const std::size_t size = record_size(record);
  if (kind == chat_kind::padding && size == 0) {
    ++received_chat_padding_;
    return;
  }
  if (kind == chat_kind::data && size != 0 && size <= k_chat_payload_size) {
    ++received_chat_data_;
    std::cout.write(reinterpret_cast<const char*>(record.data() + 3),
                    static_cast<std::streamsize>(size));
    std::cout.flush();
    return;
  }
  if (kind == chat_kind::goodbye && size == 0) {
    remote_goodbye_ = true;
    maybe_finish();
    return;
  }
  fail("chat frame", std::make_error_code(std::errc::protocol_error));
}

void chat_session::maybe_finish() {
  if (local_goodbye_ && remote_goodbye_ && !finishing_) {
    if (!finish_started_) {
      finish_started_ = true;
      finish_when_drained();
    }
  }
}

void chat_session::print_statistics() const noexcept {
  const auto& tunnel = inner_.next_layer();
  std::cerr << "sent data=" << sent_chat_data_
            << " padding=" << sent_chat_padding_
            << " received data=" << received_chat_data_
            << " padding=" << received_chat_padding_ << '\n';
  std::cerr << "cells sent data=" << tunnel.sent_data()
            << " padding=" << tunnel.sent_padding()
            << " received data=" << tunnel.received_data()
            << " padding=" << tunnel.received_padding() << '\n';
}

bexec::task<void> chat_session::outer_handshake_task() {
  const auto error = co_await outer_.async_handshake(
      context_.get_post_scheduler(), config_.side == role::server
                                         ? bnio::ssl::handshake_type::server
                                         : bnio::ssl::handshake_type::client);
  if (error) {
    fail("outer TLS handshake", error);
    co_return;
  }

  std::cerr << "outer TLS ready\n";
  operations_.start(pump_task(), task_receiver{*this, "cell pump"});
  operations_.start(inner_handshake_task(), task_receiver{*this, "inner TLS"});
}

bexec::task<void> chat_session::inner_handshake_task() {
  const auto error = co_await inner_.async_handshake(
      context_.get_post_scheduler(), config_.side == role::server
                                         ? bnio::ssl::handshake_type::server
                                         : bnio::ssl::handshake_type::client);
  if (error) {
    fail("inner TLS handshake", error);
    co_return;
  }

  std::cerr << "chat ready\n";
  operations_.start(stdin_task(), task_receiver{*this, "stdin"});
  operations_.start(chat_write_task(), task_receiver{*this, "chat write"});
  operations_.start(chat_read_task(), task_receiver{*this, "chat read"});
}

bexec::task<void> chat_session::pump_task() {
  auto& tunnel = inner_.next_layer();
  std::array<std::byte, obfuscated_stream::frame_size> incoming{};

  while (!finishing_) {
    (void)cell_timer_.expires_after(k_cell_period);
    const auto timer_error = co_await cell_timer_.async_wait();
    if (timer_error) {
      if (!finishing_) fail("cell timer", timer_error);
      co_return;
    }

    pump_busy_ = true;
    const auto outgoing = tunnel.make_cell();
    const auto write = co_await await_io(outer_.async_write(
        context_.get_post_scheduler(),
        bnio::const_buffer(outgoing.data(), outgoing.size())));
    if (write.error) {
      pump_busy_ = false;
      if (!finishing_) fail("outer TLS write", write.error);
      co_return;
    }

    std::size_t offset = 0;
    while (offset < incoming.size()) {
      const auto read = co_await await_io(outer_.async_read_some(
          context_.get_post_scheduler(),
          bnio::mutable_buffer(incoming.data() + offset,
                               incoming.size() - offset)));
      if (read.error || read.size == 0) {
        pump_busy_ = false;
        if (!finishing_) {
          fail("outer TLS read",
               read.error ? read.error
                          : std::make_error_code(std::errc::connection_reset));
        }
        co_return;
      }
      offset += read.size;
    }

    const auto accept_error = tunnel.accept_cell(incoming);
    pump_busy_ = false;
    if (accept_error) {
      if (!finishing_) fail("tunnel frame", accept_error);
      co_return;
    }
    if (tunnel.close_complete()) co_return;
  }
}

bexec::task<void> chat_session::chat_write_task() {
  while (!finishing_ && !local_goodbye_) {
    (void)chat_timer_.expires_after(k_chat_period);
    const auto timer_error = co_await chat_timer_.async_wait();
    if (timer_error) {
      if (!finishing_) fail("chat timer", timer_error);
      co_return;
    }

    const auto record = make_chat_record();
    const auto kind =
        static_cast<chat_kind>(std::to_integer<std::uint8_t>(record[0]));
    const auto write = co_await await_io(
        inner_.async_write(context_.get_post_scheduler(),
                           bnio::const_buffer(record.data(), record.size())));
    if (write.error || write.size != record.size()) {
      if (!finishing_) {
        fail("inner TLS write",
             write.error ? write.error
                         : std::make_error_code(std::errc::io_error));
      }
      co_return;
    }
    if (kind == chat_kind::goodbye) {
      local_goodbye_ = true;
      maybe_finish();
    }
  }
}

bexec::task<void> chat_session::chat_read_task() {
  while (!finishing_ && !remote_goodbye_) {
    const auto read = co_await await_io(inner_.async_read_some(
        context_.get_post_scheduler(),
        bnio::mutable_buffer(chat_read_buffer_.data() + chat_read_offset_,
                             chat_read_buffer_.size() - chat_read_offset_)));
    if (read.error || read.size == 0) {
      if (!finishing_) {
        fail("inner TLS read",
             read.error ? read.error
                        : std::make_error_code(std::errc::connection_reset));
      }
      co_return;
    }
    chat_read_offset_ += read.size;
    if (chat_read_offset_ == chat_read_buffer_.size()) {
      read_chat_record(chat_read_buffer_);
      chat_read_offset_ = 0;
    }
  }
}

bexec::task<void> chat_session::stdin_task() {
  constexpr int kInputDescriptor = 0;
  std::array<char, 4096> buffer{};
  const bnio::async_io::descriptor_view input(kInputDescriptor);

  while (!finishing_ && !stdin_eof_) {
    const auto polled = co_await await_poll(
        context_.get_post_scheduler().async_poll(input, POLLIN | POLLHUP));
    if (polled.error) {
      if (!finishing_) fail("stdin poll", polled.error);
      co_return;
    }
    if ((polled.events & (POLLIN | POLLHUP)) == 0) continue;

    for (;;) {
      const ssize_t count =
          ::read(kInputDescriptor, buffer.data(), buffer.size());
      if (count > 0) {
        stdin_data(buffer.data(), static_cast<std::size_t>(count));
        break;
      }
      if (count == 0) {
        stdin_eof_ = true;
        break;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      fail("stdin read", {errno, std::generic_category()});
      co_return;
    }
  }
}

bexec::task<void> chat_session::finish_task() {
  const auto inner_shutdown_error =
      co_await inner_.async_shutdown(context_.get_post_scheduler());
  if (inner_shutdown_error) {
    if (!succeeded_) fail("inner TLS shutdown", inner_shutdown_error);
    co_return;
  }

  while (pump_busy_ || inner_.next_layer().pending_bytes() != 0) {
    (void)finish_timer_.expires_after(std::chrono::milliseconds(10));
    const auto error = co_await finish_timer_.async_wait();
    if (error) {
      if (!succeeded_) fail("finish timer", error);
      co_return;
    }
  }

  inner_.next_layer().request_close();
  while (!inner_.next_layer().close_complete()) {
    (void)finish_timer_.expires_after(std::chrono::milliseconds(10));
    const auto error = co_await finish_timer_.async_wait();
    if (error) {
      if (!succeeded_) fail("finish timer", error);
      co_return;
    }
  }

  const auto outer_shutdown_error =
      co_await outer_.async_shutdown(context_.get_post_scheduler());
  if (outer_shutdown_error) {
    if (!succeeded_) fail("outer TLS shutdown", outer_shutdown_error);
    co_return;
  }

  finishing_ = true;
  succeeded_ = true;
  print_statistics();
  inner_.next_layer().fail(std::make_error_code(std::errc::operation_canceled));
  (void)outer_.next_layer().close();
  (void)context_.stop();
}

}  // namespace ssl_tunnel
