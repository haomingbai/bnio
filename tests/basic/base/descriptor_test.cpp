#include <bnio/base.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include <cerrno>

namespace {

using bnio::base::set_descriptor_nonblocking;

TEST(DescriptorTest, preserves_status_flags_and_does_not_adopt_the_fd) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  for (int fd : fds) {
    const int flags = ::fcntl(fd, F_GETFL);
    const int descriptor_flags = ::fcntl(fd, F_GETFD);
    EXPECT_GE(flags, 0);
    EXPECT_EQ(set_descriptor_nonblocking(fd, flags), 0);
    EXPECT_EQ(::fcntl(fd, F_GETFL), flags | O_NONBLOCK);
    EXPECT_EQ(set_descriptor_nonblocking(fd), 0);
    EXPECT_EQ(::fcntl(fd, F_GETFL), flags | O_NONBLOCK);
    EXPECT_EQ(::fcntl(fd, F_GETFD), descriptor_flags);
    EXPECT_EQ(::close(fd), 0);
  }
}

TEST(DescriptorTest, distinguishes_lookup_and_update_failures) {
  EXPECT_EQ(set_descriptor_nonblocking(-1), -EBADF);
  EXPECT_EQ(set_descriptor_nonblocking(-1, 0), -EBADF);
  errno = EIO;
  EXPECT_EQ(set_descriptor_nonblocking(-1, -1), -EIO);
}

}  // namespace
