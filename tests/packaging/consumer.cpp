#include <bnio/bnio.h>

int main() {
  const auto address = bnio::async_io::ip::address::loopback_v4();
  return address.is_v4() ? 0 : 1;
}
