#include <bnio/bnio.h>
#include <bnio/ssl.h>

#include <array>
#include <bexec/bexec.hpp>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "operation_registry.hpp"
#include "session.hpp"
#include "task_helpers.hpp"
#include "tls.hpp"

namespace ssl_tunnel {
namespace {

struct accepted_connection {
  std::error_code error;
  bnio::tcp_socket socket;
};

class server {
 public:
  server(bnio::io_context& context, options config)
      : context_(context),
        config_(std::move(config)),
        outer_context_(make_tls_context(config_, false)),
        inner_context_(make_tls_context(config_, true)) {}

  [[nodiscard]] std::error_code open() noexcept {
    const auto address = bnio::ip::make_address(config_.address);
    if (!address) return std::make_error_code(std::errc::invalid_argument);

    const auto protocol =
        address->is_v6() ? bnio::ip::tcp::v6() : bnio::ip::tcp::v4();
    std::error_code error = acceptor_.open(protocol);
    if (!error) error = acceptor_.set_reuse_address(true);
    if (!error) {
      error = acceptor_.bind(bnio::ip::endpoint(*address, config_.port));
    }
    if (!error) error = acceptor_.listen(1);
    if (error) return error;

    bnio::ip::endpoint local;
    error = acceptor_.local_endpoint(local);
    if (error) return error;
    std::cerr << "listening on " << config_.address << ':' << local.port()
              << '\n';
    return {};
  }

  void start() { operations_.start(accept_task(), completion{this}); }

  [[nodiscard]] int result() const noexcept {
    return session_ != nullptr && session_->succeeded() ? 0 : 1;
  }

 private:
  class completion {
   public:
    explicit completion(server* owner) noexcept : owner_(owner) {}
    void set_value() noexcept {}
    void set_stopped() noexcept {
      if (!owner_->context_.is_stopped()) {
        owner_->fail("accept",
                     std::make_error_code(std::errc::operation_canceled));
      }
    }
    void set_error(std::exception_ptr error) noexcept {
      owner_->fail("accept", std::make_error_code(std::errc::io_error));
      try {
        if (error) std::rethrow_exception(error);
      } catch (const std::exception& exception) {
        std::cerr << "ssl tunnel accept: " << exception.what() << '\n';
      } catch (...) {
      }
    }

   private:
    server* owner_;
  };

  void fail(const char* stage, std::error_code error) noexcept {
    if (failed_) return;
    failed_ = true;
    std::cerr << "ssl tunnel " << stage << " failed: " << error.message()
              << '\n';
    (void)context_.stop();
  }

  bexec::task<void> accept_task() {
    auto accepted = co_await bexec::then(
        acceptor_.async_accept(context_.get_post_scheduler()),
        [](std::error_code error, bnio::tcp_socket socket) {
          return accepted_connection{error, std::move(socket)};
        });
    if (accepted.error) {
      fail("accept", accepted.error);
      co_return;
    }

    session_ = std::make_shared<chat_session>(context_, config_,
                                              std::move(accepted.socket),
                                              outer_context_, inner_context_);
    session_->start();
  }

  bnio::io_context& context_;
  options config_;
  bnio::ssl::context outer_context_;
  bnio::ssl::context inner_context_;
  bnio::tcp_acceptor acceptor_;
  operation_registry operations_;
  std::shared_ptr<chat_session> session_;
  bool failed_ = false;
};

}  // namespace
}  // namespace ssl_tunnel

int main(int argc, char** argv) {
  try {
    ssl_tunnel::options config =
        ssl_tunnel::parse_options(ssl_tunnel::role::server, argc, argv);
    bnio::io_context context;
    if (!context.is_open()) {
      std::cerr << "io_context unavailable\n";
      return 1;
    }
    ssl_tunnel::server service(context, std::move(config));
    const std::error_code error = service.open();
    if (error) {
      std::cerr << "server: " << error.message() << '\n';
      return 1;
    }
    service.start();
    (void)context.run();
    return service.result();
  } catch (const ssl_tunnel::help_requested&) {
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "server: " << error.what() << '\n';
    return 1;
  }
}
