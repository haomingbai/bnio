# Layer 3: `bnio::io_context` — High-Level Async I/O Context

Namespace `bnio`. Public umbrella `include/bnio/io_context.h` exposes one
platform-neutral class definition. `detail::native_context` aliases the
configured `io_uring_context` or `kqueue_context`; the shared runtime state,
worker ownership, timers, and source implementation live under
`detail/posix/io_context/` and `src/posix/io_context*.cpp`.

`io_context` is the event-loop owner and scheduler factory:

1. **Event loop host** — `run()` drives the selected io_uring or kqueue loop.
   Each thread calling `run()` creates a native context directly.
2. **Scheduler factory** — produces dispatch, post, and defer schedulers.
3. **Passive I/O backend** — publishes scheduler I/O to the running worker's
   own queue or, for every other producer, to the shared queue that a worker
   drains on its owning native-context thread.

The public class is intentionally a coordinator. It owns a small set of
cohesive `detail` state objects rather than defining all internal data inline:

| State / Detail Type | Header | Responsibility |
|---------------------|--------|----------------|
| `detail::native_context` and related aliases | `detail/posix/io_context/native_context.h` | Select the native context, options, operation bases, and shared task state. |
| platform task queue state | `async_io/linux/io_uring_context_base/operation_base.h`, `async_io/bsd/kqueue_context_base/operation_base.h` | Shared CPU/I/O queues, passive-timer callback, awake/running worker counts, suspend worker-state list, submit lock, and the two-phase stop state (`stop_requested`, tri-state `life_state`, Phase-2 completion hook). |
| `detail::timer_state_data` | `detail/posix/io_context/timer_types.h` | Intrusive timer heap/list and the non-blocking passive-timer callback state. |

The aggregate `detail/posix/io_context/native_io.h` is included after the complete
`io_context` declaration, so templates can call private context hooks without
splitting a class definition across files. It owns the shared forwarding,
timer-wait, and write-all templates, then selects only the backend request
factories under `detail/{linux,bsd}/io_context_native_io/`. Those factories
adapt views and buffers to the selected Layer 2 backend. Both backends use
the same `native_io_sender` and `native_io_operation`, including poll.

### Passive I/O Publication

```mermaid
graph LR
    I["operation"] --> E["publish_io()"]
    E --> L["worker-local I/O queue (caller is a worker of this io_context)"]
    E --> Q["shared lower-priority I/O queue (all other producers)"]
    I --> D["publish_io_deferred() (defer kind)"]
    D --> Q
    L --> W["native context run loop takes all I/O"]
    Q --> W
    W --> U["prepare SQEs or readiness registrations"]
```

There are two publication paths, mirroring `publish_cpu()`. When the caller is
a worker of this `io_context` — `current_worker_native_ != nullptr` and its
`get_global_state() == &global_state_` — `publish_io()` posts straight to that
worker's local I/O queue: no lock, no atomic, and no wakeup, because the
publisher is the thread that drains the queue, and the operation stays on the
worker that owns the connection. Any other producer publishes to the shared I/O
queue and wakes one sleeping worker when the shared awake count indicates that
a worker is sleeping.

The bound-state check is required, not redundant: under a nested `run()` an
outer worker's handler may publish to a different context while
`current_worker_native_` still points at the OUTER worker's native context, and
the inner run loop never drains the outer worker's local queue. The check
routes that publication to the shared queue instead of stranding it.

`publish_io()` and `publish_cpu()` are each split into the local fast path and
a deferred variant, `publish_io_deferred()` / `publish_cpu_deferred()`.
Running workers hold a `running_workers` slot, so their deferred publish
enqueues lock-free via the shared queue's closed tag bit and takes
`submit_lock` only when `awake_workers < running_workers` indicates a sleeping
peer may need a wakeup. External (non-worker) callers serialize against Phase-2
shutdown and destruction under `submit_lock`, checking `life_state == none`,
enqueuing via the same closed-bit helper, and calling
`wake_one_sleeping_locked()`. The defer scheduler kind routes every submission
it initiates — `schedule()` and all I/O operations — through these variants and
never takes the worker-local fast path, even when `start()` runs on a worker of
this context, so accept re-arms and similar work rotate across all workers
instead of staying pinned to the publishing worker's connection affinity. A
Phase-2 `life_state` (`aborting` or `stopping`) returns `false` and the caller
completes the operation inline; a Phase-1 `request_stop()` alone still
accepts. Defer affects queue selection only, except that `async_accept` on
the defer scheduler skips the eager probe so BSD/kqueue accepts enter
`publish_io_deferred()` and rotate across workers via peer handoff (matching
Linux `io_uring`). For other deferred I/O operations when an eager probe is
enabled, `start()` first checks for stop and then probes the descriptor. An
immediate result goes through `publish_cpu_deferred()`.

Workers give CPU work priority by default. A positive
`cpu_batch_interval` adds [periodic checks](worker-scheduling.md#optional-checks-during-cpu-work)
during continuous CPU work. Each I/O pop takes a complete list. Linux
can combine retry, local and shared work in one submit. Kqueue takes the
first nonempty queue, local first, and can take both queues when periodic
checks are enabled. The [I/O source order](worker-scheduling.md#7-io-handling)
also applies to the recheck before sleep. A single operation needs no
explicit flush.

Layer 3 does not implement native submission. It wraps platform request objects
in high-level senders, publishes CPU or I/O work through the two paths above,
and lets whichever `run()` worker takes the work own the native preparation.
On BSD, a socket transfer or accept can skip its first nonblocking call
and go straight to readiness registration. Connect must start before the
write filter can signal its outcome. On Linux, requests validate arguments
and optionally attempt immediate I/O before the worker prepares the SQE.

BSD regular-file requests use a documented blocking-at-start fallback:
streaming `start()` performs one `::read()` or `::write()` at the kernel file
position, and positioned `start()` performs one `::pread()` or `::pwrite()`
at the explicit offset, then posts the receiver completion through the shared
CPU queue. Thus data transfer is finished when `start()` returns, but no
receiver is called inline. Regular files never arm a kqueue filter
(`EVFILT_READ` on a regular file never fires); non-regular streaming
descriptors (pipes, ttys) are switched to `O_NONBLOCK` and wait on readiness
instead. This keeps
the public sender interface aligned with Linux without pretending that kqueue
provides asynchronous regular-file kernel work.

### Configuration

```cpp
using platform_io_context_options =
    /* io_uring_context_options or kqueue_context_options */;

struct io_context_options {
    std::uint32_t concurrency_hint = 1;
    bool enable_immediate_io = detail::default_enable_immediate_io;
    platform_io_context_options platform{};
};
```

`concurrency_hint` is advisory. The constructor opens the shared wake
channel through `native_task_queue_state::open_wake_channel()`. Linux
returns the eventfd open result directly. BSD saves the pipe result for
every worker to check at entry. An admitted `run()` that passes the stop
check constructs a native context and attaches the shared group state.
The worker joins the suspend list when it prepares to sleep.
This preserves **one thread, one uring/kqueue** without a construction-time
primary context. Work may be started before `run()` because it first enters the
shared queues.

Only a negative `queue_init()` result goes through
`detail::map_native_open_error()` in `native_context.h`. It maps Linux ring
open failures to `not_enough_memory` and preserves the BSD errno in the
generic category. Errors after a successful queue open come from
`run_error()` on both backends, including wake registration failures.

`enable_immediate_io` (default `false` on Linux `io_uring`, `true` on BSD
`kqueue`) selects the eager immediate-completion mode (see "Eager
Immediate-Completion Toggle" below). It is read once at `io_context`
construction and is immutable afterwards.

When single-issuer mode is available, each lazily created Linux ring is
initially disabled. The same thread that calls its `run()` enables the ring
before preparing or submitting SQEs, becoming that ring's designated issuer.

High-level CPU work follows the same two paths as I/O: `publish_cpu()` posts to
the running worker's own CPU queue when the caller is a worker of this context
and to the shared CPU queue otherwise. The deferred variants
(`publish_cpu_deferred()` / `publish_io_deferred()`) always take the shared
queue and carry the defer scheduler kind's traffic. A shared publication targets one
sleeping worker via `wake_one_sleeping()` and falls back to the shared
wake channel if the suspend list is empty. I/O uses the
worker-local I/O queue when the caller is a worker of this context and the
lower-priority shared I/O queue otherwise. The worker that removes an I/O
batch owns all SQ preparation and submission for that batch, so high-level
queue code needs no native ring synchronization. The high-level context
owns the timer heap. Native workers query the next deadline
while choosing their blocking timeout. Timer-ready completions bypass the
shared CPU queue: the worker that performs the timer check links them directly
into its local CPU queue. No reusable timer SQE or timer-update request
exists. Worker scheduling (suspend-list sleep/wake, directed wakeup) is
documented in
[`worker-scheduling.md`](worker-scheduling.md).

The high-level `io_context` owns the shared state and passes it to each
native worker through `set_global_state()` before the worker runs. The
worker joins the suspend list only while preparing to sleep or waiting.
The shared state holds CPU and I/O work, timer hooks, the awake-worker
count and the group's two-phase stop state (`stop_requested` and the
tri-state `life_state`). Direct users of the Linux backend must supply
this state before `run()`. A standalone kqueue context can run with local
queues alone.

The fallback in `drain_shared_queues_for_stop()` first completes Phase 2.
Each pass calls `global_state_.drain_cpu_all()`, then
`global_state_.drain_io_stopped()`, then `drain_ready_timers()`. Layer 2
owns both intrusive queue traversals. Layer 3 detaches the ready timers
and repeats until all three sources were empty in the same pass.

`io_context::request_stop()` is Phase 1: it stores the request and writes the
shared wake channel without taking a lock. `io_context::stop()` adds the
no-worker fallback: when `running_workers == 0` it completes Phase 2 and
drains inline. Phase 2 (`complete_stop()`) is elected by a CAS on
`life_state` none → aborting → stopping; the winner aborts pending timer
waits, publishes `stopping` under the submit lock, and calls the backend
`wake_all_sleeping()`. Linux writes the shared eventfd once and leaves
it readable for late polls. On kqueue the shared hint is followed by one
write to each suspended worker's channel. A loser waits until `stopping`
is visible.
Workers drive the same transition
from `should_finish()`, `finish()`, `queue_exit()`, and `consume_io_tasks()`.
`join()` drives Phase 2, waits for worker cleanup, and covers callbacks
from every concurrent drain of accepted work. The caller still owns the
threads and other external calls. Native loop entry requires
`stop_requested == 0` and `life_state == none`, so a worker that races the
stop request cannot enter a new idle run loop; it drains and returns
`operation_canceled`. A worker that entered the loop returns an empty
error_code when the stop ends it.

Before blocking, a worker sets its waiting flag, links into the suspend
list and decrements the shared awake count. It then rechecks completions,
CPU work, I/O work and timers. A single elected fetcher may wait for the
timer mutex during the final check. A worker that loses the election
limits this sleep to 1 ms and checks again. A successful fetch supplies
the next deadline or allows an indefinite wait when the heap is empty.
See [timer delivery](../timer.md) for the lock order and wakeup rules.

### Sender Factories

Streams expose the high-level async I/O factories. Schedulers expose the
lowest-layer factories for socket views, file descriptors, polling, DNS, and
timers. Each factory returns a sender. Connecting a sender to a receiver and
calling `start()` begins the asynchronous I/O. The submission policy travels as
a compile-time template parameter, `io_context::schedule_kind` (`dispatch`,
`post`, or `defer`; the enumerator set lives in `bnio::detail` and the class
re-exposes the alias): the `io_context::async_*` member templates default to
`post`. The `basic_scheduler<Kind>::async_*` overloads forward that kind to
the context, which builds `native_io_sender<Kind, Request>`,
`resolve_sender<Kind>` or the corresponding composed transfer.

#### Stream Level

Stream senders deliver `set_value(ec, ...)`. The last column describes
the payload that follows the status. The caller interprets both together,
including partial transfers. See the [completion rules](#completion-arbitration-design).

| Factory | Owner | Arguments after `ec` |
|---------|-------|-------------------------------|
| `socket.async_read(scheduler, buffer, flags)` | `tcp_socket` | `size_t` total bytes read until buffer full or EOF |
| `socket.async_read_some(scheduler, buffer, flags)` | `tcp_socket` | `size_t` bytes read by one operation |
| `socket.async_write(scheduler, buffer, flags)` | `tcp_socket` | `size_t` total bytes written |
| `socket.async_write_some(scheduler, buffer, flags)` | `tcp_socket` | `size_t` bytes written by one operation |
| `acceptor.async_accept(scheduler, flags)` | `tcp_acceptor` | `tcp_socket` new connection |
| `socket.async_connect(scheduler, endpoint)` | `tcp_socket` | `()` |
| `socket.async_send_to(scheduler, buffer, endpoint, flags)` | `udp::socket` | one datagram byte count |
| `socket.async_receive_from(scheduler, buffer, endpoint, flags)` | `udp::socket` | one datagram byte count |
| `socket.async_send(scheduler, buffer, flags)` | connected `udp::socket` | one datagram byte count |
| `socket.async_receive(scheduler, buffer, flags)` | connected `udp::socket` | one datagram byte count |
| `socket.async_read(scheduler, buffer, flags)` | `local::stream_socket` | `size_t` total bytes read until buffer full or EOF |
| `socket.async_read_some(scheduler, buffer, flags)` | `local::stream_socket` | `size_t` bytes read by one operation |
| `socket.async_write(scheduler, buffer, flags)` | `local::stream_socket` | `size_t` total bytes written |
| `socket.async_write_some(scheduler, buffer, flags)` | `local::stream_socket` | `size_t` bytes written by one operation |
| `acceptor.async_accept(scheduler, flags)` | `local::stream_acceptor` | `local::stream_socket` new connection |
| `socket.async_connect(scheduler, endpoint)` | `local::stream_socket` | `()` |
| `socket.async_send_to(scheduler, buffer, endpoint, flags)` | `local::datagram_socket` | one datagram byte count |
| `socket.async_receive_from(scheduler, buffer, endpoint, flags)` | `local::datagram_socket` | one datagram byte count |
| `socket.async_send(scheduler, buffer, flags)` | connected `local::datagram_socket` | one datagram byte count |
| `socket.async_receive(scheduler, buffer, flags)` | connected `local::datagram_socket` | one datagram byte count |
| `stream.async_handshake(scheduler, type)` | `ssl::stream` | `()` |
| `stream.async_handshake(scheduler, type, factory)` | `ssl::stream` | `()` after any callback-driven retries |
| `stream.async_read(scheduler, buffer, flags)` | `ssl::stream` | `size_t` plaintext bytes read by one operation |
| `stream.async_read_some(scheduler, buffer, flags)` | `ssl::stream` | `size_t` plaintext bytes read by one operation |
| `stream.async_write(scheduler, buffer, flags)` | `ssl::stream` | `size_t` total plaintext bytes written |
| `stream.async_write_some(scheduler, buffer, flags)` | `ssl::stream` | `size_t` plaintext bytes accepted by one SSL write step |
| `stream.async_shutdown(scheduler)` | `ssl::stream` | `()` |

#### Scheduler Level

A schedule sender delivers just the leading `std::error_code`. In the table,
`()` means that the value contains no further arguments.

| Factory | Lowest-Layer Parameter | Arguments after `ec` |
|---------|------------------------|-------------------------------|
| `bexec::schedule(scheduler)` | dispatch, post or defer scheduler | `()` |
| `scheduler.async_read(view, buffer, flags)` | `stream_socket_view` | `size_t` total bytes read until buffer full or EOF |
| `scheduler.async_read_some(view, buffer, flags)` | `stream_socket_view` | `size_t` bytes read by one operation |
| `scheduler.async_write(view, buffer, flags)` | `stream_socket_view` | `size_t` total bytes written |
| `scheduler.async_write_some(view, buffer, flags)` | `stream_socket_view` | `size_t` bytes written by one operation |
| `scheduler.async_accept(view, flags)` | `stream_socket_view` | native fd |
| `scheduler.async_connect(view, endpoint)` | `stream_socket_view` | `()` |
| `scheduler.async_send(view, buffer, flags)` | `datagram_socket_view` | one datagram byte count |
| `scheduler.async_receive(view, buffer, flags)` | `datagram_socket_view` | one datagram byte count |
| `scheduler.async_send_to(view, buffer, endpoint, flags)` | `datagram_socket_view` | one datagram byte count |
| `scheduler.async_receive_from(view, buffer, endpoint, flags)` | `datagram_socket_view` | one datagram byte count |
| `scheduler.async_read(view, buffer, flags)` / `async_read_some(...)` | `local::stream_socket_view` | `size_t` total / one-attempt bytes read |
| `scheduler.async_write(view, buffer, flags)` / `async_write_some(...)` | `local::stream_socket_view` | `size_t` total / one-attempt bytes written |
| `scheduler.async_accept(view, flags)` / `async_connect(view, endpoint)` | `local::stream_socket_view` | native fd / `()` |
| `scheduler.async_send(view, buffer, flags)` / `async_receive(...)` | `local::datagram_socket_view` | one datagram byte count |
| `scheduler.async_send_to(view, buffer, endpoint, flags)` / `async_receive_from(...)` | `local::datagram_socket_view` | one datagram byte count |
| `scheduler.async_read(descriptor, buffer)` | `descriptor_view` | `size_t` total bytes read until buffer full or EOF, advancing the kernel file position |
| `scheduler.async_read_some(descriptor, buffer)` | `descriptor_view` | `size_t` bytes read by one streaming operation |
| `scheduler.async_write(descriptor, buffer)` | `descriptor_view` | `size_t` total bytes written, advancing the kernel file position |
| `scheduler.async_write_some(descriptor, buffer)` | `descriptor_view` | `size_t` bytes written by one streaming operation |
| `scheduler.async_read(file, buffer, offset)` | `random_access_file` | `size_t` total bytes read at `offset` until buffer full or EOF |
| `scheduler.async_read_some(file, buffer, offset)` | `random_access_file` | `size_t` bytes read by one positioned operation |
| `scheduler.async_write(file, buffer, offset)` | `random_access_file` | `size_t` total bytes written at `offset` |
| `scheduler.async_write_some(file, buffer, offset)` | `random_access_file` | `size_t` bytes written by one positioned operation |
| `scheduler.async_poll(descriptor, mask)` | `descriptor_view` | `unsigned` ready-event mask |
| `scheduler.async_resolve(query, result)` / `async_resolve(host, service, result)` | `dns_query` / `string_view` | `size_t` resolved endpoint count |

The bnio senders in these tables report results through
`set_value(std::error_code, ...)`. The leading `ec` carries zero, an I/O
error or a cancellation status. Context shutdown can abort inflight I/O
or queued work with `operation_canceled`. Timer cancellation through the
object API and kernel-level `ECANCELED` also use the value channel.
Write-all and read-all senders include the bytes transferred so far.

The other channel, `set_stopped()`, carries no payload. An operation uses
it when it observes a stop request through its receiver environment,
including tokens forwarded or injected by composite sender algorithms.
An observed token request takes priority over context shutdown at the
operation's arbitration point. A later request leaves the result intact.

#### Scheduling policy belongs to the application

A short read can finish a message or leave a frame incomplete. EOF can
terminate a stream cleanly or reveal a truncated frame. After a short write,
the caller may need the byte count to resume. Keeping the status and payload
together lets the protocol make those decisions. The same principle applies
to scheduling. A service shutting down may expect `operation_canceled`,
while a task that required a particular worker may need to report it.

The `bexec::scheduler` concept leaves a schedule sender's value signature
open. Direct composition preserves the status as data. For example,
`bexec::schedule(post) | bexec::then(f)` calls `f(ec)` even when the
status is `operation_canceled`. Token cancellation skips `f`.
An algorithm that consumes a scheduling step internally can proceed only on
`set_value()`. It propagates `set_error(E)` or `set_stopped()` from that step.
An application that uses bnio for such a step wraps the scheduler and
adapts the sender returned by `schedule()`.

| Algorithm | Where the application supplies the adapter |
|-----------|-------------------------------------------|
| `bexec::starts_on` | The target scheduler. Rejection prevents the child from starting. |
| `bexec::on` | Wrap each bnio scheduler, whether it is the target or the receiver environment's return scheduler. Return rejection replaces the stored completion, even if the child already ran. |
| `bexec::simple_counting_scope::join()` or `bexec::counting_scope::join()` | The receiver environment's scheduler, checked at connection even for an empty scope. A deferred join schedules delivery when the final association is released. |

In the [example source](../../../examples/scheduler_adapter/scheduler_adapter.cpp),
`scheduler_adapter::schedule()` returns `base.schedule() | policy`.
The `as_error` policy wraps the receiver, forwards its environment and
maps a nonzero code to `set_error(ec)` directly. The other policy throws
`std::system_error` inside `then`, which reports
`set_error(std::exception_ptr)`. Both map zero to
`set_value()` and preserve token cancellation through `set_stopped()`.
Keep the original scheduler for I/O factories. See the
[adapter guide](../../usage/02-scheduling-and-cancellation.md#scheduler-adapters) and
[run instructions](../../examples.md#scheduler_adapter).

#### Completion Arbitration Design

The contract above is implemented with one arbitration point per
operation; the abort machinery itself is untouched.

- **Arbitration in `execute()`, aborts unchanged.** Every operation's
  `execute()` has a `stopped` branch, and that branch arbitrates: it
  queries the stop token in the receiver environment — cancelled delivers
  `set_stopped()`, otherwise it delivers
  `set_value(operation_canceled, ...)` with the operation's cancellation
  payload. The `value`/`value_with_ec` branches never consult the token,
  so real results and kernel-level `ECANCELED` are delivered unchanged.
  `complete_submit_stopped()` in both backends still only marks a
  completion as stopped. The same cancellation rule covers inflight
  requests, queued requests and publication rejection. On io_uring,
  a teardown guard at the top of `consume_io_tasks()` routes I/O consumed
  in the stopping/closing state through the stop channel instead of
  preparing SQEs the dying ring could no longer submit.
- **`start()` pre-checks flipped to the stop channel.** Operations that
  pre-checked the token in `start()` and used to deliver
  `value(operation_canceled)` now mark the stopped channel, so the same
  `execute()` arbitration delivers `set_stopped()` — at that point the
  token necessarily wins. Write-all does this inline
  (`detail/posix/io_context/transfer_all.h`).
- **Schedule observes once, in order.** Inline dispatch, rejected publication
  and queued delivery all call the same
  [`complete()`](../../../include/bnio/detail/posix/io_context/class.h).
  It checks the receiver token first, then `context_->is_stopped()`, and
  sends a zero status if neither is set. A Phase 1 `request_stop()` alone
  can still leave external submissions queued. The stop drain completes
  them with `operation_canceled` unless it observes token cancellation.
  Once publication is closed, rejected submissions complete inline.
- **Timers stage the channel; `execute()` maps it.** `timer_wait_operation::start()`
  (`detail/posix/io_context/timer_wait.h`) checks the stop token and calls
  `io_context::start_timer_wait_locked()` (`src/posix/io_context_timer.cpp`),
  which stages `timer_completion_kind::stopped` (or `start()` delivers
  `set_stopped()` inline if the wait is rejected); `abort_pending_timer_waits()`
  on context stop and the timer object API stage `::canceled`. `execute()`
  maps stopped → `set_stopped()` and canceled →
  `set_value(operation_canceled)`. Timer aborts do not re-check the token:
  the kind is fixed when staged by the stop requester.
- **Composite operations.** The [transfer loop](../../../include/bnio/detail/posix/io_context/transfer_all.h)
  and TLS read/write handlers forward a child's `set_stopped()` directly.
  During a TLS handshake or shutdown, the final post's `set_stopped()`
  takes precedence over the staged result. A post reporting a status
  through `set_value` leaves the staged result intact.
- **DNS resolution.** Both backends use the same
  [POSIX operation](../../../include/bnio/detail/posix/io_context/resolve.h).
  It remembers cancellation at `start()`. If that check passed, the worker or
  stop drain queries the receiver environment again before reading the context
  stop state. A rejected publish runs the same checks inline. A token observed
  at either check yields `set_stopped()`. A stopped context otherwise yields
  `set_value(operation_canceled, 0)`. Both paths leave the output untouched.
  After the checks, synchronous resolution determines the result.
  The lower-level [native senders](async-io-layer.md) sample the token at
  startup only and do not observe the high-level context stop state.

#### Eager Immediate-Completion Toggle

The immutable `io_context_options::enable_immediate_io` option defaults to
`false` on Linux `io_uring` (submitting straight to the ring) and `true` on
BSD `kqueue` (readiness-based reactor). The eager path stays available on
Linux when explicitly enabled. It controls optional probes. File offset
validation and mandatory initial calls such as BSD connect still run when the
option is off.
[Read and write operations](io-context-read-all-eager.md) describes each path.

### Internal Header Layout

The shared `io_context` layer keeps one class declaration and one source
implementation:

| Header | Contents |
|--------|----------|
| `io_context.h` | Public umbrella that includes both the context and `io_context_cpo.h`. |
| `detail/posix/io_context/class.h` | `io_context`, schedulers, operation base, and private hooks. |
| `detail/posix/io_context/native_context.h` | Backend-selected native type aliases. |
| `detail/posix/io_context/options.h` | `io_context_options` and the selected native context options. |
| `detail/posix/io_context/{timer_types,steady_timer}.h` | Timer slots, queues, state, and public `steady_timer`. |
| `detail/posix/io_context/native_io.h` | Scheduler/context forwarding, backend request factories and the local stream write specialization of `transfer_traits`. |
| `detail/posix/io_context/file_factories.h` | Selects the platform file request factories. |
| `detail/posix/io_context/{stream_file_io,random_access_file_io}.h` | Context/scheduler streaming and positioned file I/O forwarding. |
| `detail/posix/io_context/resolve.h` | CPU-queued POSIX DNS resolution sender (`resolve_sender` / `resolve_operation`). |
| `detail/posix/io_context/schedule_policy.h` | Per-`schedule_kind` dispatch to local/shared or deferred publish primitives. |
| `detail/posix/io_context/timer_wait.h` | Shared timer wait sender. |
| `detail/posix/io_context/transfer_all.h` | Whole-buffer state, loop and default `transfer_traits<Handle, Writing>` error policy. |
| `detail/posix/io_context/native_io_sender.h` | Shared admission, queue routing and terminal delivery. |
| `detail/{linux,bsd}/io_context_native_io/` | High-level adapters to native request objects. |
| `src/posix/io_context{,_queue,_timer,_timer_state}.cpp` | Shared lifecycle, queue, timer, and timer-state implementations. |

The alias `detail::native_request_operation<Request>` names a public
[Layer 2 request base](async-io-layer.md#native-request-contracts).
Linux factories construct `io_uring_*_request` objects from the socket and
file request headers. BSD factories use `kqueue_*_request` from the socket
and file operation headers. Only Layer 2 uses its private receiver adapters.
On Linux the scheduler and the raw native operations share request types.
The scheduler calls the request's typed completion hook and selects the
optional probe. The raw adapter always defers valid I/O to the ring.

Detail headers are installable because public inline templates reference them.
User code should normally include `bnio/io_context.h`, not the detail headers
directly.

### Read/Write Semantic Split

The I/O API intentionally separates a native-attempt operation from a composed
full-write operation:

- For TCP and local streams and file descriptors, `async_read()` is read-all: it
  repeats bounded native reads until the supplied buffer is full or EOF is
  observed (EOF completes successfully with the bytes read so far).
  `async_read_some()` means "one read attempt". Callers that need a different
  byte count build their own parser/state loop.
- For TLS streams, both `async_read()` and `async_read_some()` mean one
  plaintext `SSL_read` step (read-some), because TLS records and application
  protocol frames do not map cleanly to a caller's buffer size. The TLS
  EOF/close encodings are documented in the usage guide.
- `async_write_some()` means "one write attempt". It preserves native short
  write behavior and reports the bytes accepted by that attempt.
- `async_write()` means "write the whole supplied buffer". It composes
  `async_write_some()` in a loop and reports the total bytes written.

The split exists because io_uring SQEs carry a kernel-sized length field while
public buffers are `std::size_t`. Every one-attempt operation bounds the native
request length before preparing the SQE. Write-all operations then repeat those
bounded attempts until the public buffer is exhausted.

#### Streaming vs Random-Access File I/O

Descriptor I/O comes in two families that differ only in how the byte range is
chosen:

- **Streaming** (`descriptor_view`): every operation transfers at the kernel
  file position and advances it, like a plain `::read()`/`::write()`. On
  io_uring the SQE carries `offset = -1`; the eager path probes with
  `preadv2`/`pwritev2` at `pos = -1` with `RWF_NOWAIT`. Use this family for
  sequential readers/writers, pipes, ttys, and anything feeding or draining a
  stream.
- **Positioned** (`random_access_file`): every operation takes an explicit
  offset (`::pread()`/`::pwrite()` on BSD, an explicit SQE offset on Linux)
  and never touches the kernel file position. Offsets beyond the `int64_t`
  range are rejected up front with `EOVERFLOW` at the operation layer. Use
  this family for offset-addressed file work: parallel range I/O on one file,
  headers/footers, database-style pages.

Choose by ownership of the position: if the kernel should track "where am I"
for you, streaming; if the caller computes every offset, positioned.

Two contracts apply to the streaming family:

- **One in-flight streaming operation per descriptor.** Concurrent streaming
  reads (or writes) on the same fd race on the shared kernel file position —
  each completion advances it past the other operation's intended range.
  Callers must chain streaming rounds (as `file_cat` does with
  `repeat_until`) or give each stream its own fd. Positioned operations have
  no such restriction; any number may be in flight on one file.
- **`O_APPEND` is honored by the kernel.** A streaming write on an
  `O_APPEND` descriptor is the kernel-atomic append: the position is
  atomically moved to EOF before the transfer, so concurrent appenders on
  the same open file description cannot interleave bytes.

#### Write-All as `state + inline child loop`

Read-all and write-all use the same loop. `transfer_operation` owns the
transfer state and directly drives each step's `native_io_operation` inside a
`bnio::detail::manual_lifetime` slot (avoiding `bexec::repeat_until`'s
per-step state machine and double-CAS while keeping `transfer_loop()` available
for unit tests and sender composition). Each iteration creates a child for the
next buffer slice. `finish_step()` updates the state and returns only the
status; when `state.done` is set, the operation delivers the status and the
cumulative byte count from the state. A step reporting both progress and an
error contributes its bytes before delivery. An out-of-range count reports
`protocol_error` and leaves the previous total intact. A zero-byte success
ends a read at EOF and reports a broken pipe for a nonempty write.

The write path follows this sequence.

```mermaid
stateDiagram-v2
    [*] --> Start
    Start --> Done: buffer.size == 0
    Start --> Stopped: set_stopped() — stop token already cancelled
    Start --> SubmitSome: remaining > 0
    SubmitSome --> Advance: set_value(empty ec, n > 0)
    Advance --> Done: transferred == buffer.size
    Advance --> SubmitSome: transferred < buffer.size
    SubmitSome --> ValueError: set_value(ec, transferred) — recoverable failure or context abort (ec == operation_canceled)
    SubmitSome --> Stopped: set_stopped() — stop token cancelled between steps
    SubmitSome --> ValueError: set_value(ec, 0) — EOF / invariant violation
    Done --> [*]: set_value(empty ec, total)
    ValueError --> [*]: set_value(ec, transferred)
    Stopped --> [*]: set_stopped()
```

The state contains:

| Field | Purpose |
|-------|---------|
| scheduler/context pointer | Creates each next child sender against the same provider. |
| handle | IP or local stream socket view, `descriptor_view`, or `random_access_file`. |
| buffer | Original non-owning `mutable_buffer` (reads) or `const_buffer` (writes); caller storage must outlive the composed operation. |
| flags or offset | Socket flags, or the `random_access_file` starting offset (streaming descriptor state tracks no offset). |
| transferred | Number of bytes successfully written so far. |
| done | Predicate flag checked after each child completion. |

For streaming descriptor writes, each child transfers at the kernel file
position and advances it, so retries simply continue the stream. For
random-access writes, each child uses `offset + transferred`, so retries write
the next file range while the kernel file position stays untouched. For socket
writes, each child advances the buffer pointer
by `transferred`. A child result of zero before completion is treated as an
error to avoid an infinite repeat loop.

This design keeps each native I/O operation simple and single-purpose while
making full-write behavior explicit, testable, and reusable. Every child
attempt uses `async_write_some()` and enters the same passive I/O path.

#### SSL Use of the Same Pattern

TLS child operations use the [inline storage utilities](../../../include/bnio/common/manual_storage.h).
The read, write and post alternatives share a buffer sized and aligned for
the largest requirements. A separate slot holds the handshake retry
operation. Connecting the child directly in the slot supports an immovable
operation state without an allocation by the storage utility.

`ssl::stream<NextLayer>` drives OpenSSL through memory BIOs. The factories in
`ssl/detail/common.h` refill and flush them through the immediate next layer's
`async_read_some(scheduler, buffer)` and `async_write_some(scheduler, buffer)`.
Both senders report an error code and byte count or signal stopped. The
transport can itself be a TLS stream. Each layer encrypts the bytes it
receives from the layer above it.

TLS accepts a flags parameter for API compatibility and ignores its value.
For a transport write the factory checks whether `MSG_NOSIGNAL` exists and
the next layer accepts a third argument. When both conditions hold it passes
that flag, preserving SIGPIPE suppression on Linux sockets. Otherwise it
uses the two-argument write. A transport needs no descriptor for this path.

`ssl::stream::async_write()` tracks plaintext bytes accepted by `SSL_write`,
flushes encrypted BIO output, and repeats until the entire buffer is accepted
and flushed.

`ssl::stream::async_write_some()` is the escape hatch for callers that want one
SSL write step and their own retry policy. `ssl::stream::async_read()` remains a
read-some operation because TLS records and application protocol frames do not
map cleanly to a caller's buffer size.

Each transport completion must fit the exact window offered by the memory
BIO. An excessive count returns `make_no_ssl_error()` before committing or
consuming bytes. If a custom transport factory or its child connection
throws after the public operation has started, the operation reports
`std::errc::protocol_error` and preserves prior plaintext progress.

Handshake and shutdown deliver the final completion through a schedule
handoff (`post_receiver`). If the scheduler throws while creating or
connecting the post, the operation delivers inline with the same priority.

1. A receiver stop token that is cancelled wins over everything: the handoff
   delivers `set_stopped()` even when a completion is staged (`set_stopped()`
   overrides the staged result).
2. A staged completion (value or error the state machine produced: a TLS
   failure, an orderly close, transferred bytes) is delivered unchanged. The
   schedule's own abort result (`value(operation_canceled)` when the context
   stopped before the handoff ran) is dropped — a staged result is never
   overwritten by a fabricated cancel, matching the usage contract that
   already-completed results are delivered unchanged.

This ordering works because every `submit_post()` call site stages a
completion before submitting, so the post receiver always finds a staged
result.

TLS completion encodings follow the TCP precedent direction by direction:

- `SSL_ERROR_ZERO_RETURN` on a plaintext read is an orderly close (the peer
  sent `close_notify`): it completes with an empty ec, like the TCP
  zero-byte read.
- On a write step, and on any 0-byte transport write inside the write-all
  loop, the completion is `broken_pipe`, matching the TCP write-all
  zero-byte encoding; an interrupted write-all must never surface as a
  successful short write.
- A 0-byte transport read (the peer vanished without `close_notify`) keeps
  `connection_reset`, the same pass-through a TCP socket reports on
  `ECONNRESET`; `tests/integration/io_context/ssl_transfer_test.cpp` locks
  this truncation behavior in.
- The handshake/shutdown state machine keeps `connection_reset` for
  `ZERO_RETURN`/EOF: a close_notify during the handshake is a failure, not
  an orderly end of application data.

#### SSL Error Attribution Against the Thread-Local OpenSSL Queue

OpenSSL reports a call's failure through a thread-local error queue
(`ERR_get_error()` pops one entry). That queue outlives any single call, so
reading it at the failure site without controlling what is in it attributes
whatever the thread did earlier — or fabricates an error when the queue is
empty. The state machine therefore binds the read to the call with two
rules:

1. Every OpenSSL call whose failure is reported through the queue
   (`SSL_do_handshake`, `SSL_shutdown`, `SSL_read`, `SSL_write`, the
   memory-BIO steps, and the `ssl::context` loaders) is preceded on that
   thread by `base::clear_errors()`. Inside `stream_coordinator::drive_loop()`,
   the clear runs lazily once per pass via `ensure_errors_cleared()` before
   the first OpenSSL call (and resets at the top of each pass after
   `launch_transport()` may have executed user or nested TLS code). The first
   entry popped after a failure is then necessarily one the failing call
   itself enqueued. Clearing again after `base::last_error()` pops its entry
   discards the rest of that failure's error stack, so no entry can leak
   into a later queue reader.
2. Invalid stream checks and out-of-window transport counts report
   `make_no_ssl_error()` directly. Neither check calls OpenSSL or reads the
   thread-local queue.

An empty queue is no longer papered over with `protocol_error`:
`make_no_ssl_error()` is `-1` in the OpenSSL error category (message: "no
OpenSSL error was recorded"). Real OpenSSL error codes are non-negative —
`ERR_get_error()` returns `0` only for an empty queue — so `-1` cannot
collide with a genuine error code, and a different category makes the
value unequal to every `std::errc` code.

A worker clears the queue, makes the OpenSSL call and reads any failure
on the same thread before it suspends. A continuation can run on another
worker, whose queue belongs to that worker. The operation carries the
captured error code across that boundary. In particular, an invalid stream
must leave the calling thread's existing queue intact.

`SslErrorQueueHygieneTest` checks the same invalid handshake on two fresh
workers, one with a seeded queue and one with an empty queue. It creates
both SSL contexts before starting the workers to isolate process-wide
initialization. Each worker owns a separate stream and I/O context and
waits for both completions before stopping its context.

### Operation Flow Through Layers

```mermaid
sequenceDiagram
    participant User
    participant Ctx as io_context
    participant S as scheduler
    participant Stream as tcp_socket
    participant Op as operation
    participant Worker as run-loop worker
    participant UCtx as io_uring_context
    participant Ring as base::ring
    participant K as Kernel

    User->>Ctx: get_post_scheduler()
    Ctx-->>User: scheduler
    User->>Stream: async_read(scheduler, buffer, flags)
    Stream-->>User: sender

    User->>Op: connect(receiver) → start()
    Op->>Ctx: publish_io(*this)

    Note over Ctx: local I/O queue if the caller is a worker, else shared. defer kind always takes the shared queue via publish_io_deferred()
    Ctx->>Worker: notify one worker if sleeping (shared path only)
    Worker->>UCtx: run(): CPU queue first
    UCtx->>UCtx: Check retry, local and shared I/O in order while space remains
    UCtx->>Ring: get_sqe() + operation.prepare(sqe)
    Ring->>K: io_uring_submit()

    Note over K: async I/O ...

    K-->>Ring: CQE ready
    UCtx->>Ring: collect_ready_cqes()
    UCtx->>Op: (result = res), execute()
    Op-->>User: set_value(receiver, ec, bytes)
```

### Sender/Receiver Model & CPOs

`bnio` uses `bexec`'s sender/receiver model. Customization Point Objects
(CPOs) enable generic code to call async operations on any provider:

```cpp
auto scheduler = ctx.get_post_scheduler();
auto buffer = bnio::buffer(bytes);  // caller-owned byte storage

// Stream call:
auto stream_sender = socket.async_read(scheduler, buffer, 0);

// Lowest-layer call:
auto low_sender = scheduler.async_read(socket.view(), buffer, 0);

// Through CPO (generic):
auto cpo_sender = bnio::async_read(scheduler, socket, buffer);
```

| CPO | Invokes | Header |
|-----|---------|--------|
| `bnio::async_read(provider, stream, buf)` | `stream.async_read(provider, buf)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_read_some(provider, stream, buf)` | `stream.async_read_some(provider, buf)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_write(provider, stream, buf)` | `stream.async_write(provider, buf)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_write_some(provider, stream, buf)` | `stream.async_write_some(provider, buf)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_send(provider, socket, buf[, flags])` | `socket.async_send(provider, buf[, flags])` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_receive(provider, socket, buf[, flags])` | `socket.async_receive(provider, buf[, flags])` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_send_to(provider, socket, buf, ep[, flags])` | `socket.async_send_to(provider, buf, ep[, flags])` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_receive_from(provider, socket, buf, ep[, flags])` | `socket.async_receive_from(provider, buf, ep[, flags])` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_accept` | `acceptor.async_accept(provider)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_connect` | `stream.async_connect(provider, ep)` or lowest-layer fallback | `io_context_cpo.h` |
| `bnio::async_read(provider, descriptor, buf)` | `provider.async_read(descriptor, buf)` (streaming) | `io_context_cpo.h` |
| `bnio::async_read_some(provider, descriptor, buf)` | `provider.async_read_some(descriptor, buf)` (streaming) | `io_context_cpo.h` |
| `bnio::async_write(provider, descriptor, buf)` | `provider.async_write(descriptor, buf)` (streaming) | `io_context_cpo.h` |
| `bnio::async_write_some(provider, descriptor, buf)` | `provider.async_write_some(descriptor, buf)` (streaming) | `io_context_cpo.h` |
| `bnio::async_read(provider, file, buf, offset)` | `provider.async_read(file, buf, offset)` (positioned) | `io_context_cpo.h` |
| `bnio::async_read_some(provider, file, buf, offset)` | `provider.async_read_some(file, buf, offset)` (positioned) | `io_context_cpo.h` |
| `bnio::async_write(provider, file, buf, offset)` | `provider.async_write(file, buf, offset)` (positioned) | `io_context_cpo.h` |
| `bnio::async_write_some(provider, file, buf, offset)` | `provider.async_write_some(file, buf, offset)` (positioned) | `io_context_cpo.h` |
| `bnio::async_poll` | `provider.async_poll(descriptor, mask)` | `io_context_cpo.h` |
| `bnio::async_resolve` | `provider.async_resolve(query, result_view)` | `io_context_cpo.h` |
| `bnio::ssl::async_handshake` | `stream.async_handshake(provider, type[, factory])` | `ssl/cpo.h` or `ssl.h` |
| `bnio::ssl::async_shutdown` | `stream.async_shutdown(provider)` | `ssl/cpo.h` or `ssl.h` |

Provider concepts:

```cpp
template <class Scheduler, class Source, class Buffer>
concept reads_bytes =
    bexec::scheduler<std::remove_cvref_t<Scheduler>> &&
    requires(Scheduler& scheduler, Source& source, Buffer&& buffer) {
      {
        async_read(scheduler, source, std::forward<Buffer>(buffer))
      } -> bexec::sender;
    };

template <class Scheduler, class Sink, class Buffer>
concept writes_bytes =
    bexec::scheduler<std::remove_cvref_t<Scheduler>> &&
    requires(Scheduler& scheduler, Sink& sink, Buffer&& buffer) {
      {
        async_write(scheduler, sink, std::forward<Buffer>(buffer))
      } -> bexec::sender;
    };

template <class Scheduler, class Acceptor>
concept accepts_connections =
    bexec::scheduler<std::remove_cvref_t<Scheduler>> &&
    requires(Scheduler& scheduler, Acceptor& acceptor) {
      { async_accept(scheduler, acceptor) } -> bexec::sender;
    };

// connects_stream, polls_descriptor, and resolves_dns follow the same shape;
// see include/bnio/io_context_cpo/concepts.h.

// Streaming descriptor I/O uses the same reads_bytes/writes_bytes concepts
// with async_io::descriptor_view as the source/sink type. Positioned calls
// take async_io::random_access_file plus an explicit offset argument and are
// bound by the CPO's own requires-clause, not by these concepts.
```

---
