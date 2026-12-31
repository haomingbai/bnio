/**
 * @file operation.h
 * @brief Coordinated SSL read/write operation state.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
#define BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_

#include <bnio/common/status_value.h>
#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/coordinated_operation.h>
#include <bnio/ssl/detail/read_write/state.h>

#include <bexec/receiver.hpp>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Scheduler, class NextLayer, class Holder, class Receiver,
          application_io Application, bool CompleteBuffer>
class io_operation : private coordinated_operation_base<
                         io_operation<Scheduler, NextLayer, Holder, Receiver,
                                      Application, CompleteBuffer>,
                         Scheduler, NextLayer, Receiver> {
  using base_type = coordinated_operation_base<
      io_operation<Scheduler, NextLayer, Holder, Receiver, Application,
                   CompleteBuffer>,
      Scheduler, NextLayer, Receiver>;
  friend base_type;

 public:
  static constexpr std::size_t k_coalesce_limit = 40 * 1024;

  static constexpr bool nothrow_connect =
      base_type::nothrow_base_move &&
      std::is_nothrow_move_constructible_v<Holder>;

  io_operation(Scheduler&& scheduler, bnio::ssl::stream<NextLayer>& stream,
               Holder&& buffer, Receiver&& receiver) noexcept(nothrow_connect)
      : base_type(std::move(scheduler), stream, std::move(receiver),
                  Application == application_io::read, false),
        buffer_(std::move(buffer)) {}

  io_operation(const io_operation&) = delete;
  io_operation& operator=(const io_operation&) = delete;
  io_operation(io_operation&&) = delete;
  io_operation& operator=(io_operation&&) = delete;

  void start() noexcept {
    if (bnio::detail::stop_requested(this->receiver_)) {
      complete_stopped();
      return;
    }
    if (buffer_.size() == 0) {
      complete_value(base::empty_error_code, 0);
      return;
    }
    if (!this->stream_->valid()) {
      complete_value(base::make_no_ssl_error(), 0);
      return;
    }
    if constexpr (Application == application_io::read) {
      this->submit_read();
    } else {
      this->submit_write();
    }
  }

 private:
  void step_ssl() noexcept {
    if (bnio::detail::stop_requested(this->receiver_)) {
      this->stopped = true;
      this->wait = op_wait::done;
      return;
    }
    auto& coord = this->stream_->coordinator();
    SSL* const ssl = coord.ssl();
    if constexpr (Application == application_io::read) {
      step_read(coord, ssl);
    } else {
      step_write(coord, ssl);
    }
  }

  void step_read(stream_coordinator& coord, SSL* ssl) noexcept {
    const std::uint64_t before = coord.tx_queued();
    coord.ensure_errors_cleared();
    const int result =
        SSL_read(ssl, buffer_.data(), bounded_int_size(buffer_.size()));
    this->record_tx_target(coord, before);
    if (result > 0) {
      bytes_ = static_cast<std::size_t>(result);
      this->finish_or_flush(coord, base::empty_error_code);
      return;
    }
    this->handle_ssl_error(coord, ssl, result, base::empty_error_code,
                           /*flush_on_zero_return=*/true,
                           /*flush_on_fatal=*/false);
  }

  void step_write(stream_coordinator& coord, SSL* ssl) noexcept {
    const auto* data = static_cast<const char*>(buffer_.data());
    for (;;) {
      const std::size_t remaining = buffer_.size() - bytes_;
      const std::uint64_t before = coord.tx_queued();
      coord.ensure_errors_cleared();
      const int result =
          SSL_write(ssl, data + bytes_, bounded_int_size(remaining));
      this->record_tx_target(coord, before);
      if (result > 0) {
        bytes_ += static_cast<std::size_t>(result);
        if constexpr (CompleteBuffer) {
          if (bytes_ < buffer_.size()) {
            if (BIO_ctrl_pending(coord.write_bio()) >= k_coalesce_limit) {
              this->wait = op_wait::wait_tx_space;
              return;
            }
            continue;
          }
        }
        this->finish_or_flush(coord, base::empty_error_code);
        return;
      }
      this->handle_ssl_error(coord, ssl, result,
                             std::make_error_code(std::errc::broken_pipe),
                             /*flush_on_zero_return=*/false,
                             /*flush_on_fatal=*/false);
      return;
    }
  }

  void deliver() noexcept {
    if (this->stopped) {
      complete_stopped();
    } else {
      complete_value(this->ec, bytes_);
    }
  }

  void complete_value(std::error_code error, std::size_t bytes) noexcept {
    if constexpr (Application == application_io::read) {
      buffer_.commit(bytes);
    }
    bnio::detail::set_status_value(std::move(this->receiver_), error, bytes);
  }

  void complete_stopped() noexcept {
    if constexpr (Application == application_io::read) {
      buffer_.commit(0);
    }
    bexec::set_stopped(std::move(this->receiver_));
  }

  Holder buffer_;
  std::size_t bytes_ = 0;
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_READ_WRITE_OPERATION_H_
