#include <array>
#include <asio.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iomanip>
#include <iostream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using asio::ip::udp;

constexpr unsigned long k_default_base_port = 9100;
constexpr unsigned long k_default_sockets = 16;
constexpr unsigned long k_max_sockets = 256;
constexpr unsigned long k_default_duration_sec = 5;
constexpr unsigned long k_default_payload_size = 64;
constexpr unsigned long k_max_payload_size = 2048;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;
constexpr auto k_watchdog_interval = std::chrono::milliseconds(50);

[[nodiscard]] unsigned long parse_arg(char** argv, int argc, int index,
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

[[nodiscard]] unsigned parse_clamped(char** argv, int argc, int index,
                                     unsigned long fallback,
                                     unsigned long maximum) {
  const unsigned long value = parse_arg(argv, argc, index, fallback);
  if (value > maximum) {
    return static_cast<unsigned>(maximum);
  }
  return static_cast<unsigned>(value);
}

class udp_client_slot {
 public:
  udp_client_slot(asio::io_context& ctx, const udp::endpoint& remote,
                  std::size_t payload_size, std::error_code& ec)
      : strand_(asio::make_strand(ctx)),
        sk_(strand_),
        watchdog_(strand_),
        payload_size_(payload_size) {
    sbuf_.fill('x');
    sk_.open(udp::v4(), ec);
    if (ec) {
      return;
    }
    sk_.connect(remote, ec);
  }

  udp_client_slot(const udp_client_slot&) = delete;
  udp_client_slot& operator=(const udp_client_slot&) = delete;
  udp_client_slot(udp_client_slot&&) = delete;
  udp_client_slot& operator=(udp_client_slot&&) = delete;

  void start() {
    do_receive();
    do_send();
    arm_watchdog();
  }

  [[nodiscard]] std::uint64_t total() const noexcept { return total_; }
  [[nodiscard]] std::uint64_t retransmits() const noexcept {
    return retransmits_;
  }

 private:
  void do_send() {
    send_in_flight_ = true;
    sk_.async_send(asio::buffer(sbuf_.data(), payload_size_),
                   [this](std::error_code ec, std::size_t /*sent*/) {
                     send_in_flight_ = false;
                     if (ec == asio::error::operation_aborted) {
                       return;
                     }
                     if (pending_send_) {
                       pending_send_ = false;
                       do_send();
                     }
                   });
  }

  void do_receive() {
    sk_.async_receive(asio::buffer(rbuf_),
                      [this](std::error_code ec, std::size_t /*n*/) {
                        if (ec == asio::error::operation_aborted) {
                          return;
                        }
                        if (!ec) {
                          ++total_;
                          ++gen_;
                          do_receive();
                          if (!send_in_flight_) {
                            do_send();
                          } else {
                            pending_send_ = true;
                          }
                          return;
                        }
                        do_receive();
                      });
  }

  // Periodic watchdog: avoids per-datagram timer churn while recovering
  // immediately if a loopback UDP datagram is ever dropped under heavy load.
  void arm_watchdog() {
    watchdog_.expires_after(k_watchdog_interval);
    watchdog_.async_wait([this](std::error_code ec) {
      if (ec) {
        return;
      }
      if (gen_ == last_seen_gen_) {
        ++retransmits_;
        if (!send_in_flight_) {
          do_send();
        } else {
          pending_send_ = true;
        }
      } else {
        last_seen_gen_ = gen_;
      }
      arm_watchdog();
    });
  }

  asio::strand<asio::io_context::executor_type> strand_;
  udp::socket sk_;
  asio::steady_timer watchdog_;
  std::array<char, k_max_payload_size> sbuf_{};
  std::array<char, k_max_payload_size> rbuf_{};
  std::size_t payload_size_ = k_default_payload_size;
  std::uint64_t total_ = 0;
  std::uint64_t retransmits_ = 0;
  std::uint64_t gen_ = 0;
  std::uint64_t last_seen_gen_ = 0;
  bool send_in_flight_ = false;
  bool pending_send_ = false;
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
  const unsigned long base_port_ul =
      parse_arg(argv, argc, 1, k_default_base_port);
  const unsigned socket_count =
      parse_clamped(argv, argc, 2, k_default_sockets, k_max_sockets);
  const unsigned long duration_sec =
      parse_arg(argv, argc, 3, k_default_duration_sec);
  const std::size_t payload_size = static_cast<std::size_t>(
      parse_clamped(argv, argc, 4, k_default_payload_size, k_max_payload_size));
  const unsigned worker_count =
      parse_clamped(argv, argc, 5, k_default_workers, k_max_workers);

  if (base_port_ul > 65535UL || base_port_ul + socket_count - 1UL > 65535UL) {
    std::cerr << "port range exceeds 65535\n";
    return 1;
  }
  const auto base_port = static_cast<std::uint16_t>(base_port_ul);

  asio::io_context ctx(static_cast<int>(worker_count));
  const auto loopback = asio::ip::make_address_v4("127.0.0.1");

  std::deque<udp_client_slot> slots;
  for (unsigned i = 0; i < socket_count; ++i) {
    const auto port =
        static_cast<std::uint16_t>(static_cast<unsigned>(base_port) + i);
    std::error_code ec;
    slots.emplace_back(ctx, udp::endpoint(loopback, port), payload_size, ec);
    if (ec) {
      std::cerr << "client socket setup failed on port " << port << ": "
                << ec.message() << '\n';
      return 1;
    }
  }

  for (udp_client_slot& slot : slots) {
    slot.start();
  }

  std::thread timer([&ctx, duration_sec] {
    std::this_thread::sleep_for(std::chrono::seconds(duration_sec));
    ctx.stop();
  });

  const auto start = std::chrono::steady_clock::now();
  run_context(ctx, worker_count);
  const auto end = std::chrono::steady_clock::now();
  timer.join();

  std::uint64_t total = 0;
  std::uint64_t retransmits = 0;
  for (const udp_client_slot& slot : slots) {
    total += slot.total();
    retransmits += slot.retransmits();
  }

  const double secs = std::chrono::duration<double>(end - start).count();
  const double rate = secs > 0.0 ? static_cast<double>(total) / secs : 0.0;
  const double throughput_mib = secs > 0.0
                                    ? static_cast<double>(total) *
                                          static_cast<double>(payload_size) /
                                          secs / (1024.0 * 1024.0)
                                    : 0.0;

  std::cout << "sockets: " << socket_count << '\n'
            << "workers: " << worker_count << '\n'
            << "payload_size: " << payload_size << " bytes\n"
            << "duration: " << secs << " s\n"
            << "total: " << total << " datagrams\n"
            << "retransmits: " << retransmits << '\n'
            << "rate: " << static_cast<std::uint64_t>(rate) << " msg/s\n"
            << "throughput: " << std::fixed << std::setprecision(2)
            << throughput_mib << " MiB/s\n";
  return 0;
}
