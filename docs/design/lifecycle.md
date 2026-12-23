# Lifecycle & Ownership

**The most critical concept in bnio.** Every type falls into one of three
categories: RAII owner, non-owning view, or pure value type. Misunderstanding
which is which leads to use-after-free, double-close, or dangling file
descriptors.

See [`architecture.md`](architecture.md) for the overall three-layer design.

## Classification

```mermaid
graph TB
    subgraph OWN["RAII Owners — destroy = release resource"]
        O1["base::ring → io_uring instance"]
        O2["base::probe → io_uring_probe"]
        O3["base::kqueue → kqueue fd"]
        O4["tcp_socket → socket fd"]
        O5["tcp_acceptor → socket fd"]
        O5b["udp::socket → socket fd"]
        O6["ssl::context → SSL_CTX*"]
        O7["ssl::tcp::stream → SSL* + BIO* + NextLayer"]
        O8["io_context → native workers + timer heap"]
        O9["linux_native::io_uring_context → base::ring (non-movable)"]
        O10["bsd_native::kqueue_context → base::kqueue (non-movable)"]
    end

    subgraph VIEW["Non-Owning Views — destroy = nothing"]
        V1["base::submission_queue_entry → ring's SQE slot"]
        V2["base::completion_queue_entry → ring's CQE slot"]
        V3["base::event → external kevent"]
        V4["base::event_list_view → external kevent array"]
        V5["async_io::buffer_view → external bytes"]
        V6["async_io::descriptor_view → fd value"]
        V7["async_io::*_socket_view → fd value"]
        V8["mutable_buffer / const_buffer → external bytes"]
        V9["dynamic_string_buffer → external std::string"]
    end

    subgraph VAL["Value Types — copy = independent"]
        VL1["async_io::ip::address"]
        VL2["async_io::ip::endpoint"]
        VL3["bnio::ip::tcp"]
        VL4["base::params"]
    end
```

## Lifecycle Dependency Graph

Arrows mean "must outlive":

```mermaid
graph TB
    Ctx["io_context"] -->|"owns"| Workers["native workers"]
    Workers -->|"each owns"| UCtx["io_uring_context (Linux)"]
    UCtx -->|"owns"| Ring["base::ring"]
    Workers -->|"each owns"| KCtx["kqueue_context (BSD)"]
    KCtx -->|"owns"| KQ["base::kqueue"]

    OpOwner["operation owner<br/>(caller / combinator / coroutine frame / registry)"] -->|"must outlive"| Ops["all pending operations"]
    Ctx -->|"must outlive"| Ops

    Ring -->|"must outlive"| SQE["submission_queue_entry"]
    Ring -->|"must outlive (until cqe_seen)"| CQE["completion_queue_entry"]

    TCPSock["tcp::socket"] -->|"must outlive"| SView["stream_socket_view from view()"]
    TCPAcpt["tcp::acceptor"] -->|"must outlive"| LView["stream_socket_view from view()"]
    UDPSock["udp::socket"] -->|"must outlive"| DView["datagram_socket_view from view()"]

    UserBuf["caller-owned byte storage"] -->|"must outlive"| BufView["buffer_view"]
    UserBuf -->|"must outlive"| MBuf["mutable_buffer / const_buffer"]

    SSLCtx["ssl::context"] -->|"must outlive for copied callbacks (cert_cb)"| SSLStream["ssl::tcp::stream"]
    SSLStream -->|"owns"| Inner["tcp_socket (NextLayer)"]
```

## Rules

### Rule 1: `ring` must outlive all SQE and CQE wrappers

SQE and CQE objects contain raw pointers into the ring's internal queues. Once
the ring is destroyed, those pointers dangle.

```cpp
// WRONG — sqe dangles after ring is destroyed
bnio::base::submission_queue_entry get_sqe() {
    bnio::base::ring ring;
    ring.queue_init(8);
    return ring.get_sqe();   // points into ring; ring dies here
}

// RIGHT — ring outlives all SQE/CQE use
void ok() {
    bnio::base::ring ring;
    ring.queue_init(8);
    auto sqe = ring.get_sqe();
    // ... use sqe, submit, wait for cqe ...
}   // ring destroyed after all uses complete
```

### Rule 2: Buffers must outlive the async operation that uses them

`mutable_buffer`, `const_buffer`, and `buffer_view` hold raw pointers. The
pointed-to storage must remain valid until the I/O operation completes.
For `async_write()`, completion means the composed write-all operation has
finished every internal `async_write_some()` attempt. The buffer must therefore
outlive the full composed operation, not just the first native submission.

```cpp
// WRONG — stack buffer dies before operation completes
void bad(bnio::io_context& ctx, bnio::tcp_socket& sock) {
    auto scheduler = ctx.get_post_scheduler();
    std::string msg = "hello";
    auto sender = sock.async_write(scheduler, bnio::buffer(msg), 0);
    // msg goes out of scope; the write reads freed memory
}

// RIGHT — keep buffer alive until completion
void good(bnio::io_context& ctx, bnio::tcp_socket& sock) {
    auto scheduler = ctx.get_post_scheduler();
    auto msg = std::make_shared<std::string>("hello");
    auto sender = sock.async_write(scheduler, bnio::buffer(*msg), 0);
    // receiver captures msg via shared_ptr — alive until completion
}
```

### Rule 3: `io_context` and operation storage must both remain alive

Operations are borrowed by `io_context`: it stores operation addresses in
intrusive queues and in io_uring `user_data`, then calls `execute()` when work is
ready to complete. It does not own, move, or destroy operations. The operation's
external owner must keep the operation object alive until a terminal completion
has run, and `io_context` must also outlive all operations submitted on it.

`request_stop()` and `stop()` return without waiting for workers.
Even after every worker exits, another caller of `stop()` can still own a
batch of accepted operations. Before reusing storage during shutdown,
wait for the [join barrier](#shared-queue-delivery-after-stop) or ensure
that every worker and every caller draining the queues has finished.
Before destroying the context, also finish all external calls and retire
any signal handlers that can access it.

```cpp
// WRONG — ctx destroyed before operation completes
void bad() {
    bnio::io_context ctx;
    auto scheduler = ctx.get_post_scheduler();
    bnio::tcp_socket sock;
    sock.open(bnio::ip::tcp::v4());
    auto sender = sock.async_read(scheduler, some_buffer, 0);
    // ... connect, start ...
}   // ctx destroyed; operation in pending_io list dangles
```

### Rule 4: `view()` returns a non-owning reference — do not outlive the owner

`tcp_socket::view()`, `tcp_acceptor::view()`, and similar methods return
non-owning views holding the owner's fd value. The view is valid only as long
as the owner exists.

```cpp
// RIGHT — high-level stream API keeps the owner explicit
bnio::tcp_socket sock;                        // owner
sock.open(bnio::ip::tcp::v4());
auto stream_sender = sock.async_read(scheduler, buffer, 0);  // sock outlives it

// Also right — explicit low-level view, same lifetime
auto view = sock.view();                      // non-owning
auto low_sender = scheduler.async_read(view, buffer, 0);  // fine: sock still alive
```

### Rule 5: Read CQE fields before `cqe_seen()`, not after

`cqe_seen()` marks the CQE slot as consumed. The kernel may reuse that slot
immediately. Always read all needed fields first.

```cpp
bnio::base::completion_queue_entry cqe;
ring.wait_cqe(cqe);

int res = cqe.res();                // ✓ read first
uint64_t data = cqe.get_data64();   // ✓ read first
ring.cqe_seen(cqe);                 // ✓ mark seen last

// cqe.res() after cqe_seen() → undefined behavior
```

### Rule 6: `ssl::context` lifetime depends on how its callbacks are dispatched

`ssl::tcp::stream` keeps only a non-owning `ssl::context_view` internally,
even when it is constructed from (or switched to) an owning `ssl::context`.
The stream constructor and `ssl::tcp::stream::set_context()` take the owning
`ssl::context&` directly; the `context_view` overloads remain for callers
that already hold a non-owning handle. The view neither keeps the context
alive nor frees it. OpenSSL's `SSL_new` and `SSL_set_SSL_CTX` take their own
reference to the native `SSL_CTX`, and the constructor context's native
`SSL_CTX` also remains referenced as the connection's `session_ctx` until
`SSL_free`, so a live stream can outlive the bnio context without freeing the
native context.

The bnio owner matters for callbacks. `ssl::context` owns one heap closure
per installed channel in its inline callback slot:

- `set_alpn_callback()` — ALPN protocol selection;
- `set_servername_callback()` — SNI servername;
- `set_client_hello_callback()` — ClientHello inspection and retry;
- `set_cert_callback()` — per-connection certificate selection.

All four use the same binding and ownership rules: the callable and every
bound argument are decay-copied into the closure, `std::reference_wrapper`
arguments are stored as references and unwrapped on every call, a
default-constructed allocator is rebound to the closure (a named allocator may
be supplied as the first template argument), installing a new callback
replaces and destroys the previous closure with the strong exception
guarantee, and the native registration is updated before the old closure is
destroyed. Moving the context after installing a callback is safe: the native
registration and the heap closure do not move, and only the ownership slot
changes hands. Every user callable receives a freshly constructed
`context_view` and `stream_view`, never a bnio owner reference.

Callback dispatch and teardown fall into two categories:

- **Dynamically looked-up callbacks** — ALPN, servername, and client_hello.
  Their registrations live on the native `SSL_CTX` and are looked up through
  the connection's *current* `SSL_CTX` at invocation time. A stream may
  outlive the bnio context: destroying the context clears those native
  registrations and the callbacks are simply disabled. No per-connection copy
  keeps pointing at the closure.
- **Copied-argument callbacks** — currently only the certificate callback.
  OpenSSL copies `cert_cb` and `cert_cb_arg` from the `SSL_CTX` into every SSL
  object's own `CERT` at `SSL_new` and `SSL_set_SSL_CTX` time. The high-level
  `set_cert_callback()` still stores the raw heap closure pointer in
  `cert_cb_arg`, exactly like the other channels, so the owning
  `ssl::context` (and its closure) **must outlive every stream that may
  invoke the certificate callback**. Replacing or clearing the callback while
  a live stream may still invoke the previous generation is unsupported: the
  previous closure is destroyed on replacement. A context switch through
  `sni_out::set_context()` or `ssl::tcp::stream::set_context()` duplicates
  the target context's copied registration into the connection, so a target
  context with a certificate callback must outlive the stream as well.

  ex_data-based indirection does not solve the underlying C++ lifetime
  problem: freeing the indirection at context destruction still leaves the
  per-SSL copies dangling, and not freeing it is a leak. The owning API
  therefore chooses a strict contract instead. Users who need streams to
  outlive the context with a certificate callback must use the non-owning
  `context_view::native_handle()` / raw `set_cert_cb` surface and manage the
  callback and its argument lifetime themselves. The same rule will apply to
  future copied-argument callbacks (`msg`, `default_passwd`,
  `allow_early_data`, `async`, `record_padding`, CT validation, `security`,
  and ctx-level custom extensions); currently only `cert_cb` is implemented.
- Every trampoline is `noexcept` and catches everything, so no exception
  crosses the OpenSSL C boundary. ALPN reports
  `SSL_TLSEXT_ERR_ALERT_FATAL`; SNI reports it with `SSL_AD_INTERNAL_ERROR`
  recorded in the alert slot when one exists; client_hello reports
  `SSL_CLIENT_HELLO_ERROR` with `SSL_AD_INTERNAL_ERROR`; certificate
  selection returns `0` (abort the handshake).

Destroying the bnio context clears its native callback registrations and then
destroys the closures. For dynamically looked-up callbacks this also disables
them on streams that outlive the context: such a stream can still handshake
through its own native `SSL_CTX` reference, but no callback owned by the
destroyed context runs. It does not make a stream safe when a certificate
callback was copied into it; the owning API requires the context to outlive
those streams. Using the non-owning view and raw native setters moves that
lifetime management back to the caller.

`client_hello_result::retry` and `cert_result::retry` pause the handshake.
Resume them through the 3-argument
`async_handshake(scheduler, type, factory)` overload: the factory receives
only callback-driven pause codes (`client_hello_cb`, `x509_lookup`, `async`,
`async_job`, `retry_verify`) and returns a sender that performs the user's
asynchronous work. Transport progress (`want_read` and `want_write`) is
internal: the operation flushes pending output, performs the requested
transport step, and resumes the SSL attempt itself. The 2-argument overload
has no resume surface, so a callback-driven pause completes with
`std::errc::operation_not_supported`.

Pass the owning context directly to the constructor or `set_context()`, e.g.
`stream.set_context(ctx)`. The `context_view` overload is only for call sites
that already hold a non-owning handle.

```cpp
// WRONG for callbacks — ctx dies before the handshake. With only dynamically
// looked-up callbacks (ALPN/SNI/client_hello) the stream still handshakes but
// those callbacks are disabled. With a certificate callback installed this is
// a lifetime contract violation: the connection copied cert_cb_arg and may
// reach a destroyed closure.
bnio::ssl::tcp::stream<bnio::tcp_socket> make_stream() {
    bnio::ssl::context ctx;                    // local
    bnio::tcp_socket sock;
    sock.open(bnio::ip::tcp::v4());
    return bnio::ssl::tcp::stream(std::move(sock), ctx);
}   // ctx destroyed → callbacks cleared and closures freed

// RIGHT — ssl::context outlives ssl::tcp::stream (required with cert_cb)
bnio::ssl::context ctx;                        // outer scope
bnio::tcp_socket sock;
sock.open(bnio::ip::tcp::v4());
bnio::ssl::tcp::stream stream(std::move(sock), ctx); // ctx outlives stream
```

## Operation Lifecycle

Operations use **intrusive linked lists** and native completion identifiers
(io_uring `user_data` on Linux, kqueue `udata` on BSD) for queuing. This
imposes hard constraints:

- **Non-copyable, non-movable** — `operation_base` and all derived types
  disable copy and move. Moving would break the intrusive list pointers.
- **Externally owned** — operation storage is supplied by the caller or by a
  higher-level lifetime container such as a sender adaptor, operation registry,
  coroutine frame, session object, or heap allocation.
- **Borrowed by `io_context` after `start()`** — the run loop observes the
  operation pointer, fills result fields, and calls `execute()`. Completion does
  not destroy the operation object.

```cpp
auto sender = socket.async_read(scheduler, buffer, 0);
auto op = bexec::connect(std::move(sender), my_receiver);
bexec::start(op);
// op must remain alive until the receiver gets set_value/set_stopped.
```

Composite senders such as write-all operations own additional nested state:

- A durable state object tracks the original buffer, the bytes transferred,
  and the done flag (random-access state additionally tracks the current
  offset; streaming state relies on the kernel file position).
- A `repeat_until` operation owns the loop machinery and predicate.
- Each loop iteration constructs one child `async_write_some*` operation for the
  current buffer slice.

The parent operation must outlive all of these nested objects. This is why the
write-all operation stores the state beside the `repeat_until` operation rather
than on the stack inside `start()`.

```mermaid
graph TB
    UserOp["write_all_operation"] --> State["write_all_state<br/>buffer + transferred + done"]
    UserOp --> Repeat["bexec::repeat_until operation"]
    Repeat --> Child["current async_write_some operation"]
    Child --> Ctx["io_context / io_uring"]
    Ctx --> Child
    Child --> Repeat
    Repeat -->|"predicate sees done"| UserOp
    UserOp --> Receiver["downstream receiver"]
```

### `operation_base` Inheritance Chain

```
detail::native_operation_base                (intrusive node: next, result, flags, execute())
    = async_io::linux_native::io_uring_operation_base   (Linux)
    = async_io::bsd_native::kqueue_operation_base       (BSD)
    ├── detail::native_io_operation_base        (io_context::operation_base;
    │                                             inflight I/O list links + prepare/perform hooks)
    │     ├── detail::native_io_operation<Request,Receiver>  (read/write/accept/connect)
    │     └── detail::native_poll_operation<Receiver>        (descriptor polling)
    ├── detail::timer_operation_base            (timer completion posting)
    ├── detail::resolve_operation<Receiver>     (DNS resolution; submitted to the CPU queue)
    └── io_context::operation                   (CPU-queue work, e.g. posted schedulers)

Composite operations are not necessarily derived from `operation_base`
themselves. For example, the write-all sender owns a
`repeat_until` operation, and each repeat iteration owns a child
`native_io_operation` that is submitted to the native backend. SSL
read/write uses the same shape: it owns SSL state plus a
`repeat_until` loop whose children are transport read/write operations.
```

Both the Linux and BSD base classes disable copy and move because they are
intrusive list nodes. The `native_*` aliases in
`detail/posix/io_context/native_context.h` select the matching backend at build time,
so the shared `io_context` layer is written against a single platform-neutral
vocabulary.

## Move-Only and Non-Movable Types

The following types are **move-only** (copy deleted, move allowed) because they
own unique resources:

| Type | Resource Owned |
|------|---------------|
| `base::ring` | `io_uring` instance |
| `base::probe` | `io_uring_probe` |
| `base::kqueue` | kqueue fd |
| `tcp_socket` | socket file descriptor |
| `tcp_acceptor` | socket file descriptor |
| `ssl::context` | `SSL_CTX*` |
| `ssl::tcp::stream<NextLayer>` | `SSL*` + `BIO*` + `NextLayer` |

The following types are **non-movable** (both copy and move deleted) because
they own non-transferable runtime state:

| Type | Reason |
|------|--------|
| `io_context` | Owns native workers, timer heap, and mutexes. |
| `linux_native::io_uring_context` | Owns one ring, normalized options, and single-owner run-loop state. |
| `bsd_native::kqueue_context` | Owns one kqueue fd, normalized options, and single-owner run-loop state. |

```cpp
// These are all compile errors:
//   ring r2 = r1;           // copy deleted
//   tcp_socket s2 = s1;     // copy deleted
//   io_context c2 = c1;     // copy deleted
//   io_context c2 = std::move(c1);  // move deleted

// Move is allowed for move-only types:
bnio::tcp_socket a;
a.open(bnio::ip::tcp::v4());
bnio::tcp_socket b = std::move(a);  // ok; a is now closed
```

## Quick Checklist

Before writing bnio code, verify:

- [ ] `ring` / `io_context` outlives all submitted operations.
- [ ] Operation storage outlives each operation's terminal completion.
- [ ] Every buffer outlives the I/O operation that uses it.
- [ ] All CQE fields are read **before** `cqe_seen()`.
- [ ] All SQE fields are set **before** `ring::submit()`.
- [ ] `ssl::context` outlives every stream that may invoke a copied-argument
      callback (currently `set_cert_callback()`), and that callback is not
      replaced or cleared while such a stream is alive. A context switch to
      such a context also requires that context to outlive the stream.
- [ ] For dynamically looked-up callbacks (ALPN, SNI servername,
      client_hello), a stream may safely outlive the context: the SSL object
      keeps the native `SSL_CTX` alive, and destroying the context clears the
      registrations, which disables those callbacks.
- [ ] Views from `view()` do not outlive their owner.
- [ ] Move-only types are moved, not copied.
- [ ] Signal handlers call `io_context::request_stop()` only; `stop()` is
      not async-signal-safe.

## Concurrent Shutdown: Submit-Path Locking

Concurrent shutdown — an external thread submitting while another thread
stops or destroys the context — is handled by the two-phase stop and one
lock shared by submission and the Phase-2 shutdown publication.

### The submit lock

`global_state_.submit_lock` (a `std::mutex`) serializes the state-involving
parts of every submission with the Phase-2 stop publication and destruction:

- `publish_cpu()` and `publish_io()` (their shared-queue path, taken whenever
  the caller is not a worker of this context) run
  **lock → check `life_state == none` → enqueue → wake** inside the
  critical section. The critical section contains only state-involving work;
  the caller executes the operation afterwards. Only `none` accepts;
  `aborting` and `stopping` reject and the caller completes inline. A
  Phase-1 `request_stop()` alone does not reject publications.
- `complete_stop()` (the Phase-2 CAS winner) aborts pending timer waits
  first, then publishes `stopping` under the same lock. `~io_context()`
  publishes the terminal `stopping` state and closes the wake channel under
  the same lock.
- Runtime wakeups — publish paths, timer paths, native
  `notify_one_waiter()` — are bound to the submit lock, so a close can never
  race one. The stop broadcast runs outside `submit_lock`: `request_stop()`
  writes the shared wake channel lock-free, and `complete_stop()` delegates
  its broadcast to the backend `wake_all_sleeping()`, also outside
  `submit_lock`; under Rule 3 neither may race destruction. On kqueue the
  shared stop write is lock-free and the per-worker stop writes take only
  the suspend-list lock; on io_uring the single shared eventfd write is
  lock-free. Linux workers also take `submit_lock` to check the terminal
  state and drain the shared eventfd. No shared read can consume the
  final wake. The per-worker eventfd drain is independent.

`publish_cpu` / `publish_io` **assume the publish happens against a running
(non-stopped) context**; the in-lock check makes that assumption explicit
and atomic with the enqueue. When the context is already stopping they do
not enqueue (the queue may no longer be drained) and return `false`; the
caller then completes the operation inline, and the final channel of that
inline completion is decided by the operation's observation-point
arbitration (see "Stop-channel arbitration" below): a cancelled receiver
stop token delivers `set_stopped`, while a publish rejected by context stop
with no token race delivers `set_value(operation_canceled)`. This
closes both previously-documented shutdown races:

Only the shared-queue path can return `false`. A caller that is itself a
worker of this context publishes to its own local queue without the lock and
without the shutdown check, and always reports success: the publisher is the
thread that drains that queue, and native `finish()` keeps consuming and
aborting I/O until both queues stay empty, so such an operation is still
delivered — through the stop channel as `set_value(operation_canceled)`
when no stop token races, not stranded — even while the context is
stopping.

- an operation submitted after the last worker's final drain completes
  inline instead of stranding in a queue no worker ever drains again;
- an in-flight submission cannot touch the shared queue or the wake channel
  after the destructor begins tearing the context down.

Stopping has two phases:

- **Phase 1 — `request_stop()`.** Lock-free and the only context operation
  valid in an async signal handler. It stores `stop_requested = 1` and
  writes the shared wake channel as a stop hint: on kqueue that write is not
  a reliable broadcast, because the first worker to drain the pipe can drop
  another sleeper's pending `EV_CLEAR` event. One woken worker is enough —
  it elects Phase 2. It does not abort timers, publish `stopping`, drain, or
  wait, and it is idempotent.
- **Phase 2 — `complete_stop()`** (internal, idempotent). One caller is
  elected by a CAS on `life_state` through `stop_transition::none` (0) →
  `stop_transition::aborting` (1) → `stop_transition::stopping` (2). The
  winner aborts pending timer waits, publishes `stopping` under
  `submit_lock`, calls `notify_all`, and calls the backend
  `wake_all_sleeping()`. Linux leaves a single shared eventfd write
  readable even if SQPOLL installs a worker's poll after the write.
  The kqueue backend writes a shared hint and then each suspended worker's own
  channel (outside `submit_lock`, under only the suspend-list lock). A loser
  waits until `stopping` is visible. `life_state` remains a
  `std::atomic<int>` whose values are the three
  `bnio::async_io::stop_transition` enumerators: `none` (no stop transition
  has started; work is accepted), `aborting`, and `stopping`.

`stop()` requests Phase 1. When it sees no worker under the lifecycle lock,
it also runs Phase 2 and drains the shared queues inline. Otherwise it returns
without waiting for workers to leave. Only `request_stop()` is signal-safe.

The context is single-shot. A stop request immediately sets `is_stopped()`
and prevents entry into a new native run loop. Calls that already entered the
loop return success on normal shutdown. For the handoff when entry races
shutdown, see [shared-queue delivery](#shared-queue-delivery-after-stop).

### Timer abort ordering

The Phase-2 winner (`complete_stop()`) calls `abort_pending_timer_waits()`
**before** publishing `life_state = stopping` under `submit_lock`. This
guarantees that when any worker observes `stopping` and enters its final
`finish()` drain, the aborted timer operations are already staged on
`timers_.ready`. Without this ordering a worker that is actively spinning
(not sleeping in a syscall) could observe `stopping`, drain the still-empty
`timers_.ready` in `finish()`, and exit before the abort moves the
operations — permanently stranding them with no worker left to drain.
Phase 1 (`request_stop()`) deliberately does not touch timers: the abort
belongs to the single elected Phase-2 transition.

### Abnormal close delivers every completion

`queue_exit()` no longer discards pending work on either platform. It marks
the context finishing and delivers a terminal completion for every operation
that was published. On Linux, `io_uring_context::queue_exit()` first drains
the completions the kernel has already posted, then closes the ring, and only
then aborts and delivers the remaining inflight and shared-queued I/O with
`-ECANCELED`; with no stop token racing, each aborted completion is delivered
as `set_value(operation_canceled)`. Closing the ring first guarantees that the
kernel no longer accesses user buffers when a receiver runs. The cost is that
a completion not yet posted at that point is reported as
`operation_canceled` rather than as its real result. On BSD,
`kqueue_context::queue_exit()` (`src/async_io/bsd/kqueue_context.cpp`) keeps
the original order — guarded by a not-already-finished precondition, it marks
finishing, aborts inflight I/O, drains local CPU tasks, and consumes I/O tasks
(re-aborting after each batch) until both queues stay empty, all before the
kqueue is released. Within the `queue_exit()` / `finish()` scope, therefore, a
forced or abnormal close reaches a terminal receiver call for every operation
that was published to the context — nothing is silently dropped, even when
`run()` never drained the queues. The same delivery guarantee covers fatal
run-loop errors, which route through the `finish_drain` phase (drain → abort →
deliver) instead of exiting the loop directly.

Both `queue_exit()` implementations complete a pending Phase 2 first, so an
unclean teardown aborts timer waits before its delivery pass. The reordered
Linux path relies on closing the ring to retire inflight requests. bnio
submits poll-armed socket and pipe requests without `IOSQE_ASYNC`, for which
cancellation on ring teardown is synchronous; io-wq-backed work is not used
and would need its own guarantee. The normal stop path likewise completes
Phase 2 before draining: each worker drives `complete_stop()` from
`should_finish()`, `finish()`, `queue_exit()`, or `consume_io_tasks()`.
`finish()` then drains ready CQEs, aborts the remaining inflight I/O while
the ring is still open, and the ring is closed when the native context is
destroyed.

Two boundaries keep that statement scoped. First, it covers the teardown
paths above, not `~io_context()` itself: the destructor publishes the
terminal state and closes the wake channel without delivering any pending
completion — outstanding operations are dropped, which is the caller's
responsibility under Rule 3 (`io_context` and operation storage must both
remain alive until terminal completion). Second, the normal stop path
delivers through the exiting workers — each completes Phase 2 before its
final drain — or through the no-worker `stop()` fallback, which completes
Phase 2 and drains inline; `join()` is the barrier that waits for both the
workers and the drain.

### Shared-queue delivery after stop

The [lifecycle implementation](../../src/posix/io_context.cpp) tracks two
ways a thread can own unfinished work. An empty queue alone proves little.
A thread can take a whole batch, enter its first callback and still owe all
the remaining completions.

| Owner | How `join()` accounts for it |
|---|---|
| A call to `run()` admitted before the barrier closes | Its worker slot covers the entry checks, native loop, native teardown and any drain before slot release. |
| A `stop()` or `join()` caller draining with no workers | It increments `shutdown_.drains` before unlocking and decrements it after the last callback returns. |
| The last worker exiting during shutdown | Under the same mutex it drops the last slot and registers a fallback drain. A joiner cannot observe a gap between the two. |

The lifecycle mutex protects these transitions and `shutdown_.sealed`.
Queue consumers release it before Phase 2, native teardown or user callbacks.
A receiver can therefore call `stop()` again. Starting `join()` inside a
worker or drain callback would wait for that same callback to finish.

#### Entry and exit

Until the barrier seals entry, `run()` acquires a slot before checking for
stop. If a stop request arrived before entry or during a successful native
open, the caller drains shared work and returns `operation_canceled`.
A failed open returns `not_enough_memory` under the existing error mapping.
If shutdown raced the failure, the last worker's handoff still covers the
queued work. Without a stop request, a later `run()` can retry the open.

A joiner drives Phase 2, waits for zero worker slots and takes a turn
draining. It drops its own drain count **before** waiting for the other
drainers, so two joiners can finish together. Since a late `run()` can
still acquire a slot during a drain, the final condition checks both counts
again. The joiner seals entry under that same lock when both are zero.
Later runs return `operation_canceled` without taking a slot or draining.

The barrier covers callbacks for accepted work. The application still owns
the calling threads, other join receivers and external operations rejected
and completed inline. Finish those calls before destroying the context.

#### Queue ownership and delivery

Phase 2 closes admission before a fallback drain starts. A shared publisher
checks for `none` and enqueues under `submit_lock`. The final `stopping`
store under that lock waits for publishers that already passed the check.
Timer admission uses `timers_.mutex` and the same phase check. A worker
retains responsibility for its own local queues until native teardown.

Multiple workers and fallback drainers can make progress concurrently.
Each pass takes batches from three sources and repeats until all are empty.

- The shared CPU head is exchanged with null. The owner unlinks each
  operation before `execute()`, since a callback can destroy its storage.
- The shared I/O head is also exchanged with null. The owner marks each
  request stopped and calls its normal completion logic without submitting
  an SQE or a kevent.
- The owner detaches `timers_.ready` under `timers_.mutex` and delivers it
  after unlocking. Phase 2 cancels pending waits. Already staged waits keep
  their selected value, cancellation or token stop.

A queue pop determines which thread owns each callback. The two counts
determine when all of those callbacks have returned.

#### Why the destructor does not drain

`~io_context()` publishes the terminal state and closes the wake channel
without delivering completions. That remains a Rule 3 obligation: the
caller must keep the context and operation storage alive until terminal
completion. `stop()`'s no-worker fallback and `join()` are the APIs that
guarantee it; `request_stop()` alone does not.

### Stop-channel arbitration

The unified stop contract decouples the internal stopped marker from the
final receiver signal. `complete_submit_stopped()` — the pure virtual every
abort path calls
(`include/bnio/async_io/linux/io_uring_context_base/operation_base.h:240`,
`include/bnio/async_io/bsd/kqueue_context_base/operation_base.h:266`) —
only tags the completion as stopped; the abort machinery itself
(`abort_inflight_io()`, `drain_io_list_complete_stopped()`, publish
rejection) is unchanged. Arbitration lives at a single point, each
operation's `execute()`: the `stopped` branch queries the receiver's stop
token — a cancelled token wins and delivers `set_stopped()`, otherwise the
abort delivers `set_value(operation_canceled)` with the operation's payload
(e.g. zero bytes transferred). The `value` / `value_with_ec` branches never
query the token: real results and kernel `ECANCELED` are delivered
untouched. See the io_uring I/O operation
(`include/bnio/detail/linux/io_context_native_io/common.h:204`) and its
kqueue mirrors (`include/bnio/detail/bsd/io_context_native_io/common.h:131`
and `:288`). `start()` applies the same rule proactively: its token
pre-check no longer produces `value(operation_canceled)` directly but tags
the completion stopped and routes through the same arbitration
(`include/bnio/detail/linux/io_context_native_io/common.h:157`).

`schedule_sender::complete()` arbitrates in the order token →
`context_->is_stopped()` → `value({})`
(`include/bnio/detail/posix/io_context/class.h:176`), which makes both
"queued CPU work that never ran delivers `value(operation_canceled)`" and
"the token wins the race" hold at the single delivery point.

The [POSIX DNS operation](../../include/bnio/detail/posix/io_context/resolve.h)
remembers cancellation seen at startup and checks the token again if needed
at execution. The CPU queue publishes the startup observation to whoever
takes the operation. A worker, a stop drain and a rejected publisher all
use the same completion order. Observed cancellation delivers `set_stopped()`.
Otherwise a stopped context yields `set_value(operation_canceled, 0)`.
Once started, the resolver runs synchronously and its result stands. The caller keeps the
output storage alive until completion. The native `async_io` DNS senders
sample the token only at startup.

Two teardown rules complete the picture. Both native consume loops drive
the shared Phase 2 first when they observe a Phase-1 request, then gate on
`stop_requested() || closing_requested()` up front:
`io_uring_context::consume_io_tasks()`
(`src/async_io/linux/io_uring_context_io_tasks.cpp:38`) and
`kqueue_context::consume_io_tasks()`
(`src/async_io/bsd/kqueue_context_io_tasks.cpp:35`) route every I/O
operation consumed in that state straight through the stop channel
(`drain_io_list_complete_stopped()`) instead of preparing it. On io_uring
a submit failure on a dying ring (e.g. `EBADFD`) must not surface as a
generic error where the contract requires the cancellation channel; on
kqueue an `EV_ADD` during teardown would arm a new event filter and let
an operation published while `finish()` drains its queues run for real —
both platforms now refuse new I/O past the stop observation, which also
implements the not-yet-executed queued-work rule of the stop contract
uniformly. `kqueue_context::queue_exit()` keeps its alignment with the
io_uring abort-and-deliver pattern (see "Abnormal close delivers every
completion"): the guard drains the queues through the stop channel on the
first pass, and the surrounding `while (consume_io_tasks())` loop still
guarantees every operation published from an abort completion reaches a
terminal receiver call. Timer aborts do not arbitrate at all:
`abort_pending_timer_waits()` stages `timer_completion_kind::canceled` on
the Phase-2 CAS winner (`complete_stop()`), the kind is fixed at staging
time, and `execute()` maps it directly to `set_value(operation_canceled)`
(`include/bnio/detail/posix/io_context/class.h:800`,
`include/bnio/detail/posix/io_context/timer_wait.h:40`; see
[`timer.md`](timer.md)).

One deliberate layering difference remains: the async_io-layer post
operations (`kqueue_post_operation` / `io_uring_post_operation`) keep
delivering `set_value({})` when a posted task is never executed because
the context stopped — the async_io layer does not observe io_context
lifecycle state, so a queued-but-unexecuted post is not reported as
`operation_canceled`.

### Why both consume loops refuse new I/O past the stop observation

Both native `consume_io_tasks()` implementations open with the same
guard (`stop_requested() || closing_requested()`) and route everything
they pop from the worker-local and shared I/O queues through
`drain_io_list_complete_stopped()` — marked stopped and pushed to the
CPU queue, never prepared.  Three properties justify making the two
platforms symmetric here instead of leaving kqueue on its historical
"register anyway, abort later" path:

1. **Liveness.**  The `finish()` drain loop and its nested-publish drain
   break only when `run_cpu_batch()` *and* `consume_io_tasks()` both report
   no work.  A
   receiver that unconditionally republishes an immediately-ready I/O
   operation (a poll on a permanently readable descriptor, a self-pipe
   read) after every completion feeds the loop forever if the consume
   pass really registers the operation: `EV_ADD` succeeds against the
   still-open kqueue fd, the level-triggered filter fires at once, the
   completion runs the receiver, and the receiver republishes —
   `finish()` never returns, and a `join()` barrier would wait forever
   for `running_workers` to drop (`stop()` itself no longer waits).
   With the guard, the same
   republish is consumed and cancelled instead: the receiver observes
   the stop channel (`set_value(operation_canceled)` for a token-less
   receiver, `set_stopped()` for a cancelled one), the chain ends, and
   the next pass finds both sources empty.  The convergence argument is
   the same one the nested-publish drain already makes —
   the guard changes the *delivery channel* of republished work, not
   the loop's drain-until-empty shape.

2. **One queued-work rule.**  The stop contract guarantees that work
   published before Phase 2 made the stopping state visible completes, and
   work that never ran reports `operation_canceled`.  With kqueue
   registering during teardown, which side of that rule an operation
   landed on depended on a scheduling race between the worker's consume
   pass and the stop publication; both platforms now decide by state
   alone.

3. **One error surface.**  A submit or registration failure during
   teardown (`EBADFD` on a dying ring, `EIO` from `EV_RECEIPT`) would
   report a generic errno where the contract requires the cancellation
   channel.  Refusing to prepare anything past the stop observation
   removes the failure mode instead of mapping its errors.

**State coverage.**  `stop_requested()` reads the native context's own
state and holds for `finishing` (set by the native `stop()`, and by
`queue_exit()` before its delivery pass) and `finished`.
`closing_requested()` reads the shared `life_state` and holds only once
Phase 2 publishes `stop_transition::stopping` (value 2), and once
`~io_context()` publishes the terminal state. A Phase-1
`io_context::request_stop()` alone does not trip it. The native consume
loops call the shared Phase-2 hook before testing the guard, so a worker
that observes only the request completes the transition and then sees
`stopping`; a native-only stop (no shared state, standalone context)
trips it through `stop_requested()`.

**Interaction with `queue_exit()`.**  `queue_exit()` stores
`finishing`, runs `abort_inflight_io()`, drains the CPU queue, and then
loops `while (consume_io_tasks()) { abort_inflight_io();
drain_local_cpu_tasks(); }` to close the nested-publish window: a
receiver completed by an abort may publish follow-up I/O, and that
follow-up must itself reach a terminal call.  The guard slots into this
loop without changing its guarantee: the first consume pass pops
everything queued and delivers it stopped, `drain_local_cpu_tasks()`
runs those completions, and any follow-up published from them is
consumed by the next pass — the loop exits only when a full pass finds
nothing, exactly as before.  What changes is the channel: follow-up
work that previously would have been registered against the closing
kqueue (and could itself complete with a real result, or die on an
`EV_RECEIPT` error) is now uniformly cancelled.  Every published
operation still reaches exactly one terminal receiver call, so the
no-lost-work contract documented in "Abnormal close delivers every
completion" holds; the
`finish_no_new_io_after_stop` regression
(`tests/integration/io_context/lifecycle/`) pins both the liveness
bound and the per-operation terminal-call accounting.

**Boundary — eager completion is best-effort.**  The guard governs the
I/O queues — operations are aborted *before* any syscall or registration
is attempted for them.  An operation whose request completes immediately
inside `start()` (a non-blocking read that finds data, eager mode) is a
CPU-queue citizen by construction and never passes through
`consume_io_tasks()`; like io_uring in the same configuration, bnio does
not intercept that path during teardown.  This is deliberate: the eager
probe is a plain syscall that never reaches the submission path, so it
neither registers kernel state that teardown would have to unwind nor
touches descriptor lifetime — resource release stays exactly where it
was without the probe.  Teardown is therefore **best-effort** for this
class of work: whatever the probe already did is real and is delivered
as-is, and no attempt is made to un-do it.  Checking whether a stop has
been requested — and keeping every object the operation touches alive —
remains the receiver's own responsibility.  A receiver that keeps
restarting eager-completing work past a stop-channel completion violates
the stop contract on both platforms alike; the poll-based regression
above deliberately avoids that path so the guard's contract stays the
pinned one.

### A failed native enter is reported through run()'s result

The native constructor opens the queue. If it leaves the queue closed,
`run_native_loop()` returns `not_enough_memory` regardless of the opening
error. A successful open can still be followed by a Linux entry failure
when enabling the ring or submitting a wake poll. In that case the worker
records the negative result in `enter_run_error_`, calls `finish()` and
returns the corresponding generic-category error. The field belongs to
the native worker, while shared queues can still have other consumers.

### Native context single-owner guarantee

`io_uring_context` and `kqueue_context` are **single-owner, non-reentrant**
by design.  Each call to `io_context::run()` creates a fresh native context
instance; no two threads ever share the same native context in production
use.  Concurrent calls to `run()` on the same native context object are
**undefined behavior**.  The `run_state_.run_active` CAS in `enter_run()` exists to
make races easier to detect under debug assertions, not to make concurrent
calls correct.  Callers that bypass `io_context` and use the native
contexts directly must ensure at most one thread calls `run()` at a time.
Calling `run()` again after the single run loop has reached finished is
likewise not supported; a caller that races a completed run loop past its
lifetime is outside the contract.

### Performance overhead

Measured on macOS (Apple Silicon, 18 logical cores, kqueue) with the
internal schedule-throughput harness (report in `.artifacts/lock-bench/`):
1M empty `schedule()` tasks per run, 5 runs per cell, 1–128 concurrent
submitters, 1–2 workers, pre-allocated operation pools (no hot-path
allocation). Regression vs. the lock-free baseline (negative = faster):

| scheme | 1–8 submitters | 18 | 36–128 |
|--------|---------------:|---:|-------:|
| `std::mutex` (merged) | −1.2% | −1.0% | −2.2% |
| spin lock (rejected) | −63.5% | −14.7% | −6.3% |
| `std::shared_mutex` (rejected) | +42.0% | +60.5% | +97.5% |

`std::mutex` is throughput-neutral (≈ −6% … +5% per cell) and stable at
every concurrency level: serializing the tiny critical section removes the
cross-thread CAS contention on the shared queue head that the lock-free
path suffers from. The spin lock is dramatically faster at low contention
(1.5–2.5×) but unstable under oversubscription — a preempted holder stalls
every waiter, and the two measurement matrices disagreed by 20–40 points.
The rw lock collapses above ~18 submitters (its shared-mode reader count is
a single contended cacheline). The `std::mutex` scheme is the merged one.
