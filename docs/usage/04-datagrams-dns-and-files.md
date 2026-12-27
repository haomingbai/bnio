# Chapter 4: UDP, Local Datagrams, DNS, Timers, and File I/O

**What you'll learn**

- How to send and receive datagrams with unconnected and connected `udp::socket`
  and `local::datagram_socket`.
- How to resolve hostnames asynchronously with `dns_query`, `dns_result_view`,
  and `async_resolve(...)`.
- How `steady_timer` handles relative/absolute expiries, clamping, cancellation,
  moves, and unregistered timers.
- How to poll arbitrary file descriptors with `async_poll(...)`.
- How to choose between streaming (`descriptor_view`) and positioned
  (`random_access_file`) asynchronous file I/O.

## UDP Datagrams (Unconnected and Connected)

Unlike TCP streams, UDP operations always transfer **exactly one datagram**.
They preserve message boundaries and never perform stream-style read-all or
write-all loops (`async_read` / `async_write` do not apply to UDP).

`bnio::udp::socket` (aliased as `bnio::udp_socket`) supports two modes:

### Unconnected Mode: `async_send_to` and `async_receive_from`

Use unconnected operations when a single socket communicates with multiple
peers:

```cpp
bnio::io_context ctx;
auto scheduler = ctx.get_post_scheduler();

bnio::udp::socket sock;
if (auto ec = sock.open(bnio::ip::udp::v4())) {
  // handle error
}

auto dest = bnio::ip::endpoint::loopback_v4(9000);
std::string payload = "ping";

// async_send_to copies `dest` when the sender is created.
auto send_sender =
    sock.async_send_to(scheduler, bnio::buffer(payload), dest, 0);

// async_receive_from borrows `peer` as output storage: keep `peer` alive
// until the receive operation completes!
std::array<char, 2048> reply{};
bnio::ip::endpoint peer{};
auto recv_sender =
    sock.async_receive_from(scheduler, bnio::buffer(reply), peer, 0);
```

### Connected Mode: `connect`, `async_send`, and `async_receive`

Call `sock.connect(endpoint)` synchronously to set a default peer, then exchange
datagrams without passing an endpoint on every call:

```cpp
bnio::udp::socket sock;
std::error_code ec;
if ((ec = sock.open(bnio::ip::udp::v4())) ||
    (ec = sock.connect(bnio::ip::endpoint::loopback_v4(9000)))) {
  // handle error
}

auto send_sender = sock.async_send(scheduler, bnio::buffer(payload), 0);
auto recv_sender = sock.async_receive(scheduler, bnio::buffer(reply), 0);
```

### Key UDP Rules

- **Endpoint lifetime:** `async_send_to()` copies its destination endpoint when
  the owner creates the sender. By contrast, `async_receive_from()` **borrows**
  the output endpoint reference — keep that endpoint object alive until
  completion.
- **Representable destination required:** `bind()`, `connect()`, and
  `async_send_to()` all require a representable address; an unspecified
  destination fails with `std::errc::invalid_argument`. Even on a connected
  socket, `async_send_to()` never falls back to the default peer for an invalid
  address.
- **`MSG_TRUNC`:** On platforms where passing `MSG_TRUNC` returns the full
  datagram length rather than the truncated length, the reported `std::size_t`
  count can exceed your buffer's capacity. Only the bytes that fit inside the
  buffer are accessible.

## Local (AF_UNIX) Datagram Sockets

`bnio::local::datagram_socket` mirrors `udp::socket` for local IPC using
`bnio::local::datagram_protocol{}` and `bnio::local::endpoint` (see
[Local endpoints](03-buffers-and-streams.md#local-endpoints) in Chapter 3 for
path and Linux abstract-namespace rules):

- Use `async_send_to(scheduler, buffer, endpoint, flags)` and
  `async_receive_from(scheduler, buffer, peer, flags)` for per-datagram
  addressing. Keep the output `peer` endpoint alive until completion.
- Call `connect(endpoint)` to set a default peer, then use `async_send(...)`
  and `async_receive(...)`.
- The underlying non-owning view is `bnio::async_io::local::datagram_socket_view`.
- If decoding the peer address fails on receive, the operation reports
  `std::errc::address_family_not_supported` and resets the output endpoint,
  matching the IP decoders.

## Asynchronous DNS Resolution

DNS resolution runs on the context's scheduler and fills a caller-owned array
of `bnio::ip::endpoint` values:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>

#include <array>
#include <iostream>
#include <ranges>
#include <system_error>

struct resolve_receiver {
  bnio::io_context* ctx = nullptr;
  bnio::dns_result_view results;

  void set_value(std::error_code ec, std::size_t count) noexcept {
    if (ec) {
      std::cerr << "resolve failed: " << ec.message() << '\n';
    } else {
      for (const auto& ep : results | std::views::take(count)) {
        std::cout << "port=" << ep.port() << '\n';
      }
    }
    ctx->stop();
  }

  void set_stopped() noexcept { ctx->stop(); }
};

int main() {
  bnio::io_context ctx;
  std::array<bnio::ip::endpoint, 8> storage{};

  auto query = bnio::udp::make_resolve_query(
      "localhost", "8080", bnio::ip::udp::v4());
  auto sender = ctx.get_post_scheduler().async_resolve(
      query, bnio::dns_result_view(storage));

  auto op = bexec::connect(
      std::move(sender),
      resolve_receiver{&ctx, bnio::dns_result_view(storage)});
  bexec::start(op);
  ctx.run();
}
```

### DNS Types and Contracts

- **`bnio::dns_query`** — fixed-capacity owned query storing the host, service
  name or decimal port string, address-version filter, transport filter, and
  flags.
  - Setters accept a `std::string_view`, including a substring of the field's
    current contents.
  - Excess length or an embedded NUL clears the affected field and makes
    `query.valid()` return `false`; attempting resolution then fails with
    `std::errc::invalid_argument` until every invalid field is reassigned.
  - An empty field is valid and passes a null pointer to the platform resolver.
- **`bnio::dns_result_view`** — non-owning view over caller-owned
  `bnio::ip::endpoint` storage. Keep the backing storage alive until completion.
  `view.size()` is the **capacity**, not the number of resolved entries —
  iterating over the view covers the full capacity, so always bound your loop
  by the `std::size_t count` delivered to `set_value(ec, count)`.
- **`bnio::dns_transport` and `bnio::dns_query_flags`** — transport filters
  (`any`, `tcp`, `udp`) and flags (`passive`, `canonical_name`, `numeric_host`,
  `numeric_service`), combinable with `operator|`.
- **`bnio::udp::make_resolve_query(host, service, protocol)`** (plus a
  `std::uint16_t` port overload) builds a `dns_query` with UDP transport and
  the protocol's address family already configured.
- **Cancellation:** `async_resolve(...)` senders declare `set_stopped_t()` in
  their completion signatures, so connected receivers must implement
  `set_stopped()`. High-level DNS checks the receiver's stop token at startup
  and, if still active, again at execution; observing cancellation at either
  point delivers `set_stopped()` without writing endpoints. The context stop
  check runs next and yields `set_value(operation_canceled, 0)`. Once
  resolution enters the synchronous resolver call, a later token cancellation
  cannot interrupt it.

## Timers with `steady_timer`

`bnio::steady_timer` schedules monotonic deadlines on an `io_context`. Construct
one with either a relative duration or an absolute `time_point`, then await
`timer.async_wait()` (which completes with `set_value(std::error_code)` or
`set_stopped()`):

```cpp
bnio::io_context ctx;
bnio::steady_timer long_timer(ctx, std::chrono::seconds(10));
bnio::steady_timer short_timer(ctx, std::chrono::milliseconds(100));

// Calling long_timer.cancel() from short_timer's receiver completes
// long_timer's pending wait with std::errc::operation_canceled.
```

### Expiry Calculation and Edge Cases

- The relative constructor and `expires_after(duration)` truncate fractional
  clock ticks toward zero.
- Deadlines outside the clock's representable range saturate at
  `time_point::min()` (already expired) or `time_point::max()` (no finite
  timeout).
- A floating-point `NaN` duration behaves like a zero delay.
- A timer set to `time_point::max()` (no finite timeout) can still be cancelled
  or rescheduled later.

### Cancellation, Moves, and Unregistered Timers

- **Operations that cancel pending waits:** Calling `cancel()`,
  `expires_at(...)`, or `expires_after(...)`, moving from or move-assigning a
  `steady_timer`, or destroying it cancels its pending waits with
  `set_value(std::errc::operation_canceled)`.
- **Unregistered timers (`!timer.has_context()`):** A moved-from timer, or a
  timer constructed after context-stop Phase 2 has begun, has no bound context
  (`context == nullptr`). It remains completely legal to use:
  - `cancel()`, `expires_at(...)`, and `expires_after(...)` all return `0`
    (zero pending waits cancelled). Both `expires_at(...)` and
    `expires_after(...)` still update the saved expiry.
  - `expiry()` returns the saved expiry.
  - `async_wait()` completes inline with `set_value(operation_canceled)` — or
    `set_stopped()` if the receiver's stop token is already cancelled.
- **Registration timing and concurrency:** A Phase-1 `request_stop()` alone
  still allows new timer registrations; Phase 2 leaves newly constructed timers
  unregistered while keeping their expiry. A wait uses the timer object's
  registration at `bexec::start()`, including a replacement timer move-assigned
  after `bexec::connect()`. Keep the timer object alive and serialize moving,
  reassigning, and destroying it with wait registration. Observing
  `has_context() == true` does not reserve registration against a concurrent
  stop.

## Polling Descriptors with `async_poll`

To wait for readiness on any POSIX file descriptor (such as `STDIN_FILENO`, a
pipe, or a third-party library's socket), wrap the descriptor in
`bnio::async_io::descriptor_view` and call `scheduler.async_poll(view, mask)`:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>
#include <poll.h>
#include <unistd.h>

#include <iostream>
#include <system_error>

struct poll_receiver {
  bnio::io_context* ctx = nullptr;

  void set_value(std::error_code ec, unsigned ready_mask) noexcept {
    if (!ec && (ready_mask & POLLIN)) {
      std::cout << "stdin is readable\n";
    }
    ctx->stop();
  }

  void set_stopped() noexcept { ctx->stop(); }
};

// auto sender = ctx.get_post_scheduler().async_poll(
//     bnio::async_io::descriptor_view(STDIN_FILENO), POLLIN);
```

> **Ready-mask contract:** The `unsigned` ready mask is meaningful **only when
> `ec == {}`**. On error or cancellation, `bnio` always delivers `0` for the
> mask — errors travel solely in `ec`, and a negative native result is never
> cast to `unsigned`, so a failed poll can never trigger a spurious
> `ready_mask & POLLIN` branch.

## File I/O: Streaming vs Positioned

File descriptor I/O comes in two non-owning view families, both supporting
`async_read` (read-all), `async_read_some`, `async_write` (write-all), and
`async_write_some`:

| Family | View type | Offset handling | Concurrency on one fd | Best for |
|--------|-----------|-----------------|-----------------------|----------|
| **Streaming** | `bnio::async_io::descriptor_view(fd)` | Uses and advances the kernel file position (like `::read` / `::write`). `O_APPEND` yields kernel-atomic appends. | **At most one** streaming operation in flight per fd (concurrent ops race on the shared kernel position). | Sequential files, pipes, sockets, ttys (e.g., `file_cat`). |
| **Positioned** | `bnio::async_io::random_access_file(fd)` (or constructed from `descriptor_view`) | Mandatory trailing `offset` argument; leaves the kernel file position untouched. Read-all and write-all advance through `offset + transferred` per step. | **Any number** of positioned operations may overlap freely on one file. | Parallel range I/O, file headers/footers, database pages. |

```cpp
auto io = ctx.get_post_scheduler();

// Streaming: transfers at current kernel offset and advances it.
bnio::async_io::descriptor_view stream_fd(fd);
auto s1 = io.async_read_some(stream_fd, bnio::buffer(buf));

// Positioned: transfers at explicit offset 4096 without moving kernel offset.
bnio::async_io::random_access_file raf(fd);
auto s2 = io.async_read(raf, bnio::buffer(buf), 4096);
```

> **Watch out — positioned offset limits:** On `random_access_file`, any offset
> outside the signed `int64_t` range fails immediately with `EOVERFLOW`, even
> when `enable_immediate_io` is `false`. Passing `UINT64_MAX` explicitly never
> selects streaming mode — use `descriptor_view` whenever you want streaming
> semantics.

## Next Steps

- **Previous:** [Chapter 3: Buffers, TCP, and Local (AF_UNIX) Sockets](03-buffers-and-streams.md)
- **Next:** [Chapter 5: TLS with OpenSSL](05-tls-and-ssl.md)
- **Index:** [Usage Guide](index.md)
- **Runnable examples:** [`udp_echo`](../examples.md#udp_echo),
  [`udp_connected`](../examples.md#udp_connected),
  [`dns_lookup`](../examples.md#dns_lookup),
  [`timer_chain`](../examples.md#timer_chain),
  [`timer_cancel`](../examples.md#timer_cancel),
  [`poll_fd`](../examples.md#poll_fd), and
  [`file_cat`](../examples.md#file_cat)
