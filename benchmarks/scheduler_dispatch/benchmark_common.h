#pragma once

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string_view>
#include <system_error>

namespace scheduler_dispatch {

constexpr std::size_t k_max_workers = 64;
constexpr std::size_t k_max_chains = 4096;

enum class dispatch_mode {
  post,
  defer,
};

struct config {
  std::size_t workers = 1;
  std::size_t chains = 64;
  std::uint64_t total_ops = 2000000;
  dispatch_mode mode = dispatch_mode::post;
};

enum class parse_result {
  ok,
  help,
  error,
};

[[nodiscard]] inline std::string_view mode_name(dispatch_mode mode) noexcept {
  return mode == dispatch_mode::defer ? "defer" : "post";
}

inline void print_usage(std::ostream& stream, std::string_view program) {
  stream << "usage: " << program << " [options]\n\n"
         << "Measures io_context scheduler dispatch throughput across\n"
         << "concurrent self-reposting task chains.\n\n"
         << "options:\n"
         << "  --workers W        Worker threads (default: 1, max: 64)\n"
         << "  --chains C         Concurrent task chains (default: 64, max: "
            "4096)\n"
         << "  --ops N            Total dispatches across all chains "
            "(default: 2000000)\n"
         << "  --mode post|defer  Scheduling mode (default: post)\n"
         << "  --help, -h         Show this message\n";
}

template <class UInt>
[[nodiscard]] inline bool parse_positive_uint(std::string_view text,
                                              UInt& value) {
  if (text.empty()) {
    return false;
  }

  UInt parsed = 0;
  const char* const first = text.data();
  const char* const last = first + text.size();
  const auto [position, error] = std::from_chars(first, last, parsed);
  if (error != std::errc{} || position != last || parsed == 0) {
    return false;
  }

  value = parsed;
  return true;
}

[[nodiscard]] inline bool parse_mode(std::string_view text,
                                     dispatch_mode& mode) {
  if (text == "post") {
    mode = dispatch_mode::post;
    return true;
  }
  if (text == "defer") {
    mode = dispatch_mode::defer;
    return true;
  }
  return false;
}

template <class UInt>
[[nodiscard]] inline bool parse_uint_option(int& index, int argc, char* argv[],
                                            UInt& value,
                                            std::string_view option) {
  if (++index >= argc ||
      !parse_positive_uint(std::string_view{argv[index]}, value)) {
    std::cerr << option << " requires a positive integer\n";
    return false;
  }
  return true;
}

[[nodiscard]] inline parse_result parse_options(int argc, char* argv[],
                                                config& result) {
  for (int index = 1; index < argc; ++index) {
    const std::string_view argument{argv[index]};
    if (argument == "--help" || argument == "-h") {
      return parse_result::help;
    }

    if (argument == "--workers") {
      if (!parse_uint_option(index, argc, argv, result.workers, "--workers")) {
        return parse_result::error;
      }
      continue;
    }
    if (argument == "--chains") {
      if (!parse_uint_option(index, argc, argv, result.chains, "--chains")) {
        return parse_result::error;
      }
      continue;
    }
    if (argument == "--ops") {
      if (!parse_uint_option(index, argc, argv, result.total_ops, "--ops")) {
        return parse_result::error;
      }
      continue;
    }
    if (argument == "--mode") {
      if (++index >= argc ||
          !parse_mode(std::string_view{argv[index]}, result.mode)) {
        std::cerr << "--mode requires 'post' or 'defer'\n";
        return parse_result::error;
      }
      continue;
    }

    constexpr std::string_view workers_prefix = "--workers=";
    constexpr std::string_view chains_prefix = "--chains=";
    constexpr std::string_view ops_prefix = "--ops=";
    constexpr std::string_view mode_prefix = "--mode=";

    if (argument.starts_with(workers_prefix)) {
      if (!parse_positive_uint(argument.substr(workers_prefix.size()),
                               result.workers)) {
        std::cerr << "--workers requires a positive integer\n";
        return parse_result::error;
      }
      continue;
    }
    if (argument.starts_with(chains_prefix)) {
      if (!parse_positive_uint(argument.substr(chains_prefix.size()),
                               result.chains)) {
        std::cerr << "--chains requires a positive integer\n";
        return parse_result::error;
      }
      continue;
    }
    if (argument.starts_with(ops_prefix)) {
      if (!parse_positive_uint(argument.substr(ops_prefix.size()),
                               result.total_ops)) {
        std::cerr << "--ops requires a positive integer\n";
        return parse_result::error;
      }
      continue;
    }
    if (argument.starts_with(mode_prefix)) {
      if (!parse_mode(argument.substr(mode_prefix.size()), result.mode)) {
        std::cerr << "--mode requires 'post' or 'defer'\n";
        return parse_result::error;
      }
      continue;
    }

    std::cerr << "unknown option: " << argument << '\n';
    return parse_result::error;
  }

  if (result.workers > k_max_workers) {
    std::cerr << "--workers must be at most " << k_max_workers << '\n';
    return parse_result::error;
  }
  if (result.chains > k_max_chains) {
    std::cerr << "--chains must be at most " << k_max_chains << '\n';
    return parse_result::error;
  }

  return parse_result::ok;
}

inline void print_results(std::string_view backend, const config& config,
                          std::chrono::steady_clock::duration elapsed) {
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(elapsed).count();
  const double seconds = std::chrono::duration<double>(elapsed).count();
  const std::uint64_t rate =
      seconds > 0.0 ? static_cast<std::uint64_t>(
                          static_cast<double>(config.total_ops) / seconds)
                    : 0;

  std::cout << "backend: " << backend << '\n'
            << "mode: " << mode_name(config.mode) << '\n'
            << "workers: " << config.workers << '\n'
            << "chains: " << config.chains << '\n'
            << "total_ops: " << config.total_ops << '\n'
            << "elapsed_ms: " << std::fixed << std::setprecision(3)
            << elapsed_ms << '\n'
            << "rate: " << rate << " ops/s\n";
}

}  // namespace scheduler_dispatch
