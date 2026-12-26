/**
 * @file resolve.h
 * @brief UDP DNS query factories.
 */

#pragma once
#ifndef BNIO_UDP_RESOLVE_H_
#define BNIO_UDP_RESOLVE_H_

#include <bnio/async_io/dns/types.h>
#include <bnio/ip.h>

#include <cstdint>
#include <string_view>

namespace bnio::udp {

/**
 * Creates a UDP-transport dns_query with the address-family filter preset,
 * ready for async_resolve().
 */
[[nodiscard]] inline dns_query make_resolve_query(
    std::string_view host, std::string_view service,
    ip::udp protocol = {}) noexcept {
  dns_query query(host, service);
  query.set_transport(dns_transport::udp);
  query.set_address_version(protocol.version());
  return query;
}

/**
 * Same as above, resolving a numeric port as the service.
 */
[[nodiscard]] inline dns_query make_resolve_query(
    std::string_view host, std::uint16_t port, ip::udp protocol = {}) noexcept {
  dns_query query(host, port);
  query.set_transport(dns_transport::udp);
  query.set_address_version(protocol.version());
  return query;
}

}  // namespace bnio::udp

#endif  // BNIO_UDP_RESOLVE_H_
