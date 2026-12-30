// Neutral standalone-Asio load generator for SSL/TLS echo, stream, and
// full-duplex benchmarks. Completes all TLS handshakes before starting the
// measurement timer so handshake latency does not skew steady-state numbers.

#include <algorithm>
#include <asio.hpp>
#include <asio/ssl/context.hpp>
#include <asio/ssl/stream.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using asio::ip::tcp;

namespace {

constexpr std::uint16_t k_default_port = 8094;
constexpr unsigned long k_default_connections = 1;
constexpr unsigned long k_default_duration_sec = 5;
constexpr std::size_t k_default_msg_size = 4096;
constexpr std::size_t k_min_msg_size = 64;
constexpr std::size_t k_max_msg_size = 1048576;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 1024;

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

[[nodiscard]] std::size_t parse_msg_size(char** argv, int argc, int index) {
  const unsigned long value =
      parse_ulong(argv, argc, index, k_default_msg_size);
  return std::clamp(static_cast<std::size_t>(value), k_min_msg_size,
                    k_max_msg_size);
}

[[nodiscard]] unsigned parse_workers(char** argv, int argc, int index) {
  const unsigned long value = parse_ulong(argv, argc, index, k_default_workers);
  return static_cast<unsigned>(std::min(value, k_max_workers));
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

struct client_stats {
  std::atomic<std::uint64_t> ops{0};
  std::atomic<std::uint64_t> bytes{0};
  std::atomic<std::uint64_t> tx_ops{0};
  std::atomic<std::uint64_t> tx_bytes{0};
  std::atomic<std::uint64_t> rx_ops{0};
  std::atomic<std::uint64_t> rx_bytes{0};
  std::atomic<std::uint64_t> errors{0};
};

class client_conn : public std::enable_shared_from_this<client_conn> {
 public:
  client_conn(asio::io_context& ctx, asio::ssl::context& ssl_ctx,
              bench_mode mode, std::size_t msg_size,
              const std::atomic<bool>& stopping, client_stats& stats)
      : strand_(ctx.get_executor()),
        stream_(ctx, ssl_ctx),
        mode_(mode),
        stopping_(stopping),
        stats_(stats),
        send_buf_(msg_size, 'c'),
        recv_buf_(mode == bench_mode::stream ? 0 : msg_size) {}

  template <class OnReady>
  void connect_and_handshake(const tcp::endpoint& endpoint,
                             OnReady&& on_ready) {
    auto self = shared_from_this();
    stream_.lowest_layer().async_connect(
        endpoint,
        asio::bind_executor(strand_, [self = std::move(self),
                                      on_ready =
                                          std::forward<OnReady>(on_ready)](
                                         std::error_code ec) mutable {
          if (ec) {
            on_ready(ec);
            return;
          }
          if (self->mode_ == bench_mode::echo ||
              self->mode_ == bench_mode::duplex) {
            std::error_code opt_ec;
            self->stream_.lowest_layer().set_option(tcp::no_delay(true),
                                                    opt_ec);
          }
          auto self2 = self;
          self->stream_.async_handshake(
              asio::ssl::stream_base::client,
              asio::bind_executor(
                  self->strand_,
                  [self2 = std::move(self2), on_ready = std::move(on_ready)](
                      std::error_code hs_ec) mutable { on_ready(hs_ec); }));
        }));
  }

  void start_traffic() {
    if (mode_ == bench_mode::duplex) {
      do_duplex_write();
      do_duplex_read();
    } else {
      do_write();
    }
  }

  void close() {
    auto self = shared_from_this();
    asio::post(strand_, [self = std::move(self)] {
      std::error_code ec;
      self->stream_.lowest_layer().shutdown(tcp::socket::shutdown_both, ec);
      self->stream_.lowest_layer().close(ec);
    });
  }

  void close_immediate() noexcept {
    std::error_code ec;
    stream_.lowest_layer().shutdown(tcp::socket::shutdown_both, ec);
    stream_.lowest_layer().close(ec);
  }

 private:
  void do_write() {
    if (stopping_.load(std::memory_order_relaxed)) {
      return;
    }
    auto self = shared_from_this();
    asio::async_write(
        stream_, asio::buffer(send_buf_),
        asio::bind_executor(strand_, [self = std::move(self)](
                                         std::error_code ec,
                                         std::size_t written) {
          if (ec) {
            if (!self->stopping_.load(std::memory_order_relaxed)) {
              self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
            }
            return;
          }
          if (self->stopping_.load(std::memory_order_relaxed)) {
            return;
          }
          if (self->mode_ == bench_mode::stream) {
            self->stats_.ops.fetch_add(1, std::memory_order_relaxed);
            self->stats_.bytes.fetch_add(written, std::memory_order_relaxed);
            self->do_write();
          } else {
            self->do_read();
          }
        }));
  }

  void do_read() {
    if (stopping_.load(std::memory_order_relaxed)) {
      return;
    }
    auto self = shared_from_this();
    asio::async_read(
        stream_, asio::buffer(recv_buf_),
        asio::bind_executor(
            strand_, [self = std::move(self)](std::error_code ec, std::size_t) {
              if (ec) {
                if (!self->stopping_.load(std::memory_order_relaxed)) {
                  self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
                }
                return;
              }
              if (self->stopping_.load(std::memory_order_relaxed)) {
                return;
              }
              self->stats_.ops.fetch_add(1, std::memory_order_relaxed);
              self->stats_.bytes.fetch_add(self->send_buf_.size(),
                                           std::memory_order_relaxed);
              self->do_write();
            }));
  }

  void do_duplex_write() {
    if (stopping_.load(std::memory_order_relaxed)) {
      return;
    }
    auto self = shared_from_this();
    asio::async_write(
        stream_, asio::buffer(send_buf_),
        asio::bind_executor(strand_, [self = std::move(self)](
                                         std::error_code ec,
                                         std::size_t written) {
          if (ec) {
            if (!self->stopping_.load(std::memory_order_relaxed)) {
              self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
            }
            return;
          }
          if (self->stopping_.load(std::memory_order_relaxed)) {
            return;
          }
          self->stats_.tx_ops.fetch_add(1, std::memory_order_relaxed);
          self->stats_.tx_bytes.fetch_add(written, std::memory_order_relaxed);
          self->stats_.ops.fetch_add(1, std::memory_order_relaxed);
          self->stats_.bytes.fetch_add(written, std::memory_order_relaxed);
          self->do_duplex_write();
        }));
  }

  void do_duplex_read() {
    if (stopping_.load(std::memory_order_relaxed)) {
      return;
    }
    auto self = shared_from_this();
    stream_.async_read_some(
        asio::buffer(recv_buf_),
        asio::bind_executor(strand_, [self = std::move(self)](
                                         std::error_code ec, std::size_t n) {
          if (ec || n == 0) {
            if (!self->stopping_.load(std::memory_order_relaxed)) {
              self->stats_.errors.fetch_add(1, std::memory_order_relaxed);
            }
            return;
          }
          if (self->stopping_.load(std::memory_order_relaxed)) {
            return;
          }
          self->stats_.rx_ops.fetch_add(1, std::memory_order_relaxed);
          self->stats_.rx_bytes.fetch_add(n, std::memory_order_relaxed);
          self->stats_.ops.fetch_add(1, std::memory_order_relaxed);
          self->stats_.bytes.fetch_add(n, std::memory_order_relaxed);
          self->do_duplex_read();
        }));
  }

  asio::strand<asio::io_context::executor_type> strand_;
  asio::ssl::stream<tcp::socket> stream_;
  bench_mode mode_;
  const std::atomic<bool>& stopping_;
  client_stats& stats_;
  std::vector<char> send_buf_;
  std::vector<char> recv_buf_;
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
  const std::size_t connections = static_cast<std::size_t>(
      parse_ulong(argv, argc, 3, k_default_connections));
  const auto duration_sec =
      static_cast<int>(parse_ulong(argv, argc, 4, k_default_duration_sec));
  const std::size_t msg_size = parse_msg_size(argv, argc, 5);
  const unsigned worker_count = parse_workers(argv, argc, 6);

  std::signal(SIGPIPE, SIG_IGN);

  asio::ssl::context ssl_ctx(asio::ssl::context::tls_client);
  std::error_code ec;
  ssl_ctx.set_verify_mode(asio::ssl::verify_none, ec);
  if (ec) {
    std::cerr << "set_verify_mode failed: " << ec.message() << '\n';
    return 1;
  }

  asio::io_context ctx(static_cast<int>(worker_count));
  asio::steady_timer timer(ctx);
  const tcp::endpoint endpoint(asio::ip::make_address_v4("127.0.0.1"), port);

  std::atomic<bool> stopping{false};
  std::atomic<bool> setup_failed{false};
  std::atomic<std::size_t> pending_handshakes{connections};
  client_stats stats;
  std::chrono::steady_clock::time_point measure_start{};
  std::chrono::steady_clock::time_point measure_end{};

  std::vector<std::shared_ptr<client_conn>> clients;
  clients.reserve(connections);
  for (std::size_t i = 0; i < connections; ++i) {
    clients.push_back(std::make_shared<client_conn>(ctx, ssl_ctx, mode,
                                                    msg_size, stopping, stats));
  }

  for (auto& conn : clients) {
    conn->connect_and_handshake(endpoint, [&](std::error_code hs_ec) {
      if (hs_ec) {
        if (!setup_failed.exchange(true, std::memory_order_relaxed)) {
          std::cerr << "connect/handshake failed: " << hs_ec.message() << '\n';
          stopping.store(true, std::memory_order_relaxed);
          ctx.stop();
        }
        return;
      }
      if (pending_handshakes.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        if (setup_failed.load(std::memory_order_relaxed)) {
          return;
        }
        measure_start = std::chrono::steady_clock::now();
        timer.expires_after(std::chrono::seconds(duration_sec));
        timer.async_wait([&](std::error_code wait_ec) {
          if (!wait_ec) {
            measure_end = std::chrono::steady_clock::now();
            stopping.store(true, std::memory_order_relaxed);
            for (auto& c : clients) {
              c->close_immediate();
            }
            ctx.stop();
          }
        });
        for (auto& c : clients) {
          c->start_traffic();
        }
      }
    });
  }

  run_context(ctx, worker_count);

  if (setup_failed.load(std::memory_order_relaxed)) {
    return 1;
  }

  if (measure_end == std::chrono::steady_clock::time_point{}) {
    measure_end = std::chrono::steady_clock::now();
  }

  const double secs =
      std::chrono::duration<double>(measure_end - measure_start).count();
  const std::uint64_t total_ops = stats.ops.load(std::memory_order_relaxed);
  const std::uint64_t total_bytes = stats.bytes.load(std::memory_order_relaxed);
  const std::uint64_t errors = stats.errors.load(std::memory_order_relaxed);
  const double rate = secs > 0.0 ? static_cast<double>(total_ops) / secs : 0.0;
  const double throughput_mib =
      secs > 0.0 ? static_cast<double>(total_bytes) / secs / (1024.0 * 1024.0)
                 : 0.0;

  std::cout << "mode: " << mode_name(mode) << '\n'
            << "connections: " << connections << '\n'
            << "workers: " << worker_count << '\n'
            << "message_size: " << msg_size << " bytes\n"
            << "duration: " << std::fixed << std::setprecision(3) << secs
            << " s\n"
            << "total_ops: " << total_ops << '\n'
            << "total_bytes: " << total_bytes << '\n'
            << "rate: " << static_cast<std::uint64_t>(rate) << " ops/s\n"
            << "throughput_mib: " << std::fixed << std::setprecision(2)
            << throughput_mib << " MiB/s\n";
  if (mode == bench_mode::duplex) {
    const std::uint64_t tx_ops = stats.tx_ops.load(std::memory_order_relaxed);
    const std::uint64_t rx_ops = stats.rx_ops.load(std::memory_order_relaxed);
    const std::uint64_t tx_bytes =
        stats.tx_bytes.load(std::memory_order_relaxed);
    const std::uint64_t rx_bytes =
        stats.rx_bytes.load(std::memory_order_relaxed);
    const double tx_mib_s =
        secs > 0.0 ? static_cast<double>(tx_bytes) / secs / (1024.0 * 1024.0)
                   : 0.0;
    const double rx_mib_s =
        secs > 0.0 ? static_cast<double>(rx_bytes) / secs / (1024.0 * 1024.0)
                   : 0.0;
    std::cout << "tx_ops: " << tx_ops << '\n'
              << "rx_ops: " << rx_ops << '\n'
              << "tx_mib_s: " << std::fixed << std::setprecision(2) << tx_mib_s
              << " MiB/s\n"
              << "rx_mib_s: " << std::fixed << std::setprecision(2) << rx_mib_s
              << " MiB/s\n"
              << "errors: " << errors << '\n';
  }
  return 0;
}
