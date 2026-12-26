#pragma once

#include <bnio/ssl/context.h>
#include <openssl/ssl.h>

#include <system_error>

#include "options.hpp"

namespace ssl_tunnel {

[[nodiscard]] bnio::ssl::context make_tls_context(const options& config,
                                                  bool inner);

[[nodiscard]] std::error_code configure_peer(SSL* ssl, const options& config,
                                             bool inner) noexcept;

}  // namespace ssl_tunnel
