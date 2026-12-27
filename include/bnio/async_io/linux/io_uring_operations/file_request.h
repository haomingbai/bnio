/**
 * @file file_request.h
 * @brief Linux file requests with positioned validation and NOWAIT probing.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_FILE_REQUEST_H_
#define BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_FILE_REQUEST_H_

#include <bnio/async_io/buffer_view.h>
#include <bnio/async_io/descriptor_view.h>
#include <bnio/async_io/linux/io_uring_context_base/context.h>
#include <bnio/async_io/linux/io_uring_operations/helpers.h>
#include <bnio/async_io/linux/io_uring_operations/request_operation.h>
#include <bnio/async_io/random_access_file.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace bnio::async_io::linux_native {

/** @cond BNIO_DETAIL */
namespace detail {

/** Identifies unsupported NOWAIT probes that should fall back to the ring. */
[[nodiscard]] inline bool should_defer_nowait_error(int error) noexcept {
  return error == ENOSYS || error == EOPNOTSUPP || error == EINVAL ||
         error == ESPIPE;
}

/** Returns RWF_NOWAIT, including for older libc headers. */
[[nodiscard]] constexpr int nowait_flag() noexcept {
#ifdef RWF_NOWAIT
  return RWF_NOWAIT;
#else
  return 0x00000008;
#endif
}

}  // namespace detail
/** @endcond */

/**
 * Common offset validation and optional NOWAIT probe for Linux file requests.
 * Stream requests use the current file position. Positioned requests reject
 * offsets above the signed kernel limit before either probing or submission.
 */
class io_uring_file_request : public detail::byte_result {
 protected:
  /** Selects the kernel file position for a stream. */
  explicit io_uring_file_request(descriptor_view fd) noexcept
      : descriptor_(fd.native_handle()),
        offset_(static_cast<std::uint64_t>(-1)) {}

  /** Checks an explicit offset before it can be used as a stream sentinel. */
  io_uring_file_request(random_access_file file, std::uint64_t offset) noexcept
      : descriptor_(file.native_handle()),
        valid_(detail::valid_random_access_offset(offset)),
        offset_(offset) {}

  /** Validates the request even when skipping the optional syscall. */
  int start(bool eager, iovec view, bool write) noexcept {
    if (!valid_) return -EOVERFLOW;
#if defined(SYS_preadv2) && defined(SYS_pwritev2)
    if (!eager || io_uring_context::try_skip_nowait_probe(descriptor_, write)) {
      return -EAGAIN;
    }

    // The Linux syscall ABI splits the offset only on 32-bit platforms.
    const auto low = static_cast<unsigned long>(offset_);
    const auto high = sizeof(unsigned long) == 4
                          ? static_cast<unsigned long>(offset_ >> 32)
                          : 0UL;
    const auto result =
        ::syscall(write ? SYS_pwritev2 : SYS_preadv2, descriptor_, &view, 1,
                  low, high, detail::nowait_flag());
    if (result >= 0) return static_cast<int>(result);
    const int error = errno;
    if (error == EOPNOTSUPP) {
      io_uring_context::record_nowait_unsupported(descriptor_, write);
    }
    return detail::should_defer_nowait_error(error) ? -EAGAIN : -error;
#else
    (void)eager;
    (void)view;
    (void)write;
    return -EAGAIN;
#endif
  }

  /** Borrowed descriptor. */
  int descriptor_;
  /** True for streams and representable explicit offsets. */
  bool valid_ = true;
  /** Explicit offset or the current-position sentinel for streams. */
  std::uint64_t offset_;
};

/** Reads into a borrowed buffer and reports status and a byte count. */
class io_uring_read_request : public io_uring_file_request {
 public:
  /** Reads at the current file position. */
  io_uring_read_request(descriptor_view fd, buffer_view buffer) noexcept
      : io_uring_file_request(fd), buffer_(buffer) {}
  /** Reads at the supplied absolute offset. */
  io_uring_read_request(random_access_file file, buffer_view buffer,
                        std::uint64_t offset) noexcept
      : io_uring_file_request(file, offset), buffer_(buffer) {}

  /** Prepares the SQE for the validated offset. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_read(descriptor_, buffer_.data,
                  detail::bounded_io_size(buffer_.size), offset_);
  }

  /** Attempts a NOWAIT read when enabled. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    return start(eager, {buffer_.data, detail::bounded_io_size(buffer_.size)},
                 false);
  }

 private:
  buffer_view buffer_;
};

/** Writes a borrowed payload and reports status and a byte count. */
class io_uring_write_request : public io_uring_file_request {
 public:
  /** Writes at the current file position. */
  io_uring_write_request(descriptor_view fd, const void* data,
                         std::size_t size) noexcept
      : io_uring_file_request(fd),
        data_(data),
        size_(detail::bounded_io_size(size)) {}
  /** Writes at the supplied absolute offset. */
  io_uring_write_request(random_access_file file, const void* data,
                         std::size_t size, std::uint64_t offset) noexcept
      : io_uring_file_request(file, offset),
        data_(data),
        size_(detail::bounded_io_size(size)) {}

  /** Prepares the SQE for the validated offset. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_write(descriptor_, data_, size_, offset_);
  }

  /** Attempts a NOWAIT write when enabled. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    return start(eager, {const_cast<void*>(data_), size_}, true);
  }

 private:
  const void* data_;
  unsigned size_;
};

}  // namespace bnio::async_io::linux_native
#endif  // BNIO_ASYNC_IO_LINUX_IO_URING_OPERATIONS_FILE_REQUEST_H_
