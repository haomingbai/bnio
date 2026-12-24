/**
 * @file resolve.h
 * @brief CPU-queued DNS sender shared by the POSIX schedulers.
 */

#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_RESOLVE_H_
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#include <bnio/detail/status_value.h>
#include <bnio/io_context.h>
#else
#define BNIO_DETAIL_POSIX_IO_CONTEXT_RESOLVE_H_

#include <bnio/async_io/dns/resolve.h>

#include <system_error>
#include <type_traits>
#include <utility>

namespace bnio::detail {

template <io_context::schedule_kind Kind, class Receiver>
class resolve_operation : public native_operation_base {
 public:
  resolve_operation(io_context& context, async_io::dns_query query,
                    async_io::dns_result_view result, Receiver receiver)
      : context_(&context),
        query_(std::move(query)),
        result_(result),
        receiver_(std::move(receiver)) {}

  void start() noexcept {
    // Publish the snapshot with the operation. A worker can execute and
    // destroy this operation as soon as the queue accepts it.
    canceled_at_start_ = detail::stop_requested(receiver_);
    if (!schedule_policy<Kind>::publish_cpu(*context_, *this)) {
      // Rejected work has no queue owner. Use the same arbitration inline.
      execute();
    }
  }

  void execute() noexcept override {
    // A stop drain and a worker must both notice cancellation while queued.
    if (canceled_at_start_ || detail::stop_requested(receiver_)) {
      bexec::set_stopped(std::move(receiver_));
      return;
    }

    if (context_->is_stopped()) {
      bexec::set_value(std::move(receiver_),
                       std::make_error_code(std::errc::operation_canceled),
                       std::size_t{0});
      return;
    }

    // Past both checks the synchronous resolver owns the borrowed output
    // until it returns. A later stop cannot replace its result.
    std::size_t count = 0;
    const std::error_code ec = async_io::resolve_dns(query_, result_, count);
    bnio::detail::set_status_value(std::move(receiver_), ec, count);
  }

 private:
  io_context* context_;
  async_io::dns_query query_;
  async_io::dns_result_view result_;
  std::remove_cvref_t<Receiver> receiver_;
  bool canceled_at_start_ = false;
};

template <io_context::schedule_kind Kind = io_context::schedule_kind::post>
class resolve_sender {
 public:
  using completion_signatures = bexec::completion_signatures<
      bexec::set_value_t(std::error_code, std::size_t), bexec::set_stopped_t()>;

  resolve_sender(io_context& context, async_io::dns_query query,
                 async_io::dns_result_view result)
      : context_(&context), query_(std::move(query)), result_(result) {}

  template <class Receiver>
  auto connect(Receiver receiver) && {
    return resolve_operation<Kind, std::remove_cvref_t<Receiver> >(
        *context_, std::move(query_), result_, std::move(receiver));
  }

  template <class Receiver>
  auto connect(Receiver receiver) const& {
    return resolve_operation<Kind, std::remove_cvref_t<Receiver> >(
        *context_, query_, result_, std::move(receiver));
  }

 private:
  io_context* context_;
  async_io::dns_query query_;
  async_io::dns_result_view result_;
};

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_CLASS_H_
#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_RESOLVE_H_
