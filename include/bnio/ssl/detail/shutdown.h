/**
 * @file shutdown.h
 * @brief SSL shutdown async operation.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_SHUTDOWN_H_
#define BNIO_SSL_DETAIL_SHUTDOWN_H_

#include <bnio/ssl/base/errors.h>
#include <bnio/ssl/detail/state_machine.h>

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

template <class Scheduler, class NextLayer, class Receiver>
class shutdown_operation
    : public operation_base<shutdown_operation<Scheduler, NextLayer, Receiver>,
                            Scheduler, NextLayer, Receiver> {
 public:
  using base =
      operation_base<shutdown_operation<Scheduler, NextLayer, Receiver>,
                     Scheduler, NextLayer, Receiver>;

  using base::base;

  void on_start() noexcept { this->kick(resume_action::shutdown); }

  void resume(resume_action action) noexcept {
    if (action != resume_action::shutdown) {
      this->post_complete_value(
          std::make_error_code(std::errc::protocol_error));
      return;
    }
    bnio::ssl::base::clear_errors();
    const int result = SSL_shutdown(native_ssl(*this->stream_));
    if (result == 1) {
      this->flush_then(resume_action::finish);
      return;
    }
    if (result == 0) {
      this->flush_then(resume_action::shutdown);
      return;
    }
    this->handle_ssl_error_value(
        SSL_get_error(native_ssl(*this->stream_), result),
        resume_action::shutdown);
  }
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_SHUTDOWN_H_
