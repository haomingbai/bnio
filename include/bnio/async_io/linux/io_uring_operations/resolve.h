/**
 * @file resolve.h
 * @brief io_uring DNS resolve operations.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RESOLVE_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RESOLVE_H_

#include <bnio/async_io/dns.h>
#include <bnio/async_io/linux/io_uring_context_base.h>
#include <bnio/common/status_value.h>
#include <bnio/common/stop_requested.h>

#include <bexec/completion_signatures.hpp>
#include <bexec/receiver.hpp>
#include <cstddef>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::async_io::linux_native {

/**
 * Posts a synchronous DNS query onto an io_uring_context run loop.
 */
template <class Receiver>
class io_uring_resolve_operation : public io_uring_operation_base {
 public:
  /**
   * Creates a DNS resolution operation for a context and query.
   */
  io_uring_resolve_operation(io_uring_context& context,
                             bnio::async_io::dns_query query,
                             bnio::async_io::dns_result_view result,
                             Receiver receiver)
      : context_(&context),
        query_(std::move(query)),
        result_(result),
        receiver_(std::move(receiver)) {}

  /**
   * Copy construction is disabled because operations are queued intrusively.
   */
  io_uring_resolve_operation(const io_uring_resolve_operation&) = delete;

  /**
   * Copy assignment is disabled because operations are queued intrusively.
   */
  io_uring_resolve_operation& operator=(const io_uring_resolve_operation&) =
      delete;

  /**
   * Move construction is disabled because operations are queued intrusively.
   */
  io_uring_resolve_operation(io_uring_resolve_operation&&) = delete;

  /**
   * Move assignment is disabled because operations are queued intrusively.
   */
  io_uring_resolve_operation& operator=(io_uring_resolve_operation&&) = delete;

  /**
   * Destroys the operation without delivering an additional signal.
   */
  ~io_uring_resolve_operation() noexcept override = default;

  /**
   * Posts this operation to the run loop.
   *
   * A stop token cancelled at start completes through set_stopped();
   * resolve runs on the CPU queue, which io_context::stop() does not
   * abort, so no other path yields a stopped completion.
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
  io_uring_context* context_;
  bnio::async_io::dns_query query_;
  bnio::async_io::dns_result_view result_;
  std::remove_cvref_t<Receiver> receiver_;
  bool stopped_ = false;
};

/**
 * Sender returned by io_uring_context DNS resolution APIs.
 */
class io_uring_resolve_sender {
 public:
  /**
   * Completion signatures produced by a DNS resolution sender.
   *
   * set_value(ec, count) is the universal exit; set_stopped is emitted
   * only when the receiver's stop token was cancelled at start(). The
   * CPU-queue resolve is not aborted by io_context::stop().
   */
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  /**
   * Creates a DNS sender for a context and query.
   */
  io_uring_resolve_sender(io_uring_context& context,
                          bnio::async_io::dns_query query,
                          bnio::async_io::dns_result_view result)
      : context_(&context), query_(std::move(query)), result_(result) {}

  /**
   * Connects an rvalue DNS sender to a receiver, moving the query.
   */
  template <class Receiver>
  auto connect(Receiver receiver) && {
    return io_uring_resolve_operation<std::remove_cvref_t<Receiver>>(
        *context_, std::move(query_), result_, std::move(receiver));
  }

  /**
   * Connects an lvalue DNS sender to a receiver, copying the query.
   */
  template <class Receiver>
  auto connect(Receiver receiver) const& {
    return io_uring_resolve_operation<std::remove_cvref_t<Receiver>>(
        *context_, query_, result_, std::move(receiver));
  }

 private:
  io_uring_context* context_;
  bnio::async_io::dns_query query_;
  bnio::async_io::dns_result_view result_;
};

/** @cond BNIO_DETAIL */

inline auto io_uring_context::async_resolve(
    bnio::async_io::dns_query query, bnio::async_io::dns_result_view result) {
  return io_uring_resolve_sender(*this, std::move(query), result);
}

inline auto io_uring_context::async_resolve(
    std::string_view host, std::string_view service,
    bnio::async_io::dns_result_view result) {
  return async_resolve(bnio::async_io::dns_query(host, service), result);
}

/** @endcond */

}  // namespace bnio::async_io::linux_native

#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_RESOLVE_H_
