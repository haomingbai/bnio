#include <bnio/bnio.h>

#include <bexec/scheduler.hpp>
#include <bexec/sync_wait.hpp>
#include <cerrno>
#include <system_error>
#include <tuple>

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
  bnio::io_context context;
  context.stop();
  auto result = bexec::this_thread::sync_wait(
      bexec::schedule(context.get_post_scheduler()));
  if (!result) return 3;
  if (std::get<0>(*result) != std::errc::operation_canceled) return 4;
#endif
  return 0;
}
