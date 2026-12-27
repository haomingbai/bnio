/**
 * @file stream_class.h
 * @brief Compatibility include for the generic SSL stream.
 */

#pragma once
#ifndef BNIO_SSL_TCP_STREAM_CLASS_H_
#define BNIO_SSL_TCP_STREAM_CLASS_H_

#include <bnio/ssl/stream_class.h>

namespace bnio::ssl::tcp {
/** Re-exports the generic stream for existing TCP-header users. */
using bnio::ssl::stream;
}  // namespace bnio::ssl::tcp

#endif  // BNIO_SSL_TCP_STREAM_CLASS_H_
