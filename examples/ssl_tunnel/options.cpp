#include "options.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace ssl_tunnel {
namespace {

[[nodiscard]] std::string_view program_name(int argc, char** argv) noexcept {
  if (argc > 0 && argv != nullptr && argv[0] != nullptr) return argv[0];
  return "bnio_ssl_tunnel";
}

void print_usage(role side, std::string_view program) {
  std::cout << "Usage: " << program;
  if (side == role::server) {
    std::cout << " [--listen IP]";
  } else {
    std::cout << " [--connect HOST]";
  }
  std::cout << " [--port N] [--cert FILE --key FILE] [--ca FILE]"
               " [--server-name NAME]"
               " [--inner-cert FILE] [--inner-key FILE]"
               " [--inner-ca FILE] [--inner-server-name NAME] [--help]\n";
  if (side == role::server) {
    std::cout << "Server certificate and key are required. --ca enables client "
                 "certificate verification.\n";
  } else {
    std::cout << "Client certificate and key are optional. --ca selects the "
                 "server trust file; without it, system trust is used.\n";
  }
  std::cout << "Defaults: address 127.0.0.1, port 9444. Inner TLS settings "
               "inherit the corresponding outer settings.\n";
}

[[nodiscard]] std::string take_value(int& index, int argc, char** argv,
                                     std::string_view name) {
  if (index + 1 >= argc || argv[index + 1] == nullptr ||
      std::string_view(argv[index + 1]).starts_with("--")) {
    throw std::invalid_argument(std::string(name) + " requires a value");
  }
  ++index;
  return argv[index];
}

[[nodiscard]] std::uint16_t parse_port(std::string_view text, role side) {
  unsigned value = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  const unsigned minimum = side == role::server ? 0U : 1U;
  if (error != std::errc{} || end != text.data() + text.size() ||
      value < minimum || value > 65535U) {
    throw std::invalid_argument("--port must be " +
                                std::string(side == role::server
                                                ? "between 0 and 65535"
                                                : "between 1 and 65535"));
  }
  return static_cast<std::uint16_t>(value);
}

void validate_pair(const std::string& cert, const std::string& key,
                   std::string_view label, bool required) {
  if (cert.empty() != key.empty() || (required && cert.empty())) {
    throw std::invalid_argument(
        std::string(label) + " certificate and key must be provided " +
        (required ? "together" : "together or omitted"));
  }
}

}  // namespace

options parse_options(role side, int argc, char** argv) {
  if (argc < 0 || (argc > 0 && argv == nullptr)) {
    throw std::invalid_argument("invalid argument list");
  }

  options result;
  result.side = side;
  const auto program = program_name(argc, argv);
  for (int index = 1; index < argc; ++index) {
    if (argv[index] == nullptr) throw std::invalid_argument("null argument");
    const std::string_view argument(argv[index]);
    if (argument == "--help" || argument == "-h") {
      print_usage(side, program);
      throw help_requested{};
    }
    if (argument == "--listen") {
      if (side != role::server) {
        throw std::invalid_argument(
            "--listen is only available in server mode");
      }
      result.address = take_value(index, argc, argv, argument);
    } else if (argument == "--connect") {
      if (side != role::client) {
        throw std::invalid_argument(
            "--connect is only available in client mode");
      }
      result.address = take_value(index, argc, argv, argument);
    } else if (argument == "--port") {
      result.port = parse_port(take_value(index, argc, argv, argument), side);
    } else if (argument == "--cert") {
      result.cert = take_value(index, argc, argv, argument);
    } else if (argument == "--key") {
      result.key = take_value(index, argc, argv, argument);
    } else if (argument == "--ca") {
      result.ca = take_value(index, argc, argv, argument);
    } else if (argument == "--server-name") {
      result.server_name = take_value(index, argc, argv, argument);
    } else if (argument == "--inner-cert") {
      result.inner_cert = take_value(index, argc, argv, argument);
    } else if (argument == "--inner-key") {
      result.inner_key = take_value(index, argc, argv, argument);
    } else if (argument == "--inner-ca") {
      result.inner_ca = take_value(index, argc, argv, argument);
    } else if (argument == "--inner-server-name") {
      result.inner_server_name = take_value(index, argc, argv, argument);
    } else {
      throw std::invalid_argument("unknown option: " + std::string(argument));
    }
  }

  if (result.address.empty()) {
    throw std::invalid_argument("address must not be empty");
  }
  if (side == role::server) {
    validate_pair(result.cert, result.key, "server", true);
    validate_pair(result.inner_cert.empty() ? result.cert : result.inner_cert,
                  result.inner_key.empty() ? result.key : result.inner_key,
                  "inner server", true);
    if (!result.server_name.empty() || !result.inner_server_name.empty()) {
      throw std::invalid_argument(
          "server-name options are only available in client mode");
    }
  } else {
    validate_pair(result.cert, result.key, "client", false);
    validate_pair(result.inner_cert.empty() ? result.cert : result.inner_cert,
                  result.inner_key.empty() ? result.key : result.inner_key,
                  "inner client", false);
    if (result.server_name.empty()) result.server_name = result.address;
    if (result.inner_server_name.empty()) {
      result.inner_server_name = result.server_name;
    }
  }
  return result;
}

}  // namespace ssl_tunnel
