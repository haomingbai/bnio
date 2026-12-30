// Shared in-memory self-signed certificate and private key for SSL benchmarks.
// Valid from 2026-12-30 to 2126-12-06 (CN=localhost, RSA-2048).

#pragma once
#ifndef BNIO_BENCHMARKS_SSL_CERTS_H_
#define BNIO_BENCHMARKS_SSL_CERTS_H_

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

#include <cerrno>
#include <string_view>
#include <system_error>

namespace bnio::ssl_bench {

inline constexpr std::string_view k_test_certificate =
    R"(-----BEGIN CERTIFICATE-----
MIIC6jCCAdKgAwIBAgIUAv3spUbWXxlhTnCtTYpSR+DN694wDQYJKoZIhvcNAQEL
BQAwFDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIzMDE1MTU0M1oYDzIxMjYx
MjA2MTUxNTQzWjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwggEiMA0GCSqGSIb3DQEB
AQUAA4IBDwAwggEKAoIBAQCePClo4F6HCqBukzkx+OpeNE/Pzjh/j8WK6uU0GQx3
Efdu+IjUH5JrQjpIEBBezEVdFH1WPnl3kh8QPtUhcGWsFBxQehbbl/oydkAev+1T
s2yjICzcOU71+BPZLx3t2daa5JLt/Z3VF9sIxNyDgEi0oY/ZzSUcMpfvcpBvuxdU
aK73jjVLny4NGIV6i3FcpyflJMWuZZ4ngOqtGuARPzFPquj02uJ3R6ffE1eAY7Jo
kXAmUnESNC4+SeSqXfd1KU7n3wKgN4due01oF4Z+cdr/zkmilkxtk03T8mxcYjQg
hbbCSGOxML7/PUCJpqtAw1jPoHJXXvEzwz51Vp+kaXgZAgMBAAGjMjAwMB0GA1Ud
DgQWBBS1UN24xogsV5MylVgKFFSZ/4l2mzAPBgNVHRMBAf8EBTADAQH/MA0GCSqG
SIb3DQEBCwUAA4IBAQAhecNgweSQ+ZcISZEvbgyEBsYx70tVRrh8+6cuFdkgnQ/K
+uAp+P4V7FZF9FdutbDqvPGnatMi1XiPkxf/khAlrlTqJH4AAE8MtRrwutV0MZ9H
JtV9HlUCCmZEvKA1Om9IEQfoAz85/DV47dAcpCBeaSbecIxPBj03sNFfcex0/g/Z
4LWLpo+Xhfe+bRYAtDGBHXVGzKaQkVGNXhkVd2rOUVXgISck7T2Vl0ER9+iMJY3k
Uig8h9ZEJzBFaXaz+UTmcUOSBqYChPidg/1/XGLIsSvI4kxgvWR+e1rjPQNX36+L
Hasr811lELLw/q44Lx5wjZ46vThGi7klmcu+xQHZ
-----END CERTIFICATE-----
)";

inline constexpr std::string_view k_test_private_key =
    R"(-----BEGIN PRIVATE KEY-----
MIIEvAIBADANBgkqhkiG9w0BAQEFAASCBKYwggSiAgEAAoIBAQCePClo4F6HCqBu
kzkx+OpeNE/Pzjh/j8WK6uU0GQx3Efdu+IjUH5JrQjpIEBBezEVdFH1WPnl3kh8Q
PtUhcGWsFBxQehbbl/oydkAev+1Ts2yjICzcOU71+BPZLx3t2daa5JLt/Z3VF9sI
xNyDgEi0oY/ZzSUcMpfvcpBvuxdUaK73jjVLny4NGIV6i3FcpyflJMWuZZ4ngOqt
GuARPzFPquj02uJ3R6ffE1eAY7JokXAmUnESNC4+SeSqXfd1KU7n3wKgN4due01o
F4Z+cdr/zkmilkxtk03T8mxcYjQghbbCSGOxML7/PUCJpqtAw1jPoHJXXvEzwz51
Vp+kaXgZAgMBAAECggEABC9gds3LLXFGXBfu12FEJtDL4cz/jHIod6IUUbv63iuL
VFpK8vW3aR8gjJdHxsLkCVzy636UafYjQuPI8WaelDFMLJ26Cb21VQA9j5w+Ah/f
MIy3wW0oZzpUB6nAT4u0KlCy1fJ5nVeRVPDkYy7+Q7Be1JQhYxavrMCmZmoeNeUf
QQbSzA6ZbRea3q1pxqcCPjSfrZCj8dnh+xNpzDOm/YbnuqOa5iTlaVnUsfV7Ib2z
boS/8oRl4u3Zr8dZp9uixcmValH/go5us8/adHKC2vS4VcTTG1o6WVv8Ge3BHys/
hXNwhCwfqHv8ejMyTtiXhmpiY7DT79Ch4tGLKuWPjQKBgQDP4mSv1HMptWl+2vnh
2AF1X3pYZoPLVneKGkZ0oAj7zGWKfmWUq1yoaHq6MYbYe7NC0Xof7/hBPOQQ1ffp
HJtoDZKTnFHTESiBty0eOlIRDJCda/E1pc9oeCgAXcJzK3BrGWDOIlrRp2+6txyB
X1XvOoQqzcg9cCTyaNb/bZ8wnQKBgQDC2+9wOv7t7oIn1Y875pGNkVh5wygwe723
xsBaOCEVQLUU3KAwDT4LLPOC7LIzE1vSXaDA1lQ8NUTNLALF7KrYPDtBvXB6UkUW
sly3sbVcyCul+4e5Z/mj8rnOGKdaNJKTZpjic5LKK1G0UUq4x61w0XaEkSfAs/IN
a51Obn62rQKBgHd/A7GuxaQsC8BHz2vq5qu5fnJiO1AfHAfeorFXbNKQ462AipOz
DUghBqsQ3RqDwL+f+jtxjZqyjca/uAnfz9U4OBFxwfc53bbyvJSroZD7UAWtjrHv
5hF/QD81phjd13k41VSomtv5C1ig+VnEm3kwgdi5AWmPlS1i5nNdaCxhAoGAZCSF
9IbNV1h5WaF+oElJypjFAKbUc75UbSte1b78+aAssBEG3ksf9LxgVYvxtSAg04c8
w34jAmJZ/pu8vR15W/HwfkOul57KVPTLg7h3vbw9+mq/gQC3opNu/EVdVJWqMsjK
j67X5MDIl8Qjg71THKT5pP24kWepYU5KJPHSe20CgYAlPx5FxOCxjh7YXWDKG+LJ
1FwM9padeKFA8OgOK5bvkmjfnK6IdnDLVimz7vZjwnOxEf/sURaOYGiMXm42JWDY
yCEaPjvz6fgnZMFC0/pt/hIABei1XjjBfzE5Dh5DqU++1OhdJlzaWIbUxZAMX8sn
EEePnO62IZ/XY4W0ZGwX/Q==
-----END PRIVATE KEY-----
)";

#if defined(BNIO_SSL_CONTEXT_H_)
[[nodiscard]] inline std::error_code load_server_credentials(
    bnio::ssl::context& ctx) noexcept {
  BIO* cert_bio = BIO_new_mem_buf(k_test_certificate.data(),
                                  static_cast<int>(k_test_certificate.size()));
  if (cert_bio == nullptr) {
    return std::make_error_code(std::errc::not_enough_memory);
  }
  X509* cert = PEM_read_bio_X509(cert_bio, nullptr, nullptr, nullptr);
  BIO_free(cert_bio);
  if (cert == nullptr) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  BIO* key_bio = BIO_new_mem_buf(k_test_private_key.data(),
                                 static_cast<int>(k_test_private_key.size()));
  if (key_bio == nullptr) {
    X509_free(cert);
    return std::make_error_code(std::errc::not_enough_memory);
  }
  EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
  BIO_free(key_bio);
  if (key == nullptr) {
    X509_free(cert);
    return std::make_error_code(std::errc::invalid_argument);
  }

  std::error_code ec = ctx.use_certificate(cert);
  if (!ec) {
    ec = ctx.use_private_key(key);
  }
  if (!ec) {
    ec = ctx.check_private_key();
  }
  EVP_PKEY_free(key);
  X509_free(cert);
  return ec;
}
#endif

#if defined(ASIO_SSL_CONTEXT_HPP)
inline void load_server_credentials(asio::ssl::context& ctx,
                                    std::error_code& ec) {
  ctx.use_certificate_chain(
      asio::buffer(k_test_certificate.data(), k_test_certificate.size()), ec);
  if (ec) {
    return;
  }
  ctx.use_private_key(
      asio::buffer(k_test_private_key.data(), k_test_private_key.size()),
      asio::ssl::context::pem, ec);
}
#endif

}  // namespace bnio::ssl_bench

#endif  // BNIO_BENCHMARKS_SSL_CERTS_H_
