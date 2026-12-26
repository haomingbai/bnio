#include "tls.hpp"

#include <arpa/inet.h>
#include <bnio/ssl/base/errors.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <stdexcept>
#include <string>
#include <system_error>

namespace ssl_tunnel {
namespace {

[[nodiscard]] const std::string& select_inner(const std::string& outer,
                                              const std::string& inner,
                                              bool use_inner) noexcept {
  return use_inner && !inner.empty() ? inner : outer;
}

[[nodiscard]] const std::string& peer_name(const options& config,
                                           bool inner) noexcept {
  if (inner && !config.inner_server_name.empty()) {
    return config.inner_server_name;
  }
  if (!config.server_name.empty()) return config.server_name;
  return config.address;
}

[[nodiscard]] bool is_ip_address(const std::string& name) noexcept {
  in_addr address_v4{};
  in6_addr address_v6{};
  return inet_pton(AF_INET, name.c_str(), &address_v4) == 1 ||
         inet_pton(AF_INET6, name.c_str(), &address_v6) == 1;
}

void check(std::error_code error, const char* operation) {
  if (error) throw std::system_error(error, operation);
}

}  // namespace

bnio::ssl::context make_tls_context(const options& config, bool inner) {
  const auto method = config.side == role::server
                          ? bnio::ssl::context_method::tls_server
                          : bnio::ssl::context_method::tls_client;
  bnio::ssl::context context(method);
  if (!context.valid()) {
    throw std::system_error(bnio::ssl::base::make_no_ssl_error(),
                            "create TLS context");
  }

  check(context.set_min_proto_version(TLS1_3_VERSION),
        "set minimum TLS version");
  check(context.set_max_proto_version(TLS1_3_VERSION),
        "set maximum TLS version");
  context.set_options(SSL_OP_NO_TICKET);
  context.set_session_cache_mode(SSL_SESS_CACHE_OFF);
  if (config.side == role::server) {
    bnio::ssl::base::clear_errors();
    if (SSL_CTX_set_num_tickets(context.native_handle(), 0) != 1) {
      throw std::system_error(bnio::ssl::base::last_error(),
                              "disable TLS session tickets");
    }
  }

  const auto& cert = select_inner(config.cert, config.inner_cert, inner);
  const auto& key = select_inner(config.key, config.inner_key, inner);
  if (cert.empty() != key.empty() ||
      (config.side == role::server && cert.empty())) {
    throw std::invalid_argument(
        "each server TLS layer requires a certificate and private key; client "
        "identity files must be provided together");
  }
  if (!cert.empty()) {
    check(context.use_certificate_chain_file(cert.c_str()),
          "load TLS certificate chain");
    check(context.use_private_key_file(key.c_str()), "load TLS private key");
    check(context.check_private_key(), "check TLS private key");
  }

  const auto& ca = select_inner(config.ca, config.inner_ca, inner);
  if (config.side == role::server) {
    if (!ca.empty()) {
      check(context.load_verify_locations(ca.c_str(), nullptr),
            "load client CA certificate");
      context.set_verify_mode(SSL_VERIFY_PEER |
                              SSL_VERIFY_FAIL_IF_NO_PEER_CERT);
    }
  } else {
    if (ca.empty()) {
      check(context.set_default_verify_paths(), "load system CA certificates");
    } else {
      check(context.load_verify_locations(ca.c_str(), nullptr),
            "load server CA certificate");
    }
    context.set_verify_mode(SSL_VERIFY_PEER);
  }
  return context;
}

std::error_code configure_peer(SSL* ssl, const options& config,
                               bool inner) noexcept {
  if (ssl == nullptr) return std::make_error_code(std::errc::invalid_argument);

  if (config.side == role::server) {
    const auto& ca = select_inner(config.ca, config.inner_ca, inner);
    SSL_set_verify(ssl,
                   ca.empty()
                       ? SSL_VERIFY_NONE
                       : SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                   nullptr);
    return bnio::ssl::base::empty_error_code;
  }

  SSL_set_verify(ssl, SSL_VERIFY_PEER, nullptr);
  const auto& name = peer_name(config, inner);
  if (name.empty()) return std::make_error_code(std::errc::invalid_argument);
  if (is_ip_address(name)) {
    bnio::ssl::base::clear_errors();
    if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), name.c_str()) != 1) {
      return bnio::ssl::base::last_error();
    }
    return bnio::ssl::base::empty_error_code;
  }

  bnio::ssl::base::clear_errors();
  if (SSL_set_tlsext_host_name(ssl, name.c_str()) != 1) {
    return bnio::ssl::base::last_error();
  }
  bnio::ssl::base::clear_errors();
  if (X509_VERIFY_PARAM_set1_host(SSL_get0_param(ssl), name.c_str(), 0) != 1) {
    return bnio::ssl::base::last_error();
  }
  return bnio::ssl::base::empty_error_code;
}

}  // namespace ssl_tunnel
