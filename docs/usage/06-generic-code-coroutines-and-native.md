# Chapter 6: Generic Code, Coroutines, and Native Adapters

**What you'll learn**

- A complete quick-reference table of every `bnio` operation family and its
  `set_value` signature.
- How to write transport-agnostic code using `bnio` customization point objects
  (CPOs) and C++20 capability concepts.
- How to build a C++20 coroutine awaiter on top of ordinary `bexec` senders.
- How to use the Layer 2 native request contracts (`linux_native` /
  `bsd_native`) when building low-level adapters.

## Operation Summary Reference

Every `bnio` sender completes via `set_value(std::error_code, ...)` (with
`set_stopped()` emitted if and only if the receiver's stop token was observed
as cancelled). The table below lists the payload arguments following the leading
`std::error_code`, where `()` means `ec` is the only argument:

| Operation family | Common APIs | Arguments after `ec` |
|------------------|-------------|----------------------|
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
| TLS handshake / shutdown | `ssl::stream::async_handshake(...)`, `async_shutdown(...)` | `()` |
| TLS reads / writes | `ssl::stream::async_read(...)`, `async_read_some(...)`, `async_write(...)`, `async_write_some(...)` | `std::size_t` |

## Customization Point Objects (CPOs) and Concepts

Generic library code should constrain on capabilities rather than concrete
socket or scheduler types. `<bnio/bnio.h>` (and `<bnio/io_context.h>` /
`<bnio/io_context_cpo.h>`) provides CPOs and C++20 concepts for every operation
family.

### Available CPOs

```cpp
// Stream & file byte transfers:
bnio::async_read(scheduler, source, buffer);
bnio::async_read_some(scheduler, source, buffer);
bnio::async_write(scheduler, sink, buffer);
bnio::async_write_some(scheduler, sink, buffer);

// Datagram transfers (UDP and local datagram owners or views):
bnio::async_send(scheduler, socket, buffer /*, flags*/);
bnio::async_receive(scheduler, socket, buffer /*, flags*/);
bnio::async_send_to(scheduler, socket, buffer, endpoint /*, flags*/);
bnio::async_receive_from(scheduler, socket, buffer, endpoint /*, flags*/);

// Connections, polling, and DNS:
bnio::async_accept(scheduler, acceptor);
bnio::async_connect(scheduler, stream, endpoint);
bnio::async_poll(scheduler, descriptor, poll_mask);
bnio::async_resolve(scheduler, query, result_view);

// TLS lifecycle:
bnio::ssl::async_handshake(scheduler, stream, handshake_type /*, factory*/);
bnio::ssl::async_shutdown(scheduler, stream);
```

How dispatch works:

- For owning stream or socket objects (`tcp_socket`, `local::stream_socket`,
  `udp::socket`, `local::datagram_socket`, `ssl::stream`, etc.), the CPO calls
  the object's member customization first (such as `stream.async_read(scheduler, buffer)`).
- For non-owning Layer 2 views (`stream_socket_view`, `datagram_socket_view`,
  `descriptor_view`, `random_access_file`, etc.), the CPO falls back to the
  scheduler's member function.
- For the datagram CPOs (`async_send`, `async_receive`, `async_send_to`,
  `async_receive_from`), pass the scheduler first, then the UDP or local socket
  owner or view, then the buffer, then the endpoint (for `*_to` / `*_from`),
  and optional flags last.
- `bnio::ssl::async_handshake` and `bnio::ssl::async_shutdown` forward to the
  SSL stream's corresponding members so generic code can drive TLS streams
  uniformly.
- Pure scheduling uses `bexec::schedule(scheduler)` directly rather than a
  `bnio` CPO.

### Scheduler Capability Concepts

| Concept | Meaning |
|---------|---------|
| `bexec::scheduler<Scheduler>` | Copy-constructible, equality-comparable handle whose `schedule()` returns a sender (value signature left open). |
| `bnio::reads_bytes<Scheduler, Source, Buffer>` | `bnio::async_read(scheduler, source, buffer)` returns a sender. |
| `bnio::writes_bytes<Scheduler, Sink, Buffer>` | `bnio::async_write(scheduler, sink, buffer)` returns a sender. |
| `bnio::accepts_connections<Scheduler, Acceptor>` | `bnio::async_accept(scheduler, acceptor)` returns a sender. |
| `bnio::connects_stream<Scheduler, Stream, Endpoint>` | `bnio::async_connect(scheduler, stream, endpoint)` returns a sender. |
| `bnio::polls_descriptor<Scheduler, Descriptor>` | `bnio::async_poll(scheduler, descriptor, mask)` returns a sender. |
| `bnio::resolves_dns<Scheduler, Query>` | `bnio::async_resolve(scheduler, query, result_view)` returns a sender. |

Combining CPOs with concepts lets one template work across `tcp_socket`,
`local::stream_socket`, `ssl::stream`, `descriptor_view`, and any future stream
type:

```cpp
template <class Scheduler, class Stream>
  requires bnio::reads_bytes<Scheduler, Stream, bnio::mutable_buffer> &&
           bnio::writes_bytes<Scheduler, Stream, bnio::const_buffer>
auto echo_once(Scheduler scheduler, Stream& stream,
               bnio::mutable_buffer input, bnio::const_buffer output) {
  auto read_sender  = bnio::async_read(scheduler, stream, input);
  auto write_sender = bnio::async_write(scheduler, stream, output);

  // Compose or connect the returned senders as needed.
  (void)read_sender;
  (void)write_sender;
}
```

## Bridging Senders to C++20 Coroutines

`bnio` does not introduce a separate coroutine-only async API. Instead, C++20
coroutines are a thin awaiter layer built directly on `bexec::connect` and
`bexec::start` — see the complete working implementation in
[`benchmarks/throughput/bnio_throughput_benchmark.cpp`](../../benchmarks/throughput/bnio_throughput_benchmark.cpp).

The pattern is straightforward: store the connected operation state inside the
awaiter object (which lives in the coroutine frame across suspension), call
`bexec::start(operation_)` in `await_suspend`, capture the completion in the
receiver, and resume the coroutine handle:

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

  auto await_resume() noexcept { return take_result(); }

 private:
  void resume() noexcept { continuation_.resume(); }

  std::coroutine_handle<> continuation_;
  operation_type operation_;
};
```

Because this is just a `bexec` receiver wrapper, every guarantee from Chapters
1–5 carries over unchanged:

- Operations remain lazy until `await_suspend` calls `bexec::start()`.
- The receiver still handles only `set_value` and `set_stopped`.
- The immovable operation state lives safely inside the coroutine frame until
  completion.
- Any `bnio` sender (TCP, local sockets, UDP, TLS, DNS, poll, timers, and
  `bexec::schedule`) can be adapted by matching its `set_value` argument shape.

With an awaiter helper in place, async flows read linearly:

```cpp
auto result =
    co_await async_result(socket.async_read(scheduler, bnio::buffer(bytes)));

if (!result || result.value() == 0) {
  co_return;
}
```

## Working Directly with Layer 2 Native Adapters

Most applications should stay on Layer 3 (`bnio::io_context`). If you are
building a custom runtime or low-level adapter directly on Layer 2, include the
platform-specific request headers:

- Linux (`io_uring`): `<bnio/async_io/linux/io_uring_operations.h>`
  (`bnio::async_io::linux_native`)
- BSD / macOS (`kqueue`): `<bnio/async_io/bsd/kqueue_operations.h>`
  (`bnio::async_io::bsd_native`)

These headers expose the
[Layer 2 request contracts](../design/architecture/async-io-layer.md#native-request-contracts):

- A **request** describes a single attempt. The connected operation owns the
  request by value, while the caller must keep its buffers, descriptor, and any
  output endpoint alive until completion.
- On Linux, bind the
  [worker's shared state](../design/lifecycle.md#native-shared-state-lifetime)
  before starting a native socket or file operation with `bexec::start(op)`,
  and keep driving the worker until completion is delivered.
- The raw receiver implements `set_value(std::error_code ec, int result, unsigned flags)`
  and `set_stopped()`.
- Always check `ec` **before** interpreting the signed `result` — a successful
  `accept` can legitimately return descriptor `0`.
- For raw `accept` or `receive_from` operations, inspect the output endpoint if
  your code requires the peer address: an unrecognized address clears the
  endpoint while preserving a successful CQE.

## Next Steps

- **Previous:** [Chapter 5: TLS with OpenSSL](05-tls-and-ssl.md)
- **Index:** [Usage Guide](index.md)
- **Deep dives:** [Architecture](../design/architecture.md),
  [Lifecycle & Ownership](../design/lifecycle.md), and
  [Runnable Examples](../examples.md)
