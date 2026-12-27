#pragma once

#include <bnio/bnio.h>
#include <bnio/ssl.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

#include "obfuscated_stream.hpp"
#include "operation_registry.hpp"
#include "options.hpp"

namespace ssl_tunnel {

/** Owns one client or server session for the nested TLS tunnel example. */
class chat_session {
 public:
  /** Creates the outer TCP/TLS and inner TLS stream owners. */
  chat_session(bnio::io_context& context, options config,
               bnio::tcp_socket socket, bnio::ssl::context& outer_context,
               bnio::ssl::context& inner_context);

  chat_session(const chat_session&) = delete;
  chat_session& operator=(const chat_session&) = delete;

  /** Begins TLS handshakes and the session tasks. */
  void start() noexcept;
  /** Returns whether the session completed successfully. */
  [[nodiscard]] bool succeeded() const noexcept { return succeeded_; }

 private:
  void fail(std::string_view stage, std::error_code error) noexcept;
  void finish_when_drained();
  void stdin_data(const char* data, std::size_t size);
  [[nodiscard]] std::array<std::byte, 256> make_chat_record();
  void read_chat_record(const std::array<std::byte, 256>& record);
  void maybe_finish();
  void print_statistics() const noexcept;

  bnio::io_context& context_;
  options config_;
  bnio::ssl::tcp::stream<> outer_;
  bnio::ssl::tcp::stream<obfuscated_stream> inner_;
  bnio::steady_timer cell_timer_;
  bnio::steady_timer chat_timer_;
  bnio::steady_timer finish_timer_;
  operation_registry operations_;
  std::array<std::byte, 256> chat_read_buffer_{};
  std::size_t chat_read_offset_ = 0;
  std::string pending_input_;
  std::size_t input_offset_ = 0;
  std::uint64_t sent_chat_data_ = 0;
  std::uint64_t sent_chat_padding_ = 0;
  std::uint64_t received_chat_data_ = 0;
  std::uint64_t received_chat_padding_ = 0;
  bool stdin_eof_ = false;
  bool local_goodbye_ = false;
  bool remote_goodbye_ = false;
  bool pump_busy_ = false;
  bool finish_started_ = false;
  bool finishing_ = false;
  bool succeeded_ = false;

  class task_receiver;
  friend class task_receiver;

  [[nodiscard]] bexec::task<void> outer_handshake_task();
  [[nodiscard]] bexec::task<void> inner_handshake_task();
  [[nodiscard]] bexec::task<void> pump_task();
  [[nodiscard]] bexec::task<void> chat_read_task();
  [[nodiscard]] bexec::task<void> chat_write_task();
  [[nodiscard]] bexec::task<void> stdin_task();
  [[nodiscard]] bexec::task<void> finish_task();
};

}  // namespace ssl_tunnel
