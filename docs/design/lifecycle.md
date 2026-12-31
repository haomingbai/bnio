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
        O5c["local::stream_socket / stream_acceptor / datagram_socket → AF_UNIX fd"]
        O6["ssl::context → SSL_CTX*"]
        O7["ssl::stream → SSL* + BIO* + NextLayer"]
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

    SSLCtx["ssl::context"] -->|"must outlive for copied callbacks (cert_cb)"| SSLStream["ssl::stream"]
    SSLStream -->|"owns by value"| Inner["NextLayer (socket, custom stream or ssl::stream)"]
    SSLStream -->|"must outlive"| TLSOps["operations borrowing this stream"]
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
non-owning views holding the owner's fd value. Keep the descriptor open
and bound to the same resource while a view is in use. The Layer 3 socket
helpers close a replaced descriptor during `assign()`. On failure to set
`O_NONBLOCK`, they leave the owner closed and preserve the setup error for
the accept sender. The Layer 1 flag operation never takes ownership.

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

`ssl::stream` borrows an `ssl::context_view` during construction and
`set_context()`. Both also accept `ssl::context&` or
`ssl::base::context_base&` directly. The stream keeps the resulting
`SSL*` in a `stream_view` and releases it on destruction. It does not keep
the C++ context alive. OpenSSL's `SSL_new` and `SSL_set_SSL_CTX` take their own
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
  `sni_out::set_context()` or `ssl::stream::set_context()` duplicates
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
bnio::ssl::stream<> make_stream() {
    bnio::ssl::context ctx;                    // local
    bnio::tcp_socket sock;
    sock.open(bnio::ip::tcp::v4());
    return bnio::ssl::stream(std::move(sock), ctx);
}   // ctx destroyed → callbacks cleared and closures freed

// RIGHT — ssl::context outlives ssl::stream (required with cert_cb)
bnio::ssl::context ctx;                        // outer scope
bnio::tcp_socket sock;
sock.open(bnio::ip::tcp::v4());
bnio::ssl::stream stream(std::move(sock), ctx); // ctx outlives stream
```

### Rule 7: Keep every layer alive and stationary during TLS operations

`ssl::stream<NextLayer>` stores its next layer by value. Its senders borrow
the stream, and child operations can borrow windows in its BIOs. Finish
those operations before moving or destroying the stream. The references
returned by `next_layer()` and `lowest_layer()` belong to the owning stack.

For `ssl::stream<ssl::stream<Socket>>`, each layer has its own SSL object,
BIOs and callback lifetime requirements. Handshake the socket-facing stream
first via `next_layer()`, then handshake the application-facing stream.
Shut down in reverse order so each layer can exchange its close notification
over a working transport. Releasing an SSL object does not run this protocol.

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
  and the done flag. Positioned requests add the total to the starting
  offset. Streaming requests rely on the kernel file position.
- A `bnio::detail::manual_lifetime` slot owns the currently active child
  `async_write_some*` / `async_read_some*` operation.
- Each step constructs one child operation for the current buffer slice, and
  `child_receiver` either starts the next step or completes the parent.

The parent operation stores the state beside the active child slot.
The state outlives every child, including children started after `start()`
returns. `finish_step` accounts for the child's valid byte count before
`transfer_traits` normalizes any error. The policy sees the cumulative count
and owns no child state.

```mermaid
graph TB
    UserOp["transfer_operation"] --> State["transfer_state<br/>buffer + transferred + done"]
    UserOp --> Child["manual_lifetime<br/>current async_write_some operation"]
    Child --> Ctx["io_context / native backend"]
    Ctx --> Child
    Child -->|"finish_step() sees done"| UserOp
    UserOp --> Receiver["downstream receiver"]
```

### `operation_base` Inheritance Chain

```
detail::native_operation_base                (intrusive node: next, result, flags, execute())
    = async_io::linux_native::io_uring_operation_base   (Linux)
    = async_io::bsd_native::kqueue_operation_base       (BSD)
    ├── detail::native_io_operation_base        (io_context::operation_base)
    │     └── detail::native_request_operation<Request>  (platform alias)
    │           ├── detail::native_io_operation<Kind, Request, Receiver>
    │           └── async_io::detail::receiver_operation<...>  (Linux raw requests)
    │                 └── async_io::linux_native::io_uring_raw_request_operation<Request, Receiver, AbortResult>
    ├── detail::timer_operation_base
    ├── detail::resolve_operation<Kind, Receiver>
    └── io_context::schedule_sender<Kind>::operation<Receiver>
```

Both native base classes disable copy and move because the queues link
the operations by address. The [native aliases](../../include/bnio/detail/posix/io_context/native_context.h)
select the backend at build time. The request base is
`async_io::linux_native::io_uring_request_operation<Request>` on Linux or
`async_io::bsd_native::kqueue_request_operation<Request>` on BSD.

The connected operation stores its request by value. Send-to and connect
copy the destination address. The descriptor, data buffers and receive-from
output endpoint remain borrowed through completion. Linux binds the pointers
in a datagram `msghdr` during SQE preparation at the operation's final address.
BSD retains the same request across readiness notifications. In both cases a
receiver may destroy the operation as soon as it receives a terminal signal.

The Linux raw accept operation borrows an optional IP endpoint. It owns
the native address buffer and resets its capacity before each retry. The
receive-from request owns the message, vector and peer address. Both decode
the peer before calling the receiver. An error or abort leaves the caller's
endpoint untouched. An undecodable peer on a successful CQE resets the
endpoint and preserves the raw result. The [typed receive-from path](architecture/async-io-layer.md#raw-linux-socket-and-file-operations)
reports a decoding error and zero bytes.

Composite operations can own child operations. For example, the write-all
sender (`transfer_operation`) stores the active `native_io_operation` in a
`bnio::detail::manual_lifetime<T>` slot and loops directly through its
`child_receiver` (while `transfer_loop()` keeps the `repeat_until` helper for
tests). The TLS handshake driver uses
`bnio::detail::manual_variant<Ts...>` for the active transport read, write
or completion post. TLS `async_read` / `async_read_some` and `async_write` /
`async_write_some` store separate `rx_child_` and `tx_child_`
`bnio::detail::manual_lifetime<T>` slots and coordinate through the stream's
[atomic event-word `stream_coordinator`](ssl-duplex.md), allowing at most one
read and at most one write or shutdown concurrently without overlapping BIO
access. `shutdown_operation` also joins the coordinator's write slot and runs
its `post_child_` after releasing coordination ownership. Handshake retry uses
a separate `bnio::detail::manual_lifetime<T>` for its factory's single child
type.

Both [storage utilities](../../include/bnio/common/manual_storage.h) destroy
the old child before invoking the next factory. They construct the result
directly in aligned storage and mark it active only after construction
succeeds. If the factory throws, the slot stays empty. Reset clears the
active marker before invoking the destructor, so a reentrant reset is safe.
The driver serializes replacement. No storage access is safe after a terminal
receiver destroys the parent.

Handshake has at most one outstanding child and drives its state or next action
in one atomic slot. A child publishes its action with an exchange. If the
driver was idle, that child takes over. Otherwise the active driver picks up
the action after the current `start()` returns. This bounds the stack even when
an inline transport accepts one byte per write. A short write advances the BIO
and queues the next flush. A hard SSL error stays staged until its alert has
drained, unless a transport failure takes precedence.

Read, write, and shutdown operations share the per-stream
`stream_coordinator`, whose single atomic event word guarantees that at most
one thread executes `SSL*` or BIO calls at a time and that at most one
transport read and one transport write are in flight. See
[ssl-duplex.md](ssl-duplex.md) for the memory-ordering proof and lifetime
invariants.

The driver releases ownership only if the slot still says running. A failed compare-exchange acquires
the published action and a successful release is the driver's final
access to the operation. The terminal post can invoke a receiver that
immediately destroys the operation, including on another thread.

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
| `udp::socket` | UDP socket file descriptor |
| `local::stream_socket`, `local::stream_acceptor`, `local::datagram_socket` | AF_UNIX socket file descriptor |
| `ssl::context` | `SSL_CTX*` |
| `ssl::stream<NextLayer>` | `SSL*`, transport BIOs and `NextLayer` |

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

A thread can submit work while another thread requests stop. As required
by [Rule 3](#rule-3-io_context-and-operation-storage-must-both-remain-alive),
the context must stay alive through both calls. The submit lock orders
shared publication and shutdown. It cannot extend the context lifetime.

### The submit lock

External callers and the defer scheduler publish CPU tasks and I/O under
`global_state_.submit_lock`. They check that `life_state` is `none`, enqueue
and then check whether to wake a worker. Phase 1 leaves admission open.
If the check observes `aborting` or `stopping`, the caller releases the lock
and completes the rejected operation inline according to the
[stop-channel rules](#stop-channel-arbitration).

After enqueueing, the publisher can no longer rely on the operation's
storage. A worker may take the batch and finish the operation before
publication returns. The publishing thread releases the lock before
invoking a receiver itself.

The Phase-2 winner stages timer cancellations under the timer mutex. It
then acquires `submit_lock` to publish `stopping`, which waits for shared
publishers that passed the admission check. A worker publishing to its
own queues skips this lock and the admission check. That worker remains
responsible for the local batch through its final drain.

On Linux the lock also orders shared eventfd reads before the terminal
wake. Workers leave the shared counter readable once they observe
`stopping`. The [wake protocol](architecture/worker-scheduling.md#51-stop-broadcast-wake_all_sleeping)
covers delayed SQPOLL registration and the separate kqueue broadcast.
The destructor closes the shared wake channel under `submit_lock` after
callers have finished using the context.

### Stop phases

1. **`request_stop()`** sets `stop_requested = 1` and writes a shared wake
   hint. It is lock-free, idempotent and safe in an async signal handler.
   It leaves timers and queues alone. Waking one worker is enough for that
   worker to initiate Phase 2.
2. **`complete_stop()`** elects a single caller by changing `life_state`
   from `none` to `aborting` with a compare-and-exchange. This caller aborts
   pending timer waits, stores `stopping` under `submit_lock`, then notifies
   other callers and broadcasts to sleeping workers outside the lock.
   Other callers wait until `stopping` is visible. Linux leaves a shared
   eventfd write readable for late polls. Kqueue writes a shared hint and
   then each sleeping worker's own channel under the suspend-list lock.

`stop()` requests Phase 1. Under the lifecycle lock it checks for workers
and a sealed join barrier. If there are no workers and entry is still open,
it registers a drain, releases the lock and drains inline after Phase 2.
Otherwise it returns without waiting for workers to leave. Only
`request_stop()` is signal-safe.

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

### Native shared state lifetime

`io_uring_context` and `kqueue_context` borrow the state passed to
`set_global_state()`. Keep the state alive until every bound native
context has been destroyed. The destructor calls `queue_exit()` and
checks the group for a pending stop, even after `run()` or an earlier
`queue_exit()` returned. Closing the native queue preserves the binding.

Linux permits opening a ring before binding a worker group. During this
interval, `queue_exit()` and destruction release the ring without draining
queues. An early `stop()` marks it finishing without sending a wake. Bind
the group before publishing work or entering `run()`, even after an early
stop.

To release the state while a native object still exists, wait until
`run()` and other calls on that object have returned. With the state
still alive, call `queue_exit()` and then `set_global_state(nullptr)`.
Repeat for each remaining bound object before releasing the state.

The high-level `io_context` owns its shared state and destroys each
native worker before releasing its worker slot. Its callers do not
need to unbind workers.

### Abnormal close delivers every completion

`queue_exit()` no longer discards pending work on either platform. It marks
the context finishing and delivers a terminal completion for every operation
that was published. On Linux, explicit teardown, shared shutdown and fatal exits
use the same `finish()` path. The worker marks itself finishing and collects
ready completions. For outstanding requests it attempts kernel cancellation,
collects the corresponding CQEs and closes the ring before delivering
cancellation callbacks. An operation that finished concurrently keeps its
actual result. An operation that never obtained an SQE needs no kernel
cancellation. A request that is already running may delay shutdown.

The [cancellation collector](architecture/async-io-layer.md#error-routing-and-delivery-guarantees)
keeps the original operation linked until it observes its CQE or closes the
ring. An acknowledgement for a cancel SQE alone cannot release the target.
Only the retiring worker changes the inflight list. It stages terminal
callbacks locally while the ring may still refer to the operation.

On BSD,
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
unclean teardown aborts timer waits before its delivery pass. A graceful native
`io_uring_context::stop()` waits for submitted requests to finish.
A shared stop can force the close described above. A fatal submit error
precludes further SQ submissions, including cancel SQEs. If cancellation
or CQE collection fails, the worker closes the ring and supplies a terminal
result for each unresolved request. A fallback result cannot certify that
the kernel has released every reference. Follow the
[buffer lifetime rules](../usage/03-buffers-and-streams.md#buffers-and-dynamic-buffers)
and use natural completion for work that requires a confirmed kernel result.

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
Both native `queue_init()` functions return negative errno on failure.
Only the high-level caller maps that result. Linux reports
`not_enough_memory` for a failed ring open. BSD preserves the errno from
opening the kqueue or setting up its private wake pipe in the generic category.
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

- `drain_cpu_all()` exchanges the shared CPU head with null. The owner
  saves each successor and clears the link before `execute()`. The callback
  can immediately destroy the operation or reuse its storage. New work
  cannot become part of the detached batch.
- `drain_io_stopped()` exchanges the shared I/O head with null. The owner marks each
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

For high-level I/O, `complete_submit_stopped()` marks an operation for
cancellation. In `execute()` the stopped branch checks the receiver's
token. A cancelled token selects `set_stopped()`. Otherwise the receiver
gets `set_value(operation_canceled, ...)` with the appropriate payload,
such as zero bytes transferred. The same arbitration applies to a token
already cancelled at startup, a rejected publication and a queued request
aborted during shutdown.

The [shared operation](../../include/bnio/detail/posix/io_context/native_io_sender.h)
checks both the token and the context before any native probe. Phase 1 can
still queue cancellation for later delivery. Phase 2 rejects new work and
the caller completes it inline. A stop racing a probe cannot undo the
syscall. Both backends deliver real results and native errors, including kernel
`ECANCELED`, without another token check. The high-level `schedule()`
operation checks the token first, then `context_->is_stopped()`, and
delivers success if neither requested cancellation.

The [POSIX DNS operation](../../include/bnio/detail/posix/io_context/resolve.h)
remembers cancellation seen at startup and checks the token again if needed
at execution. The CPU queue publishes the startup observation to whoever
takes the operation. A worker, a stop drain and a rejected publisher all
use the same completion order. Observed cancellation delivers `set_stopped()`.
Otherwise a stopped context yields `set_value(operation_canceled, 0)`.
Once started, the resolver runs synchronously and its result stands. The
caller keeps output storage alive until completion. The native `async_io`
DNS senders sample the token only at startup.

Queued I/O is subject to the [batch boundary checks](#why-both-consume-loops-refuse-new-io-past-the-stop-observation)
below. Timer aborts use a separate rule. The Phase-2 winner assigns
`timer_completion_kind::canceled` to pending waits. Their `execute()`
delivers `set_value(operation_canceled)`. A result already staged in the
ready list remains unchanged. See [timer delivery](timer.md).

One deliberate layering difference remains: the async_io-layer post
operations (`kqueue_post_operation` / `io_uring_post_operation`) keep
delivering `set_value({})` when a posted task is never executed because
the context stopped — the async_io layer does not observe io_context
lifecycle state, so a queued-but-unexecuted post is not reported as
`operation_canceled`.

### Why both consume loops refuse new I/O past the stop observation

Both backends check for stop when entering `consume_io_tasks()`. A worker
that observes a Phase-1 request first drives the shared stop transition.
Native `stop()` sets the local state to `finishing`. The group reaches
terminal shutdown when Phase 2 publishes `stopping`. Either condition
routes unprepared I/O through `drain_queued_io()` for cancellation.

A request can arrive while a worker is preparing a batch. Before taking
the next queue after a nonempty batch, the worker checks for native stop,
a Phase-1 request or a Phase-2 transition. This check only reads atomics.
When it observes stop, the next queue remains untouched for the normal
drain. Linux still submits the SQEs it has already prepared. On kqueue
the filters already registered remain subject to the existing completion
and cancellation rules. The check and the next pop are separate. A stop
request racing that pop can overlap preparation of the newly detached
batch. There is no check between operations in the same batch.

Registering a new read filter on an empty pipe could leave a stopping
worker waiting forever. On a readable pipe it could let queued work
succeed after the worker observed stop. Skipping registration also
prevents an error on a closing queue from replacing cancellation.

**Follow-up I/O during teardown.** On an unclean `queue_exit()`, Linux
collects available completions, attempts cancellation and closes the ring
before delivering the remaining callbacks. Kqueue aborts its registrations while the queue is
still open. On both backends a receiver can publish follow-up I/O. The
worker cancels that queued work and delivers the completions until a
full pass finds no more work. The `finish_no_new_io_after_stop` regression
checks that the worker exits and each operation completes once.

**Eager completion.** A nonblocking operation that completes in `start()`
queues only its result for delivery. It bypasses `consume_io_tasks()`,
so the batch checks cannot undo the syscall. The receiver must keep
resources alive until completion and stop resubmitting work on shutdown.

### A failed native enter is reported through run()'s result

After `queue_init()` succeeds, the worker still has to install its wake
sources. Linux may also need to enable the ring. On BSD the shared pipe
opens once when the high-level context calls `open_wake_channel()` at
construction. Each worker checks `wake_open_error` and registers its
wake filters before it counts as awake.
An earlier deadline published during registration can therefore still
wake a sleeper if the new worker never starts.

If entry fails, the native worker records the first error, marks itself
finishing and calls `finish()`. Wake registration happens with the native
worker bound to the current thread. Linux ring enablement can fail before
that binding is installed.

The drain can execute shared CPU work and cancel unprepared shared I/O
even when a sibling worker is healthy. Batches already taken by siblings
remain theirs. Entry failure alone leaves the group open. The high-level
`run()` reports the corresponding generic-category error after the drain.

An unsuccessful BSD shared pipe open persists for the lifetime of the
context. Replacing that pipe in `run()` would race the lock-free stop
writer. Stop and join the affected context before replacing it.

### Runtime worker failures

Once startup succeeds, a fatal native wait, wake re-arm or SQ submission
failure also ends the affected worker through its completion drain.
`io_context::run()` reports the generic-category error. This leaves the
group available to sibling workers and subsequent calls to `run()`.
Per-operation errors still travel through the operation's receiver.
Native callers can distinguish startup errors with `enter_run_error()`
and inspect either kind with `run_error()` after the loop returns.

The last awake worker on either backend hands off a possible earlier
deadline to a sleeper before leaving an active timer service. See
[timer wakeups](architecture/worker-scheduling.md#52-timer-wakeups-wake_one_if_all_workers_sleeping).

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
internal schedule-throughput harness:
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
