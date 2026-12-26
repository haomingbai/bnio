/**
 * @file protocol.h
 * @brief Local (AF_UNIX) protocol tags.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LOCAL_PROTOCOL_H_
#define BNIO_ASYNC_IO_LOCAL_PROTOCOL_H_

#include <bnio/async_io/local/endpoint.h>
#include <sys/socket.h>

namespace bnio::async_io::local {

/**
 * Protocol tag for a local (AF_UNIX) byte-stream socket.
 *
 * Stateless value type in the role of ip::tcp; carries the socket(2) triple
 * consumed at open().
 */
class stream_protocol {
 public:
  /**
   * Endpoint type used by local stream sockets.
   */
  using endpoint = local::endpoint;

  /**
   * Returns the socket type: SOCK_STREAM.
   */
  [[nodiscard]] int type() const noexcept { return SOCK_STREAM; }

  /**
   * Returns the socket protocol: 0 (no protocol selection within AF_UNIX).
   */
  [[nodiscard]] int protocol() const noexcept { return 0; }

  /**
   * Returns the address family: AF_UNIX.
   */
  [[nodiscard]] int family() const noexcept { return AF_UNIX; }
};

/**
 * Protocol tag for a local (AF_UNIX) datagram socket, preserving message
 * boundaries.
 */
class datagram_protocol {
 public:
  /**
   * Endpoint type used by local datagram sockets.
   */
  using endpoint = local::endpoint;

  /**
   * Returns the socket type: SOCK_DGRAM.
   */
  [[nodiscard]] int type() const noexcept { return SOCK_DGRAM; }

  /**
   * Returns the socket protocol: 0 (no protocol selection within AF_UNIX).
   */
  [[nodiscard]] int protocol() const noexcept { return 0; }

  /**
   * Returns the address family: AF_UNIX.
   */
  [[nodiscard]] int family() const noexcept { return AF_UNIX; }
};

}  // namespace bnio::async_io::local

#endif  // BNIO_ASYNC_IO_LOCAL_PROTOCOL_H_
