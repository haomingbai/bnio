/**
 * @file dynamic_string.h
 * @brief Dynamic buffer alias backed by std::string.
 */

#pragma once
#ifndef BNIO_BUFFER_DYNAMIC_STRING_H_
#define BNIO_BUFFER_DYNAMIC_STRING_H_

#include <bnio/buffer/dynamic.h>

#include <string>

namespace bnio {

/** Dynamic buffer backed by std::string. */
using dynamic_string_buffer = basic_dynamic_buffer<std::string>;

}  // namespace bnio

#endif  // BNIO_BUFFER_DYNAMIC_STRING_H_
