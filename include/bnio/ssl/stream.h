/**
 * @file stream.h
 * @brief Generic SSL stream entry point.
 *
 * This header defines ssl::stream without including TCP socket operations.
 * Include <bnio/ssl.h> for the default TCP transport and the full SSL API.
 */

#pragma once
#ifndef BNIO_SSL_STREAM_H_
#define BNIO_SSL_STREAM_H_

#include <bnio/ssl/stream_class.h>
#include <bnio/ssl/stream_operations.h>

namespace bnio::ssl::tcp {
/** The 0.6.x spelling names the same class template, including deduction. */
using bnio::ssl::stream;
}  // namespace bnio::ssl::tcp

#endif  // BNIO_SSL_STREAM_H_
