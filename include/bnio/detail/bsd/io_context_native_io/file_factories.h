/**
 * @file file_factories.h
 * @brief BSD native file I/O request factories.
 *
 * Streaming requests transfer at and advance the kernel file position;
 * positioned requests take an explicit offset and leave it untouched.
 */

#pragma once
#ifndef BNIO_DETAIL_BSD_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_
#define BNIO_DETAIL_BSD_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_

#include <bnio/async_io/bsd/kqueue_operations/file.h>
#include <bnio/async_io/random_access_file.h>
#include <bnio/buffer/basic.h>

/** @cond BNIO_DETAIL */
namespace bnio::detail {

/** Creates one streaming read request; advances the kernel file position. */
[[nodiscard]] inline auto make_stream_file_read_request(
    async_io::descriptor_view descriptor, mutable_buffer buffer) {
  return async_io::bsd_native::kqueue_stream_file_read_request(descriptor,
                                                               buffer.view());
}

/** Creates one streaming write request; advances the kernel file position. */
[[nodiscard]] inline auto make_stream_file_write_request(
    async_io::descriptor_view descriptor, const_buffer buffer) {
  return async_io::bsd_native::kqueue_stream_file_write_request(
      descriptor, buffer.data(), buffer.size());
}

/** Creates one positioned read request at an explicit offset, without
 *  observing or advancing the kernel file position. */
[[nodiscard]] inline auto make_random_access_read_request(
    async_io::random_access_file file, mutable_buffer buffer,
    std::uint64_t offset) {
  return async_io::bsd_native::kqueue_random_access_read_request(
      file, buffer.view(), offset);
}

/** Creates one positioned write request at an explicit offset, without
 *  observing or advancing the kernel file position. */
[[nodiscard]] inline auto make_random_access_write_request(
    async_io::random_access_file file, const_buffer buffer,
    std::uint64_t offset) {
  return async_io::bsd_native::kqueue_random_access_write_request(
      file, buffer.data(), buffer.size(), offset);
}

}  // namespace bnio::detail
/** @endcond */

#endif  // BNIO_DETAIL_BSD_IO_CONTEXT_NATIVE_IO_FILE_FACTORIES_H_
