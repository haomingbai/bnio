/**
 * @file ssl.h
 * @brief Aggregate header for bnio SSL/TLS support.
 */

#pragma once
#ifndef BNIO_SSL_H_
#define BNIO_SSL_H_

#include <bnio/ssl/callback.h>
#include <bnio/ssl/context.h>
#include <bnio/ssl/context_view.h>
#include <bnio/ssl/cpo.h>
#include <bnio/ssl/handshake_pause.h>
#include <bnio/ssl/stream.h>
// Keep the default transport complete for 0.6.x callers. Include
// <bnio/ssl/stream.h> directly for a stream without TCP socket dependencies.
#include <bnio/tcp.h>

#endif  // BNIO_SSL_H_
