/**
 * @file protocol.h
 * @brief Local protocol tags and their corresponding socket owners.
 */

#pragma once
#ifndef BNIO_LOCAL_PROTOCOL_H_
#define BNIO_LOCAL_PROTOCOL_H_

#include <bnio/async_io/local/protocol.h>
#include <bnio/export.h>

namespace bnio::local {

class BNIO_EXPORT stream_socket;
class BNIO_EXPORT stream_acceptor;
class BNIO_EXPORT datagram_socket;

/** Local socket address shared by stream and datagram owners. */
using endpoint = async_io::local::endpoint;

/** AF_UNIX stream protocol and its owning types. */
struct stream_protocol : async_io::local::stream_protocol {
  /** Owning local stream socket. */
  using socket = stream_socket;
  /** Owning local stream listener. */
  using acceptor = stream_acceptor;
};

/** AF_UNIX datagram protocol and its owning type. */
struct datagram_protocol : async_io::local::datagram_protocol {
  /** Owning local datagram socket. */
  using socket = datagram_socket;
};

}  // namespace bnio::local

#endif  // BNIO_LOCAL_PROTOCOL_H_
