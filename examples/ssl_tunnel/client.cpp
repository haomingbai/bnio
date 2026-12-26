#include <bnio/bnio.h>
#include <bnio/ssl.h>

#include <array>
#include <bexec/bexec.hpp>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "operation_registry.hpp"
#include "session.hpp"
#include "task_helpers.hpp"
#include "tls.hpp"

namespace ssl_tunnel {
namespace {

struct resolve_result {
  std::error_code error;
  std::size_t count = 0;
};

class client {
 public:
  client(bnio::io_context& context, options config)
      : context_(context),
        config_(std::move(config)),
        outer_context_(make_tls_context(config_, false)),
        inner_context_(make_tls_context(config_, true)) {}

  void start() { operations_.start(connect_task(), completion{this}); }

  [[nodiscard]] int result() const noexcept {
    return session_ != nullptr && session_->succeeded() ? 0 : 1;
  }

 private:
  class completion {
   public:
    explicit completion(client* owner) noexcept : owner_(owner) {}
    void set_value() noexcept {}
    void set_stopped() noexcept {
      if (!owner_->context_.is_stopped()) {
        owner_->fail("connect",
                     std::make_error_code(std::errc::operation_canceled));
      }
    }
    void set_error(std::exception_ptr error) noexcept {
      owner_->fail("connect", std::make_error_code(std::errc::io_error));
      try {
        if (error) std::rethrow_exception(error);
      } catch (const std::exception& exception) {
        std::cerr << "ssl tunnel connect: " << exception.what() << '\n';
      } catch (...) {
      }
    }

   private:
    client* owner_;
  };

  void fail(const char* stage, std::error_code error) noexcept {
    if (failed_) return;
    failed_ = true;
    std::cerr << "ssl tunnel " << stage << " failed: " << error.message()
              << '\n';
    (void)context_.stop();
  }

  bexec::task<void> connect_task() {
    endpoints_.fill({});
    auto query = bnio::dns_query(config_.address,
                                 static_cast<std::uint16_t>(config_.port));
    query.set_transport(bnio::dns_transport::tcp);
    const auto resolved = co_await bexec::then(
        context_.get_post_scheduler().async_resolve(
            std::move(query), bnio::dns_result_view(endpoints_)),
        [](std::error_code error, std::size_t count) {
          return resolve_result{error, count};
        });
    if (resolved.error || resolved.count == 0) {
      fail("resolve", resolved.error
                          ? resolved.error
                          : std::make_error_code(std::errc::host_unreachable));
      co_return;
    }

    std::error_code last_error =
        std::make_error_code(std::errc::address_not_available);
    const auto scheduler = context_.get_post_scheduler();
    for (std::size_t index = 0; index < resolved.count; ++index) {
      const auto endpoint = endpoints_[index];
      (void)socket_.close();
      const auto protocol = endpoint.version() == bnio::ip::address::version::v6
                                ? bnio::ip::tcp::v6()
                                : bnio::ip::tcp::v4();
      last_error = socket_.open(protocol);
      if (last_error) continue;

      std::cerr << "connecting to " << config_.address << ':' << config_.port
                << '\n';
      last_error = co_await socket_.async_connect(scheduler, endpoint);
      if (last_error) continue;

      session_ =
          std::make_shared<chat_session>(context_, config_, std::move(socket_),
                                         outer_context_, inner_context_);
      session_->start();
      co_return;
    }

    fail("connect", last_error);
  }

  bnio::io_context& context_;
  options config_;
  bnio::ssl::context outer_context_;
  bnio::ssl::context inner_context_;
  std::array<bnio::ip::endpoint, 32> endpoints_{};
  bnio::tcp_socket socket_;
  operation_registry operations_;
  std::shared_ptr<chat_session> session_;
  bool failed_ = false;
};

}  // namespace
}  // namespace ssl_tunnel

int main(int argc, char** argv) {
  try {
    ssl_tunnel::options config =
        ssl_tunnel::parse_options(ssl_tunnel::role::client, argc, argv);
    bnio::io_context context;
    if (!context.is_open()) {
      std::cerr << "io_context unavailable\n";
      return 1;
    }
    ssl_tunnel::client service(context, std::move(config));
    service.start();
    (void)context.run();
    return service.result();
  } catch (const ssl_tunnel::help_requested&) {
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "client: " << error.what() << '\n';
    return 1;
  }
}
