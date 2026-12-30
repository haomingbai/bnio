# Chapter 5: TLS with OpenSSL

**What you'll learn**

- How to configure `bnio::ssl::context` for certificates, peer verification,
  and ALPN.
- How to choose or compose a TLS transport using `<bnio/ssl/stream.h>` (TCP,
  local streams, custom transports, and nested TLS).
- How `async_handshake`, `async_read`, `async_write`, `async_shutdown`, EOF,
  truncation, and OpenSSL error queue hygiene work.
- How to switch contexts and install ALPN, SNI, ClientHello, and certificate
  callbacks without violating callback lifetime rules.
- How to pause and asynchronously resume handshakes using
  `handshake_pause_reason` and the 3-argument `async_handshake` overload.

## Configuring `ssl::context`

`bnio::ssl::context` is a move-only RAII owner of an OpenSSL `SSL_CTX`. Select
the protocol mode in the constructor via `bnio::ssl::context_method`:

- `context_method::tls` — generic `TLS_method()` (default)
- `context_method::tls_client` — `TLS_client_method()`
- `context_method::tls_server` — `TLS_server_method()`

Common configuration steps (every mutating call returns `std::error_code`):

- **Identities from files or memory:**
  - Files: `use_certificate_chain_file(path)` and `use_private_key_file(path)`,
    followed by `check_private_key()`.
  - In memory: `use_certificate(x509)` and `use_private_key(evp_pkey)` (also
    available on `bnio::ssl::context_view`, mirroring `SSL_CTX_use_certificate`
    and `SSL_CTX_use_PrivateKey`).
- **Peer verification:**
  - `set_verify_mode(flags)` using OpenSSL `SSL_VERIFY_*` constants.
  - `set_verify_depth(depth)` to bound certificate chain length.
  - `load_verify_locations(ca_file, ca_dir)` for explicit trust anchors, or
    `set_default_verify_paths()` for the system trust store.
- **ALPN negotiation:**
  - **Client:** call `set_alpn_protos(data, length)` with OpenSSL's wire format
    (each protocol name prefixed by its 1-byte length, e.g. `{2, 'h', '2'}`).
  - **Server:** install a callback with `set_alpn_callback(fn, args...)`
    receiving `(context_view, stream_view, context::alpn_out&, std::span<const unsigned char>)`;
    call `alpn_out::set(data, len)` to select a protocol or leave it untouched
    to skip ALPN.
  - **Reading the result:** after handshake completion, call
    `stream.get_alpn_selected()` (or `stream_view::alpn_selected()`), which
    returns an empty span if no protocol was negotiated.

```cpp
bnio::io_context ctx;
auto scheduler = ctx.get_post_scheduler();

// Check returned std::error_code values in production code.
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

// Assume `socket` is an already-connected bnio::tcp_socket.
bnio::ssl::stream<> stream(std::move(socket), client_ctx);
auto handshake =
    stream.async_handshake(scheduler, bnio::ssl::handshake_type::client);
// Connect, start, and await successful completion before inspecting ALPN:
auto negotiated = stream.get_alpn_selected();
```

## Choosing a TLS Transport

`bnio::ssl::stream<NextLayer>` is generic over its underlying byte stream:

- Include **`<bnio/ssl/stream.h>`** when you want `bnio::ssl::stream<NextLayer>`
  without pulling in the TCP socket implementation.
- Include **`<bnio/ssl.h>`** (or `<bnio/bnio.h>`) for the default
  `bnio::ssl::stream<>` over TCP plus the TLS CPOs. (The 0.6.x spelling
  `bnio::ssl::tcp::stream` names the same template, and the headers under
  `<bnio/ssl/tcp/>` forward to the generic implementation.)

### Requirements for a Custom `NextLayer`

`ssl::stream<NextLayer>` stores its transport **by value**. Any transport works
if it is:

- nothrow-movable;
- provides `async_read_some(scheduler, bnio::mutable_buffer)` and
  `async_write_some(scheduler, bnio::const_buffer)` whose senders complete with
  `set_value(std::error_code, std::size_t)` or `set_stopped()`.

If the transport's `async_write_some` accepts a third flags argument and
`MSG_NOSIGNAL` is available, `ssl::stream` passes `MSG_NOSIGNAL`; two-argument
transports need no socket API at all. The optional `lowest_layer()` accessor is
enabled whenever `NextLayer` provides `lowest_layer()`.

### Nesting TLS Over Local Streams or Another TLS Layer

Because `ssl::stream` itself satisfies the transport requirements, you can layer
two TLS sessions directly over a `bnio::local::stream_socket` (or TCP socket).
Construct the full stack before creating senders that borrow it:

```cpp
#include <bnio/local.h>
#include <bnio/ssl/stream.h>
#include <utility>

using transport_tls   = bnio::ssl::stream<bnio::local::stream_socket>;
using application_tls = bnio::ssl::stream<transport_tls>;

application_tls wrap(bnio::local::stream_socket socket,
                     bnio::ssl::context& transport_ctx,
                     bnio::ssl::context& application_ctx) {
  return {transport_tls{std::move(socket), transport_ctx}, application_ctx};
}
```

Handshake the outer/transport layer first (`stream.next_layer().async_handshake(...)`),
then handshake the inner/application layer (`stream.async_handshake(...)`), and
send application traffic over `stream`. See
[`tests/integration/io_context/ssl_nested_stream_test.cpp`](../../tests/integration/io_context/ssl_nested_stream_test.cpp)
for a complete bidirectional example, and [`examples/ssl_tunnel/`](../examples.md#ssl_tunnel)
for nested TLS with a custom framing adapter.

## Handshake, Data Transfer, Shutdown, and Error Semantics

### Core Operations

- **Handshake:** `stream.async_handshake(scheduler, handshake_type::client)` or
  `handshake_type::server`. The 2-argument overload completes with
  `set_value(std::error_code)`. (See [Pausing and resuming handshakes](#pausing-and-resuming-handshakes-asynchronously)
  for the 3-argument overload.)
- **Reading:** Both `ssl::stream::async_read()` and `ssl::stream::async_read_some()`
  perform **one plaintext `SSL_read` attempt**. There is intentionally no
  read-all loop for TLS because TLS record boundaries and application protocols
  do not align to arbitrary caller buffer sizes.
- **Writing:** `ssl::stream::async_write()` is **write-all** — it repeats
  `SSL_write` and flushes encrypted BIO output until the entire plaintext buffer
  is sent. `ssl::stream::async_write_some()` performs a single SSL write step.
  TLS stream operations ignore the socket flags parameter.
- **Shutdown:** `stream.async_shutdown(scheduler)` exchanges TLS `close_notify`
  and leaves the underlying transport open. For nested TLS, shut down the inner
  `stream` first, then `stream.next_layer()`, and finally close the socket via
  `stream.lowest_layer().close()`. To abort without waiting for shutdown, stop
  the context and drain outstanding completions.
- **Full-duplex concurrency:** A single `ssl::stream` supports at most one
  in-flight read (`async_read` / `async_read_some`) and at most one in-flight
  write or shutdown (`async_write` / `async_write_some` / `async_shutdown`)
  concurrently, including across multiple worker threads. Access to the
  underlying OpenSSL `SSL` object and BIO pair is coordinated internally (see
  [`../design/ssl-duplex.md`](../design/ssl-duplex.md)). Do not run two reads
  concurrently, two writes/shutdowns concurrently, or overlap
  `async_handshake` with application I/O or shutdown.

### EOF, Truncation, and Peer-Close Encodings

TLS streams align their completion codes with plain descriptors and TCP sockets:

| Condition | Operation | Completion |
|-----------|-----------|------------|
| Orderly TLS close (peer sent `close_notify`) | `async_read` / `async_read_some` | `set_value({}, 0)` — matches zero-byte EOF on TCP |
| Transport closed without `close_notify` (truncated stream) | `async_read` / `async_read_some` | `set_value(connection_reset, n)` — matches `ECONNRESET` on TCP |
| Peer disappears mid-write (0-byte transport write or `SSL_ERROR_ZERO_RETURN`) | `async_write` | `set_value(broken_pipe, n)` — matches write-all zero-byte encoding on TCP |
| Invalid stream (`!stream.valid()`) on handshake, shutdown, or nonempty transfer | any | `set_value(bnio::ssl::make_no_ssl_error(), ...)` with `0` progress, without entering OpenSSL *(an already-stopped token still delivers `set_stopped()`, and empty buffer transfers still succeed immediately unless stopped)* |

### OpenSSL Error Queue Hygiene and `make_no_ssl_error()`

OpenSSL reports failures through a thread-local error queue. `bnio` clears the
calling thread's OpenSSL error queue immediately before every OpenSSL call whose
failure is read from that queue, and clears any residual entries after capturing
the failing code. As a result, the `std::error_code` delivered by a failed
handshake, read, write, or shutdown is always the error produced by that
specific call — never leftover state from earlier OpenSSL work on the same
thread.

When a failure path never records an OpenSSL error (such as operating on an
invalid stream), `bnio` reports `bnio::ssl::make_no_ssl_error()`. This sentinel
lives in the OpenSSL error category with the message `"no OpenSSL error was
recorded"`, never collides with a genuine OpenSSL error code, and never equals
any `std::errc` value.

> **Composition tip:** TLS senders created with `io_context` schedulers support
> status-only `bexec::when_all` with built-in buffers and nothrow-movable
> receivers. Connecting a named (lvalue) handshake sender copies its scheduler
> and retry factory; move the sender (`std::move(sender)`) when using a
> move-only retry factory.

## Context Switching and TLS Callbacks

### Switching Contexts Synchronously

`ssl::stream::set_context(ssl::context&)` mirrors OpenSSL's `SSL_set_SSL_CTX`:
it replaces the `SSL_CTX` behind an existing stream before the handshake without
rebuilding the `SSL` object or its BIOs. It returns `std::error_code`
synchronously (not a sender), performs no SNI or certificate selection itself,
and does not validate certificates. Pass the owning `ssl::context&` directly (a
`context_view` overload also exists for callers that only hold a non-owning
handle).

### Installing Callbacks on `ssl::context`

`ssl::context` owns closures installed through four setters:

- `set_alpn_callback(fn, args...)`
- `set_servername_callback(fn, args...)`
- `set_client_hello_callback(fn, args...)`
- `set_cert_callback(fn, args...)`

All four follow `std::thread`-style argument binding:

- The callable and every bound argument are decay-copied into a heap closure
  owned by the `ssl::context`. Wrap references in `std::ref(...)` /
  `std::cref(...)` to forward by reference.
- Reinstalling a callback replaces and destroys the previous closure.
- Moving an `ssl::context` after installing callbacks is safe because native
  registrations point to the heap closure state.
- Every callback is invoked with non-owning views valid **only for the duration
  of the call**:

```cpp
result fn(bnio::ssl::context_view ctx,
          bnio::ssl::stream_view ssl,
          out_proxy& out,
          BoundArgs... args);
```

- **Exception safety:** Exceptions thrown by a callback never cross the OpenSSL
  C boundary; every trampoline catches them and fails closed (ALPN and SNI send
  a fatal internal-error alert, ClientHello returns `SSL_CLIENT_HELLO_ERROR`
  with an internal-error alert, and certificate selection aborts the handshake).

#### Callback Signatures and Output Proxies

- **SNI (`set_servername_callback`):**
  `int fn(context_view, stream_view, sni_out&, ...)`
  Return an OpenSSL status (`SSL_TLSEXT_ERR_OK`, `SSL_TLSEXT_ERR_NOACK`,
  `SSL_TLSEXT_ERR_ALERT_FATAL`, etc.). Read the offered hostname with
  `ssl.servername()`, switch contexts with `out.set_context(target_ctx)`
  (mirrors `SSL_set_SSL_CTX`), or record a fatal alert with `out.set_alert(...)`.
- **ClientHello (`set_client_hello_callback`):**
  `client_hello_result fn(context_view, stream_view, alert_out&, ...)`
  Return `client_hello_result::success`, `error`, or `retry` (mapping directly
  to `SSL_CLIENT_HELLO_*`); use `out.set(...)` to record the alert sent on
  `error`.
- **Certificate selection (`set_cert_callback`):**
  `cert_result fn(context_view, stream_view, cert_out&, ...)`
  Return `cert_result::ok`, `fail`, or `retry`. Install an identity with
  `out.use_certificate(x509)` and `out.use_private_key(evp_pkey)` (mirroring
  `SSL_use_certificate` / `SSL_use_PrivateKey`; OpenSSL increments the
  reference count so the caller retains ownership). Both return
  `std::error_code` (`{}` on success, the recorded OpenSSL error on failure, or
  `make_no_ssl_error()` if OpenSSL was not reached, such as a null connection).

### Callback Lifetime Rules: Dynamically Looked-Up vs Copied

> **Watch out:** Callback lifetimes split into two distinct rules depending on
> how OpenSSL stores the callback pointer. See Rule 6 in
> [`../design/lifecycle.md`](../design/lifecycle.md#rule-6-sslcontext-lifetime-depends-on-how-its-callbacks-are-dispatched)
> for full details.

1. **Dynamically looked-up callbacks (ALPN, SNI, ClientHello):**
   OpenSSL looks these up through the connection's current `SSL_CTX` at
   invocation time, and the `SSL` object holds its own reference to the native
   `SSL_CTX`. A stream **may outlive** the owning `bnio::ssl::context`:
   destroying the `bnio::ssl::context` clears those native registrations and
   cleanly disables the callbacks without leaving dangling pointers.
2. **Copied-argument callbacks (currently `set_cert_callback`, and any future
   copied-argument callbacks):**
   OpenSSL copies `cert_cb` and `cert_cb_arg` into each `SSL` object at
   `SSL_new` and `SSL_set_SSL_CTX` time. Therefore:
   - The owning `ssl::context` **must outlive every stream** that may invoke
     the certificate callback.
   - This also applies to any target context switched into a stream via
     `stream.set_context(target)` or `sni_out::set_context(target)` if that
     target context has a certificate callback installed.
   - Do **not** replace or clear `set_cert_callback()` while a live stream may
     still invoke the previous closure.
   - If you require streams to outlive the context with a certificate callback,
     install a raw native callback through `context_view::native_handle()` and
     manage the callback and argument lifetime yourself.

## Pausing and Resuming Handshakes Asynchronously

Sometimes a TLS server cannot pick a certificate or inspect a ClientHello
synchronously (for example, it needs to fetch a certificate from a database or
KMS over the network). Returning `client_hello_result::retry` or
`cert_result::retry` pauses the OpenSSL handshake cleanly.

To handle pauses, use the **3-argument `async_handshake` overload**:

```cpp
auto handshake = stream.async_handshake(
    scheduler,
    bnio::ssl::handshake_type::server,
    [&](std::error_code pause_ec) {
      auto reason = bnio::ssl::handshake_pause_reason_of(pause_ec);
      // Perform async work (e.g., fetch cert & call stream.set_context(...)
      // or install cert) and return a sender whose empty completion resumes
      // the handshake.
      return fetch_cert_sender(reason);
    });
```

Key contracts for callback-driven retry:

- **Pause codes (`<bnio/ssl/handshake_pause.h>`, included by `<bnio/bnio.h>`):**
  The resume factory receives a plain `std::error_code` belonging to
  `bnio::ssl::handshake_pause_category()`. Always classify it with
  `handshake_pause_reason_of(ec)` (and `is_handshake_pause(ec)` /
  `make_handshake_pause_error(reason)`) rather than casting raw integers.
  `handshake_pause_reason::none` produces an empty error code and is returned
  for unrecognized codes.
- **Which pauses reach the factory:** Only callback-driven pauses reach your
  factory:
  - `handshake_pause_reason::client_hello_cb`
  - `handshake_pause_reason::x509_lookup`
  - `handshake_pause_reason::async`
  - `handshake_pause_reason::async_job`
  - `handshake_pause_reason::retry_verify`

  Transport progress (`handshake_pause_reason::want_read` and `want_write`) is
  handled internally by `ssl::stream` and never reaches the factory.
- **2-argument overload behavior:** Because the 2-argument `async_handshake`
  has no resume factory, any callback-driven pause completes with
  `std::errc::operation_not_supported`.
- **Resume sender lifetime:** The resume sender may connect to an immovable
  operation state. `ssl::stream` stores that child inline and destroys it before
  calling the factory for a subsequent pause. Keep any resources borrowed by the
  child alive until its completion (note that the factory and OpenSSL may still
  allocate memory internally).

See [`examples/ssl_dynamic_cert/`](../../examples/ssl_dynamic_cert) (walkthrough
in [`../examples.md#ssl_dynamic_cert`](../examples.md#ssl_dynamic_cert)) for a
complete working server and client combining per-SNI certificate selection,
paused/resumed handshakes, and embedded test identities.

## Next Steps

- **Previous:** [Chapter 4: UDP, Local Datagrams, DNS, Timers, and File I/O](04-datagrams-dns-and-files.md)
- **Next:** [Chapter 6: Generic Code, Coroutines, and Native Adapters](06-generic-code-coroutines-and-native.md)
- **Index:** [Usage Guide](index.md)
- **Runnable examples:** [`ssl_dynamic_cert`](../examples.md#ssl_dynamic_cert),
  [`ssl_tunnel`](../examples.md#ssl_tunnel), and
  [`mini_curl`](../examples.md#mini_curl)
