# bnio

**bnio** is a C++20 asynchronous I/O library built on the sender/receiver model
([bexec](https://github.com/haomingbai/bexec)). Every async operation returns a
lazy sender that composes cleanly without callbacks hidden behind type erasure
or mandatory heap allocations.

On Linux, bnio runs natively on `io_uring`; on macOS and BSD, it runs on
`kqueue`. Both backends share the same high-level `io_context`, socket, timer,
DNS, file, and TLS APIs.

## Highlights

- **Sender/receiver native**: Every async factory returns a lazy sender that
  binds via `bexec::connect` and starts via `bexec::start`.
- **Status-in-value completions**: Operations report results through
  `set_value(std::error_code, ...)` and cooperative cancellation through
  `set_stopped()`, keeping partial progress (such as short reads/writes) intact
  without exception overhead.
- **Full transport stack**: TCP, UDP, AF_UNIX local sockets (stream and
  datagram), OpenSSL TLS (`bnio::ssl::stream<NextLayer>` over TCP or custom
  transports), asynchronous DNS resolution, steady timers, descriptor polling,
  and streaming/positioned file I/O.
- **Native multi-worker event loops**: Per-worker `io_uring` rings on Linux and
  per-worker `kqueue` loops on macOS/BSD, with `post`, `dispatch`, and `defer`
  schedulers.
- **Composable**: Built-in concepts and CPOs for generic async code, and
  straightforward C++20 coroutine integration on top of standard senders.

> **Requirements:** C++20 compiler, CMake ≥ 3.20, `liburing` ≥ 2.1 on Linux,
> and OpenSSL ≥ 1.1.1 for TLS (disable TLS with `-DBNIO_ENABLE_SSL=OFF`).

## Quick start

Build the library and run the test suite:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

A minimal one-shot timer program:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>

#include <chrono>
#include <iostream>
#include <system_error>

struct timer_receiver {
  void set_value(std::error_code ec) noexcept {
    if (ec) {
      std::cout << "Timer wait failed: " << ec.message() << '\n';
    } else {
      std::cout << "Timer expired.\n";
    }
    ioc.stop();
  }

  void set_stopped() noexcept {
    std::cout << "Timer wait stopped.\n";
    ioc.stop();
  }

  bnio::io_context& ioc;
};

int main() {
  bnio::io_context ctx;
  bnio::steady_timer timer(ctx, std::chrono::milliseconds(100));

  auto op = bexec::connect(timer.async_wait(), timer_receiver{ctx});
  bexec::start(op);

  ctx.run();
}
```

Include `<bnio/bnio.h>` for the full public API, or narrower headers such as
`<bnio/tcp.h>`, `<bnio/udp.h>`, `<bnio/local.h>`, `<bnio/ssl/stream.h>`, or
`<bnio/buffer.h>` when you only need a subset.

## Integrating bnio

### CMake subdirectory

```cmake
add_subdirectory(bnio)
target_link_libraries(your_app PRIVATE bnio::bnio)
```

### Installed package (CMake / pkg-config)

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

### Prebuilt & CPack packages

Prebuilt DEB and RPM packages (`runtime` + `development`) are published on
[GitHub Releases](https://github.com/haomingbai/bnio/releases) along with
SHA-256 checksums (see [docs/release-packages.md](docs/release-packages.md)):

```sh
# Debian / Ubuntu
sha256sum -c SHA256SUMS.deb &&
  sudo dpkg -i bnio-*-Linux-runtime.deb bnio-*-Linux-development.deb

# Fedora / RHEL (release RPMs are unsigned; local dnf install requires a policy that allows them)
sha256sum -c SHA256SUMS.rpm &&
  sudo dnf install ./bnio-*-Linux-runtime.rpm ./bnio-*-Linux-development.rpm
```

To build packages locally with CPack:

```sh
cmake -S . -B build-pkg -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
  -DBNIO_INSTALL=ON -DBNIO_PACKAGE=ON
cmake --build build-pkg
(cd build-pkg && cpack -G DEB && cpack -G RPM)
```

## Documentation

- [Usage Guide](docs/usage/index.md) — step-by-step chapters covering senders,
  schedulers, buffers, TCP/UDP/local sockets, DNS, timers, files, TLS, and
  coroutines
- [Examples](docs/examples.md) — runnable programs including an echo server,
  TLS tunnel, dynamic SNI certificate server, scheduler adapters, and `mini_curl`
- [Build & Packaging](docs/build.md) — build options, dependency providers,
  sanitizers, coverage, and CPack details
- [Benchmarks](docs/benchmark/index.md) — performance comparisons against
  standalone Asio
- [Architecture & Design](docs/design/architecture.md) — layered design,
  [lifecycle rules](docs/design/lifecycle.md), and backend internals
- [Roadmap](docs/roadmap.md) — upcoming milestones

## License

MIT — see [LICENSE](LICENSE).
