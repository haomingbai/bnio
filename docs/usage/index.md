# bnio Usage Guide

Welcome to the `bnio` usage guide. This guide is organized as a progressive,
tutorial-style walkthrough of the library: start with the sender/receiver model
and a minimal event loop, move on to schedulers, cancellation, and streams, and
finish with TLS, generic programming, coroutines, and native adapters.

If you are new to `bnio`, read Chapters 1 through 3 in order. Chapters 4, 5, and
6 can be read in any order depending on the protocols and abstractions you need.

## Chapters

| Chapter | Topic | What you will learn |
|---------|-------|---------------------|
| [Chapter 1](01-getting-started.md) | **Getting Started** | `io_context`, lazy senders (`factory -> connect -> start -> run`), writing receivers, why I/O status travels in `set_value`, operation-state lifetime, and your first complete program. |
| [Chapter 2](02-scheduling-and-cancellation.md) | **Scheduling, Cancellation, and Context Lifecycle** | `post` / `dispatch` / `defer` schedulers, direct scheduling with `bexec::schedule`, writing a `scheduler_adapter` for `starts_on` / `on` / `join`, cancellation arbitration, `io_context_options`, passive submission & `cpu_batch_interval`, and `run()` / `stop()` / `request_stop()` / `join()`. |
| [Chapter 3](03-buffers-and-streams.md) | **Buffers, TCP, and Local (AF_UNIX) Sockets** | Fixed and dynamic buffers, read-all vs read-some and write-all vs write-some, IP addresses and endpoints, TCP servers & clients, AF_UNIX stream sockets & acceptors, and closing descriptors safely across `io_uring` and `kqueue`. |
| [Chapter 4](04-datagrams-dns-and-files.md) | **UDP, Local Datagrams, DNS, Timers, and File I/O** | Unconnected and connected UDP and AF_UNIX datagrams, asynchronous DNS resolution, `steady_timer` expiry and cancellation rules, descriptor polling (`async_poll`), and streaming vs positioned file I/O. |
| [Chapter 5](05-tls-and-ssl.md) | **TLS with OpenSSL** | Configuring `ssl::context`, choosing or nesting a TLS transport (`<bnio/ssl/stream.h>`), handshake/read/write/shutdown and error semantics, context switching, ALPN/SNI/ClientHello/certificate callbacks and their lifetime rules, and callback-driven handshake pause/retry. |
| [Chapter 6](06-generic-code-coroutines-and-native.md) | **Generic Code, Coroutines, and Native Adapters** | Complete operation signature table, customization point objects (CPOs) and scheduler capability concepts, building a C++20 coroutine awaiter over `bexec` senders, and Layer 2 native request contracts. |

## Quick Header Map

Most applications only need the top-level umbrella header:

```cpp
#include <bnio/bnio.h>
```

When you want finer-grained includes, pick from the public headers below.
Headers and namespaces under `detail` are private implementation details.

| Header | Contents |
|--------|----------|
| `<bnio/bnio.h>` | Complete high-level application API (context, sockets, buffers, DNS, timers, TLS when enabled, CPOs). |
| `<bnio/io_context.h>` | `bnio::io_context`, `io_context_options`, `steady_timer`, schedulers, and CPOs (`<bnio/io_context_cpo.h>`). |
| `<bnio/buffer.h>` | `mutable_buffer`, `const_buffer`, `bnio::buffer(...)`, and `dynamic_buffer(...)` adapters. |
| `<bnio/ip.h>` | `bnio::ip::address`, `bnio::ip::endpoint`, IP parsers, and DNS aliases. |
| `<bnio/tcp.h>` | `bnio::tcp::socket` (`tcp_socket`) and `bnio::tcp::acceptor` (`tcp_acceptor`). |
| `<bnio/udp.h>` | `bnio::udp::socket` (`udp_socket`) and `bnio::udp::make_resolve_query(...)`. |
| `<bnio/local.h>` | `bnio::local::endpoint`, `stream_socket`, `stream_acceptor`, and `datagram_socket`. |
| `<bnio/ssl.h>` | `bnio::ssl::context`, default `ssl::stream<>` (includes `<bnio/tcp.h>`), TLS CPOs, and handshake-pause helpers. |
| `<bnio/ssl/stream.h>` | Generic `bnio::ssl::stream<NextLayer>` without pulling in the TCP socket implementation. |
| `<bnio/async_io.h>` | Portable Layer 2 views: `buffer_view`, `descriptor_view`, `random_access_file`, and socket views. |
| `<bnio/async_io/linux/io_uring_operations.h>` | Linux Layer 2 native request contracts (`bnio::async_io::linux_native`). |
| `<bnio/async_io/bsd/kqueue_operations.h>` | BSD/macOS Layer 2 native request contracts (`bnio::async_io::bsd_native`). |

## Related Documentation

- **Runnable examples**: [`../examples.md`](../examples.md) — walkthroughs and
  build commands for all 13 example programs in `examples/`.
- **Architecture**: [`../design/architecture.md`](../design/architecture.md) —
  the three-layer design (`base`, `async_io`, `io_context`).
- **Lifecycle & ownership**: [`../design/lifecycle.md`](../design/lifecycle.md)
  — ownership rules, shutdown ordering, and invariants.
- **Build & packaging**: [`../build.md`](../build.md) — CMake options,
  installing, and consuming `bnio`.
