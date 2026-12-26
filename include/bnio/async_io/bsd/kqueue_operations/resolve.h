/**
 * @file resolve.h
 * @brief kqueue DNS resolve operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_RESOLVE_H_
#define BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_RESOLVE_H_

#include <bnio/async_io/bsd/kqueue_context_base.h>
#include <bnio/async_io/dns.h>
#include <bnio/common/status_value.h>
#include <bnio/common/stop_requested.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::bsd_native {

/** Posts a synchronous DNS query onto a kqueue_context. */
template <class Receiver>
class kqueue_resolve_operation : public kqueue_operation_base {
 public:
  /** Binds the context, query, result view, and receiver. */
  kqueue_resolve_operation(kqueue_context& context,
                           bnio::async_io::dns_query query,
                           bnio::async_io::dns_result_view result,
                           Receiver receiver)
      : context_(&context),
        query_(std::move(query)),
        result_(result),
        receiver_(std::move(receiver)) {}

  /** Copy construction is disabled: operations are queued intrusively. */
  kqueue_resolve_operation(const kqueue_resolve_operation&) = delete;

  /** Copy assignment is disabled for the same reason. */
  kqueue_resolve_operation& operator=(const kqueue_resolve_operation&) = delete;

  /** Move construction is disabled for the same reason. */
  kqueue_resolve_operation(kqueue_resolve_operation&&) = delete;

  /** Move assignment is disabled for the same reason. */
  kqueue_resolve_operation& operator=(kqueue_resolve_operation&&) = delete;

  /** Destroys the operation without delivering a signal. */
  ~kqueue_resolve_operation() noexcept override = default;

  /**
   * Posts the operation to the run loop. The stop token is sampled here: a
   * canceled token selects set_stopped. Resolve runs on the CPU queue,
   * which io_context::stop() does not abort, so the stop channel can only
   * originate from this pre-check.
   */
  void start() noexcept {
    stopped_ = bnio::detail::stop_requested(receiver_);
    (void)context_->post(*this);
  }

  /** Delivers cancellation sampled at start or runs the queued lookup. */
  void execute() noexcept override {
    if (stopped_) {
      bexec::set_stopped(std::move(receiver_));
      return;
    }
    std::size_t count = 0;
    const std::error_code ec =
        bnio::async_io::resolve_dns(query_, result_, count);
    bnio::detail::set_status_value(std::move(receiver_), ec, count);
  }

 private:
  kqueue_context* context_;
  bnio::async_io::dns_query query_;
  bnio::async_io::dns_result_view result_;
  std::remove_cvref_t<Receiver> receiver_;
  bool stopped_ = false;
};

/** Sender returned by kqueue_context DNS resolution APIs. */
class kqueue_resolve_sender {
 public:
  /**
   * set_value(ec, count) is the universal exit (success or resolver
   * failure); set_stopped fires when the stop token is already canceled at
   * start(). Resolve runs on the CPU queue, which io_context::stop() does
   * not abort, so no operation_canceled payload is produced.
   */
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  /** Creates a DNS sender for a context and query. */
  kqueue_resolve_sender(kqueue_context& context,
                        bnio::async_io::dns_query query,
                        bnio::async_io::dns_result_view result)
      : context_(&context), query_(std::move(query)), result_(result) {}

  /** Connects an rvalue sender, moving the query into the operation. */
  template <class Receiver>
  auto connect(Receiver receiver) && {
    return kqueue_resolve_operation<std::remove_cvref_t<Receiver>>(
        *context_, std::move(query_), result_, std::move(receiver));
  }

  /** Connects an lvalue sender, copying the query into the operation. */
  template <class Receiver>
  auto connect(Receiver receiver) const& {
    return kqueue_resolve_operation<std::remove_cvref_t<Receiver>>(
        *context_, query_, result_, std::move(receiver));
  }

 private:
  kqueue_context* context_;
  bnio::async_io::dns_query query_;
  bnio::async_io::dns_result_view result_;
};

/** @cond BNIO_DETAIL */

inline auto kqueue_context::async_resolve(
    bnio::async_io::dns_query query, bnio::async_io::dns_result_view result) {
  return kqueue_resolve_sender(*this, std::move(query), result);
}

inline auto kqueue_context::async_resolve(
    std::string_view host, std::string_view service,
    bnio::async_io::dns_result_view result) {
  return async_resolve(bnio::async_io::dns_query(host, service), result);
}

/** @endcond */

}  // namespace bnio::async_io::bsd_native

#endif  // BNIO_ASYNC_IO_BSD_KQUEUE_OPERATIONS_RESOLVE_H_
