# Layer 2: `bnio::async_io` — Platform-Neutral Vocabulary Types

Namespace `bnio::async_io`. Headers in `include/bnio/async_io/`.

The platform-neutral part of this layer defines **vocabulary types only**:
non-owning views and value types. The native sub-namespaces
(`linux_native`, `bsd_native`) additionally own the platform event-loop
contexts, which hold the native `io_uring` ring or `kqueue` descriptor.

### Non-Owning Views

#### `buffer_view`

```cpp
struct buffer_view {
    void* data = nullptr;
    std::size_t size = 0;
};
```

Plain aggregate. Copy copies pointer and size; the data is not owned.

#### `descriptor_view`

Non-owning wrapper around a native file descriptor (`int`). Destruction does
**not** close the descriptor. I/O on this view is **streaming**: every
operation transfers at the kernel file position and advances it.

#### `random_access_file`

Non-owning wrapper around a native file descriptor, constructible explicitly
from an `int` or a `descriptor_view`, with the same `native_handle()` /
`valid()` interface. I/O on this view is **positioned**: every operation takes
an explicit offset (no default) and leaves the kernel file position untouched.
Like `descriptor_view`, it owns nothing and destruction does not close the
descriptor.

#### Socket View Family

Socket-kind-specific non-owning views built on `socket_view`. Since the
local (AF_UNIX) split (see [local-socket-split.md](local-socket-split.md)),
their endpoint-taking contract is narrowed to network (IP) sockets; local
sockets have their own views:

| Type | Native Kind | Operations |
|------|-------------|------------|
| `socket_view` | Unspecified | Descriptor access only |
| `stream_socket_view` | `SOCK_STREAM` (IP) | `bind()`, `listen()`, `connect()`, `shutdown()`, socket options |
| `datagram_socket_view` | `SOCK_DGRAM` (IP) | `bind()`, `connect()`, endpoint queries; transfer is async-only |
| `local::stream_socket_view` | `SOCK_STREAM` (AF_UNIX) | `bind()`, `listen()`, `connect()`, `shutdown()`, endpoint queries |
| `local::datagram_socket_view` | `SOCK_DGRAM` (AF_UNIX) | `bind()`, `connect()`, `shutdown()`, endpoint queries; transfer is async-only |

Typed views hold the same fd value. Listening is a lifecycle state of a
stream socket, not a separate socket kind. Stream and datagram operations
remain distinct so stream partial I/O rules cannot be applied to a datagram.

### Value Types

| Type | Description |
|------|-------------|
| `async_io::ip::address` | IPv4 or IPv6 address |
| `async_io::ip::endpoint` | IP address + port number |
| `async_io::ip::tcp` | TCP protocol tag (v4/v6/any) |
| `async_io::ip::udp` | UDP protocol tag |
| `async_io::local::endpoint` | AF_UNIX endpoint (path / abstract / unspecified) |
| `async_io::local::stream_protocol` | AF_UNIX stream protocol tag |
| `async_io::local::datagram_protocol` | AF_UNIX datagram protocol tag |

These are copyable, self-contained value types.

### Native request contracts

Both native operation aggregates expose their request base and concrete
requests. A derived operation supplies the submission-error, stop and
receiver hooks. It checks admission before calling `try_complete(eager)`.
A true return leaves the terminal signed result in the operation. Otherwise
the worker takes the operation from the I/O queue and calls `prepare`.

- [`linux_native::io_uring_request_operation<Request>`](../../../include/bnio/async_io/linux/io_uring_operations/request_operation.h)
  calls `start_io(eager)` when present. A missing hook or a would-block
  result leads to an SQE. The [socket requests](../../../include/bnio/async_io/linux/io_uring_operations/socket_request.h)
  use `MSG_DONTWAIT` only for optional probes. Connect and send-to validate
  their destinations even with probing disabled. The [file requests](../../../include/bnio/async_io/linux/io_uring_operations/file_request.h)
  distinguish the stream sentinel from an explicit offset.
- [`bsd_native::kqueue_request_operation<Request>`](../../../include/bnio/async_io/bsd/kqueue_operations/request_operation.h)
  uses `start_deferred()` when provided and probing is disabled. Otherwise
  data requests call `start_io()`. The request can override `should_wait`
  for operations such as positioned reads that never wait. The worker
  registers through `kqueue_helper` and calls `perform_io()` after readiness.
  A poll only prepares the registration.

The base stores one request throughout retries. The request’s `set_value` hook
adapts a signed result to the sender's advertised completion, for example
a byte count, an accepted descriptor or connection status. The high-level
poll adapter provides this hook for the native poll request.

#### Raw Linux socket and file operations

Twelve operation classes use the same request types as the scheduler through
[`io_uring_raw_request_operation<Request, Receiver, AbortResult>`](../../../include/bnio/async_io/linux/io_uring_operations/raw_request_operation.h).
The adapter checks the receiver's stop token first. For a live operation,
`try_complete(false)` validates destinations and offsets without an eager
system call. The adapter posts validation errors to the CPU queue and
publishes valid requests to the I/O queue. The worker prepares the SQE
again on a transient `-EAGAIN`. The receiver gets
`set_value(std::error_code, int result, unsigned flags)` with the signed
result and flags from the final attempt. A context abort without a requested
token supplies `AbortResult` and zero flags.

| Operation names, omitting `io_uring_` and `_operation` | Request | AbortResult |
| --- | --- | --- |
| `accept` (both overloads) | `io_uring_accept_request` | −1 |
| `connect` | `io_uring_connect_request` | 0 |
| `recv`, `datagram_receive` | `io_uring_receive_request` | 0 |
| `send`, `datagram_send` | `io_uring_send_request` | 0 |
| `receive_from` | `io_uring_receive_from_request<ip::endpoint>` | 0 |
| `send_to` | `io_uring_send_to_request` | 0 |
| `read`, `random_access_read` | `io_uring_read_request` | 0 |
| `write`, `random_access_write` | `io_uring_write_request` | 0 |

The accept operation with a borrowed IP endpoint restores its address
capacity before each `prepare_with_peer()` call. It decodes the peer only
on success. A malformed peer resets the endpoint and leaves the accepted
descriptor intact. The receive-from request owns its `msghdr`, `iovec` and
address storage. If `update_remote_endpoint()` cannot decode the peer, it
resets the output endpoint. The raw operation preserves the successful CQE.
The typed sender reports `address_family_not_supported` and zero bytes.

Streaming and positioned `readv` and `writev` borrow an array of vectors.
`recvmsg` and `sendmsg` borrow a caller-supplied message. These six
operations prepare their own SQEs and opt into would-block retries through
the existing `io_uring_receiver_operation` base.

### `linux_native::io_uring_context` — Platform Event Loop

Within `bnio::async_io::linux_native`, `io_uring_context` owns a `base::ring`
and provides a single-threaded event loop. Under the **one-thread-one-uring**
model, each `io_context::run()` call constructs its own `io_uring_context`.
All workers in one high-level context share
an `io_uring_task_queue_state`. That state contains separate MPSC CPU and I/O
queues, the number of workers currently published as awake, the total number
of workers inside `io_context::run()` (`running_workers`, maintained by
`io_context` itself), the suspend worker-state
list (used by directed wakeup), and the two-phase stop state of the whole
worker group (`stop_requested`, tri-state `life_state`, Phase-2 hook). It
deliberately has no I/O count, batch threshold, explicit-drain flag, or
timer. A standalone
`io_uring_context` must likewise be given an externally owned task queue state
before `run()`.

Rings using `IORING_SETUP_SINGLE_ISSUER` are created with
`IORING_SETUP_R_DISABLED`. The owning run-loop thread enables its ring before
the first submission, making that thread the kernel-designated issuer even
when the context object was constructed elsewhere. When
`io_uring_context_options::enable_defer_taskrun` is `true` (default) and
`SQPOLL` is disabled, `SINGLE_ISSUER` rings are upgraded to
`IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG` with staged fallback
to `COOP_TASKRUN` (retaining `TASKRUN_FLAG`) and then bare flags on `-EINVAL`.
`base::ring::consume_ready_cqes()` flushes `IORING_SQ_TASKRUN` /
`IORING_SQ_CQ_OVERFLOW` via `get_events()` whenever `cq_ready() == 0`.

```cpp
class io_uring_context {
public:
    io_uring_context() noexcept;
    explicit io_uring_context(const io_uring_context_options& opts) noexcept;
    ~io_uring_context() noexcept;

    // non-copyable, non-movable (owns a ring and run-loop state)

    int queue_init(const io_uring_context_options& opts) noexcept;
    void queue_exit() noexcept;
    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] unsigned kernel_features() const noexcept;
    [[nodiscard]] static bool try_skip_nowait_probe(int fd, bool write) noexcept;
    static void record_nowait_unsupported(int fd, bool write) noexcept;
    void set_global_state(io_uring_task_queue_state* state) noexcept;

    // Sender factories
    [[nodiscard]] auto async_poll(descriptor_view descriptor,
                                   unsigned poll_mask);
    [[nodiscard]] auto async_resolve(dns_query query,
                                      dns_result_view result);
    [[nodiscard]] auto async_resolve(std::string_view host,
                                      std::string_view service,
                                      dns_result_view result);

    void notify_one_waiter() noexcept;
    [[nodiscard]] bool is_waiting() const noexcept;

    int post(io_uring_operation_base& op) noexcept;
    void publish_io(io_uring_io_operation_base& op) noexcept;
    void run() noexcept;
    [[nodiscard]] int enter_run_error() const noexcept;
    [[nodiscard]] int run_error() const noexcept;
    int stop() noexcept;
    [[nodiscard]] bool is_in_context() const noexcept;
};
```

Each context stores one normalized `io_uring_context_options` value instead of
copying its fields into separate members. Its single run thread is the only
owner of SQ preparation, submission, and CQ collection, so the Linux async-io
layer contains no ring mutex. Low-level senders publish an
`io_uring_io_operation_base` to one of the two I/O queues. There is no
public raw prepare, submit, or batch-submit interface. Only the run loop takes
I/O operations, fills SQEs, and calls the private ring-submission helper.

Every worker owns a **local I/O queue** next to its local CPU queue
(`io_uring_local_task_queue_state::io_head`). `publish_io()` takes the same
worker-local fast path as `post()`: an operation published from a callback
running on this context's run loop goes to the worker's own queue, and every
other publication goes to the shared MPSC I/O queue and wakes a worker.
`consume_io_tasks()` can prepare both local and shared I/O for one submit.
Only the owning worker pushes to or drains its local queue, so local
publication needs no lock, atomic operation or wakeup.
The queue links operations through the `next`
field inherited from `io_uring_operation_base`, the same intrusive link the
local CPU queue and the shared I/O queue use, because on io_uring
`io_next`/`io_prev` belong exclusively to the inflight doubly-linked list. The
kqueue backend links its I/O queues through `io_next` instead: an operation is
either queued or inflight, never both, so there `io_next` is free to double as
the queue link while `io_next`/`io_prev` together carry the inflight list.

SQ pressure is transient and is never retried inline. `prepare_io()` returns
`-EAGAIN` when `get_sqe()` finds no free slot; `consume_io_tasks()` then
submits the SQEs it already prepared and leaves the operations it could not
prepare in the run-loop-owned retry slot (`pending_io_retry_`), kept outside
every queue. The next run-loop pass retries that list in the original order
before popping any queue — no reversal, no re-push. On stop,
`drain_queued_io()` drains the retry slot together with the two I/O queues.
`arm_wake_polls()` follows the same rule: a full SQ makes it return `-EAGAIN`
immediately, and the run loop re-enters the ready-tasks phase, which re-arms
the poll on a later pass.

Every prepared SQE is immediately tracked on the worker's inflight list,
newest first. On an ordinary ring a positive short submit confirms an
oldest prefix. The worker submits the remaining SQEs before waiting. With
SQPOLL a nonnegative result confirms publication only, since the kernel
consumes entries asynchronously.

A zero count on an ordinary ring, or a transient error (`EINTR`, `EAGAIN`,
`EBUSY`, `ENOMEM`) gets one retry of the same SQ, without preparing another
copy of any request. Positive progress renews that retry. If the retry
stalls or an error is permanent, the worker stops submitting, collects
ready CQEs and closes its ring. An unsuccessful enter may already have
published the SQ tail, so a subsequent submit could otherwise replay a
request after its receiver ran.

A ready terminal CQE takes precedence. Unconfirmed requests receive the
submit error (`EAGAIN` for a repeated zero). Earlier inflight requests
without a terminal CQE are cancelled. If the SQ filled, a permanent error
also applies to the unprepared remainder of that batch. After a repeated
transient failure the worker cancels the remainder. A successful retry
keeps the remainder in its usual retry slot. The worker does not request
a group stop or change any peer's ring.

Each ready-task pass first drains CQEs to keep the completion ring from
overflowing. When the worker reaches I/O submission, it handles the retry
slot first, then local and shared queues while SQ space remains. After a
nonempty retry or local batch, the worker rechecks stop before taking the
next queue. A stop leaves later queues for cancellation and preserves the
single submit for prepared SQEs. Before blocking the worker publishes the
local waiting flag, decrements the shared awake count, and repeats the
CQE/CPU/I/O checks. A producer publishing after that transition wakes exactly
one sleeping worker through its per-worker wake channel (`wake_one_sleeping`),
falling back to the shared broadcast channel only when nobody is suspended.
This supplies low-load progress while busy workloads form batches naturally.

Wake channels come from two places: a per-worker channel opened by
`queue_init()` (`local_state()->wake_channel_`) for directed wakeups, and the
shared channel owned by the task queue state. Call
`io_uring_task_queue_state::open_wake_channel()` before starting workers.
It returns the eventfd open result directly. `wake_all_sleeping()` writes once.
While the context is active, a shared wake CQE drains that counter.
The worker re-arms the poll before blocking. Once `stopping` is published
the counter stays readable
for workers whose SQPOLL thread installs the poll late. The
[stop broadcast protocol](worker-scheduling.md#51-stop-broadcast-wake_all_sleeping)
orders the last drain with the terminal publication. Native cross-thread
publication (`notify_one_waiter()`) also uses the shared channel. The
`io_uring_context_options::event_fd` field is retained for API compatibility
but is not consulted by the implementation.

#### Internal submission contract

`post()` and `publish_io()` are internal submission APIs. They perform no
lifecycle gating at this layer: neither consults the shared stop state, and
both always enqueue. Gating happens one layer up, in the `io_context` queue
(`bnio::io_context::publish_io` / `publish_cpu`): it serializes against the
Phase-2 `complete_stop()` / `~io_context()` with `submit_lock` and accepts
only `life_state == none`. An `aborting` or `stopping` state refuses the
operation and the caller completes it inline, so a submission through that
layer never strands. A Phase-1 `request_stop()` does not reject publications;
only the Phase-2 transition does.

The async_io layer omits the gate because these are internal interfaces: it
assumes a correctly driven lifecycle. Anyone calling `post()` or
`publish_io()` directly must guarantee the context keeps running until every
submitted operation reaches a terminal receiver call (a `set_value` —
success, error, or `operation_canceled` — or a `set_stopped` on token
cancellation).

This layer also does not observe `io_context` stop. Token cancellation is
honored everywhere (a stopped branch that sees a cancelled receiver token
delivers `set_stopped()`), but a posted CPU task drained during a stop
delivers `set_value({})`, and `async_resolve()` runs and delivers its real
result. This is the intentional layering difference from the `io_context`
schedule sender, whose single observation point arbitrates the receiver
token first and otherwise reports `set_value(operation_canceled)` when the
context stopped. Only the high-level layer, which owns `life_state`, can
implement that not-yet-executed-work rule.

#### Error routing and delivery guarantees

Run-loop failures never strand operations. The phase machine routes fatal
errors — a failed wake-poll re-arm, a fatal `io_uring_enter` error, or a
failed `enter_run()` setup — through `finish_drain` (or, in `enter_run()`,
directly into `finish()`): drain ready CQEs and CPU tasks, abort remaining
inflight and shared-queued I/O, and deliver every completion before the
context reaches `finished`. Both `finish()` and `queue_exit()` complete a
pending Phase 2 first, so the timer aborts that Phase 2 stages are delivered
by the same drain. A fatal ring or wake-channel error therefore cannot exit
the loop with receivers left silent.

The [native receiver operation](../../../include/bnio/async_io/detail/receiver_operation.h)
checks for token cancellation at startup, including before reporting an
invalid positioned offset. Both platforms retain the signed result and flags
from the final attempt. A submission or registration error replaces an
earlier result with the negative errno and clears the flags, including on
rearm. Typed poll senders adapt the raw result and deliver a zero mask for
any error.

`complete_submit_stopped()` marks an abort. At delivery, an observed token
stop selects `set_stopped()`. Otherwise the receiver gets
`set_value(operation_canceled, ...)`. A kernel completion, even one with
`ECANCELED`, keeps its own status without a second token check.

An aborted accept always reports an invalid descriptor (`-1`), including the
raw Linux accept operation. A successful accept can legitimately return
descriptor zero. Other aborted raw operations report zero result and flags.
The higher-level requests use zero bytes for aborted reads and writes and
preserve prior progress on a composed transfer.

An SQ with no free slot delays the next wait until the kernel consumes
entries. A failed submit after the worker has prepared a wake poll follows
the [wake-poll retry rules](worker-scheduling.md#91-wake-poll-re-arm-policy-and-the-no-unbounded-block-invariant).
The worker never prepares a second copy of an unresolved poll.

A teardown guard at the top of `consume_io_tasks()` protects the
cancellation contract once the context is stopping or closing: I/O
operations consumed from the SQ-full retry slot or either I/O queue are
then cancelled through `drain_queued_io()` instead of
being prepared and submitted — with the ring going away, a submit failure
such as `EBADFD` would surface as a generic error where the contract
requires the stop channel, and the guard also implements the
not-yet-executed queued-work rule. The guard gates only the
stopping/closing state; the normal run path is unchanged. kqueue
`consume_io_tasks()` carries the same teardown guard
(`kqueue_context::consume_io_tasks()`): an `EV_ADD` during teardown would
arm a new event filter and let an operation published while `finish()`
drains its queues run for real, so on kqueue too the drained operations
are routed through the stop channel instead of being registered. See
[`lifecycle.md`](../lifecycle.md) for the full teardown rules.

On forced exit, including an unclean `queue_exit()`,
[`retire_ring()`](../../../src/async_io/linux/io_uring_context_cqe.cpp)
first collects ready CQEs. If requests remain, `cancel_inflight()` drives
the same collector through two stages.

1. `cancel_inflight_sync()` tries synchronous cancellation when supported
   by liburing. It retries an interrupted registration and drains the CQ
   even if registration fails. Registration leaves the SQ untouched. After
   a fatal loop error the worker stops here to avoid replaying the SQ.
2. On a working ring, `cancel_one_inflight()` targets the current list head.
   SQPOLL normally starts here to put cancellation behind the original
   requests. Only one cancel SQE with null user data can be outstanding.
   The worker waits for both its acknowledgement and the target CQE, in
   either order. Even `-ENOENT` or `-EALREADY` on the cancellation requires
   accounting for the target.

In both stages `finish_cancel_cqe()` routes a cancelled operation through
the stop path. Concurrent completions retain their actual results, including
accepted descriptors. Wake tags never identify user operations.

The worker closes the ring before delivering these cancellations. If
the ring cannot complete cancellation, it applies the fallback rules
above to unresolved requests. Each aborted operation's `execute()`
delivers `set_stopped()` for a cancelled token or
`set_value(operation_canceled, ...)` otherwise. Explicit teardown leaves
the shared state bound.

### `io_uring_context_options`

```cpp
struct io_uring_context_options {
    unsigned entries = 256;
    unsigned setup_flags =
        IORING_SETUP_COOP_TASKRUN |
        IORING_SETUP_SINGLE_ISSUER |
        IORING_SETUP_R_DISABLED;
    unsigned cqe_batch_window = 64;
    unsigned wait_spin_count = 4;
    unsigned cqe_inline_completion_threshold = 64;
    unsigned local_queue_threshold = 0;
    bool enable_sqpoll = false;
    unsigned sqpoll_thread_cpu = 0;
    unsigned sqpoll_idle_ms = 1000;
    int event_fd = -1;
    unsigned cpu_batch_interval = 0;
};
```

`set_global_state()` is a non-thread-safe setter that must receive externally
owned shared state before work is published or `run()` is called.
Keep the state alive through [destruction or explicit unbinding](../lifecycle.md#native-shared-state-lifetime).
`io_context` owns one such state and calls the setter for every native
worker. Direct users of `io_uring_context` must supply their own state.

CPU operations derive from `io_uring_operation_base`. I/O operations add the
prepare contract and reuse the base class's intrusive link:

```cpp
class io_uring_operation_base {
public:
    io_uring_operation_base* next = nullptr;
    int result = 0;
    unsigned flags = 0;

    // non-copyable, non-movable (intrusive list node)

    virtual ~io_uring_operation_base() = default;
    virtual void execute() noexcept = 0;
};

class io_uring_io_operation_base : public io_uring_operation_base {
public:
    virtual void prepare(base::submission_queue_entry& sqe) noexcept = 0;
    virtual void complete_submit_error(int result) noexcept = 0;
    virtual void complete_submit_stopped() noexcept = 0;
    [[nodiscard]] virtual bool rearm_on_eagain() const noexcept { return false; }

    io_uring_io_operation_base* io_next = nullptr;
    io_uring_io_operation_base* io_prev = nullptr;
};

// Selected members, including those inherited from io_uring_queue_base.
struct io_uring_task_queue_state {
    int open_wake_channel() noexcept;
    [[nodiscard]] bool drain_cpu_all() noexcept;
    [[nodiscard]] bool drain_io_stopped() noexcept;
    std::atomic<io_uring_operation_base*> cpu_head;
    std::atomic<io_uring_io_operation_base*> io_head;
    std::atomic<std::size_t> awake_workers;
    std::atomic<std::size_t> running_workers;   // total workers inside io_context::run() (maintained by io_context)
    io_uring_worker_state_list workers;     // sleeping workers for directed wake
    std::atomic<int> stop_requested{0};     // Phase-1 request: 0 = none, 1 = requested
    using complete_stop_fn = void (*)(void*) noexcept;
    complete_stop_fn complete_stop = nullptr;   // idempotent Phase-2 hook
    void* complete_stop_owner = nullptr;
    std::atomic<int> life_state{0};  // stop-transition state: none 0, aborting 1, stopping 2
    void* timeout_heap = nullptr;
    try_fetch_timeout_fn try_fetch_timeout_operations = nullptr;
    try_fetch_timeout_fn fetch_before_wait = nullptr;
    bnio::base::wake_channel wake_channel_;     // wake_all_sleeping() terminal wake + native notify_one_waiter
    std::mutex submit_lock;                     // orders stopping, submissions and shared wake drains
};
```

Both backends inherit the two drain methods from the same
[`task_queue_state`](../../../include/bnio/async_io/detail/task_queue.h)
template. Each method claims one batch with an acquire exchange and
returns whether it found work. CPU tasks execute their selected completion.
Queued I/O takes the stopped path before execution. Neither method holds
the submission lock during delivery.

The stop state belongs to the worker group. Phase 1 is the plain
`stop_requested` flag; Phase 2 is the `life_state` CAS through none →
aborting → stopping. A worker that observes either the request or a Phase-2
state drives the hook: `should_finish()`, `finish()`, `queue_exit()`, and
`consume_io_tasks()` call it before acting on the stop state. The gate
`closing_requested()` is true only at `stopping` (2). Every worker treats
`stopping` as the signal to finish, including a worker racing with late
registration.

Parking is a two-stage publication. The worker first marks its local state as
waiting, then decrements `awake_workers`. It rechecks CQEs and CPU work and
checks for timer and I/O work before blocking. If work appeared, it
unlinks itself, increments `awake_workers` and resumes. A producer that sees
a waiting worker writes that worker's eventfd, closing the lost-wakeup window
without a timer. Each worker owns a **per-worker** wake channel for directed
wakeup (one sleeping worker is enough for a single publication), plus the
shared channel used for the stop hint and as a fallback when nobody is
suspended. CPU-task fetching (`fetch_cpu_task()` → local → shared) and
the suspend worker-state list are shared with the kqueue backend;
see [`worker-scheduling.md`](worker-scheduling.md).

### Linux file probes

The file request validates its offset first. An eligible eager probe calls
`io_uring_context::try_skip_nowait_probe(fd, write)`. A matching hint
consumes one skip and sends this request to the ring. If the syscall
returns `EOPNOTSUPP`, `record_nowait_unsupported(fd, write)` sets the next
31 skips on the active worker. A different descriptor or direction clears
the hint. A non-eager request neither probes nor consumes a skip.

The existing current-context pointer selects the worker. Each context
owns its own hint and resets the budget on `queue_init()`. A nested run
therefore preserves the outer budget. The hint never owns a descriptor.

### `bsd_native::kqueue_context` — Passive Readiness Event Loop

The BSD backend uses the same CPU/I/O publication split. A
`kqueue_task_queue_state` owns separate MPSC heads, `awake_workers` /
`running_workers` (the latter maintained by `io_context::run()`), the
suspend worker-state list, and the
worker-group two-phase stop state (`stop_requested` plus tri-state
`life_state`: none 0, aborting 1, stopping 2). Local CPU and I/O queues
are non-atomic in all modes — both are owned exclusively by the worker
thread.

```cpp
class kqueue_context {
public:
    int queue_init(const kqueue_context_options& opts = {}) noexcept;
    void queue_exit() noexcept;
    [[nodiscard]] bool is_open() const noexcept;
    void set_global_state(kqueue_task_queue_state* state) noexcept;

    int post(kqueue_operation_base& op) noexcept;
    void publish_io(kqueue_io_operation_base& op) noexcept;
    void notify_one_waiter() noexcept;
    [[nodiscard]] bool is_waiting() const noexcept;

    void run() noexcept;
    [[nodiscard]] int enter_run_error() const noexcept;
    [[nodiscard]] int run_error() const noexcept;
    int stop() noexcept;
    [[nodiscard]] bool is_in_context() const noexcept;
};
```

The worker normalizes `event_batch_window == 0` to one event.
When the count exceeds the `int` range of `kevent()` or the event array
would exceed `PTRDIFF_MAX` bytes, `queue_init()` returns `-EINVAL` before
allocating the event buffer. A caller can correct the options and retry.

`queue_init()` opens the kqueue and prepares both ends of its private
wake pipe for nonblocking use. A partial failure closes the new resources
and returns the negative errno. A native caller binding shared state must
also call `kqueue_task_queue_state::open_wake_channel()` before `run()` and
observe the [shared state lifetime](../lifecycle.md#native-shared-state-lifetime).
The method records the pipe result in `wake_open_error`. On entry each
worker checks that result before registering the shared and local filters.
A failed registration triggers a drain before `run()` returns. Read
`enter_run_error()` afterwards to obtain the negative errno. Both native
backends also provide `run_error()`, which includes fatal errors during
the loop. A failed `kevent()` wait other than `EINTR` ends the worker
through the finish drain. An empty event batch is still a normal return.

A standalone context has no shared state at `run()` entry. It makes one
extra registration for `(wakeup_ident, EVFILT_USER)` with `EV_CLEAR`
before it can publish a wait. Other filters can use the same number.
Shared workers use their group pipe and skip this registration.

Native kqueue releases wake filters on close. When built with libkqueue,
the worker explicitly removes the pipe filters at the end of the drain,
including after a partial startup. The compatibility library can process
close asynchronously, after the descriptor numbers have been reused.
Cleanup leaves the original registration or wait error intact.

Starting readiness-backed work only publishes a
`kqueue_io_operation_base`. The run-loop thread is the sole owner of
`kqueue_helper` preparation, `kevent()` registration, and the active
registration table. The backend consequently exposes no public `prepare()`,
`submit()`, or batch-submit API and has no submission or registration mutex.

The helper rejects negative file descriptors with `EBADF` before converting
them to unsigned `kevent` identifiers. A failed read, write or poll preparation
creates no filters. Poll reports a zero mask and the worker delivers the error
through its normal completion queue. Descriptor zero remains valid.

The default kqueue policy registers the first nonempty I/O batch, local
before shared. When periodic checks are enabled, the worker can also
register a shared batch after a local one. It rechecks stop before taking
that second batch, as described in the
[shutdown rules](../lifecycle.md#why-both-consume-loops-refuse-new-io-past-the-stop-observation).

Immediately before a blocking `kevent()` call, the worker marks itself
waiting, updates the shared awake count, and rechecks events, CPU work,
I/O work, and shutdown. Producers that observe a waiting worker wake
one worker through its per-worker wake channel. The shared wake channel
provides a best-effort fallback on kqueue.
Worker sleep/wake and the suspend worker-state list are shared with the
io_uring backend — see
[`worker-scheduling.md`](worker-scheduling.md).

Each `(ident, filter)` queue has one armed head. On a readiness event the
worker removes that filter, detaches the head and arms its successor before
attempting I/O. The operation remains inflight while its node is detached.
Only a node with no successor and either an armed filter or a predecessor
can be the queue tail.

On `EAGAIN` or `EWOULDBLOCK`, the worker appends the detached node behind
any remaining waiters. An empty queue needs a fresh `EV_ADD`. A failed
registration completes the operation once with the registration error.
When a poll waits for both read and write readiness, losing one filter
can also remove the head of the other queue. The worker detaches both
nodes before promoting either successor. It keeps at most two pending
heads for that descriptor and handles further failures in a loop.
After a successful retry registration the operation remains pending and
can still be cancelled by Phase 2. Poll operations translate readiness
to poll masks without issuing a data syscall.

---
