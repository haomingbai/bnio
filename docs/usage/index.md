# Usage Guide

This guide introduces bnio in the order most users need it: first the
sender/receiver operation model, then the available operation families, then
the scheduler capability concepts used by generic code, followed by submission
mode choices and coroutine integration.

## Public API

Use the umbrella header for the high-level application API.

```cpp
#include <bnio/bnio.h>
```

Applications typically use `bnio::io_context`, the socket owners and their
schedulers. The portable views in `<bnio/async_io.h>` include
`bnio::async_io::buffer_view`, `descriptor_view` and the local socket views.

For a native adapter, include `<bnio/async_io/linux/io_uring_operations.h>`
on Linux or `<bnio/async_io/bsd/kqueue_operations.h>` on BSD. These headers
expose the [Layer 2 request contracts](../design/architecture/async-io-layer.md#native-request-contracts)
in `bnio::async_io::linux_native` and `bnio::async_io::bsd_native`.
A request describes one attempt. The connected operation owns the request,
and the caller keeps its buffers, descriptor and any output endpoint alive
until completion. Headers and names under `detail` are private.

On Linux, start a native socket or file operation with `bexec::start(op)`
after binding the [worker's shared state](../design/lifecycle.md#native-shared-state-lifetime).
Keep driving the worker until delivery. The raw receiver takes
`set_value(std::error_code, int result, unsigned flags)` or `set_stopped()`.
Check the error before interpreting the signed result. A successful accept
can return descriptor zero. For a raw accept or receive-from operation,
also check the output endpoint if the peer address is required. An
unrecognized address clears the endpoint and preserves a successful CQE.

For architecture background, see [`../design/architecture.md`](../design/architecture.md).
For lifetime rules, see [`../design/lifecycle.md`](../design/lifecycle.md).
For runnable examples, see [`../examples.md`](../examples.md).

## 1. Basic sender/receiver operations

At the `io_context` layer, every asynchronous factory returns a lazy sender.
Creating the sender does not start I/O. The common lifecycle is:

```text
factory call -> sender -> bexec::connect(receiver) -> operation
operation -> bexec::start(operation) -> ctx.run() -> receiver completion
```

A minimal receiver handles the two completion channels bnio senders emit:

```cpp
struct read_receiver {
  // set_value carries the result. The leading std::error_code distinguishes
  // the outcomes that the operation can report itself:
  //   ec == {}       → no I/O error, check the byte count
  //   ec == canceled → cancelled by a non-token source: io_context::stop()
  //                    aborting the operation, a timer object-API
  //                    cancellation, or a kernel-level cancel
  //   ec == <other>  → I/O error, interpreted by the caller
  void set_value(std::error_code ec, std::size_t n) noexcept {
    if (ec) {
      // Failure or non-token cancellation. Write-all/read-all senders
      // still report the bytes transferred so far through n.
    } else {
      // n bytes were transferred.
    }
  }

  // set_stopped is emitted if and only if the operation observed that the
  // stop token visible in its receiver environment was cancelled — the
  // cooperative, user-driven cancellation channel. It carries no payload.
  void set_stopped() noexcept {
    // The stop token was cancelled; no result is reported.
  }
};
```

A sender is connected to a receiver to create an operation state. Keep that
operation state alive until completion. In this small example the operation
lives on the stack until `ctx.run()` returns:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>

#include <array>

int main() {
  bnio::io_context ctx;
  auto scheduler = ctx.get_post_scheduler();

  bnio::tcp_socket socket;
  // Assume socket has already been opened and connected.

  std::array<char, 4096> bytes{};
  auto sender = socket.async_read(scheduler, bnio::buffer(bytes), 0);
  auto operation = bexec::connect(std::move(sender), read_receiver{});

  bexec::start(operation);
  ctx.run();
}
```

### Why I/O status travels with the value

A short read may contain a complete line or only part of a fixed-size frame.
At EOF a file copy may be finished, while a parser still waiting for a
header has a truncated message. After a short write, the byte count tells
the caller where to resume. Even `operation_canceled` can mean an expected
shutdown for a server or a missed delivery for its client.

bnio keeps the status and any progress together in `set_value(ec, ...)`
so the application can make that decision. A zero code tells you that the
operation reported no I/O error. Check the count against your protocol.
Read-all and write-all operations can report a nonzero code alongside the
bytes already transferred. A context abort, timer cancellation through
the object API and kernel-level `ECANCELED` also travel as values.

An observed stop request from the receiver's token has its own channel,
`set_stopped()`, with no status or byte count. The token may come from
the caller or from an enclosing algorithm such as `when_all`. Receivers
expose the token through `get_env()`. The I/O and schedule senders here
use only these two channels. An application adapter can introduce
`set_error` when its policy needs it.

Value signatures describe the actual arguments. For example,
`set_value_t(std::error_code, std::size_t)` accepts a receiver with only
`void set_value(std::error_code&&, std::size_t&&) && noexcept` for the value
channel. The sender passes both arguments as rvalues, including on error.
Move an accepted socket into the object that will own it. Copy any status
or count you need beyond the callback.

### Cancellation and stop

Which channel a cancellation fires on depends only on its source:

| Cancellation source | Completion |
|---------------------|------------|
| Stop token visible in the receiver environment (user-provided, or forwarded by a composite sender algorithm) | `set_stopped()` |
| `io_context::stop()` (or `request_stop()` whose Phase 2 is completed by a worker or `join()`) aborting inflight I/O or not-yet-executed queued work | `set_value(operation_canceled, ...)` |
| `steady_timer::cancel()`, `expires_after()`, timer destruction | `set_value(operation_canceled)` |
| `async_wait()` on an unregistered timer (moved-from `steady_timer`, or waits aborted by the context-stop Phase 2) | `set_value(operation_canceled)` |
| Kernel-level cancel (CQE / kevent reporting `ECANCELED`) | `set_value(ECANCELED, ...)` |

Rules that follow from the table:

- A token cancellation observed during completion arbitration takes priority
  over context stop. Each operation defines when it checks the token. A later
  cancellation cannot replace an already selected result.
- `io_context::stop()` requests the stop and returns. Phase 1 only records
  the request; Phase 2 (abort pending timers, publish `stopping`) and the
  drain are completed by the workers as they leave `run()`, by `join()`, or —
  when no worker is running — synchronously by the `stop()` caller, which
  also drains the shared queues inline. `io_context::request_stop()` is the
  async-signal-safe Phase-1-only form. It leaves timer cancellation and
  delivery to Phase 2 and the drainers. After a signal, use `join()` from
  ordinary code to wait for worker cleanup and accepted callbacks. Finish
  external calls and retire signal handlers before destroying the context.
- The relative `steady_timer` constructor and `expires_after()` truncate
  fractional clock ticks toward zero. Deadlines outside the clock range
  saturate at `time_point::min()` (expired) or `time_point::max()` (no finite
  timeout). A floating-point NaN acts like a zero delay. A timer with no
  finite timeout can still be cancelled or rescheduled.
- An unregistered timer (`context == nullptr`, observable via
  `steady_timer::has_context()`) is legal to keep using: `cancel()` and
  `expires_after()` return `0` (no pending waits to cancel; `expires_at()`
  still updates the saved expiry), `expiry()` returns the saved expiry, and
  `async_wait()` completes inline with `set_value(operation_canceled)` — or
  `set_stopped()` when the receiver's stop token is already cancelled.
- A timer constructed after Phase 2 begins keeps its expiry and remains
  unregistered. A Phase-1 request alone still allows registration. A wait
  uses the timer object's registration at `start()`, including a replacement
  assigned after `connect()`. Keep that object alive and serialize moving,
  reassigning and destroying it with wait registration. A move cancels
  previously submitted waits. A positive `has_context()` observation does
  not reserve a registration across a concurrent stop.
- Already-completed results are delivered unchanged: work whose result exists
  before a stop is not fabricated as cancelled.
- Queued I/O that has not reached the kernel is aborted by a stop and completes
  with `set_value(operation_canceled, ...)`. Each native I/O step checks the
  receiver's stop token and the context before touching the descriptor.
  After `request_stop()`, a new step can queue its cancellation without
  reading or writing any bytes. A stop racing an eager syscall cannot undo
  its effects. Keep the descriptor and buffers alive through completion.
  For TLS streams this covers
  staged completions too: a handshake or read/write result the SSL state
  machine has already produced (a TLS failure, an orderly close, transferred
  bytes) is delivered unchanged even when the context stopped before the
  final post-handoff to the receiver runs; the post step never overwrites the
  staged result with `operation_canceled`.
- Write-all and read-all senders report the bytes transferred so far when
  they complete with `set_value(operation_canceled, ...)`; on
  `set_stopped()` no byte count is reported.
- `io_context::run()` returns success on normal shutdown and
  `operation_canceled` when a stop request prevents entry. Linux maps a
  failed ring open to `not_enough_memory` and reports specific errors from
  enabling the ring or installing wake polls. BSD reports the errno from
  queue creation, wake pipe setup or filter registration. If the shared
  pipe could not open at construction, stop and join the context and
  create a new one. A worker that fails to register a wake filter can
  still deliver callbacks during its [exit drain](../design/lifecycle.md).
  Use `join()` to wait for all accepted work, including work claimed by
  another thread.
- With `bexec::this_thread::sync_wait`, `set_stopped()` yields `std::nullopt`.
  A context stop that aborts the operation yields an engaged optional
  carrying `operation_canceled`.
- `when_all` over children aborted by a context stop aggregates their
  `set_value(operation_canceled, ...)` completions instead of
  short-circuiting with `set_stopped()`. The scheduler's read-all,
  write-all and DNS senders, timer waits and `join()` support this
  composition even with an empty receiver environment. Connecting
  these senders is nonthrowing for nothrow-movable receivers. Keep
  `join()` off worker threads and out of stop and join callbacks.
- High-level DNS checks the receiver token at startup and, if still active,
  again at execution. Cancellation observed at either point delivers
  `set_stopped()` without writing endpoints. The context stop check follows
  separately and can yield `set_value(operation_canceled, 0)`. A token
  cancellation after its last check cannot interrupt resolution. Keep the
  output alive until completion.
- DNS `async_resolve(...)` senders declare `set_stopped_t()` in their
  completion signatures: receivers connected to them must handle
  `set_stopped()` (source-breaking change; previously cancellation was
  reported through `set_value` only).

### Direct scheduling

An `io_context` provides three lightweight scheduler handles.

```cpp
bnio::io_context ctx;

auto post = ctx.get_post_scheduler();       // Queue accepted work.
auto dispatch = ctx.get_dispatch_scheduler(); // schedule() may run inline.
auto defer = ctx.get_defer_scheduler();     // Use the shared queue.
```

A direct schedule sender delivers `set_value(std::error_code)`. The code
is zero when the turn runs and `operation_canceled` if shutdown rejects
or aborts it. A `then` continuation runs for **both** codes.
Here the application chooses to return a boolean. Token cancellation
skips the continuation.

```cpp
auto turn = bexec::schedule(post) | bexec::then([](std::error_code ec) noexcept {
    return !ec;
});
```

The [direct scheduling tests](../../tests/integration/io_context/io_context_scheduler_test.cpp)
also combine a continuation and raw schedule senders with `when_all`.
After `ctx.stop()` drains a context with no workers, a new external
submission completes inline. A Phase 1 `request_stop()` alone still
allows work to queue. For queued work on a live context, keep a worker
driving `ctx.run()`. The private loop in
`bexec::this_thread::sync_wait` drives only its own scheduler.

The defer scheduler routes every submission it initiates — `schedule()` and
all I/O operations — through the shared queues, bypassing the worker-local
queues entirely, so any worker can take the work. Use it where pinning work
to the publishing worker's connection affinity is undesirable, such as an
accept loop whose re-arms should rotate across all workers.

### Scheduler adapters

`bexec::scheduler` checks that a copy-constructible, equality-comparable
handle produces a sender. That sender can carry data. Algorithms such as
`starts_on`, `on` and deferred scope joins consume the schedule completion
internally. They need a P2300 scheduling step with
zero arguments on `set_value()`. Only that signal advances the step.
`set_error(E)` and `set_stopped()` end it. A generic execution library
cannot infer a scheduling decision from a `std::error_code` value.

Wrap the handle at the point where your application makes that decision.
The [runnable adapter](../../examples/scheduler_adapter/scheduler_adapter.cpp)
stores a bnio scheduler and a stateless policy. The entire scheduling
customization is a pipe expression.

```cpp
template <class Base, class Policy>
struct scheduler_adapter {
    Base base;
    [[no_unique_address]] Policy policy;

    auto schedule() const noexcept(noexcept(base.schedule() | policy)) {
        return base.schedule() | policy;
    }
    bool operator==(const scheduler_adapter& other) const noexcept {
        return base == other.base;
    }
};
```

**Policy A** uses the example's `as_error{}` closure. Its sender connects
the original sender to a receiver that forwards `get_env()` and
`set_stopped()`. The receiver turns a zero code into `set_value()` and
a nonzero code into `set_error(ec)`. This adds no allocation or extra
queue entry. A `bexec::upon_error` handler on the adapted schedule can now
accept a `std::error_code` directly. A handler on the full algorithm
also needs to accept any setup or child errors, including
`std::exception_ptr`.

```cpp
auto target = scheduler_adapter{defer, as_error{}};
auto work = bexec::starts_on(target, bexec::just(42));
```

**Policy B** uses a throwing continuation. A normal `void` return produces
`set_value()`. If the callable throws, `then` delivers the exception as
`set_error(std::exception_ptr)`. A waiting caller can catch the original
`std::system_error` and inspect `code()`.

```cpp
auto as_exception = bexec::then([](std::error_code ec) {
    if (ec) throw std::system_error(ec);
});
auto throwing_target = scheduler_adapter{post, as_exception};
```

Choose the adapter at each scheduling site.

| Algorithm | Where to supply a wrapped bnio scheduler | What happens on rejection |
|-----------|------------------------------------------|---------------------------|
| `bexec::starts_on(target, child)` | The target argument | The child never starts. |
| `bexec::on(target, child)` | The target argument and any bnio scheduler returned by the receiver's `get_scheduler` query | A rejected target skips the child. A rejected return replaces the saved result after the child may already have run. |
| `bexec::simple_counting_scope::join()` and `bexec::counting_scope::join()` | The receiver environment, even if the scope might be empty | An empty scope completes inline. A deferred join reports rejection when the last association is released. |

For example, a receiver can return
`bexec::env_with_scheduler{scheduler_adapter{post, as_error{}}}` from
`get_env()`. Keep the contexts and connected operation alive through final
delivery. Continue passing the original handle to I/O factories such as
`socket.async_read(post, buffer)`. The wrapper only supplies `schedule()`.
See the [example walkthrough](../examples.md#scheduler_adapter) for how to
drive both queues and test the shutdown paths.

## 2. Operation types

Each sender in this table starts its `set_value` arguments with a
`std::error_code`. The last column lists the remaining arguments, with
`()` meaning the status is the only argument.

| Operation family | Common APIs | Arguments after `ec` |
|------------------|-------------|-------------------------|
| Scheduling | `bexec::schedule(scheduler)` | `()` |
| TCP accept | `tcp_acceptor::async_accept(...)` | `tcp_socket` |
| TCP connect | `tcp_socket::async_connect(...)` | `()` |
| UDP datagram | `udp::socket::async_send_to(...)`, `async_receive_from(...)` | `std::size_t` |
| Connected UDP datagram | `udp::socket::async_send(...)`, `async_receive(...)` | `std::size_t` |
| Local stream accept | `local::stream_acceptor::async_accept(...)` | `local::stream_socket` |
| Local stream connect | `local::stream_socket::async_connect(...)` | `()` |
| Local datagram | `local::datagram_socket::async_send_to(...)`, `async_receive_from(...)` | `std::size_t` |
| Connected local datagram | `local::datagram_socket::async_send(...)`, `async_receive(...)` | `std::size_t` |
| Byte reads | `async_read(...)`, `async_read_some(...)` | `std::size_t` |
| Byte writes | `async_write(...)`, `async_write_some(...)` | `std::size_t` |
| Descriptor polling | `async_poll(...)` | `unsigned` ready mask |
| DNS resolution | `async_resolve(...)` | `std::size_t` result count |
| Timer wait | `steady_timer::async_wait()` | `()` |
| TLS handshake/shutdown | `ssl::stream::async_handshake(...)`, `async_shutdown(...)` | `()` |
| TLS reads/writes | `ssl::stream::async_read(...)`, `async_write(...)` | `std::size_t` |

For `async_poll(...)`, the `unsigned` ready mask is meaningful only on success
(`ec == {}`). When the operation fails or is cancelled the mask is delivered as
`0`: the error itself is carried by the leading `ec`, never encoded into the
mask. A negative native result is never converted to `unsigned`, so no wrapped
value can reach a caller's `mask & POLLIN` test.

The TCP and local stream acceptors transfer ownership only on success.
On any error, including context shutdown, the delivered socket is closed
and `native_handle()` is `-1`. Even if a scheduler supplies a nonnegative
payload with the error, the acceptor ignores it. A successful accept can
legitimately return descriptor `0`.

All of these senders complete with `set_value(std::error_code, ...)` as the
universal result exit (the leading `ec` distinguishes success, recoverable
failure, and non-token cancellation; see "Cancellation and stop" above).
`set_stopped()` is emitted if and only if the stop token visible in the
receiver environment is cancelled. The bnio sender/receiver contract uses
only these two completion channels; `set_error` is not part of it — no bnio
`completion_signatures` include it, and no bnio receiver implements it.

`ssl::stream::set_context(ssl::context&)` is the synchronous TLS control
primitive: it mirrors OpenSSL's `SSL_set_SSL_CTX` by replacing the context
behind an existing stream without rebuilding the SSL object or its BIOs. It
performs no certificate or SNI selection of its own, does not validate
certificates, and is intended to be called before the handshake. Pass the
owning `ssl::context` directly; a `context_view` overload remains for callers
that only hold a non-owning handle. The stream keeps no bnio reference to the
context. For dynamically looked-up callbacks (ALPN, SNI, client_hello), the
stream may outlive the owning context because destroying it clears those
registrations. A context with a certificate callback must outlive the stream
instead (see "Copied callbacks and lifetime" below). Moving the owning context
after installing a callback is safe because registrations point at heap
closure state. The call returns `std::error_code`, not a sender.

### TLS callbacks: ALPN, SNI, ClientHello, and certificate selection

`ssl::context` owns callback closures installed through
`set_alpn_callback()`, `set_servername_callback()`,
`set_client_hello_callback()`, and `set_cert_callback()`. All four use
`std::thread`-style argument binding: the callable and every bound argument
are decay-copied into a closure owned by the context, `std::reference_wrapper`
arguments are forwarded by reference, and reinstalling replaces and destroys
the previous closure. Every callable is invoked as

```cpp
result fn(context_view ctx, stream_view ssl, out_proxy& out, BoundArgs... args)
```

where both views are non-owning and valid only for the duration of the call.
Exceptions thrown by a callback never cross the OpenSSL C boundary; they fail
closed (ALPN and SNI send a fatal internal-error alert, ClientHello returns
`SSL_CLIENT_HELLO_ERROR` with an internal-error alert, certificate selection
aborts the handshake).

- **SNI** — `int fn(context_view, stream_view, sni_out&, ...)`. The returned
  `int` is passed through to OpenSSL (`SSL_TLSEXT_ERR_OK`,
  `SSL_TLSEXT_ERR_NOACK`, `SSL_TLSEXT_ERR_ALERT_FATAL`, ...).
  `sni_out::set_context(ctx)` mirrors `SSL_set_SSL_CTX` and switches the
  connection to another context; `sni_out::set_alert()` records the alert sent
  when the callback returns a fatal result. `ssl::stream_view::servername()`
  reports the offered name.
- **ClientHello** — `client_hello_result fn(context_view, stream_view,
  alert_out&, ...)`. `success`, `error`, and `retry` map directly to the
  matching `SSL_CLIENT_HELLO_*` values; `alert_out::set()` records the alert
  sent for `error`.
- **Certificate selection** — `cert_result fn(context_view, stream_view,
  cert_out&, ...)`. `cert_out::use_certificate()` and
  `cert_out::use_private_key()` mirror `SSL_use_certificate` and
  `SSL_use_PrivateKey`; OpenSSL increments the reference, so the caller keeps
  ownership. Both return `std::error_code`: success is an empty code, and a
  failed call reports the OpenSSL error that call recorded
  (`make_no_ssl_error()` is reserved for failures that never reached OpenSSL,
  such as a null connection). `fail` aborts the handshake; `ok` continues.

`context_view::use_certificate()` and `context_view::use_private_key()` install
an identity from memory on the native `SSL_CTX`, mirroring
`SSL_CTX_use_certificate` and `SSL_CTX_use_PrivateKey`.

**Context switching.** `sni_out::set_context()` inside an SNI callback and
`ssl::stream::set_context()` before the handshake both mirror
`SSL_set_SSL_CTX`. The SSL object takes its own reference to the native
`SSL_CTX`, so for dynamically looked-up callbacks (ALPN, SNI, client_hello)
the bnio owner may be destroyed afterwards: its registrations are cleared,
and none of those callbacks runs for the connection. Certificate selection is
different: `SSL_set_SSL_CTX` duplicates the target context's `cert_cb` and
`cert_cb_arg` into the connection, so a target context with a certificate
callback must outlive the stream. Switching to a context that is destroyed
earlier is unsupported.

**Callback-driven retry.** `client_hello_result::retry` and
`cert_result::retry` pause the handshake. Resume them with the 3-argument
`async_handshake(scheduler, type, factory)` overload: the factory receives
only callback-driven pause codes
(`handshake_pause_reason::client_hello_cb`,
`handshake_pause_reason::x509_lookup`, `handshake_pause_reason::async`,
`handshake_pause_reason::async_job`, and
`handshake_pause_reason::retry_verify`) and returns a sender that performs
the user's asynchronous work; an empty completion resumes the handshake.
Transport progress (`handshake_pause_reason::want_read` and
`handshake_pause_reason::want_write`) is internal to the operation and never
reaches the factory. The 2-argument overload has no resume surface, so a
callback-driven pause completes with `std::errc::operation_not_supported`.

Pause codes use a dedicated public error category, declared in
`<bnio/ssl/handshake_pause.h>` and included by `<bnio/bnio.h>`:
`handshake_pause_category()`, `make_handshake_pause_error(reason)`,
`is_handshake_pause(ec)`, and `handshake_pause_reason_of(ec)`. The factory
receives a plain `std::error_code`; use `handshake_pause_reason_of()` rather
than casting the stored value. `handshake_pause_reason::none` yields an empty
code and is also returned for unknown category values.

**Copied callbacks and lifetime.** Callbacks split into two lifetime rules.
ALPN, SNI servername, and ClientHello registrations are looked up through the
connection's current `SSL_CTX` at invocation time, so a stream may outlive the
owning context; destroying the context disables those callbacks. The
certificate callback is copied by OpenSSL into each SSL at `SSL_new` and
`SSL_set_SSL_CTX` time, so the owning `ssl::context` must outlive every stream
that may invoke it, and the callback must not be replaced or cleared while
such a stream is alive. The same rule will apply to future copied-argument
callbacks. If you need a stream to outlive a context with a certificate
callback, use the raw native setter through `context_view::native_handle()`
and manage the callback and its argument lifetime yourself; the owning API
does not support that pattern.

**Lifetime.** A context with a certificate callback must outlive every stream
that may invoke it. For ALPN, SNI, and ClientHello the owning context only
needs to outlive the streams whose handshake should still invoke those
callbacks; destroying it disables them for connections that outlive it
without leaving them with dangling state. Moving a context is safe in either
case. See Rule 6 in [`design/lifecycle.md`](../design/lifecycle.md) for the
per-channel details.

TLS streams encode EOF and close results the same way as plain descriptors
and TCP sockets:

- When `stream.valid()` is false, a handshake, shutdown or nonempty transfer
  reports `bnio::ssl::make_no_ssl_error()` without entering OpenSSL. Reads
  and writes report zero progress. A token already stopped at start still
  selects `set_stopped()`. Empty buffer transfers still succeed immediately
  unless stopped.
- TLS senders from `io_context` support status-only `bexec::when_all`
  composition with the built-in buffers and a nonthrowing receiver move.
  Connecting a named handshake sender copies its scheduler and retry factory.
  Move the sender to transfer a move-only factory.
- `ssl::stream::async_read()` and `ssl::stream::async_read_some()` both mean
  one plaintext `SSL_read` attempt. There is no read-all form for TLS: TLS
  record boundaries do not map to a caller's buffer size, so a call reports
  the bytes of a single `SSL_read` step.
- An orderly TLS close (the peer sent `close_notify`) completes a read
  successfully with `set_value({}, 0)` — the same EOF encoding as the
  zero-byte read on a plain descriptor or TCP socket.
- A transport-level close without `close_notify` is a truncated stream: the
  read completes with `set_value(connection_reset, n)`, the same pass-through
  a TCP socket reports on `ECONNRESET`.
- `ssl::stream::async_write()` is write-all. If the peer disappears mid-write
  (a transport write of 0 bytes, or `SSL_ERROR_ZERO_RETURN` during a write
  step), the write completes with `set_value(broken_pipe, n)`, matching the
  write-all zero-byte encoding for TCP.

TLS failure error codes are attributed to the failing OpenSSL call. bnio
clears the calling thread's OpenSSL error queue immediately before every
OpenSSL call whose failure is reported through the queue, so the `ec` a
failed handshake, read, write, or shutdown completes with is the error that
call recorded — never a leftover from earlier OpenSSL work on the same
thread. When a failure path reports no OpenSSL error at all (for example, a
handshake on an invalid stream never reaches OpenSSL), the operation
completes with `bnio::ssl::make_no_ssl_error()`: a dedicated value in the OpenSSL
error category whose message is "no OpenSSL error was recorded". It never
collides with a real OpenSSL error code and does not represent any TLS-level
failure.

Read and write names are intentionally precise:

`async_read()` is read-all for TCP and local streams and file descriptors. It repeats
bounded native reads until the supplied buffer is full or EOF is observed. EOF
(a native read returning 0) completes successfully with `ec={}` and the number
of bytes read so far; a size of `0` means EOF arrived before any data. A
first-step error propagates its `ec` directly.

`async_read_some()` is the explicit spelling for one read attempt. It completes
with the byte count of one bounded native read, which may be fewer than the
buffer size, including `0` for EOF on plain descriptors or TCP sockets. Use it
when the caller wants manual framing or single-read behavior.

For a TCP or local stream, use only flags that consume each reported byte
and copy it to the supplied buffer with `async_read()`. In particular,
`MSG_PEEK` can repeat the same prefix after a short read and `MSG_TRUNC`
can discard data. Both are outside the read-all contract. Use
`async_read_some(scheduler, buffer, MSG_PEEK)` to inspect one prefix
without consuming it. A single socket receive follows the platform's
flag semantics. TLS stream operations ignore the socket flags parameter.

`async_write()` is write-all for TCP streams, TLS streams, and file
descriptors. It repeats bounded native writes until the entire buffer is
transferred, or until an error, a non-token cancellation, or a stop-token
cancellation occurs.

`async_write_some()` performs one bounded write attempt and reports that
attempt's byte count. Use it when the caller wants manual framing, retry, or
backpressure policy.

File descriptors come in two families. On `async_io::descriptor_view` the four
operations are **streaming**: they transfer at the kernel file position and
advance it, exactly like `::read()`/`::write()`, so sequential pipelines track
no offsets of their own. On `async_io::random_access_file` (a non-owning view
constructed from an fd or a `descriptor_view`) the same four operations are
**positioned**: each takes a mandatory trailing `offset` argument and leaves
the kernel file position untouched; read-all/write-all on this view advance
through `offset + transferred` per step, and an offset beyond the `int64_t`
range fails with `EOVERFLOW` even when `enable_immediate_io` is false.
An explicit `UINT64_MAX` never selects streaming. Use streaming for sequential files, pipes, and
ttys; use positioned I/O when the caller computes every offset (parallel range
I/O, headers, database pages). Keep at most one streaming operation in flight
per descriptor — concurrent streaming operations race on the shared kernel
position — while positioned operations on one file may overlap freely. A
streaming write on an `O_APPEND` descriptor is the kernel-atomic append.

UDP operations always transfer exactly one datagram. `async_send_to()` and
`async_receive_from()` preserve message boundaries and never use stream-style
write-all retries. Call `udp::socket::connect(endpoint)` to set a default peer,
then use `async_send()` and `async_receive()`. For both IP and local sockets,
`bind()`, `connect()`, `async_connect()` and `async_send_to()` require a
representable address. An unspecified destination reports
`std::errc::invalid_argument`. Even on a connected socket, `async_send_to()`
never substitutes the default peer for an invalid address. The endpoint
passed to `async_receive_from()` is output storage and must remain alive until the sender
completes. On platforms where `MSG_TRUNC` returns the full datagram length,
the reported count can exceed the buffer capacity. Only the bytes that fit
are available to the caller.

Use `udp::make_resolve_query(host, service, protocol)` to create a
`dns_query` with the UDP transport and address-family filters already set, then
pass it to the existing `async_resolve()` API.

### Local (AF_UNIX) sockets

`bnio::local` is a separate type family for AF_UNIX sockets, mirroring the TCP
and UDP surface. All local owners are move-only RAII types whose `open()`,
`bind()`, `connect()`, `listen()`, `close()`, and `shutdown()` calls return
`std::error_code` rather than throwing.

Endpoints are `bnio::local::endpoint` values:

- `endpoint()` is `endpoint_kind::unspecified`; it is also the form decoded
  from an unnamed peer.
- `endpoint(path)` is a filesystem path (`endpoint_kind::path_name`).
  The view must exclude the terminator. A NUL anywhere in the view leaves
  the endpoint unspecified. An empty string retains the `path_name` kind
  but cannot be used as a socket address.
- `endpoint::abstract(name)` creates an abstract-namespace endpoint and exists
  only on Linux (`BNIO_HAS_ASYNC_IO_LINUX`). The leading NUL is implicit.
  Each byte of `name` is significant, including embedded NULs. An empty
  abstract name is valid. The implicit byte takes one byte of path capacity.
- `max_path_length` is `sizeof(sockaddr_un::sun_path)` — 108 on Linux, 104 on
  BSD. An oversized path leaves the endpoint unspecified, and the consuming
  socket call reports `std::errc::invalid_argument` without issuing a syscall.

`local::stream_protocol` and `local::datagram_protocol` are the protocol tags
passed to `open()`. Stream sockets and acceptors use
`async_io::local::stream_socket_view`; datagram sockets use
`async_io::local::datagram_socket_view`.

```cpp
bnio::io_context ctx;
auto scheduler = ctx.get_post_scheduler();

const bnio::local::endpoint path("/tmp/bnio-demo.sock");

bnio::local::stream_acceptor acceptor;
// Error codes omitted here for brevity; every call returns std::error_code.
acceptor.open(bnio::local::stream_protocol{});
acceptor.bind(path);
acceptor.listen(16);

// Completes with set_value(std::error_code, bnio::local::stream_socket).
auto accept_sender = acceptor.async_accept(scheduler);

bnio::local::stream_socket client;
client.open(bnio::local::stream_protocol{});
auto connect_sender = client.async_connect(scheduler, path);
```

`local::stream_socket` provides `async_read` / `async_read_some` /
`async_write` / `async_write_some` with the same read-all, write-all, and
one-attempt semantics as TCP. `local::stream_acceptor::async_accept()` owns the
accepted descriptor and completes with a `local::stream_socket`; as with TCP,
the socket is closed and `native_handle()` is `-1` when the operation fails or
is cancelled.

When `local::stream_socket::async_write` has transferred any bytes, it
reports `not_connected` or `connection_reset` as `broken_pipe` and returns
the total byte count. With zero progress the original error passes through.
Reads and `async_write_some` always preserve these native errors.

`local::datagram_socket` preserves message boundaries: `connect(endpoint)` sets
the default peer for `async_send()` / `async_receive()`, and
`async_send_to()` / `async_receive_from()` address each datagram explicitly.
The endpoint passed to `async_receive_from()` is output storage and must stay
alive until the sender completes.

Binding over an existing socket file fails with `EADDRINUSE`; unlinking a stale
path is the caller's job. Other common errors are `ECONNREFUSED` (connect to a
bound-but-not-listening or stale path), `EPIPE` (peer closed on send),
`ENOTCONN` (send without a default peer), `EAFNOSUPPORT` (wrong address family),
and `invalid_argument` (unspecified or oversized endpoint). Endpoint decode
failures on receive are reported as `address_family_not_supported` with the
endpoint reset, matching the IP decoders. `SOCK_SEQPACKET`, `connect_pair`,
credential passing, and descriptor passing are not part of this API.

### Choosing a TLS transport

Include `<bnio/ssl/stream.h>` for `bnio::ssl::stream<NextLayer>` without
the TCP socket implementation. The `<bnio/ssl.h>` umbrella includes
`<bnio/tcp.h>` for the default `ssl::stream<>` and provides the TLS CPOs.
The 0.6.x spelling `bnio::ssl::tcp::stream` names the same template. Both
headers under `<bnio/ssl/tcp/>` forward to the generic implementation.

The stream stores its transport by value. Supply a nothrow-movable byte
stream with `async_read_some(scheduler, mutable_buffer)` and
`async_write_some(scheduler, const_buffer)`. Its senders complete with
`set_value(std::error_code, std::size_t)` or `set_stopped()`. The write
factory uses a third flags argument when supported and `MSG_NOSIGNAL` is
available. Two-argument transports need no socket API. The optional
`lowest_layer()` accessor requires the transport to provide that member.

For two TLS sessions over a connected local stream socket, construct the
stack before creating senders that borrow it.

```cpp
#include <bnio/local.h>
#include <bnio/ssl/stream.h>
#include <utility>

using transport_tls = bnio::ssl::stream<bnio::local::stream_socket>;
using application_tls = bnio::ssl::stream<transport_tls>;

application_tls wrap(bnio::local::stream_socket socket,
                     bnio::ssl::context& transport_ctx,
                     bnio::ssl::context& application_ctx) {
  return {transport_tls{std::move(socket), transport_ctx}, application_ctx};
}
```

Complete the handshake on `stream.next_layer()` before starting the one on
`stream`. Use `stream` for application traffic. The
[nested TLS test](../../tests/integration/io_context/ssl_nested_stream_test.cpp)
shows both peers, bidirectional transfers and shutdown.

### TLS configuration

`bnio::ssl::context` owns an `SSL_CTX`. The constructor takes a
`bnio::ssl::context_method`:

- `context_method::tls` — generic `TLS_method()` (the default);
- `context_method::tls_client` — `TLS_client_method()`;
- `context_method::tls_server` — `TLS_server_method()`.

Load the server identity with `use_certificate_chain_file()` and
`use_private_key_file()` (or the in-memory `use_certificate()` /
`use_private_key()` pair), then verify it with `check_private_key()`. Peer
verification is configured with `set_verify_mode()` using the usual OpenSSL
`SSL_VERIFY_*` flags; `set_verify_depth()` bounds the chain.
`load_verify_locations(ca_file, ca_dir)` loads explicit trust anchors, and
`set_default_verify_paths()` loads the system default locations.

ALPN has two directions. A client installs its wire-format preference list
with `set_alpn_protos(data, length)`, where each protocol name is prefixed by a
one-byte length. A server installs an `int`-returning
`set_alpn_callback(fn, args...)` closure whose signature receives
`(context_view, stream_view, context::alpn_out&, std::span<const unsigned char>)`;
call `alpn_out::set(data, len)` to select a protocol or leave it untouched to
skip ALPN. `ssl::stream::get_alpn_selected()` and
`ssl::stream_view::alpn_selected()` report the negotiated protocol as an empty
span when none was selected.

Start the handshake with `async_handshake(scheduler, handshake_type::client)`
or `handshake_type::server`; the two-argument overload completes with
`set_value(std::error_code)`. The three-argument overload adds a resume factory
for callback-driven pauses (see below). `async_shutdown()` sends
`close_notify`. `set_context(ssl::context&)` mirrors `SSL_set_SSL_CTX` and is
the primitive used for SNI-driven context switching before or during the
handshake.

The resume sender can connect to an immovable operation state. The handshake
stores that child inline and destroys it before invoking the next resume
factory. Keep any resources borrowed by the child alive until its completion.
The factory and OpenSSL can still allocate memory of their own.

```cpp
bnio::io_context ctx;
auto scheduler = ctx.get_post_scheduler();

// Check configuration errors in application code.
bnio::ssl::context server_ctx(bnio::ssl::context_method::tls_server);
server_ctx.use_certificate_chain_file("cert.pem");
server_ctx.use_private_key_file("key.pem");
server_ctx.check_private_key();
server_ctx.set_verify_mode(SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT);
server_ctx.set_default_verify_paths();

bnio::ssl::context client_ctx(bnio::ssl::context_method::tls_client);
client_ctx.set_default_verify_paths();
const unsigned char alpn[] = {2, 'h', '2'};
client_ctx.set_alpn_protos(alpn, sizeof alpn);

// Assume socket is a connected bnio::tcp_socket.
bnio::ssl::stream<> stream(std::move(socket), client_ctx);
auto handshake =
    stream.async_handshake(scheduler, bnio::ssl::handshake_type::client);
// Connect, start and await successful completion before inspecting ALPN.
auto negotiated = stream.get_alpn_selected();
```

[`examples/ssl_dynamic_cert`](../../examples/ssl_dynamic_cert) combines
per-SNI certificate selection, a paused and resumed handshake, and embedded
test identities; see [`../examples.md`](../examples.md#ssl_dynamic_cert).

The sender model is the same across all operation levels. For example,
`tcp_acceptor::async_accept(scheduler, flags)` completes with a `tcp_socket`,
which owns the accepted descriptor on success. An error delivers a closed
socket. Only a successful scheduler completion transfers the descriptor.
If the owner cannot enable non-blocking mode, it closes the transferred
socket and reports the setup error.

## 3. Buffers, addresses, and context control

### Buffers and dynamic buffers

`bnio::mutable_buffer` and `bnio::const_buffer` are non-owning
`(pointer, size)` views. The free function `bnio::buffer(...)` builds them
from a pointer plus size, `std::span`, `std::array`, `std::vector`,
`std::string`, `std::string_view`, or an `bnio::async_io::buffer_view`.
`async_io::buffer_view` is the layer-2 aggregate `{void* data; std::size_t
size;}` and is accepted anywhere a buffer is expected.

A random-access range can also supply `data()` and `size()`. The pointer must
cover `size()` contiguous, trivially copyable elements in range order. The
element width is converted to bytes and const pointee types produce a
`const_buffer`. The range must be an lvalue or a `std::ranges::borrowed_range` so a temporary cannot leave
an asynchronous operation with a dangling view. `bnio::basic_dynamic_buffer<S>`
adapts writable, single-byte elements when `S` also supports `resize(size)`.
All lengths, including partial commit counts, are measured in bytes.
`dynamic_string_buffer` and `dynamic_byte_vector_buffer` are aliases for the
standard string and byte-vector cases.

```cpp
std::vector<unsigned char> bytes(128);
auto fixed = bnio::buffer(bytes);
auto dynamic = bnio::dynamic_buffer(bytes);
auto tail = dynamic.prepare(32);  // may invalidate fixed
// After writing 12 bytes into tail, keep only those bytes.
dynamic.commit(12);
```

The datagram operations `bnio::async_send`, `bnio::async_receive`,
`bnio::async_send_to` and `bnio::async_receive_from` take a scheduler first,
then a UDP or local socket owner or view. Pass the endpoint after the buffer
for the last two operations. Optional flags come last.

Every async operation takes an internal holder that keeps the *view* or
*dynamic-buffer adapter* alive for the operation's lifetime. It does not own
the underlying bytes:

- For `mutable_buffer`, `const_buffer`, and `buffer_view`, the caller owns the
  storage and must keep it valid and unmoved until the completion runs.
- `bnio::dynamic_string_buffer` and `bnio::dynamic_byte_vector_buffer<A>`
  (created with `bnio::dynamic_buffer(storage)`) reference the caller's
  `std::string` or `std::vector<std::byte>`. Constructing a socket or TLS
  read sender prepares a 4096-byte region in that container. This sender
  owns the reservation and is move-only. Keep the container alive and
  unchanged until the completion or destruction of unstarted work.
  If `prepare(n)` would exceed the container's `max_size()`, including
  by integer overflow, the built-in adapters throw `std::length_error`
  and preserve the previous prepared region. Custom storage must preserve
  the existing prefix on growth, leave storage unchanged on failure, and
  support shrinking without throwing.
  `consume(n)` is available for caller-side framing.

`async_read` / `async_write` are read-all / write-all; use
`async_read_some` / `async_write_some` for a single bounded native attempt.
Before delivering a read or receive result, the holder commits the
reported byte count up to the prepared capacity. An error with partial
progress keeps those bytes. A stopped completion, an error with zero
progress, or discarding unstarted work releases the whole reservation.
Writes borrow an immutable view and never commit. Custom adapters must
keep their prepared view valid across moves and support nonthrowing
`commit(n)` for every valid count including zero.

Socket owners create the scheduler's transfer or accept sender during
`connect`. A send-to operation copies its destination when the owner creates
the sender. A receive-from operation borrows its output endpoint until
completion. Keep the socket open for the lifetime of the operation.

With `io_context` schedulers, the built-in buffer adapters and a nonthrowing
receiver move, these connections can participate in `bexec::when_all` in
an empty environment without an exception channel. A custom scheduler's
factory or child connection can throw from `connect`. A failed connection
that has acquired a dynamic read reservation releases it during unwinding.

### Closing sockets, descriptors, and in-flight operations

`close()` closes the owned descriptor and returns it to the OS. It does not
cancel operations that are already in flight. On io_uring, an already-submitted
request holds its own reference to the file, so it still completes through its
CQE after `close()`; the receiver may run after the descriptor is gone, and the
result is whatever the kernel reports. Keep the operation state and every
buffer it references alive until that completion runs.

On a forced io_uring shutdown the worker tries to cancel pending requests
and collect their completions before closing the ring. It delivers those
cancellations after close. Keep the buffer alive through `join()` and
the last callback that uses it. A concurrent drainer may still own
callbacks after the workers exit. Neither `stop()` nor `request_stop()`
waits for all of this work.

If the ring fails or cancellation is unavailable, a synthetic result
does not confirm that the kernel released the buffer. For operations
requiring that guarantee, arrange for normal completion before stopping
the context.

On kqueue, closing a descriptor removes the kevents registered for it. An
operation that was waiting on that descriptor may therefore never complete on
its own. Do not call `close()` while operations are in flight on kqueue: wait
for them, or stop the context and wait with `join()`.

`open()` creates a non-blocking socket with close-on-exec set. Passing a
valid socket descriptor to an owning constructor or `assign()` transfers
ownership and leaves `FD_CLOEXEC` unchanged. `assign()` closes a different
old descriptor first. Even assigning the same descriptor restores
`O_NONBLOCK`, which also affects duplicates of the same open file
description. If setup fails, the transferred socket is closed. Check
`is_open()` before use. A negative descriptor clears the owner.

For a borrowed fd, `bnio::base::set_descriptor_nonblocking(fd)` from
`<bnio/base/descriptor.h>` sets the same status flag without taking
ownership. It returns zero on success and a negative errno on failure.
The caller remains responsible for closing the descriptor.

`release()` transfers descriptor ownership to the caller. Neither `release()`
nor `assign()` cancels outstanding work. `shutdown(how)` only disables one
or both directions of a connected stream socket. It leaves the descriptor
open and does not cancel operations.

`ssl::stream::async_shutdown()` exchanges TLS `close_notify` and leaves its
transport open. For nested TLS, complete shutdown on `stream` first, then
on `stream.next_layer()`. Close the underlying socket afterwards with
`stream.lowest_layer().close()`. To abort, stop the context and drain
the outstanding completions.

There is no per-object `cancel()` in this release. The only operation-level
cancel is `steady_timer::cancel()`; context-wide cancellation is
`io_context::stop()` (or `request_stop()` followed by `join()`).

### IP addresses and DNS result types

`bnio::ip::address` and `bnio::ip::endpoint` are the public IP value types.
Endpoints provide `loopback_v4(port)`, `any_v4(port)`, `loopback_v6(port)`,
and `any_v6(port)`, plus `address()` and `port()` accessors. When
`BNIO_HAS_ASYNC_IO_IP_ADDRESS_PARSER` is defined (the default on both POSIX
backends), `bnio::ip` re-exports the parsers:

```cpp
auto a = bnio::ip::make_address("127.0.0.1");   // optional<ip::address>
auto b = bnio::ip::make_addr("::1");            // alias of make_address
auto c = bnio::ip::make_v4_address("10.0.0.1"); // IPv4 only
auto d = bnio::ip::make_v6_address("fe80::1");  // IPv6 only
```

Each parser consumes the entire view using fixed-size local storage. The
view needs no terminator. Malformed input, including a NUL anywhere inside
the view, returns `std::nullopt`.

The resolver API uses three public types:

- `bnio::dns_query` — fixed-capacity owned query (`host`, service name or
  decimal port string, address-version filter, transport filter, flags).
  Setters can take a view or substring of the current field. Excess length
  or a NUL in the input clears the affected field and makes `valid()` false.
  Resolution reports `std::errc::invalid_argument` until every invalid field
  is successfully reassigned. An empty field is valid and passes a null
  pointer to the platform resolver.
- `bnio::dns_result_view` — non-owning view over caller-owned
  `bnio::ip::endpoint` storage. The view reports capacity through `size()`;
  the number of endpoints actually written is reported separately by the
  operation's success value (`std::size_t` count), not by the view. Iteration
  over the view covers the full capacity.
- `bnio::dns_transport` / `bnio::dns_query_flags` — filters
  (`any`, `tcp`, `udp`) and flags (`passive`, `canonical_name`,
  `numeric_host`, `numeric_service`) combinable with `operator|`.

`bnio::udp::make_resolve_query(host, service, protocol)` (or the
`std::uint16_t` port overload) builds a query with the UDP transport and the
protocol's address version already applied.

### `io_context` construction and lifecycle

`bnio::io_context_options` controls context creation:

```cpp
struct io_context_options {
  std::uint32_t concurrency_hint = 1;   // advisory; run() workers register lazily
  bool enable_immediate_io = true;      // eager non-blocking probe; read at construction
  platform_io_context_options platform{}; // io_uring_ or kqueue_context_options
};
```

Pass it to `bnio::io_context ctx(options);`. `concurrency_hint` is advisory
and does not pre-create threads. `enable_immediate_io` is immutable after
construction and is also queryable through `ctx.enable_immediate_io()`.
The option allows a nonblocking first attempt where supported. It never
guarantees immediate completion. A Linux worker that sees `EOPNOTSUPP` for
a file's `RWF_NOWAIT` probe temporarily sends matching operations directly
to io_uring. It checks the offset on every request and retries the probe
after at most 31 matching eligible attempts on that worker. A change of
descriptor number or read/write direction clears the hint. Calls outside
a worker do not share it.

Lifecycle and introspection methods:

| Member | Meaning |
|--------|---------|
| `is_open()` | Always true for the compiled POSIX backend; native backend failure is reported by `run()`, not here. |
| `run()` | Drives one worker on the calling thread. Returns success on normal shutdown, `operation_canceled` on rejected entry, `not_enough_memory` on Linux ring-open failure, or the specific error for other startup and fatal worker failures. A worker error alone leaves the group open. |
| `request_stop()` | Records the request and signals the shared wake channel. Lock-free and the only signal-safe context operation. |
| `stop()` | Requests stop and checks for workers under the lifecycle mutex. With no worker, it also completes Phase 2 and drains shared queues inline. |
| `join()` | Returns a sender. Starting it drives shutdown and waits for worker cleanup and all callbacks of accepted work before delivering `set_value()`. |
| `is_in_context()` | Whether the calling thread is running this context. |
| `is_stopped()` | True immediately after `request_stop()` or `stop()`, or once the Phase-2 transition has begun. |
| `get_post_scheduler()` / `get_dispatch_scheduler()` / `get_defer_scheduler()` | Scheduler handles described above. |

Stopping an `io_context` is permanent. For a multi-step exchange, keep
the context running until both peers have finished. A socket that remains
open after the workers have exited can also use a new context for later
operations. Calling `run()` again on the stopped context cannot restart it.

Keep the context alive until every signal handler that can call
`request_stop()` has returned. A receiver may call `stop()` because it never
waits for worker exit. When no worker is present it can run other callbacks
inline. Neither stop call waits for a batch already taken by another thread.
Keep the storage for every pending operation alive through its own
completion, even if an earlier callback in the batch has returned.

Concurrent `join()` callers may drain different batches. Each waits until
the callbacks of accepted work have returned, including work handed off by
a worker that failed to open its native queue during shutdown. Do not start
a join on a worker of this context or inside a callback delivered by its
shutdown drain. It would wait for itself.

The application remains responsible for joining its threads and finishing
external calls before destroying the context. The barrier excludes other
join receivers and inline rejections on external threads. Rebuild consumers
for the changed context layout.

## 4. Express scheduler capability with concepts

Generic code should usually talk about capabilities instead of concrete
scheduler types. bnio provides CPOs and concepts (available through
`bnio/bnio.h`) for that purpose.

The CPOs include:

```cpp
bnio::async_read(scheduler, source, buffer);
bnio::async_read_some(scheduler, source, buffer);
bnio::async_write(scheduler, sink, buffer);
bnio::async_write_some(scheduler, sink, buffer);
bnio::async_accept(scheduler, acceptor);
bnio::async_connect(scheduler, stream, endpoint);
bnio::async_poll(scheduler, descriptor, poll_mask);
bnio::async_resolve(scheduler, query, result_view);

bnio::ssl::async_handshake(scheduler, stream, handshake_type);
bnio::ssl::async_shutdown(scheduler, stream);
```

For stream objects, the CPO calls the stream customization first, such as
`stream.async_read(scheduler, buffer)`. For non-owning platform views, it falls
back to the scheduler member function. The `ssl::` CPOs forward to the SSL
stream's `async_handshake()` / `async_shutdown()` members and are kept for
generic code that treats TLS streams like any other stream. Scheduling is
expressed with `bexec::schedule(scheduler)`, not with a bnio CPO.

The matching concepts describe the operations a scheduler can provide:

| Concept | Meaning |
|---------|---------|
| `bexec::scheduler<Scheduler>` | A copy-constructible, equality-comparable handle whose `schedule()` returns a sender. The concept leaves the value signature open. |
| `bnio::reads_bytes<Scheduler, Source, Buffer>` | `async_read(scheduler, source, buffer)` returns a sender. |
| `bnio::writes_bytes<Scheduler, Sink, Buffer>` | `async_write(scheduler, sink, buffer)` returns a sender. |
| `bnio::accepts_connections<Scheduler, Acceptor>` | `async_accept(scheduler, acceptor)` returns a sender. |
| `bnio::connects_stream<Scheduler, Stream, Endpoint>` | `async_connect(scheduler, stream, endpoint)` returns a sender. |
| `bnio::polls_descriptor<Scheduler, Descriptor>` | `async_poll(scheduler, descriptor, mask)` returns a sender. |
| `bnio::resolves_dns<Scheduler, Query>` | `async_resolve(scheduler, query, result_view)` returns a sender. |

That lets application code express requirements directly:

```cpp
template <class Scheduler, class Stream>
  requires bnio::reads_bytes<Scheduler, Stream, bnio::mutable_buffer> &&
           bnio::writes_bytes<Scheduler, Stream, bnio::const_buffer>
auto echo_once(Scheduler scheduler, Stream& stream,
               bnio::mutable_buffer input, bnio::const_buffer output) {
  auto read_sender = bnio::async_read(scheduler, stream, input);
  auto write_sender = bnio::async_write(scheduler, stream, output);

  // Compose or connect the returned senders as needed.
  (void)read_sender;
  (void)write_sender;
}
```

This pattern works for `tcp_socket`, `local::stream_socket`,
`ssl::stream`, descriptor views, and any future type that satisfies the
same CPO contract.

## 5. Passive I/O submission

All I/O factories use one passive submission path:

```cpp
auto read = socket.async_read(scheduler, bnio::buffer(bytes));
auto write = socket.async_write(scheduler, bnio::buffer(payload));
```

Queued operations normally use the publishing worker's own I/O queue
when started from a callback on that worker. External publishers and
the defer scheduler use the shared queue. A worker handles CPU work
first by default. Linux prepares I/O in retry, local and shared order
while its submission queue has space. By default kqueue takes the first
nonempty I/O queue, local first.

Under light load the worker rechecks queued work before sleeping.
Publishing to the shared queue can wake a sleeping worker, so a lone
operation does not need a manual flush or a minimum batch size.

**Starvation risk.** With the default `cpu_batch_interval = 0`, a callback
that continually posts a successor can keep a single worker busy forever.
Shared CPU work, due timers and queued I/O may never run, even when each
callback returns quickly. A loop waiting for a timer or pipe to stop it can
therefore run indefinitely. To give those sources periodic opportunities
on either backend, configure the context before starting workers.

```cpp
bnio::io_context_options options;
options.platform.cpu_batch_interval = 8;
bnio::io_context ctx(options);
```

In this example, a worker that finds CPU work on eight consecutive ready
passes checks the shared CPU queue again, then checks timers and I/O.
Each pass counts once, even if the extra check finds more CPU work. An
empty CPU fetch resets the count. On kqueue, enabling the option also
lets a worker handle shared I/O after a local I/O batch.

Shorter intervals can cost throughput. Large batches, timer lock
contention and a full submission queue can still delay delivery.
There is no wall-clock latency guarantee.

`async_write()` writes the entire buffer. `async_write_some()` performs
one write attempt. This applies to TCP, UDP, descriptors and TLS.

## 6. Coroutine support through bexec senders

bnio's coroutine examples are adapters over ordinary senders, not a separate
async API. The bnio throughput benchmark shows the pattern in
[`../../benchmarks/throughput/bnio_throughput_benchmark.cpp`](../../benchmarks/throughput/bnio_throughput_benchmark.cpp).

The adapter connects a sender to a receiver, starts the operation when the
coroutine suspends, stores the completion, and resumes the awaiting coroutine.
This is a trimmed sketch for a one-value sender; the example file contains the
complete result storage:

```cpp
template <class Sender>
class sender_awaiter {
 public:
  using sender_type = std::remove_cvref_t<Sender>;

  class receiver {
   public:
    explicit receiver(sender_awaiter& awaiter) noexcept : awaiter_(&awaiter) {}

    void set_value(auto value) noexcept {
      awaiter_->store_value(std::move(value));
      awaiter_->resume();
    }

    void set_stopped() noexcept {
      awaiter_->store_stopped();
      awaiter_->resume();
    }

   private:
    sender_awaiter* awaiter_;
  };

  using operation_type =
      decltype(bexec::connect(std::declval<sender_type&&>(),
                              std::declval<receiver>()));

  explicit sender_awaiter(Sender&& sender)
      : operation_(bexec::connect(std::forward<Sender>(sender),
                                  receiver(*this))) {}

  bool await_ready() const noexcept { return false; }

  void await_suspend(std::coroutine_handle<> continuation) noexcept {
    continuation_ = continuation;
    bexec::start(operation_);
  }

  auto await_resume() noexcept {
    return take_result();
  }

 private:
  void resume() noexcept { continuation_.resume(); }

  std::coroutine_handle<> continuation_;
  operation_type operation_;
};
```

The important properties are the same as for manual sender/receiver usage:

- The underlying operation is still lazy until `bexec::start()` is called.
- The receiver still receives `set_value` or `set_stopped` — the adapter only
  handles these two completion channels.
- The operation state is stored inside the awaiter and must remain alive until
  completion.
- Any compatible bnio sender can be adapted this way with an awaiter that
  matches its `set_value` shape, including TCP, TLS, DNS, polling, timers, and
  scheduler operations.

Using the adapter makes coroutine code read linearly while preserving the
sender model:

```cpp
auto result =
    co_await async_result(socket.async_read(scheduler, bnio::buffer(bytes)));

if (!result || result.value() == 0) {
  co_return;
}
```

Coroutine support is therefore a convenience layer built with bexec's ordinary
`connect` and `start` operations. The same completion signatures, cancellation
behavior, and submission modes apply.
