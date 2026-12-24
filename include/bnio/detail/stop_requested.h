/**
 * @file stop_requested.h
 * @brief Receiver stop-token query shared by the I/O adapters.
 */

#pragma once
#ifndef BNIO_DETAIL_STOP_REQUESTED_H_
#define BNIO_DETAIL_STOP_REQUESTED_H_

#include <bexec/query.hpp>
#include <bexec/receiver.hpp>

namespace bnio::detail {

/** Whether the receiver has requested cooperative cancellation. */
template <class Receiver>
[[nodiscard]] bool stop_requested(const Receiver& receiver) noexcept {
  return bexec::get_stop_token(bexec::get_env(receiver)).stop_requested();
}

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_STOP_REQUESTED_H_
