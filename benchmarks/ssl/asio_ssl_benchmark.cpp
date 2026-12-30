// Standalone Asio SSL/TLS echo, stream, and full-duplex benchmark server.
// Per-session operations are serialized on an asio::strand so multi-worker
// full-duplex operation is thread-safe.

#include <algorithm>
#include <asio.hpp>
#include <asio/ssl/context.hpp>
#include <asio/ssl/stream.hpp>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "certs.h"

using asio::ip::tcp;

namespace {

constexpr std::uint16_t k_default_port = 8095;
constexpr int k_backlog = 512;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 1024;
constexpr std::size_t k_default_chunk_size = 4096;
constexpr std::size_t k_min_chunk_size = 64;
constexpr std::size_t k_max_chunk_size = 1048576;

enum class bench_mode {
  echo,
  stream,
  duplex,
};

[[nodiscard]] unsigned long parse_ulong(char** argv, int argc, int index,
                                        unsigned long fallback) {
  if (argc <= index) {
    return fallback;
  }
  char* end = nullptr;
  const unsigned long value = std::strtoul(argv[index], &end, 10);
  if (end == argv[index] || *end != '\0' || value == 0) {
    return fallback;
  }
  return value;
}

[[nodiscard]] std::uint16_t parse_port(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_port);
  if (value > 65535UL) {
    return k_default_port;
  }
  return static_cast<std::uint16_t>(value);
}

[[nodiscard]] unsigned parse_workers(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_workers);
  return static_cast<unsigned>(std::min(value, k_max_workers));
}

[[nodiscard]] std::size_t parse_chunk_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_chunk_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_chunk_size,
                    k_max_chunk_size);
}

[[nodiscard]] bool parse_mode(char** argv, int argc, int index,
                              bench_mode& out) {
  if (argc <= index) {
    out = bench_mode::echo;
    return true;
  }
  const std::string_view arg(argv[index]);
  if (arg == "echo") {
    out = bench_mode::echo;
    return true;
  }
  if (arg == "stream") {
    out = bench_mode::stream;
    return true;
  }
  if (arg == "duplex") {
    out = bench_mode::duplex;
    return true;
  }
  return false;
}

[[nodiscard]] std::string_view mode_name(bench_mode mode) noexcept {
  switch (mode) {
    case bench_mode::echo:
      return "echo";
    case bench_mode::stream:
      return "stream";
    case bench_mode::duplex:
      return "duplex";
  }
  return "echo";
}

class ssl_session : public std::enable_shared_from_this<ssl_session> {
 public:
  ssl_session(asio::io_context& ctx, tcp::socket socket,
              asio::ssl::context& ssl_ctx, bench_mode mode,
              std::size_t chunk_size)
      : strand_(ctx.get_executor()),
        stream_(std::move(socket), ssl_ctx),
        mode_(mode),
        read_buf_(chunk_size),
        write_buf_(mode == bench_mode::duplex ? chunk_size : 0, 's') {}

  void start() {
    if (mode_ == bench_mode::echo || mode_ == bench_mode::duplex) {
      std::error_code ec;
      stream_.lowest_layer().set_option(tcp::no_delay(true), ec);
    }
    auto self = shared_from_this();
    stream_.async_handshake(
        asio::ssl::stream_base::server,
        asio::bind_executor(strand_,
                            [self = std::move(self)](std::error_code ec) {
                              if (ec) {
                                self->close_socket();
                                return;
                              }
                              if (self->mode_ == bench_mode::duplex) {
                                self->active_ops_ = 2;
                                self->do_duplex_read();
                                self->do_duplex_write();
                              } else {
                                self->do_read();
                              }
                            }));
  }

 private:
  void close_socket() {
    if (!closing_) {
      closing_ = true;
      std::error_code ec;
      stream_.lowest_layer().shutdown(tcp::socket::shutdown_both, ec);
      stream_.lowest_layer().close(ec);
    }
  }

  void do_read() {
    auto self = shared_from_this();
    stream_.async_read_some(
        asio::buffer(read_buf_),
        asio::bind_executor(strand_, [self = std::move(self)](
                                         std::error_code ec, std::size_t n) {
          if (ec || n == 0) {
            self->close_socket();
            return;
          }
          if (self->mode_ == bench_mode::stream) {
            self->do_read();
          } else {
            self->do_write(n);
          }
        }));
  }

  void do_write(std::size_t n) {
    auto self = shared_from_this();
    asio::async_write(stream_, asio::buffer(read_buf_.data(), n),
                      asio::bind_executor(strand_, [self = std::move(self), n](
                                                       std::error_code ec,
                                                       std::size_t written) {
                        if (ec || written != n) {
                          self->close_socket();
                          return;
                        }
                        self->do_read();
                      }));
  }

  void do_duplex_read() {
    if (closing_) {
      --active_ops_;
      return;
    }
    auto self = shared_from_this();
    stream_.async_read_some(
        asio::buffer(read_buf_),
        asio::bind_executor(strand_, [self = std::move(self)](
                                         std::error_code ec, std::size_t n) {
          if (ec || n == 0 || self->closing_) {
            self->close_socket();
            --self->active_ops_;
            return;
          }
          self->do_duplex_read();
        }));
  }

  void do_duplex_write() {
    if (closing_) {
      --active_ops_;
      return;
    }
    auto self = shared_from_this();
    asio::async_write(
        stream_, asio::buffer(write_buf_),
        asio::bind_executor(
            strand_,
            [self = std::move(self)](std::error_code ec, std::size_t written) {
              if (ec || written != self->write_buf_.size() || self->closing_) {
                self->close_socket();
                --self->active_ops_;
                return;
              }
              self->do_duplex_write();
            }));
  }

  asio::strand<asio::io_context::executor_type> strand_;
  asio::ssl::stream<tcp::socket> stream_;
  bench_mode mode_;
  std::vector<char> read_buf_;
  std::vector<char> write_buf_;
  bool closing_ = false;
  int active_ops_ = 0;
};

class ssl_server {
 public:
  ssl_server(asio::io_context& ctx, tcp::acceptor& acceptor,
             asio::ssl::context& ssl_ctx, bench_mode mode,
             std::size_t chunk_size) noexcept
      : ctx_(ctx),
        acceptor_(acceptor),
        ssl_ctx_(ssl_ctx),
        mode_(mode),
        chunk_size_(chunk_size) {}

  void start() { do_accept(); }

 private:
  void do_accept() {
    acceptor_.async_accept([this](std::error_code ec, tcp::socket sk) {
      if (ec) {
        return;
      }
      std::make_shared<ssl_session>(ctx_, std::move(sk), ssl_ctx_, mode_,
                                    chunk_size_)
          ->start();
      do_accept();
    });
  }

  asio::io_context& ctx_;
  tcp::acceptor& acceptor_;
  asio::ssl::context& ssl_ctx_;
  bench_mode mode_;
  std::size_t chunk_size_;
};

void run_context(asio::io_context& ctx, unsigned worker_count) {
  std::vector<std::thread> workers;
  workers.reserve(worker_count > 0 ? worker_count - 1 : 0);

  for (unsigned i = 1; i < worker_count; ++i) {
    workers.emplace_back([&ctx] { ctx.run(); });
  }

  ctx.run();

  for (std::thread& worker : workers) {
    worker.join();
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::uint16_t port = parse_port(argv, argc, 1);
  bench_mode mode = bench_mode::echo;
  if (!parse_mode(argv, argc, 2, mode)) {
    std::cerr << "invalid mode: " << argv[2]
              << " (expected 'echo', 'stream', or 'duplex')\n";
    return 2;
  }
  const unsigned worker_count = parse_workers(argv, argc, 3);
  const std::size_t chunk_size = parse_chunk_size(argv, argc, 4);

  std::signal(SIGPIPE, SIG_IGN);

  asio::ssl::context ssl_ctx(asio::ssl::context::tls_server);
  std::error_code ec;
  bnio::ssl_bench::load_server_credentials(ssl_ctx, ec);
  if (ec) {
    std::cerr << "failed to load server credentials: " << ec.message() << '\n';
    return 1;
  }

  asio::io_context ctx(static_cast<int>(worker_count));
  tcp::acceptor acceptor(ctx);

  acceptor.open(tcp::v4(), ec);
  if (ec) {
    std::cerr << "open failed: " << ec.message() << '\n';
    return 1;
  }
  acceptor.set_option(asio::socket_base::reuse_address(true), ec);
  if (ec) {
    std::cerr << "setsockopt failed: " << ec.message() << '\n';
    return 1;
  }
  acceptor.bind(tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), port),
                ec);
  if (ec) {
    std::cerr << "bind failed: " << ec.message() << '\n';
    return 1;
  }
  acceptor.listen(k_backlog, ec);
  if (ec) {
    std::cerr << "listen failed: " << ec.message() << '\n';
    return 1;
  }

  asio::signal_set sigs(ctx, SIGINT, SIGTERM);
  sigs.async_wait([&ctx](std::error_code, int) { ctx.stop(); });

  ssl_server server(ctx, acceptor, ssl_ctx, mode, chunk_size);
  server.start();

  std::cout << "asio_ssl_benchmark " << port << " mode " << mode_name(mode)
            << " workers " << worker_count << " chunk " << chunk_size
            << std::endl;
  run_context(ctx, worker_count);
  return 0;
}
