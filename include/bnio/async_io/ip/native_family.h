/**
 * @file native_family.h
 * @brief POSIX address family selection for IP sockets and DNS queries.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_IP_NATIVE_FAMILY_H_
#define BNIO_ASYNC_IO_IP_NATIVE_FAMILY_H_

#include <bnio/async_io/config.h>
#include <bnio/async_io/ip/address.h>

#if defined(BNIO_HAS_ASYNC_IO_POSIX)
#include <sys/socket.h>

namespace bnio::async_io::ip {

/** Returns AF_INET or AF_INET6 for a concrete IP version, otherwise AF_UNSPEC.
 */
[[nodiscard]] constexpr int native_family(address::version version) noexcept {
  switch (version) {
    case address::version::v4:
      return AF_INET;
    case address::version::v6:
      return AF_INET6;
    case address::version::unspecified:
      return AF_UNSPEC;
  }
  return AF_UNSPEC;
}

}  // namespace bnio::async_io::ip
#endif  // defined(BNIO_HAS_ASYNC_IO_POSIX)

#endif  // BNIO_ASYNC_IO_IP_NATIVE_FAMILY_H_
