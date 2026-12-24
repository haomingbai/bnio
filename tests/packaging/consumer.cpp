#include <bnio/bnio.h>

#include <cerrno>

int main() {
#if defined(BNIO_SYSTEM_LINUX) && !defined(BNIO_DISABLE_BASE_LINUX)
  // Pull the native ring implementation into a static consumer too.
  bnio::base::ring ring;
  if (ring.enable() != -EINVAL) return 2;
#endif
  const auto address = bnio::async_io::ip::address::loopback_v4();
  return address.is_v4() ? 0 : 1;
}
