// Standalone Asio local (AF_UNIX) stream echo throughput benchmark.
// Uses a zero-per-I/O-allocation callback session matching bnio's session loop.

#include <unistd.h>

#include <algorithm>
#include <asio.hpp>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using asio::local::stream_protocol;

namespace {

constexpr const char* k_default_socket_path = "/tmp/asio-local-bench.sock";
constexpr int k_backlog = 512;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;
constexpr std::size_t k_default_buf_size = 65536;
constexpr std::size_t k_min_buf_size = 64;
constexpr std::size_t k_max_buf_size = 1048576;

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

[[nodiscard]] unsigned parse_workers(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_workers);
  return static_cast<unsigned>(std::min(value, k_max_workers));
}

[[nodiscard]] std::size_t parse_buf_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_buf_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_buf_size,
                    k_max_buf_size);
}

class local_echo_session
    : public std::enable_shared_from_this<local_echo_session> {
 public:
  local_echo_session(stream_protocol::socket socket, std::size_t buf_size)
      : socket_(std::move(socket)), buf_(buf_size) {}

  void start() { do_read(); }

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
          self->do_write(n);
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

  stream_protocol::socket socket_;
  std::vector<char> buf_;
};

class local_server {
 public:
  local_server(stream_protocol::acceptor& acceptor,
               std::size_t buf_size) noexcept
      : acceptor_(acceptor), buf_size_(buf_size) {}

  void start() { do_accept(); }

 private:
  void do_accept() {
    acceptor_.async_accept([this](std::error_code ec,
                                  stream_protocol::socket sk) {
      if (ec) {
        return;
      }
      std::make_shared<local_echo_session>(std::move(sk), buf_size_)->start();
      do_accept();
    });
  }

  stream_protocol::acceptor& acceptor_;
  std::size_t buf_size_;
};

void run_context(asio::io_context& ctx, unsigned worker_count) {
  std::vector<std::thread> workers;
  workers.reserve(worker_count - 1);

  for (unsigned index = 1; index < worker_count; ++index) {
    workers.emplace_back([&ctx] { ctx.run(); });
  }

  ctx.run();

  for (std::thread& worker : workers) {
    worker.join();
  }
}

}  // namespace

int main(int argc, char** argv) {
  const std::string socket_path =
      argc > 1 ? std::string(argv[1]) : std::string(k_default_socket_path);
  const unsigned worker_count = parse_workers(argv, argc, 2);
  const std::size_t buf_size = parse_buf_size(argv, argc, 3);

  std::signal(SIGPIPE, SIG_IGN);

  (void)::unlink(socket_path.c_str());

  asio::io_context ctx(static_cast<int>(worker_count));
  stream_protocol::acceptor acceptor(ctx);

  std::error_code ec;
  acceptor.open(stream_protocol(), ec);
  if (ec) {
    std::cerr << "open failed: " << ec.message() << '\n';
    return 1;
  }
  acceptor.bind(stream_protocol::endpoint(socket_path), ec);
  if (ec) {
    std::cerr << "bind failed: " << ec.message() << '\n';
    return 1;
  }
  acceptor.listen(k_backlog, ec);
  if (ec) {
    std::cerr << "listen failed: " << ec.message() << '\n';
    (void)::unlink(socket_path.c_str());
    return 1;
  }

  asio::signal_set sigs(ctx, SIGINT, SIGTERM);
  sigs.async_wait([&ctx](std::error_code, int) { ctx.stop(); });

  local_server server(acceptor, buf_size);
  server.start();

  std::cout << "asio_local_stream_benchmark " << socket_path << " workers "
            << worker_count << std::endl;
  run_context(ctx, worker_count);

  acceptor.close(ec);
  (void)::unlink(socket_path.c_str());
  return 0;
}
