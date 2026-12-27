// Standalone Asio single-connection TCP streaming & echo throughput benchmark.
// Uses a direct callback session with reusable buffer (zero per-I/O heap
// allocation) and single-threaded io_context concurrency hint.

#include <algorithm>
#include <asio.hpp>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using asio::ip::tcp;

namespace {

constexpr std::uint16_t k_default_port = 8093;
constexpr int k_backlog = 128;
constexpr std::size_t k_default_chunk_size = 65536;
constexpr std::size_t k_min_chunk_size = 64;
constexpr std::size_t k_max_chunk_size = 1048576;

enum class bench_mode {
  stream,
  echo,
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

[[nodiscard]] std::size_t parse_chunk_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_chunk_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_chunk_size,
                    k_max_chunk_size);
}

[[nodiscard]] bool parse_mode(char** argv, int argc, int index,
                              bench_mode& out) {
  if (argc <= index) {
    out = bench_mode::stream;
    return true;
  }
  const std::string_view arg(argv[index]);
  if (arg == "stream") {
    out = bench_mode::stream;
    return true;
  }
  if (arg == "echo") {
    out = bench_mode::echo;
    return true;
  }
  return false;
}

[[nodiscard]] std::string_view mode_name(bench_mode mode) noexcept {
  return mode == bench_mode::stream ? "stream" : "echo";
}

class tcp_session : public std::enable_shared_from_this<tcp_session> {
 public:
  tcp_session(tcp::socket socket, bench_mode mode, std::size_t chunk_size)
      : socket_(std::move(socket)), mode_(mode), buf_(chunk_size) {}

  void start() {
    if (mode_ == bench_mode::echo) {
      std::error_code ec;
      socket_.set_option(tcp::no_delay(true), ec);
    }
    do_read();
  }

 private:
  void do_read() {
    auto self = shared_from_this();
    socket_.async_read_some(
        asio::buffer(buf_),
        [self = std::move(self)](std::error_code ec, std::size_t n) {
          if (ec || n == 0) {
            std::error_code close_ec;
            self->socket_.close(close_ec);
            return;
          }
          if (self->mode_ == bench_mode::stream) {
            self->do_read();
          } else {
            self->do_write(n);
          }
        });
  }

  void do_write(std::size_t n) {
    auto self = shared_from_this();
    asio::async_write(
        socket_, asio::buffer(buf_.data(), n),
        [self = std::move(self), n](std::error_code ec, std::size_t written) {
          if (ec || written != n) {
            std::error_code close_ec;
            self->socket_.close(close_ec);
            return;
          }
          self->do_read();
        });
  }

  tcp::socket socket_;
  bench_mode mode_;
  std::vector<char> buf_;
};

class tcp_server {
 public:
  tcp_server(tcp::acceptor& acceptor, bench_mode mode,
             std::size_t chunk_size) noexcept
      : acceptor_(acceptor), mode_(mode), chunk_size_(chunk_size) {}

  void start() { do_accept(); }

 private:
  void do_accept() {
    acceptor_.async_accept([this](std::error_code ec, tcp::socket sk) {
      if (ec) {
        return;
      }
      std::make_shared<tcp_session>(std::move(sk), mode_, chunk_size_)->start();
      do_accept();
    });
  }

  tcp::acceptor& acceptor_;
  bench_mode mode_;
  std::size_t chunk_size_;
};

}  // namespace

int main(int argc, char** argv) {
  const std::uint16_t port = parse_port(argv, argc, 1);
  bench_mode mode = bench_mode::stream;
  if (!parse_mode(argv, argc, 2, mode)) {
    std::cerr << "invalid mode: " << argv[2]
              << " (expected 'stream' or 'echo')\n";
    return 2;
  }
  const std::size_t chunk_size = parse_chunk_size(argv, argc, 3);

  std::signal(SIGPIPE, SIG_IGN);

  asio::io_context ctx(1);
  tcp::acceptor acceptor(ctx);

  std::error_code ec;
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

  tcp_server server(acceptor, mode, chunk_size);
  server.start();

  std::cout << "asio_single_conn_benchmark " << port << " mode "
            << mode_name(mode) << " chunk " << chunk_size << std::endl;
  ctx.run();
  return 0;
}
