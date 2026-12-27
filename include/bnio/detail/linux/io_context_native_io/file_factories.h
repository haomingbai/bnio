/**
 * @file file_factories.h
 * @brief Linux native file I/O sender factories.
 */

#pragma once
#ifndef BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_
#define BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_

#include <bnio/async_io/linux/io_uring_operations/file_request.h>
#include <bnio/async_io/random_access_file.h>
#include <bnio/buffer/basic.h>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

[[nodiscard]] inline auto make_stream_file_read_request(
    async_io::descriptor_view descriptor, mutable_buffer buffer) {
  return async_io::linux_native::io_uring_read_request(descriptor,
                                                       buffer.view());
}

[[nodiscard]] inline auto make_stream_file_write_request(
    async_io::descriptor_view descriptor, const_buffer buffer) {
  return async_io::linux_native::io_uring_write_request(
      descriptor, buffer.data(), buffer.size());
}

[[nodiscard]] inline auto make_random_access_read_request(
    async_io::random_access_file file, mutable_buffer buffer,
    std::uint64_t offset) {
  return async_io::linux_native::io_uring_read_request(file, buffer.view(),
                                                       offset);
}

[[nodiscard]] inline auto make_random_access_write_request(
    async_io::random_access_file file, const_buffer buffer,
    std::uint64_t offset) {
  return async_io::linux_native::io_uring_write_request(file, buffer.data(),
                                                        buffer.size(), offset);
}

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_DETAIL_LINUX_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_
