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
#include <bnio/async_io/linux/io_uring_operations/random_access_file.h>
#include <bnio/async_io/random_access_file.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace bnio::async_io::linux_native::detail {

[[nodiscard]] inline bool should_defer_nowait_error(int error) noexcept {
  return error == ENOSYS || error == EOPNOTSUPP || error == EINVAL ||
         error == ESPIPE;
}

[[nodiscard]] constexpr int nowait_flag() noexcept {
#ifdef RWF_NOWAIT
  return RWF_NOWAIT;
#else
  return 0x00000008;
#endif
}

// Only a stream may use the all-ones offset. Validate an explicit
// position even when the caller skips the optional NOWAIT probe.
class file_request : public byte_result {
 protected:
  explicit file_request(descriptor_view fd) noexcept
      : descriptor_(fd.native_handle()),
        offset_(static_cast<std::uint64_t>(-1)) {}

  file_request(random_access_file file, std::uint64_t offset) noexcept
      : descriptor_(file.native_handle()),
        valid_(valid_random_access_offset(offset)),
        offset_(offset) {}

  int start(bool eager, iovec view, bool write) noexcept {
    if (!valid_) return -EOVERFLOW;
#if defined(SYS_preadv2) && defined(SYS_pwritev2)
    if (!eager) return -EAGAIN;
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
    return should_defer_nowait_error(error) ? -EAGAIN : -error;
#else
    (void)eager;
    (void)view;
    (void)write;
    return -EAGAIN;
#endif
  }

  int descriptor_;
  bool valid_ = true;
  std::uint64_t offset_;
};

class read_request : public file_request {
 public:
  read_request(descriptor_view fd, buffer_view buffer) noexcept
      : file_request(fd), buffer_(buffer) {}
  read_request(random_access_file file, buffer_view buffer,
               std::uint64_t offset) noexcept
      : file_request(file, offset), buffer_(buffer) {}

  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_read(descriptor_, buffer_.data, bounded_io_size(buffer_.size),
                  offset_);
  }

  [[nodiscard]] int start_io(bool eager) noexcept {
    return start(eager, {buffer_.data, bounded_io_size(buffer_.size)}, false);
  }

 private:
  buffer_view buffer_;
};

class write_request : public file_request {
 public:
  write_request(descriptor_view fd, const void* data, std::size_t size) noexcept
      : file_request(fd), data_(data), size_(bounded_io_size(size)) {}
  write_request(random_access_file file, const void* data, std::size_t size,
                std::uint64_t offset) noexcept
      : file_request(file, offset), data_(data), size_(bounded_io_size(size)) {}

  void prepare(bnio::base::submission_queue_entry& sqe) noexcept {
    sqe.prep_write(descriptor_, data_, size_, offset_);
  }

  [[nodiscard]] int start_io(bool eager) noexcept {
    return start(eager, {const_cast<void*>(data_), size_}, true);
  }

 private:
  const void* data_;
  unsigned size_;
};

}  // namespace bnio::async_io::linux_native::detail
#endif  // BNIO_ASYNC_IO_LINUX_DETAIL_FILE_REQUEST_H_
