# Chapter 2: Scheduling, Cancellation, and Context Lifecycle

**What you'll learn**

- The difference between the `post`, `dispatch`, and `defer` schedulers.
- How direct scheduling with `bexec::schedule` works and when to wrap it in a
  `scheduler_adapter` for `starts_on`, `on`, and `counting_scope::join()`.
- Every cancellation source in `bnio` and how completion arbitration chooses
  between `set_stopped()` and `set_value(operation_canceled, ...)`.
- How `io_context_options`, passive I/O submission, and `cpu_batch_interval`
  control latency, immediate probes, and fairness.
- How to start, stop, signal, and cleanly join an `io_context`.

## Choosing a Scheduler: `post`, `dispatch`, and `defer`

An `io_context` provides three lightweight, copyable scheduler handles:

```cpp
bnio::io_context ctx;

auto post     = ctx.get_post_scheduler();     // Queue accepted work.
auto dispatch = ctx.get_dispatch_scheduler(); // schedule() may run inline.
auto defer    = ctx.get_defer_scheduler();    // Always use the shared queues.
```

Each handle carries its scheduling policy at compile time and can be passed to
both `bexec::schedule(...)` and every I/O factory:

- **`post`** queues accepted work. When started from a worker thread of this
  context, work goes to that worker's local queue (keeping connection affinity
  and avoiding locks); external threads publish to the shared queue.
- **`dispatch`** allows `bexec::schedule(dispatch)` to run inline when the
  caller is already executing on a worker of this context.
- **`defer`** routes every submission it initiates — both `schedule()` and all
  I/O operations — through the **shared queues**, bypassing worker-local queues
  completely. Use `defer` when you do not want work pinned to the publishing
  worker's thread affinity, such as a multi-worker accept loop whose re-arms
  should rotate across all workers.

## Direct Scheduling with `bexec::schedule`

A direct `bexec::schedule(scheduler)` sender delivers `set_value(std::error_code)`:

- `ec == {}` when the scheduled turn executes.
- `ec == std::errc::operation_canceled` if context shutdown rejects or aborts
  the turn.
- `set_stopped()` if the receiver's stop token is observed as cancelled.

Because `ec` travels on the value channel, a `bexec::then` continuation runs for
**both** zero and `operation_canceled`, while token cancellation skips the
continuation:

```cpp
auto turn = bexec::schedule(post) | bexec::then([](std::error_code ec) noexcept {
  return !ec;
});
```

You can combine direct schedule senders and continuations with `bexec::when_all`
(see [`tests/integration/io_context/io_context_scheduler_test.cpp`](../../tests/integration/io_context/io_context_scheduler_test.cpp)).

Keep two runtime rules in mind when submitting work from outside a worker:

1. **Drive the loop on a worker thread.** For queued work on a live context,
   keep at least one thread running `ctx.run()`. `bexec::this_thread::sync_wait`
   runs its own private loop and does **not** drive `ctx`.
2. **Shutdown phases affect submission.** A Phase-1 `ctx.request_stop()` alone
   still allows work to queue until Phase 2 runs. Once `ctx.stop()` has drained
   a context with no workers, new external submissions complete inline with
   `operation_canceled` (or `set_stopped()` if the token is cancelled).

## Scheduler Adapters

`bexec::scheduler` only requires that a copy-constructible, equality-comparable
handle produce a sender from `schedule()`; it leaves the value signature open.
However, structured algorithms such as `bexec::starts_on`, `bexec::on`, and
deferred `counting_scope::join()` consume the scheduling step internally. They
require a P2300 scheduling step whose success signal is zero-argument
`set_value()` — only `set_value()` advances to the child work, while
`set_error(E)` and `set_stopped()` terminate the step. A generic execution
library cannot guess whether your application wants `operation_canceled` to
abort or continue.

Wrap the `bnio` scheduler at the boundary where your application chooses that
policy. The runnable example in
[`examples/scheduler_adapter/scheduler_adapter.cpp`](../../examples/scheduler_adapter/scheduler_adapter.cpp)
uses a small template storing a base scheduler and a stateless policy:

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

Two practical policies cover most applications:

### Policy A: Map Nonzero Status to `set_error(std::error_code)` (Nonthrowing)

The example's `as_error{}` closure wraps the receiver, forwards `get_env()` and
`set_stopped()`, and translates `ec == {}` into `set_value()` and nonzero `ec`
into `set_error(ec)`. It adds no heap allocation and no extra queue hop:

```cpp
auto target = scheduler_adapter{defer, as_error{}};
auto work = bexec::starts_on(target, bexec::just(42));
```

A `bexec::upon_error` handler attached to the adapted schedule receives
`std::error_code` directly. When attached to a full algorithm such as `on`, be
ready to accept any setup or child errors too (including `std::exception_ptr`).

### Policy B: Map Nonzero Status to `std::system_error` via `then`

If your codebase uses exceptions, a throwing `bexec::then` continuation turns a
normal `void` return into `set_value()` and any thrown `std::system_error` into
`set_error(std::exception_ptr)`:

```cpp
auto as_exception = bexec::then([](std::error_code ec) {
  if (ec) throw std::system_error(ec);
});
auto throwing_target = scheduler_adapter{post, as_exception};
```

A caller waiting with `bexec::this_thread::sync_wait` can then catch
`std::system_error` and inspect `code()`.

### Where to Supply the Adapter

| Algorithm | Where to supply a wrapped `bnio` scheduler | What happens on rejection |
|-----------|--------------------------------------------|---------------------------|
| `bexec::starts_on(target, child)` | The `target` argument | The child never starts. |
| `bexec::on(target, child)` | The `target` argument and any `bnio` scheduler returned by the receiver's `get_scheduler` query | A rejected target skips the child. A rejected return replaces the saved result after the child may already have run. |
| `bexec::simple_counting_scope::join()` and `bexec::counting_scope::join()` | The receiver environment, even if the scope might be empty | An empty scope completes inline. A deferred join reports rejection when the last association is released. |

For example, a receiver can expose the adapted scheduler by returning
`bexec::env_with_scheduler{scheduler_adapter{post, as_error{}}}` from
`get_env()`. Keep the contexts and connected operation alive until final
delivery, and continue passing the **unwrapped** `bnio` scheduler (`post`,
`dispatch`, or `defer`) to I/O factories such as `socket.async_read(post, buf)`
— the wrapper only adapts `schedule()`. See
[`../examples.md#scheduler_adapter`](../examples.md#scheduler_adapter) for a
walkthrough of all four test cases.

## Cancellation Sources and Arbitration Rules

Which completion channel a cancellation fires on depends solely on **what
triggered the cancellation**:

| Cancellation source | Completion |
|---------------------|------------|
| Stop token visible in the receiver environment (user-provided, or forwarded by a composite sender algorithm) | `set_stopped()` |
| `io_context::stop()` (or `request_stop()` whose Phase 2 is completed by a worker or `join()`) aborting in-flight I/O or not-yet-executed queued work | `set_value(operation_canceled, ...)` |
| `steady_timer::cancel()`, `expires_at()`, `expires_after()`, timer move construction/assignment, or timer destruction | `set_value(operation_canceled)` |
| `async_wait()` on an unregistered timer (moved-from `steady_timer`, or waits aborted by context-stop Phase 2) | `set_value(operation_canceled)` |
| Kernel-level cancel (CQE / kevent reporting `ECANCELED`) | `set_value(ECANCELED, ...)` |

Important consequences of this model:

- **Token priority during arbitration.** When an operation observes a cancelled
  stop token at its arbitration point, `set_stopped()` takes priority over
  context stop. Each operation defines when it checks the token, and a later
  cancellation can never overwrite an already-selected result.
- **Already-completed results stay intact.** Work that already produced a result
  before a stop is delivered unchanged rather than turned into
  `operation_canceled`. For TLS streams this includes staged completions: once
  the SSL state machine has produced a result (transferred bytes, orderly close,
  or TLS error), the final post-handoff never overwrites it with
  `operation_canceled` if the context stops in between.
- **Queued I/O stops before touching the descriptor.** Queued operations that
  have not yet reached the kernel are aborted on stop with
  `set_value(operation_canceled, ...)`. Each native I/O step checks the
  receiver's stop token and context state before touching the descriptor; after
  `request_stop()`, a new step can queue its cancellation without reading or
  writing bytes. However, a stop racing an eager non-blocking syscall cannot
  undo bytes already transferred — keep descriptors and buffers alive until
  completion.
- **Partial progress on composed transfers.** Read-all and write-all senders
  include the number of bytes transferred so far when completing with
  `set_value(operation_canceled, transferred)`. On `set_stopped()`, no byte
  count is reported.
- **Interaction with `sync_wait` and `when_all`.**
  - With `bexec::this_thread::sync_wait`, `set_stopped()` yields `std::nullopt`,
    whereas a context stop aborting the operation yields an engaged optional
    holding `operation_canceled`.
  - `bexec::when_all` over children aborted by a context stop aggregates their
    `set_value(operation_canceled, ...)` completions instead of short-circuiting
    with `set_stopped()`. The scheduler's read-all, write-all, and DNS senders,
    timer waits, and `join()` support this composition even with an empty
    receiver environment, and connecting them is nonthrowing for
    nothrow-movable receivers.

## Configuring `io_context` and Passive I/O Submission

### Construction Options

Pass `bnio::io_context_options` to `bnio::io_context ctx(options);`:

```cpp
struct io_context_options {
  std::uint32_t concurrency_hint = 1;     // advisory; run() workers register lazily
  bool enable_immediate_io = /* false on Linux, true on BSD */; // eager probe; read at construction
  platform_io_context_options platform{}; // io_uring_context_options or kqueue_context_options
};
```

- **`concurrency_hint`** is advisory and does not pre-create threads; workers
  register lazily when they call `ctx.run()`.
- **`enable_immediate_io`** is immutable after construction (queryable via
  `ctx.enable_immediate_io()`). It defaults to `false` on Linux `io_uring`
  (submitting directly to the ring) and `true` on BSD `kqueue`. When set to
  `true`, operations may attempt a fast non-blocking syscall before queuing to
  the native backend, though immediate completion is never guaranteed.
  - On Linux, if a worker sees `EOPNOTSUPP` from a file's `RWF_NOWAIT` probe,
    it temporarily sends matching file operations directly to `io_uring`. It
    still validates the offset on every request and retries the probe after at
    most 31 matching eligible attempts on that worker. Changing the descriptor
    number or read/write direction clears the hint, and calls outside a worker
    do not share it.

### Passive Submission and Preventing Starvation

All I/O factories share one passive submission path:

```cpp
auto read  = socket.async_read(scheduler, bnio::buffer(bytes));
auto write = socket.async_write(scheduler, bnio::buffer(payload));
```

When started from a callback on a worker of this context, queued operations use
that worker's local I/O queue (unless using `defer`). External publishers and
the `defer` scheduler use the shared queue.

By default, a worker drains CPU work before I/O:

- On Linux (`io_uring`), the worker prepares I/O in **retry, local, then
  shared** order while its submission queue has space.
- On BSD/macOS (`kqueue`), the worker takes the first nonempty I/O queue,
  **local first**.
- Under light load, the worker rechecks queued work before sleeping, and
  publishing to the shared queue wakes a sleeping worker — a single operation
  never needs a manual flush or minimum batch size.

> **Watch out — CPU starvation:** With the default `cpu_batch_interval = 0`, a
> callback that continuously posts a successor can monopolize a single worker
> forever, starving shared CPU work, due timers, and queued I/O (even if each
> callback is tiny). A loop waiting for a timer or pipe to stop it can hang
> indefinitely.

To guarantee periodic opportunities for shared CPU work, timers, and I/O on
either backend, set `options.platform.cpu_batch_interval` before starting
workers:

```cpp
bnio::io_context_options options;
options.platform.cpu_batch_interval = 8;
bnio::io_context ctx(options);
```

With `cpu_batch_interval = 8`, a worker that finds CPU work on eight consecutive
ready passes rechecks the shared CPU queue, then checks timers and I/O. Each
pass counts once (even if the extra check finds more CPU work), and an empty CPU
fetch resets the counter. On `kqueue`, enabling a positive interval also lets a
worker drain shared I/O after a local I/O batch.

Keep in mind that shorter intervals can reduce peak CPU throughput, and large
batches, timer lock contention, or a full submission queue can still delay
delivery — `cpu_batch_interval` prevents starvation rather than providing a
hard wall-clock latency guarantee.

## Context Lifecycle: `run()`, `stop()`, `request_stop()`, and `join()`

| Member | Meaning |
|--------|---------|
| `is_open()` | Always `true` for the compiled POSIX backend; native backend failures are reported by `run()`, not here. |
| `run()` | Drives one worker on the calling thread. Returns `{}` on normal shutdown, `operation_canceled` when a stop prevents entry, `not_enough_memory` on Linux ring-open failure, or the specific platform error for other startup and fatal worker failures. A single worker error leaves the context open. |
| `request_stop()` | **Phase 1 only**: records the stop request and pokes the shared wake channel. Lock-free and the **only async-signal-safe** context operation. |
| `stop()` | Requests stop and checks for running workers under the lifecycle mutex. If no worker is running, it also completes Phase 2 and drains the shared queues inline before returning. |
| `join()` | Returns a sender. Starting it drives Phase 2 shutdown and waits for worker cleanup and all callbacks of accepted work before delivering `set_value()`. |
| `is_in_context()` | Returns `true` if the calling thread is currently running a worker of this context. |
| `is_stopped()` | Returns `true` immediately after `request_stop()` or `stop()`, or once Phase 2 begins. |
| `get_post_scheduler()` / `get_dispatch_scheduler()` / `get_defer_scheduler()` | Return the lightweight scheduler handles described above. |

### Understanding Two-Phase Shutdown

Shutdown splits cleanly into two phases so signal handlers stay lock-free:

1. **Phase 1 (`request_stop()`)** only records the stop request and signals the
   shared wake channel. It does not touch timers or drain queues, leaving that
   work to workers or `join()`. Use `request_stop()` inside POSIX signal
   handlers (saving and restoring `errno`), then call `join()` from ordinary
   code after returning from the signal context.
2. **Phase 2 (timer abort + publish `stopping` + drain)** is completed by
   workers as they leave `run()`, by `join()`, or — when no worker is running —
   synchronously by `stop()` (which also drains the shared queues inline).

### Error Handling and Teardown Rules

- **`run()` startup failures.** On Linux, a failed ring open maps to
  `std::errc::not_enough_memory`; enabling the ring or installing wake polls
  reports specific errors. On BSD, `run()` reports the errno from kqueue
  creation, wake pipe setup, or filter registration. If the shared wake pipe
  failed to open at construction, stop and join the context and construct a new
  one. A worker that fails to register a wake filter can still deliver callbacks
  during its [exit drain](../design/lifecycle.md).
- **Stopping is permanent.** A stopped `io_context` cannot be restarted by
  calling `run()` again. For a multi-step exchange, keep the context running
  until all steps finish; open sockets that outlive the workers can still be
  used with a fresh `io_context`.
- **Do not deadlock `join()`.** A receiver may safely call `stop()` because
  `stop()` never waits for workers to exit (though with no workers it may run
  other queued callbacks inline). By contrast, **never** start `ctx.join()` on a
  worker thread of `ctx` or inside a callback delivered by its stop/join drain —
  it would wait for itself.
- **Safe destruction order.** Neither `stop()` nor `request_stop()` waits for a
  batch already claimed by another thread or drainer. Concurrent `join()`
  callers may drain different batches, and each waits until all callbacks of
  accepted work have returned (including work handed off by a worker whose
  native queue failed during shutdown). Before destroying `ctx`:
  1. Retire any signal handlers that can call `request_stop()`.
  2. Finish external calls and wait for `join()` (keeping operation storage
     alive through each operation's own completion, even after an earlier
     callback in the same batch returns).
  3. Join your worker threads. (The `join()` barrier covers accepted work, not
     other `join()` receivers or inline rejections on external threads.)

## Next Steps

- **Previous:** [Chapter 1: Getting Started](01-getting-started.md)
- **Next:** [Chapter 3: Buffers, TCP, and Local (AF_UNIX) Sockets](03-buffers-and-streams.md)
- **Index:** [Usage Guide](index.md)
- **Runnable examples:** [`scheduler_adapter`](../examples.md#scheduler_adapter),
  [`echo_server`](../examples.md#echo_server)
