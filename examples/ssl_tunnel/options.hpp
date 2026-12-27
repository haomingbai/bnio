#pragma once

#include <cstdint>
#include <exception>
#include <string>

namespace ssl_tunnel {

/** Selects the role for one side of the tunnel. */
enum class role { server, client };

/** Command-line configuration for the tunnel example. */
struct options {
  /** Server or client role. */
  role side = role::client;
  /** Address passed to the listening or connecting socket. */
  std::string address = "127.0.0.1";
  /** Port passed to the listening or connecting socket. */
  std::uint16_t port = 9444;
  /** Local certificate chain for the outer connection. */
  std::string cert;
  /** Private key matching the outer certificate. */
  std::string key;
  /** Trust file for verifying the outer peer. */
  std::string ca;
  /** Expected outer TLS server name. */
  std::string server_name;
  /** Local certificate chain override for the inner connection. */
  std::string inner_cert;
  /** Private key override for the inner connection. */
  std::string inner_key;
  /** Trust file override for verifying the inner peer. */
  std::string inner_ca;
  /** Expected inner TLS server name. */
  std::string inner_server_name;
};

/** Signals that option parsing printed help and the program can exit. */
class help_requested final : public std::exception {
 public:
  /** Returns the help-request marker text. */
  [[nodiscard]] const char* what() const noexcept override {
    return "help requested";
  }
};

/** Parses command-line arguments for the selected tunnel role. */
[[nodiscard]] options parse_options(role side, int argc, char** argv);

}  // namespace ssl_tunnel
