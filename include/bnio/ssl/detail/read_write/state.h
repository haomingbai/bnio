/**
 * @file state.h
 * @brief SSL read/write operation direction tag.
 */

#pragma once
#ifndef BNIO_SSL_DETAIL_READ_WRITE_STATE_H_
#define BNIO_SSL_DETAIL_READ_WRITE_STATE_H_

namespace bnio::ssl {

/** @cond BNIO_DETAIL */
namespace detail {

enum class application_io {
  read,
  write,
};

}  // namespace detail
/** @endcond */

}  // namespace bnio::ssl

#endif  // BNIO_SSL_DETAIL_READ_WRITE_STATE_H_
