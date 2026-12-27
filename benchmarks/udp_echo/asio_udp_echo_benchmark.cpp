#include <array>
#include <asio.hpp>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using asio::ip::udp;

constexpr unsigned long k_default_base_port = 9200;
constexpr unsigned long k_default_sockets = 16;
constexpr unsigned long k_max_sockets = 256;
constexpr unsigned long k_default_workers = 1;
constexpr unsigned long k_max_workers = 64;
constexpr std::size_t k_buffer_size = 2048;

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

class udp_slot {
 public:
  explicit udp_slot(udp::socket sk) noexcept : sk_(std::move(sk)) {}

  udp_slot(const udp_slot&) = delete;
  udp_slot& operator=(const udp_slot&) = delete;
  udp_slot(udp_slot&&) = delete;
  udp_slot& operator=(udp_slot&&) = delete;

  void start() { do_receive(); }

 private:
  void do_receive() {
    sk_.async_receive_from(asio::buffer(buf_), peer_,
                           [this](std::error_code ec, std::size_t n) {
                             if (ec == asio::error::operation_aborted) {
                               return;
                             }
                             if (ec || n == 0) {
                               do_receive();
                               return;
                             }
                             do_send(n);
                           });
  }

  void do_send(std::size_t n) {
    sk_.async_send_to(asio::buffer(buf_.data(), n), peer_,
                      [this](std::error_code ec, std::size_t /*sent*/) {
                        if (ec == asio::error::operation_aborted) {
                          return;
                        }
                        do_receive();
                      });
  }

  udp::socket sk_;
  std::array<char, k_buffer_size> buf_{};
  udp::endpoint peer_{};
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
  const unsigned worker_count =
      parse_clamped(argv, argc, 3, k_default_workers, k_max_workers);

  if (base_port_ul > 65535UL || base_port_ul + socket_count - 1UL > 65535UL) {
    std::cerr << "port range exceeds 65535\n";
    return 1;
  }
  const auto base_port = static_cast<std::uint16_t>(base_port_ul);

  asio::io_context ctx(static_cast<int>(worker_count));
  const auto loopback = asio::ip::make_address_v4("127.0.0.1");

  std::deque<udp_slot> slots;
  for (unsigned i = 0; i < socket_count; ++i) {
    udp::socket sk(ctx);
    std::error_code ec;
    sk.open(udp::v4(), ec);
    if (ec) {
      std::cerr << "open failed: " << ec.message() << '\n';
      return 1;
    }
    sk.set_option(asio::socket_base::reuse_address(true), ec);
    if (ec) {
      std::cerr << "setsockopt failed: " << ec.message() << '\n';
      return 1;
    }
    const auto port =
        static_cast<std::uint16_t>(static_cast<unsigned>(base_port) + i);
    sk.bind(udp::endpoint(loopback, port), ec);
    if (ec) {
      std::cerr << "bind failed on port " << port << ": " << ec.message()
                << '\n';
      return 1;
    }
    slots.emplace_back(std::move(sk));
  }

  for (udp_slot& slot : slots) {
    slot.start();
  }

  asio::signal_set sigs(ctx, SIGINT, SIGTERM);
  sigs.async_wait([&ctx](std::error_code, int) { ctx.stop(); });

  std::cout << "asio_udp_echo_benchmark " << base_port << " sockets "
            << socket_count << " workers " << worker_count << std::endl;
  run_context(ctx, worker_count);
  return 0;
}
