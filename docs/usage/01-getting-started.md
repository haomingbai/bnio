# Chapter 1: Getting Started

**What you'll learn**

- How `bnio::io_context` drives asynchronous work through `bexec` senders and receivers.
- Why creating a sender does not start I/O until `connect` and `start` run.
- How to write a receiver and why `bnio` delivers I/O status inside `set_value`.
- How to manage operation-state lifetimes in small scripts and real servers.
- How to put everything together in a complete minimal program.

## Including `bnio`

For high-level application code, include the umbrella header alongside `bexec`:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>
```

`<bnio/bnio.h>` pulls in `io_context`, schedulers, timers, buffers, IP/DNS
helpers, TCP/UDP/local sockets, CPOs, and TLS support (when built with OpenSSL).

## Lazy Senders: `factory -> connect -> start -> run`

At the `io_context` layer, every asynchronous factory returns a **lazy sender**.
Calling `socket.async_read(...)` or `timer.async_wait()` only describes the
operation; it does not touch the kernel or enqueue work.

Nothing happens until you connect the sender to a receiver to obtain an
operation state, start that operation state, and drive the `io_context` event
loop:

```text
factory call -> sender -> bexec::connect(receiver) -> operation
operation -> bexec::start(operation) -> ctx.run() -> receiver completion
```

1. **Create a sender** by calling an async factory on a socket, timer, TLS
   stream, or scheduler.
2. **Connect** the sender to a receiver with `bexec::connect(std::move(sender), receiver)`.
   This produces an immovable **operation state**.
3. **Start** the operation with `bexec::start(operation)`. This publishes the
   work to the `io_context` (or runs an eager non-blocking attempt when
   applicable).
4. **Drive the loop** by calling `ctx.run()` on one or more worker threads so
   the context can submit I/O, wait for kernel completions, and invoke your
   receiver.

## Writing Your First Receiver

Every `bnio` sender uses exactly two completion channels:

- `set_value(std::error_code, ...)` — the result channel (success, I/O error,
  or non-token cancellation).
- `set_stopped()` — cooperative cancellation observed from the receiver's stop
  token.

No `bnio` sender emits `set_error`; no `bnio` completion signature includes it,
and receivers connected directly to `bnio` senders do not need to implement it.

Here is a minimal receiver for a byte-read operation:

```cpp
#include <cstddef>
#include <system_error>

struct read_receiver {
  // set_value carries the result. The leading std::error_code distinguishes
  // the outcomes that the operation can report itself:
  //   ec == {}       -> no I/O error; inspect the byte count
  //   ec == canceled -> cancelled by a non-token source: io_context::stop()
  //                     aborting the operation, a timer object-API
  //                     cancellation, or a kernel-level cancel
  //   ec == <other>  -> I/O error, interpreted by the caller
  void set_value(std::error_code ec, std::size_t n) noexcept {
    if (ec) {
      // Failure or non-token cancellation. Read-all and write-all senders
      // still report the bytes transferred so far through n.
    } else {
      // n bytes were transferred (n == 0 on a stream read means EOF).
    }
  }

  // set_stopped is emitted if and only if the operation observed that the
  // stop token visible in its receiver environment was cancelled. It carries
  // no payload.
  void set_stopped() noexcept {
    // The stop token was cancelled; no result is reported.
  }
};
```

> **Tip:** `set_value` and `set_stopped` must be `noexcept`. If your receiver
> also needs to supply a stop token or scheduler to upstream senders, add a
> `get_env()` member function (covered in
> [Chapter 2](02-scheduling-and-cancellation.md)).

## Why I/O Status Travels in `set_value`

In network and file I/O, an "error" or partial count rarely has a single
universal meaning:

- A short read might contain a complete newline-delimited command, or only half
  of a fixed-size header.
- Reaching EOF finishes a file copy cleanly, while a framing parser expecting
  more bytes treats EOF as a truncated message.
- After a partial write fails, the byte count tells your protocol where to
  resume or how much data was already committed to the peer.
- Even `std::errc::operation_canceled` can mean an expected graceful shutdown
  for a server or a missed delivery for a client.

Because only the application knows how to interpret the status alongside the
progress, `bnio` keeps them together in `set_value(ec, ...)`:

- A zero `ec` means the operation reported no I/O error; check the accompanying
  byte count or object against your protocol.
- Read-all and write-all operations can report a nonzero `ec` together with the
  number of bytes already transferred.
- Non-token cancellations — a context stop aborting queued or in-flight work,
  timer cancellation through the `steady_timer` API, and kernel-level
  `ECANCELED` — also travel as `set_value(ec, ...)`.
- Cooperative cancellation through the receiver's stop token (supplied by the
  caller or injected by a composite algorithm such as `bexec::when_all` via
  `get_env()`) travels on its own `set_stopped()` channel with no payload.

When an application wants to turn a nonzero `std::error_code` into `set_error`
(for example, to plug a scheduler into P2300 algorithms like `bexec::starts_on`),
it adds a thin adapter at that boundary — see
[Scheduler adapters](02-scheduling-and-cancellation.md#scheduler-adapters).

### Rvalue Delivery

Value completion signatures describe the exact value types passed to your
receiver. For example, `set_value_t(std::error_code, std::size_t)` accepts a
receiver whose value overload is only:

```cpp
void set_value(std::error_code&& ec, std::size_t&& n) && noexcept;
```

Senders pass all value arguments as rvalues, including on error. Move owned
results (such as an accepted `tcp_socket`) into the object that will hold them,
and copy any status code or byte count you need beyond the callback.

## Operation-State Lifetime Basics

Connected operation states are **non-copyable and non-movable**. `io_context`
links them into intrusive queues and stores their addresses in kernel user data
(`io_uring` `user_data` / `kqueue` `udata`). It borrows the operation state; it
never owns, moves, or destroys it.

That gives you three foundational rules (documented in full in
[`../design/lifecycle.md`](../design/lifecycle.md)):

1. **Keep the operation state alive until its receiver runs.** Moving or
   destroying a started operation before `set_value` or `set_stopped` is
   undefined behavior.
2. **Keep buffers and I/O objects alive until completion.** Buffers such as
   `bnio::buffer(bytes)` are non-owning views.
3. **Keep `io_context` alive longer than every operation submitted to it.**

In a small program, keeping the operation state on the stack until `ctx.run()`
returns is enough:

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

In a server or multi-step client where operations outlive the function that
starts them, store each operation state inside a session object, a coroutine
frame (Chapter 6), a sender combinator, or a small heap-backed operation
registry (as in [`examples/echo_server/echo_server.cpp`](../../examples/echo_server/echo_server.cpp)).

## Complete Minimal Walkthrough

Here is a self-contained program you can compile and run with no network setup.
It creates an `io_context`, arms a 100 ms `steady_timer`, connects a receiver
that stops the context when the timer fires, and drives the loop with
`ctx.run()`:

```cpp
#include <bnio/bnio.h>
#include <bexec/bexec.hpp>

#include <chrono>
#include <iostream>
#include <system_error>

struct timer_receiver {
  bnio::io_context* ctx = nullptr;

  void set_value(std::error_code ec) noexcept {
    if (ec) {
      std::cerr << "timer failed or canceled: " << ec.message() << '\n';
    } else {
      std::cout << "100ms elapsed!\n";
    }
    ctx->stop();
  }

  void set_stopped() noexcept { ctx->stop(); }
};

int main() {
  bnio::io_context ctx;
  bnio::steady_timer timer(ctx, std::chrono::milliseconds(100));

  // 1. Create the lazy sender.
  auto sender = timer.async_wait();

  // 2. Connect it to a receiver -> immovable operation state on the stack.
  auto op = bexec::connect(std::move(sender), timer_receiver{&ctx});

  // 3. Start the operation (registers the wait with ctx).
  bexec::start(op);

  // 4. Run the event loop until timer_receiver calls ctx.stop().
  if (auto ec = ctx.run()) {
    std::cerr << "io_context::run error: " << ec.message() << '\n';
    return 1;
  }
  return 0;
}
```

> **Watch out:** `ctx.run()` does not automatically exit when there are no
> pending operations — it runs until `ctx.stop()` or `ctx.request_stop()` is
> called (or a fatal native error occurs). Always arrange for a terminal
> receiver or shutdown path to stop the context.

For a full multi-step network walkthrough using the exact same pattern, compare
this with [`examples/tcp_client/tcp_client.cpp`](../../examples/tcp_client/tcp_client.cpp)
(resolve → connect → write → read with a watchdog timer) and
[`examples/echo_server/echo_server.cpp`](../../examples/echo_server/echo_server.cpp)
(accept loop + per-connection sessions + signal-safe shutdown).

## Next Steps

- **Next:** [Chapter 2: Scheduling, Cancellation, and Context Lifecycle](02-scheduling-and-cancellation.md)
- **Index:** [Usage Guide](index.md)
- **Runnable examples:** [`timer_chain`](../examples.md#timer_chain),
  [`tcp_client`](../examples.md#tcp_client), and
  [`echo_server`](../examples.md#echo_server)
