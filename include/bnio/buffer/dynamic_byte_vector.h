/**
 * @file dynamic_byte_vector.h
 * @brief Dynamic buffer alias backed by std::vector<std::byte>.
 */

#pragma once
#ifndef BNIO_BUFFER_DYNAMIC_BYTE_VECTOR_H_
#define BNIO_BUFFER_DYNAMIC_BYTE_VECTOR_H_

#include <bnio/buffer/dynamic.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace bnio {

/** Dynamic buffer backed by a std::vector of bytes. */
template <class Allocator = std::allocator<std::byte>>
using dynamic_byte_vector_buffer =
    basic_dynamic_buffer<std::vector<std::byte, Allocator>>;

}  // namespace bnio

#endif  // BNIO_BUFFER_DYNAMIC_BYTE_VECTOR_H_
