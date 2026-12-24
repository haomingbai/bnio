/**
 * @file status_value.h
 * @brief By-value status completion shared by bnio senders.
 */

#pragma once
#ifndef BNIO_DETAIL_STATUS_VALUE_H_
#define BNIO_DETAIL_STATUS_VALUE_H_

#include <bexec/receiver.hpp>
#include <system_error>
#include <utility>

namespace bnio::detail {

/**
 * Delivers the declared value types as rvalues. Copy scalar results out
 * of the operation before the receiver can destroy it. A newly accepted
 * socket is constructed directly in its by-value argument.
 */
template <class Receiver, class... Payload>
void set_status_value(Receiver&& receiver, std::error_code ec,
                      Payload... payload) noexcept {
  bexec::set_value(std::forward<Receiver>(receiver), std::move(ec),
                   std::move(payload)...);
}

}  // namespace bnio::detail

#endif  // BNIO_DETAIL_STATUS_VALUE_H_
