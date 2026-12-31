/**
 * @file ring.cpp
 * @brief io_uring ring RAII wrapper implementation.
 */

#include <bnio/base/linux/completion_queue_entry.h>
#include <bnio/base/linux/params.h>
#include <bnio/base/linux/ring.h>
#include <bnio/base/linux/submission_queue_entry.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <utility>
namespace bnio::base {

ring::ring() noexcept = default;

ring::~ring() noexcept { queue_exit(); }

ring::ring(ring&& other) noexcept
    : ring_(std::exchange(other.ring_, {})),
      open_(std::exchange(other.open_, false)) {}

ring& ring::operator=(ring&& other) noexcept {
  if (this != &other) {
    queue_exit();
    ring_ = std::exchange(other.ring_, {});
    open_ = std::exchange(other.open_, false);
  }
  return *this;
}

int ring::queue_init(unsigned entries, unsigned flags) noexcept {
  queue_exit();
  ring_ = {};
  const int result = io_uring_queue_init(entries, &ring_, flags);
  open_ = result >= 0;
  return result;
}

int ring::queue_init_params(unsigned entries, params& queue_params) noexcept {
  queue_exit();
  ring_ = {};
  const int result =
      io_uring_queue_init_params(entries, &ring_, queue_params.raw());
  open_ = result >= 0;
  return result;
}

int ring::enable() noexcept {
  if (!open_) {
    return -EINVAL;
  }
#if defined(BNIO_ENABLE_RINGS_SYSCALL)
  const auto result = syscall(SYS_io_uring_register, ring_.ring_fd,
                              IORING_REGISTER_ENABLE_RINGS, nullptr, 0U);
  return result < 0 ? -errno : static_cast<int>(result);
#else
  return io_uring_enable_rings(&ring_);
#endif
}

void ring::queue_exit() noexcept {
  if (open_) {
    io_uring_queue_exit(&ring_);
    ring_ = {};
    open_ = false;
  }
}

int ring::register_sync_cancel(io_uring_sync_cancel_reg& request) noexcept {
#if defined(BNIO_HAS_SYNC_CANCEL)
  return io_uring_register_sync_cancel(&ring_, &request);
#else
  (void)request;
  return -EOPNOTSUPP;
#endif
}

int ring::sqring_wait() noexcept { return io_uring_sqring_wait(&ring_); }

int ring::submit() noexcept { return io_uring_submit(&ring_); }

int ring::submit_and_wait(unsigned wait_nr) noexcept {
  return io_uring_submit_and_wait(&ring_, wait_nr);
}

int ring::get_events() noexcept {
#if defined(BNIO_HAS_GET_EVENTS)
  return io_uring_get_events(&ring_);
#else
  return open_ ? wait_cqe_event(ring_.ring_fd, 0U) : -EINVAL;
#endif
}

unsigned ring::cq_ready() const noexcept {
  return open_ ? io_uring_cq_ready(&ring_) : 0U;
}

bool ring::cq_needs_flush() const noexcept {
  if (!open_ || ring_.sq.kflags == nullptr) {
    return false;
  }
  unsigned mask = 0;
#ifdef IORING_SQ_CQ_OVERFLOW
  mask |= IORING_SQ_CQ_OVERFLOW;
#endif
#ifdef IORING_SQ_TASKRUN
  mask |= IORING_SQ_TASKRUN;
#endif
  return mask != 0 && (IO_URING_READ_ONCE(*ring_.sq.kflags) & mask) != 0;
}

submission_queue_entry ring::get_sqe() noexcept {
  return submission_queue_entry(io_uring_get_sqe(&ring_));
}

int ring::peek_cqe(completion_queue_entry& cqe) noexcept {
  io_uring_cqe* raw_cqe = nullptr;
  const int result = io_uring_peek_cqe(&ring_, &raw_cqe);
  cqe = completion_queue_entry(raw_cqe);
  return result;
}

int ring::wait_cqe(completion_queue_entry& cqe) noexcept {
  io_uring_cqe* raw_cqe = nullptr;
  const int result = io_uring_wait_cqe(&ring_, &raw_cqe);
  cqe = completion_queue_entry(raw_cqe);
  return result;
}

int ring::wait_cqe_timeout(completion_queue_entry& cqe,
                           __kernel_timespec* timeout) noexcept {
  io_uring_cqe* raw_cqe = nullptr;
  const int result = io_uring_wait_cqe_timeout(&ring_, &raw_cqe, timeout);
  cqe = completion_queue_entry(raw_cqe);
  return result;
}

void ring::cqe_seen(completion_queue_entry cqe) noexcept {
  io_uring_cqe_seen(&ring_, cqe.raw());
}

io_uring* ring::raw() noexcept { return &ring_; }

const io_uring* ring::raw() const noexcept { return &ring_; }

int ring::native_fd() const noexcept { return ring_.ring_fd; }

int ring::wait_cqe_event(int ring_fd, unsigned wait_nr) noexcept {
  if (ring_fd < 0) {
    return -EINVAL;
  }
  const int result =
      static_cast<int>(syscall(SYS_io_uring_enter, ring_fd, 0U, wait_nr,
                               IORING_ENTER_GETEVENTS, nullptr, 0U));
  return result < 0 ? -errno : result;
}

bool ring::is_open() const noexcept { return open_; }

}  // namespace bnio::base
