#include <bnio/bnio.h>

#include <bexec/just.hpp>
#include <bexec/on.hpp>
#include <bexec/sync_wait.hpp>
#include <cerrno>
#include <system_error>

int main() {
#if defined(BNIO_SYSTEM_LINUX) && !defined(BNIO_DISABLE_BASE_LINUX)
  // Pull the native ring implementation into a static consumer too.
  bnio::base::ring ring;
  if (ring.enable() != -EINVAL) return 2;
#endif
  const auto address = bnio::async_io::ip::address::loopback_v4();
  if (!address.is_v4()) return 1;

#if defined(BNIO_HAS_IO_CONTEXT)
  // A stopped scheduler reports its status through set_value(error_code).
  // The packaged bexec must propagate that error without starting the child.
  bnio::io_context context;
  context.stop();
  try {
    (void)bexec::this_thread::sync_wait(
        bexec::starts_on(context.get_post_scheduler(), bexec::just()));
    return 3;
  } catch (const std::error_code& ec) {
    if (ec != std::errc::operation_canceled) return 4;
  }
#endif
  return 0;
}
