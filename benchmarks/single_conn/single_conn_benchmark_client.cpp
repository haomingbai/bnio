// Neutral standalone-Asio load generator for the single-connection TCP
// streaming and echo throughput benchmarks.

#include <algorithm>
#include <asio.hpp>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string_view>
#include <system_error>
#include <vector>

using asio::ip::tcp;

namespace {

constexpr std::uint16_t k_default_port = 8092;
constexpr int k_default_duration_sec = 10;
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

class client_runner {
 public:
  client_runner(asio::io_context& ctx, tcp::socket& socket,
                asio::steady_timer& timer, bench_mode mode,
                std::size_t chunk_size)
      : ctx_(ctx),
        socket_(socket),
        timer_(timer),
        mode_(mode),
        send_buf_(chunk_size, 'x'),
        recv_buf_(mode == bench_mode::echo ? chunk_size : 0) {}

  void start() { do_write(); }

  void stop() {
    stopping_ = true;
    std::error_code ec;
    socket_.shutdown(tcp::socket::shutdown_both, ec);
    socket_.close(ec);
    ctx_.stop();
  }

  [[nodiscard]] std::uint64_t total_ops() const noexcept { return total_ops_; }
  [[nodiscard]] std::uint64_t total_bytes() const noexcept {
    return total_bytes_;
  }

 private:
  void do_write() {
    asio::async_write(socket_, asio::buffer(send_buf_),
                      [this](std::error_code ec, std::size_t written) {
                        if (ec || stopping_) {
                          timer_.cancel();
                          return;
                        }
                        if (mode_ == bench_mode::stream) {
                          ++total_ops_;
                          total_bytes_ += written;
                          do_write();
                        } else {
                          do_read();
                        }
                      });
  }

  void do_read() {
    asio::async_read(socket_, asio::buffer(recv_buf_),
                     [this](std::error_code ec, std::size_t) {
                       if (ec || stopping_) {
                         timer_.cancel();
                         return;
                       }
                       ++total_ops_;
                       total_bytes_ += send_buf_.size();
                       do_write();
                     });
  }

  asio::io_context& ctx_;
  tcp::socket& socket_;
  asio::steady_timer& timer_;
  bench_mode mode_;
  std::vector<char> send_buf_;
  std::vector<char> recv_buf_;
  std::uint64_t total_ops_ = 0;
  std::uint64_t total_bytes_ = 0;
  bool stopping_ = false;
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
  const auto duration_sec =
      static_cast<int>(parse_ulong(argv, argc, 3, k_default_duration_sec));
  const std::size_t chunk_size = parse_chunk_size(argv, argc, 4);

  std::signal(SIGPIPE, SIG_IGN);

  asio::io_context ctx(1);
  tcp::socket socket(ctx);
  std::error_code ec;
  socket.connect(tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), port),
                 ec);
  if (ec) {
    std::cerr << "connect failed: " << ec.message() << '\n';
    return 1;
  }

  if (mode == bench_mode::echo) {
    socket.set_option(tcp::no_delay(true), ec);
  }

  asio::steady_timer timer(ctx, std::chrono::seconds(duration_sec));
  client_runner runner(ctx, socket, timer, mode, chunk_size);
  timer.async_wait([&runner](std::error_code wait_ec) {
    if (!wait_ec) {
      runner.stop();
    }
  });

  runner.start();
  const auto start = std::chrono::steady_clock::now();
  ctx.run();
  const auto end = std::chrono::steady_clock::now();

  const double secs = std::chrono::duration<double>(end - start).count();
  const std::uint64_t ops = runner.total_ops();
  const std::uint64_t bytes = runner.total_bytes();
  const double rate = secs > 0.0 ? static_cast<double>(ops) / secs : 0.0;
  const double throughput_mib =
      secs > 0.0 ? static_cast<double>(bytes) / secs / (1024.0 * 1024.0) : 0.0;

  std::cout << "mode: " << mode_name(mode) << '\n'
            << "chunk_size: " << chunk_size << " bytes\n"
            << "duration: " << secs << " s\n"
            << "total_ops: " << ops << '\n'
            << "total_bytes: " << bytes << '\n'
            << "rate: " << static_cast<std::uint64_t>(rate) << " ops/s\n"
            << "throughput_mbps: " << std::fixed << std::setprecision(2)
            << throughput_mib << " MiB/s\n";
  return 0;
}
