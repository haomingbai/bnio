#pragma once

#include <cstdint>
#include <exception>
#include <string>

namespace ssl_tunnel {

enum class role { server, client };

struct options {
  role side = role::client;
  std::string address = "127.0.0.1";
  std::uint16_t port = 9444;
  std::string cert;
  std::string key;
  std::string ca;
  std::string server_name;
  std::string inner_cert;
  std::string inner_key;
  std::string inner_ca;
  std::string inner_server_name;
};

class help_requested final : public std::exception {
 public:
  [[nodiscard]] const char* what() const noexcept override {
    return "help requested";
  }
};

[[nodiscard]] options parse_options(role side, int argc, char** argv);

}  // namespace ssl_tunnel
