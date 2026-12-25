/**
 * @file file_request.h
 * @brief Linux file requests with positioned validation and NOWAIT probing.
 */

#pragma once
#ifndef BNIO_ASYNC_IO_LINUX_DETAIL_FILE_REQUEST_H_
#define BNIO_ASYNC_IO_LINUX_DETAIL_FILE_REQUEST_H_

#include <bnio/async_io/buffer_view.h>
#include <bnio/async_io/descriptor_view.h>
#include <bnio/async_io/linux/detail/io_uring_request_operation.h>
#include <bnio/async_io/linux/io_uring_context_base/context.h>
#include <bnio/async_io/linux/io_uring_operations/random_access_file.h>
#include <bnio/async_io/random_access_file.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace bnio::async_io::linux_native::detail {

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

/** Common stream and positioned file validation and NOWAIT probe. */
class file_request : public byte_result {
 protected:
  /** Selects the kernel file position for a stream. */
  explicit file_request(descriptor_view fd) noexcept
      : descriptor_(fd.native_handle()),
        offset_(static_cast<std::uint64_t>(-1)) {}

  /** Checks an explicit offset before it can be used as a stream sentinel. */
  file_request(random_access_file file, std::uint64_t offset) noexcept
      : descriptor_(file.native_handle()),
        valid_(valid_random_access_offset(offset)),
        offset_(offset) {}

  /** Validates the request even when skipping the optional syscall. */
  int start(bool eager, iovec view, bool write) noexcept {
    if (!valid_) return -EOVERFLOW;
#if defined(SYS_preadv2) && defined(SYS_pwritev2)
    if (!eager) return -EAGAIN;
    auto* worker = io_uring_context::current_context_;
    if (worker && worker->nowait_skip_) {
      if (worker->nowait_fd_ == descriptor_ && worker->nowait_write_ == write) {
        --worker->nowait_skip_;
        return -EAGAIN;
      }
      worker->nowait_skip_ = 0;
    }

    // The Linux syscall ABI splits the offset only on 32-bit platforms.
    const auto low = static_cast<unsigned long>(offset_);
    const auto high = sizeof(unsigned long) == 4
                          ? static_cast<unsigned long>(offset_ >> 32)
                          : 0UL;
    const auto result =
        ::syscall(write ? SYS_pwritev2 : SYS_preadv2, descriptor_, &view, 1,
                  low, high, nowait_flag());
    if (result >= 0) return static_cast<int>(result);
    const int error = errno;
    // Probe once per 32 consecutive attempts after an unsupported call.
    // A reused descriptor still gets its own SQE and a fresh probe soon.
    if (error == EOPNOTSUPP && worker) {
      worker->nowait_fd_ = descriptor_;
      worker->nowait_write_ = write;
      worker->nowait_skip_ = 31;
    }
    return should_defer_nowait_error(error) ? -EAGAIN : -error;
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

/** One Linux file read. */
class read_request : public file_request {
 public:
  /** Reads at the current file position. */
  read_request(descriptor_view fd, buffer_view buffer) noexcept
      : file_request(fd), buffer_(buffer) {}
  /** Reads at the supplied absolute offset. */
  read_request(random_access_file file, buffer_view buffer,
               std::uint64_t offset) noexcept
      : file_request(file, offset), buffer_(buffer) {}

  /** Prepares the SQE for the validated offset. */
  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_read(descriptor_, buffer_.data, bounded_io_size(buffer_.size),
                  offset_);
  }

  /** Attempts a NOWAIT read when enabled. */
  [[nodiscard]] int start_io(bool eager) noexcept {
    return start(eager, {buffer_.data, bounded_io_size(buffer_.size)}, false);
  }

 private:
  buffer_view buffer_;
};

/** One Linux file write. */
class write_request : public file_request {
 public:
  /** Writes at the current file position. */
  write_request(descriptor_view fd, const void* data, std::size_t size) noexcept
      : file_request(fd), data_(data), size_(bounded_io_size(size)) {}
  /** Writes at the supplied absolute offset. */
  write_request(random_access_file file, const void* data, std::size_t size,
                std::uint64_t offset) noexcept
      : file_request(file, offset), data_(data), size_(bounded_io_size(size)) {}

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

}  // namespace bnio::async_io::linux_native::detail
#endif  // BNIO_ASYNC_IO_LINUX_DETAIL_FILE_REQUEST_H_
