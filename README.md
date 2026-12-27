# bnio

**bnio** is a C++20 async I/O library. Every operation is a lazy sender that
composes with the standard receiver pattern — TCP, TLS (OpenSSL), UDP, DNS
resolution, timers, and composed writes are all built in.

> **Status:** Linux runs on io_uring, macOS and BSD on kqueue. Both backends
> share the same `io_context`, TCP, UDP, DNS, timer, and TLS APIs. TLS needs
> OpenSSL ≥ 1.1.1. To build without TLS, set `-DBNIO_ENABLE_SSL=OFF`.

## Upgrading to 0.7

Rebuild the library and its consumers together. The TLS stream template now
lives in `bnio::ssl::stream` (`bnio::ssl::tcp::stream` remains as a
compatibility alias), Layer 2 native request contracts live under
`bnio::async_io::linux_native` and `bnio::async_io::bsd_native`, and the
default `FETCH` and release builds now pin bexec `v0.4.0` while manual
builds continue to support bexec `v0.3.0` (`BNIO_BEXEC_MIN_VERSION=0.3.0`).
Direct scheduling delivers status through `set_value(std::error_code)`; see
the [scheduler adapter example](docs/examples.md#scheduler_adapter) when
composing with `bexec::starts_on`, `bexec::on`, or deferred scope joins.

---

## Quick start

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

A minimal example — a one-shot timer, the same on either backend:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>
#include <chrono>
#include <iostream>
#include <ostream>
#include <system_error>

struct timer_receiver {
  // set_value carries the result, including a leading std::error_code:
  //   ec == {}       → success
  //   ec == canceled → cancelled by a non-token source: io_context::stop()
  //                    aborting the wait, a timer object-API cancellation,
  //                    or a kernel-level cancel
  //   ec == <other>  → recoverable failure (errno-derived)
  void set_value(std::error_code ec) noexcept {
    if (ec) {
      std::cout << "Timer wait failed: " << ec.message() << std::endl;
    } else {
      std::cout << "Timer expired successfully." << std::endl;
    }
    ioc.stop();
  }
  // set_stopped is emitted if and only if the stop token visible in the
  // receiver environment was cancelled (cooperative cancellation). This
  // example uses no stop token, so this branch is not reached.
  void set_stopped() noexcept {
    std::cout << "Timer wait cancelled through its stop token." << std::endl;
    ioc.stop();
  }

  bnio::io_context &ioc;
};

int main() {
  bnio::io_context ctx;
  bnio::steady_timer timer(ctx, std::chrono::milliseconds(100));

  auto sender = timer.async_wait();
  auto op = bexec::connect(std::move(sender), timer_receiver{ctx});
  bexec::start(op);

  ctx.run();  // returns once the timer completes
}
```

Use `<bnio/bnio.h>` for the public API or a narrower header such as
`<bnio/buffer.h>` for individual components. Public templates include some
low-level types from `bnio::base` and `bnio::async_io`. These namespaces and
`bnio::detail` contain implementation details.

Each async factory returns a lazy sender; `bexec::connect` binds it to a
receiver, `bexec::start` submits it, and `ctx.run()` pumps the loop until it
finishes. The [usage guide](docs/usage/index.md) covers the sender/receiver
model in depth, and [examples](docs/examples.md) has TCP, TLS, DNS, and HTTP
samples (including a small `mini_curl`).

Direct scheduling delivers the status as `set_value(std::error_code)`.
For `bexec::starts_on`, `bexec::on` and deferred scope joins, the
[scheduler adapter example](docs/examples.md#scheduler_adapter) shows
how to choose which statuses let the next step run.

---

## Using bnio

The simplest option is to add bnio straight to your CMake tree:

```cmake
add_subdirectory(bnio)
target_link_libraries(your_app PRIVATE bnio::bnio)
```

To install as a system-wide package instead, bnio ships a standard CMake package
and a pkg-config file:

```sh
cmake --install build --prefix /usr/local
```

```cmake
find_package(bnio CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE bnio::bnio)
```

```sh
c++ -std=c++20 app.cpp $(pkg-config --cflags --libs bnio)
```

bnio also builds DEB and RPM packages through CPack. Enable it with
`BNIO_PACKAGE=ON` and run `cpack`:

```sh
cmake -S . -B build-pkg -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
  -DBNIO_INSTALL=ON -DBNIO_PACKAGE=ON
cmake --build build-pkg
(cd build-pkg && cpack -G DEB && cpack -G RPM)
```

That gives you a runtime and a development package for each format —
`libbnio0` / `libbnio-dev` on Debian-style systems, `bnio` / `bnio-devel` on
RPM-based ones.

See [GitHub Releases](https://github.com/haomingbai/bnio/releases) for the
packages available for each version. Download both components and their
[checksum file](docs/release-packages.md) into the same directory.

**Release RPMs are unsigned.** On Fedora 45, RPM 6.1 requires signatures
by default for direct `rpm -i` installs. DNF5 has a
separate policy for local files. If your system requires signed packages,
[build bnio from source](docs/build.md) or use a package from a trusted signer.

```sh
# Debian / Ubuntu
sha256sum -c SHA256SUMS.deb &&
  sudo dpkg -i bnio-*-Linux-runtime.deb bnio-*-Linux-development.deb

# Fedora / RHEL, where policy permits unsigned local packages
sha256sum -c SHA256SUMS.rpm &&
  sudo dnf install ./bnio-*-Linux-runtime.rpm ./bnio-*-Linux-development.rpm
```

Build options, dependency providers, coverage, and packaging details are in
[docs/build.md](docs/build.md).

---

## License

MIT — see [LICENSE](LICENSE).
