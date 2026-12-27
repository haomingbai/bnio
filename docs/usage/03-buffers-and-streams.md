# Chapter 3: Buffers, TCP, and Local (AF_UNIX) Sockets

**What you'll learn**

- How to pass caller-owned memory with `bnio::buffer(...)` and growable
  containers with `bnio::dynamic_buffer(...)`.
- The exact contract of `async_read` (read-all) vs `async_read_some` and
  `async_write` (write-all) vs `async_write_some`, including socket flags.
- How to construct and parse IP addresses and endpoints.
- How to build TCP servers and clients with `tcp::acceptor` and `tcp::socket`.
- How to use AF_UNIX local stream sockets and acceptors (`bnio::local`).
- How to close, release, assign, and shut down descriptors safely on both
  `io_uring` and `kqueue`.

## Buffers and Dynamic Buffers

### Non-Owning Buffer Views

`bnio::mutable_buffer` and `bnio::const_buffer` are lightweight, non-owning
`(pointer, size)` views. The free function `bnio::buffer(...)` constructs them
from:

- a raw pointer and byte length;
- `std::span`, `std::array`, `std::vector`, `std::string`, `std::string_view`;
- `bnio::async_io::buffer_view` (the Layer 2 aggregate `{void* data; std::size_t size;}`,
  accepted anywhere a buffer is expected);
- any contiguous random-access range supplying `data()` and `size()` over
  trivially copyable elements in range order. Element width is converted to
  bytes, and `const` pointee types yield a `const_buffer`. The range must be an
  lvalue or a `std::ranges::borrowed_range` so a temporary cannot leave an async
  operation with a dangling pointer.

### Growable Dynamic Buffers

`bnio::basic_dynamic_buffer<S>` adapts resizable random-access containers of
writable single-byte elements that provide `resize(size)`. All lengths —
including partial commit counts — are measured in bytes. Two standard aliases
are provided:

- `bnio::dynamic_string_buffer` (wraps `std::string`)
- `bnio::dynamic_byte_vector_buffer<Allocator>` (wraps `std::vector<std::byte, Allocator>`)

Use `bnio::dynamic_buffer(storage)` to create one:

```cpp
std::vector<unsigned char> bytes(128);
auto fixed = bnio::buffer(bytes);
auto dynamic = bnio::dynamic_buffer(bytes);

auto tail = dynamic.prepare(32);  // grows storage; may invalidate `fixed`
// After writing 12 bytes into `tail`, keep only those 12 bytes:
dynamic.commit(12);
// Caller-side framing can remove processed prefix bytes later:
dynamic.consume(12);
```

### Buffer Holder Lifetime and Reservation Semantics

Every async operation stores an internal holder that keeps the *view* or
*dynamic-buffer adapter* alive for the operation's duration, **not** the
underlying bytes:

- **Fixed views (`mutable_buffer`, `const_buffer`, `buffer_view`)**: you own the
  backing storage and must keep it alive and unmoved until completion.
- **Dynamic buffers (`dynamic_buffer(storage)`)**:
  - Constructing a socket or TLS **read** sender calls `prepare(4096)` on the
    container. That sender owns the reservation and is **move-only**. Keep the
    container alive and untouched until completion (or until an unstarted sender
    is destroyed).
  - Before delivering a read or receive result, the holder calls `commit(n)` up
    to the prepared capacity. An error with partial progress preserves those
    bytes; `set_stopped()`, a zero-progress error, or destroying an unstarted
    sender releases the entire reservation.
  - **Writes** borrow an immutable view and never commit.
  - If `prepare(n)` would exceed `max_size()` (including via integer overflow),
    the built-in adapters throw `std::length_error` and preserve the previous
    prepared region.
  - Custom storage types must preserve the existing prefix on growth, leave
    storage unchanged on failure, and support nonthrowing shrink. Custom dynamic
    adapters must keep their prepared view valid across moves and provide a
    nonthrowing `commit(n)` for every valid count including `0`.

Socket owners build the underlying scheduler sender during `bexec::connect`.
With `io_context` schedulers, built-in buffer adapters, and a nothrow-movable
receiver, connecting these operations is nonthrowing and can participate in
`bexec::when_all` in an empty environment without an exception channel. If a
custom scheduler's factory or child connection throws during `connect`, any
acquired dynamic read reservation is released during stack unwinding.

## Read-All vs Read-Some and Write-All vs Write-Some

`bnio` names its byte-stream transfer operations explicitly so you always know
whether a call performs one kernel attempt or loops over the entire buffer:

| Operation | Behavior | Applies to |
|-----------|----------|------------|
| `async_read(...)` | **Read-all**: repeats bounded native reads until the buffer is full or EOF arrives. EOF completes with `ec == {}` and the bytes read so far (`0` means EOF before any data). A first-step error propagates `ec` directly. *(Exception: on `ssl::stream`, `async_read` is one plaintext `SSL_read` step — see [Chapter 5](05-tls-and-ssl.md).)* | TCP streams, local streams, file descriptors (`descriptor_view` and `random_access_file`) |
| `async_read_some(...)` | **One read attempt**: completes with the byte count of one bounded native read (possibly shorter than the buffer, or `0` for EOF). Use for manual framing or streaming chunks. | TCP streams, local streams, TLS streams, file descriptors |
| `async_write(...)` | **Write-all**: repeats bounded native writes until the entire buffer is transferred, or an error, non-token cancellation, or stop-token cancellation occurs. | TCP streams, local streams, TLS streams, file descriptors |
| `async_write_some(...)` | **One write attempt**: completes with the byte count accepted by a single bounded native write. Use for custom framing, retry, or backpressure policies. | TCP streams, local streams, TLS streams, file descriptors |

> **Watch out — datagram sockets:** UDP and local datagram sockets transfer
> discrete messages and never use `async_read` / `async_write` loops. Use
> `async_send` / `async_receive` or `async_send_to` / `async_receive_from`
> instead (covered in [Chapter 4](04-datagrams-dns-and-files.md)).

### Socket Flags and `async_read`

For TCP and local streams, only pass flags to `async_read()` that consume each
reported byte and copy it into your buffer:

- `MSG_PEEK` can repeatedly return the same prefix after a short read.
- `MSG_TRUNC` can discard unread bytes beyond the buffer.

Both violate the read-all contract. To peek without consuming, call
`async_read_some(scheduler, buffer, MSG_PEEK)`. Single-attempt receives follow
the underlying platform's flag semantics. On Linux, pass `MSG_NOSIGNAL` on
socket writes (or ignore `SIGPIPE` process-wide) so writing to a closed peer
returns `EPIPE` in `ec` instead of killing the process.

## IP Addresses and Endpoints

`bnio::ip::address` and `bnio::ip::endpoint` are plain value types. Endpoints
provide convenience constructors and accessors:

- `bnio::ip::endpoint::loopback_v4(port)` / `any_v4(port)`
- `bnio::ip::endpoint::loopback_v6(port)` / `any_v6(port)`
- `ep.address()` and `ep.port()`

When `BNIO_HAS_ASYNC_IO_IP_ADDRESS_PARSER` is defined (the default on both POSIX
backends), `bnio::ip` provides bounded, allocation-free parsers:

```cpp
auto a = bnio::ip::make_address("127.0.0.1");    // std::optional<bnio::ip::address>
auto b = bnio::ip::make_addr("::1");             // alias of make_address
auto c = bnio::ip::make_v4_address("10.0.0.1");  // IPv4 only
auto d = bnio::ip::make_v6_address("fe80::1");   // IPv6 only
```

Each parser consumes the entire `std::string_view` using fixed-size local
storage without requiring a NUL terminator. Malformed input — including an
embedded NUL anywhere in the view — returns `std::nullopt`.

For both IP and local sockets, `bind()`, `connect()`, `async_connect()`, and
`async_send_to()` require a representable address; an unspecified destination
fails with `std::errc::invalid_argument`.

## TCP Servers and Clients

`bnio::tcp::acceptor` (aliased as `bnio::tcp_acceptor`) and `bnio::tcp::socket`
(aliased as `bnio::tcp_socket`) are move-only RAII owners whose synchronous
control calls (`open`, `bind`, `listen`, `close`, `shutdown`) return
`std::error_code` rather than throwing.

### Accepting Connections

`tcp_acceptor::async_accept(scheduler, flags)` completes with
`set_value(std::error_code ec, bnio::tcp_socket client)`:

- Ownership of the accepted descriptor transfers **only on success**.
- On any error (including context shutdown), the delivered `tcp_socket` is
  closed (`native_handle() == -1`), even if a custom scheduler supplied a
  nonnegative payload alongside the error.
- Descriptor `0` is a valid socket on success — always check `ec`, never
  `native_handle() > 0`.
- If enabling non-blocking mode on the accepted socket fails, the owner closes
  the descriptor and reports the setup error.

Here is the core setup for a TCP listener:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>

#include <iostream>
#include <system_error>

struct accept_receiver {
  bnio::io_context* ctx = nullptr;

  void set_value(std::error_code ec, bnio::tcp_socket client) noexcept {
    if (ec) {
      std::cerr << "accept ended: " << ec.message() << '\n';
      ctx->stop();
      return;
    }
    // Move `client` into a session object and start reading/writing.
    (void)client.close();
    ctx->stop();
  }

  void set_stopped() noexcept { ctx->stop(); }
};

int main() {
  bnio::io_context ctx;
  bnio::tcp_acceptor acceptor;
  std::error_code ec;

  if ((ec = acceptor.open(bnio::ip::tcp::v4())) ||
      (ec = acceptor.bind(bnio::ip::endpoint::loopback_v4(8080))) ||
      (ec = acceptor.listen(128))) {
    std::cerr << "listen failed: " << ec.message() << '\n';
    return 1;
  }

  // On multi-worker servers, consider ctx.get_defer_scheduler() so accept
  // re-arms rotate across workers instead of pinning to one worker.
  auto op = bexec::connect(acceptor.async_accept(ctx.get_post_scheduler(), 0),
                           accept_receiver{&ctx});
  bexec::start(op);
  ctx.run();
}
```

### Connecting as a TCP Client

A client opens a `tcp_socket`, connects with `async_connect(scheduler, endpoint)`
(which completes with `set_value(std::error_code)`), and then writes and reads:

```cpp
bnio::tcp_socket sock;
if (auto ec = sock.open(bnio::ip::tcp::v4())) {
  // handle open error
}

auto connect_sender = sock.async_connect(
    ctx.get_post_scheduler(), bnio::ip::endpoint::loopback_v4(8080));
// Connect, start, and after ec == {} begin async_write / async_read_some.
```

> **Tip:** Keep the socket open for the entire lifetime of every in-flight
> operation on it. For complete multi-step examples with operation registries
> and signal handling, see [`examples/echo_server/echo_server.cpp`](../../examples/echo_server/echo_server.cpp)
> and [`examples/tcp_client/tcp_client.cpp`](../../examples/tcp_client/tcp_client.cpp).

## Local (AF_UNIX) Stream Sockets and Acceptors

`bnio::local` provides a dedicated type family for AF_UNIX sockets with the same
move-only RAII ownership and `std::error_code`-returning control API as TCP and
UDP.

### Local Endpoints

`bnio::local::endpoint` supports three forms:

- `bnio::local::endpoint()` — `endpoint_kind::unspecified` (also returned when
  decoding an unnamed peer).
- `bnio::local::endpoint(path)` — filesystem path (`endpoint_kind::path_name`).
  The view must exclude the NUL terminator; an embedded NUL anywhere leaves the
  endpoint unspecified. An empty string retains `path_name` kind but cannot be
  used as a socket address.
- `bnio::local::endpoint::abstract(name)` — Linux abstract namespace (available
  only when `BNIO_HAS_ASYNC_IO_LINUX` is defined). The leading NUL byte is
  implicit and consumes one byte of path capacity; every byte in `name` is
  significant, including embedded NULs. An empty abstract name is valid.

`bnio::local::endpoint::max_path_length` equals `sizeof(sockaddr_un::sun_path)`
— 108 bytes on Linux, 104 bytes on BSD/macOS. Oversized paths leave the endpoint
unspecified, causing the consuming socket call to fail with
`std::errc::invalid_argument` without issuing a syscall.

### Local Stream Server and Client

Pass `bnio::local::stream_protocol{}` to `open()`. Underlying non-owning views
use `bnio::async_io::local::stream_socket_view`.

```cpp
bnio::io_context ctx;
auto scheduler = ctx.get_post_scheduler();

const bnio::local::endpoint path("/tmp/bnio-demo.sock");

bnio::local::stream_acceptor acceptor;
// Check every returned std::error_code in production code.
acceptor.open(bnio::local::stream_protocol{});
acceptor.bind(path);
acceptor.listen(16);

// Completes with set_value(std::error_code, bnio::local::stream_socket).
auto accept_sender = acceptor.async_accept(scheduler);

bnio::local::stream_socket client;
client.open(bnio::local::stream_protocol{});
auto connect_sender = client.async_connect(scheduler, path);
```

`local::stream_socket` provides `async_read`, `async_read_some`, `async_write`,
and `async_write_some` with the same read-all, write-all, and single-attempt
semantics as `tcp::socket`. `local::stream_acceptor::async_accept()` follows the
same ownership rule as TCP: on failure or cancellation, the delivered
`local::stream_socket` is closed with `native_handle() == -1`.

### Local Stream Error Normalization and Common Pitfalls

- **Partial-write normalization:** When `local::stream_socket::async_write()`
  has already transferred at least one byte and then encounters `not_connected`
  or `connection_reset`, it normalizes the error to `broken_pipe` and reports
  the total byte count transferred. With zero bytes transferred, the original
  native error passes through unchanged. Reads and `async_write_some()` always
  preserve native errors.
- **Stale socket files:** Binding over an existing filesystem socket fails with
  `EADDRINUSE`; unlinking a stale path before `bind()` is the application's
  responsibility.
- **Other common errors:** `ECONNREFUSED` (connecting to a bound-but-not-listening
  or stale path), `EPIPE` (peer closed on send/write), `ENOTCONN` (sending
  without a peer), `EAFNOSUPPORT` (wrong address family), and `invalid_argument`
  (unspecified or oversized endpoint).
- **Out of scope:** `SOCK_SEQPACKET`, `connect_pair`, credential passing, and
  file descriptor passing (`SCM_RIGHTS`) are not part of this API.

*(For AF_UNIX datagram sockets, see [Chapter 4](04-datagrams-dns-and-files.md#local-af_unix-datagram-sockets).)*

## Closing Descriptors Safely

Calling `close()` closes the owned descriptor and returns it to the OS — it does
**not** cancel operations already in flight. Because the two POSIX backends
behave differently when a descriptor closes mid-operation, pay close attention to
this distinction:

### `io_uring` (Linux) vs `kqueue` (BSD / macOS)

- **On `io_uring`:** An already-submitted request holds its own kernel file
  reference, so it still completes via its CQE after `close()`. Your receiver
  may run after the socket is closed with whatever result the kernel reports.
  Keep the operation state and every referenced buffer alive until that
  completion arrives.
  - On a forced shutdown, the worker attempts to cancel pending requests and
    collect their CQEs before closing the ring, delivering cancellations after
    close. Keep buffers alive through `join()` and the last callback that uses
    them (a concurrent drainer may still own callbacks after workers exit;
    neither `stop()` nor `request_stop()` waits for them).
  - If the ring fails or cancellation is unavailable, a synthetic fallback
    completion does not prove the kernel has released the buffer. When you need
    that guarantee, let operations finish naturally before stopping the context.
- **On `kqueue`:** Closing a descriptor removes the kevents registered for it,
  so an operation waiting on that descriptor may **never complete on its own**.
  **Do not call `close()` while operations are in flight on `kqueue`** — wait
  for them to finish, or stop the context and wait with `join()`.

### `open`, `assign`, `release`, and `shutdown`

- **`open()`** creates a non-blocking socket with `FD_CLOEXEC` set.
- **Owning constructor / `assign(fd)`** transfers descriptor ownership and
  leaves `FD_CLOEXEC` unchanged. `assign()` closes a different previously owned
  descriptor first, and always restores `O_NONBLOCK` (even when reassigning the
  same fd, which affects duplicates sharing the same open file description). If
  setup fails, the transferred descriptor is closed — check `is_open()` before
  use. Passing a negative descriptor clears the owner.
- **Borrowed descriptors:** If you do not want to transfer ownership, call
  `bnio::base::set_descriptor_nonblocking(fd)` from `<bnio/base/descriptor.h>`.
  It returns `0` on success or a negative errno on failure, and leaves closing
  the fd to you.
- **`release()`** returns ownership of the raw fd to the caller without
  cancelling outstanding work.
- **`shutdown(how)`** disables reads, writes, or both on a connected stream
  socket while leaving the descriptor open; it does not cancel in-flight work.

> **Note:** `bnio` does not provide per-socket `cancel()`. The only
> operation-level cancellation method is `steady_timer::cancel()`; for
> context-wide cancellation, use `io_context::stop()` (or `request_stop()`
> followed by `join()`).

## Next Steps

- **Previous:** [Chapter 2: Scheduling, Cancellation, and Context Lifecycle](02-scheduling-and-cancellation.md)
- **Next:** [Chapter 4: UDP, Local Datagrams, DNS, Timers, and File I/O](04-datagrams-dns-and-files.md)
- **Index:** [Usage Guide](index.md)
- **Runnable examples:** [`echo_server`](../examples.md#echo_server),
  [`tcp_client`](../examples.md#tcp_client), and
  [`mini_curl`](../examples.md#mini_curl)
