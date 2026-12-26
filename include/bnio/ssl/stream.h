/**
 * @file stream.h
 * @brief Aggregate header for the ssl stream.
 */

#pragma once
#ifndef BNIO_SSL_STREAM_H_
#define BNIO_SSL_STREAM_H_

#include <bnio/ssl/stream_view.h>
#include <bnio/ssl/tcp/stream_class.h>
#include <bnio/ssl/tcp/stream_operations.h>

namespace bnio::ssl {

/** TLS stream over any next layer implementing the stream operations. */
using tcp::stream;

}  // namespace bnio::ssl

#endif  // BNIO_SSL_STREAM_H_
