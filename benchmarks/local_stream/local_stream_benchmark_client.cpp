// Neutral standalone-Asio load generator shared by the bnio and standalone-Asio
// local (AF_UNIX) stream echo throughput benchmarks.

#include <algorithm>
#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using asio::local::stream_protocol;

namespace {

constexpr const char* k_default_socket_path = "/tmp/bnio-local-bench.sock";
constexpr int k_default_connections = 128;
constexpr int k_default_duration_sec = 10;
constexpr std::size_t k_default_message_size = 1024;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;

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

struct client_conn : std::enable_shared_from_this<client_conn> {
  stream_protocol::socket sk;
  const std::vector<char>& sbuf;
  std::vector<char> rbuf;
  std::uint64_t count = 0;
  std::atomic<int>& active;
  asio::steady_timer& timer;

  client_conn(stream_protocol::socket s, const std::vector<char>& send_buf,
              std::atomic<int>& active_conns, asio::steady_timer& stop_timer)
      : sk(std::move(s)),
        sbuf(send_buf),
        rbuf(send_buf.size()),
        active(active_conns),
        timer(stop_timer) {}

  void go() { send(); }

  void on_disconnect() {
    if (active.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      timer.cancel();
    }
  }

  void send() {
    auto self = shared_from_this();
    asio::async_write(
        sk, asio::buffer(sbuf),
        [self = std::move(self)](std::error_code ec, std::size_t) {
          if (ec) {
            self->on_disconnect();
            return;
          }
          self->recv();
        });
  }

  void recv() {
    auto self = shared_from_this();
    asio::async_read(sk, asio::buffer(rbuf),
                     [self = std::move(self)](std::error_code ec, std::size_t) {
                       if (ec) {
                         self->on_disconnect();
                         return;
                       }
                       ++self->count;
                       self->send();
                     });
  }
};

}  // namespace

int main(int argc, char** argv) {
  const std::string socket_path =
      argc > 1 ? std::string(argv[1]) : std::string(k_default_socket_path);
  const auto connections =
      static_cast<int>(parse_ulong(argv, argc, 2, k_default_connections));
  const auto duration_sec =
      static_cast<int>(parse_ulong(argv, argc, 3, k_default_duration_sec));
  const auto message_size = static_cast<std::size_t>(
      parse_ulong(argv, argc, 4, k_default_message_size));
  const unsigned worker_count = parse_workers(argv, argc, 5);

  std::signal(SIGPIPE, SIG_IGN);

  asio::io_context ctx(static_cast<int>(worker_count));
  asio::steady_timer timer(ctx, std::chrono::seconds(duration_sec));
  timer.async_wait([&ctx](std::error_code ec) {
    if (!ec) {
      ctx.stop();
    }
  });

  const std::vector<char> send_buf(message_size, 'x');
  const stream_protocol::endpoint endpoint(socket_path);
  std::atomic<int> active_conns{connections};
  std::vector<std::shared_ptr<client_conn>> conns;
  conns.reserve(static_cast<std::size_t>(connections));

  for (int i = 0; i < connections; ++i) {
    stream_protocol::socket sk(ctx);
    std::error_code ec;
    sk.connect(endpoint, ec);
    if (ec) {
      std::cerr << "connect failed (" << i << "): " << ec.message() << '\n';
      return 1;
    }
    auto conn = std::make_shared<client_conn>(std::move(sk), send_buf,
                                              active_conns, timer);
    conn->go();
    conns.push_back(std::move(conn));
  }

  const auto start = std::chrono::steady_clock::now();
  run_context(ctx, worker_count);
  const auto end = std::chrono::steady_clock::now();

  std::uint64_t total = 0;
  for (const auto& conn : conns) {
    total += conn->count;
  }

  const double secs = std::chrono::duration<double>(end - start).count();
  const double rate = secs > 0.0 ? static_cast<double>(total) / secs : 0.0;
  const double throughput_mib = secs > 0.0
                                    ? static_cast<double>(total) *
                                          static_cast<double>(message_size) /
                                          secs / (1024.0 * 1024.0)
                                    : 0.0;

  std::cout << "connections: " << connections << '\n'
            << "workers: " << worker_count << '\n'
            << "message_size: " << message_size << " bytes\n"
            << "duration: " << secs << " s\n"
            << "total: " << total << " echoes\n"
            << "rate: " << static_cast<std::uint64_t>(rate) << " req/s\n"
            << "throughput: " << std::fixed << std::setprecision(2)
            << throughput_mib << " MiB/s\n";
  return 0;
}
