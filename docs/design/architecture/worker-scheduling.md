# Worker Scheduling: Suspend-List Registry and Directed Wakeup

This document describes how `bnio` schedules CPU work across the threads that
call `io_context::run()`. It covers the worker suspend list, the unified
`fetch_cpu_task()` path, and the directed (single worker) wakeup used by the
`io_context` publish paths.

Workers share published batches. They never inspect one another's private
queues. This keeps the local queue operations free of atomics and avoids
a global lock on the idle path. It does not guarantee an even division of
work. Both backends use the same suspend-list protocol. Examples use the
kqueue names and call out backend differences where they matter.

## 1. Problem statement

### 1.1 Fairness

A worker that drains the shared CPU queue with one `pop_cpu_all()` takes the
whole queue into its own stack before executing anything. With many workers
this is unfair: the first worker to check hoards all tasks, and every other
worker goes idle. Measurements on 8 workers showed a single worker consuming
100% CPU while the rest sat at 0%.

### 1.2 Thundering herd

The original wake path wrote the shared `wake_channel_` once; every worker
with read interest registered on that fd could wake up and race to pop the
queue, even though only one task was published.

### 1.3 Use-after-free

Workers create their local task state inside the native context they own.
When `run()` returns, the context (and its `local_state_`) is destroyed. A
publisher that wakes a worker must never touch a `local_state_` after its
owning worker has exited — otherwise it dereferences freed memory.

## 2. Data structures

### 2.1 `local_task_queue_state` — per-worker state

```cpp
struct kqueue_local_task_queue_state {
  void push_cpu(kqueue_operation_base& operation) noexcept;
  [[nodiscard]] kqueue_operation_base* pop_cpu_all() noexcept;
  kqueue_operation_base* cpu_head;                 // plain pointer, not atomic

  void push_io(kqueue_io_operation_base& operation) noexcept;
  [[nodiscard]] kqueue_io_operation_base* pop_io_all() noexcept;
  kqueue_io_operation_base* io_head;               // plain pointer, not atomic

  kqueue_local_task_queue_state* prev;            // doubly-linked list links
  kqueue_local_task_queue_state* next;
  bnio::base::wake_channel wake_channel_;         // per-worker directed wake
};
```

The local CPU queue is a plain LIFO head pointer: it is pushed only by the
worker thread itself (`post()` with `current_context_ == this`, timer and I/O
completion staging inside the run loop) and popped only by the same worker
during fetch. No remote thread ever touches it, so push is a plain head
insert and `pop_cpu_all()` is a plain read-and-clear — no CAS, no `exchange`,
no acquire/release fences on the hot path.

The local I/O queue is the same kind of plain LIFO head pointer (see §7):
`publish_io()` pushes to it only when the caller is this worker's own run-loop
thread, and `consume_io_tasks()` is its only popper. That is what makes it
safe without a lock, an atomic, or a wakeup — the publisher is the thread that
drains the queue — and what keeps an operation on the worker that owns the
connection. The two backends link it through different fields: kqueue uses
`io_next`, io_uring uses the `next` field inherited from
`io_uring_operation_base`, because on io_uring `io_next`/`io_prev` belong
exclusively to the inflight doubly-linked list.

### 2.2 `worker_state_list` — the suspend list

```cpp
struct kqueue_worker_state_list {
  std::mutex lock;                              // guards the list + node lifetime
  kqueue_local_task_queue_state* head;
  kqueue_local_task_queue_state* cursor;        // round-robin cursor for wake_one_sleeping()
};
```

The lock and the list head live in the same struct so that every operation on
the list takes exactly the lock that owns it. There is no way to touch a list
node without holding its lock — that is what makes node lifetime safe.

### 2.3 The shared state

`kqueue_task_queue_state` owns the suspend list plus the existing shared
queues:

```cpp
struct kqueue_task_queue_state {
  std::atomic<kqueue_operation_base*> cpu_head;      // shared MPSC CPU queue
  std::atomic<kqueue_io_operation_base*> io_head;    // shared MPSC I/O queue
  std::atomic<std::size_t> awake_workers;            // workers not blocked in the poller
  std::atomic<std::size_t> running_workers;          // worker slots admitted by io_context::run()
  kqueue_worker_state_list workers;                  // sleeping workers (directed-wake targets)
  std::atomic<int> stop_requested;                   // Phase-1 stop request
  int wake_open_error;                               // shared pipe open result, set before workers start
  using complete_stop_fn = void (*)(void*) noexcept;
  complete_stop_fn complete_stop;                    // idempotent Phase-2 hook
  void* complete_stop_owner;
  std::atomic<int> life_state;                       // stop-transition state: 0 none, 1 aborting, 2 stopping
  bnio::base::wake_channel wake_channel_;            // stop hint + native notify_one_waiter
  std::mutex submit_lock;                            // publish/Phase-2 publication serialization
};
```

Under the shutdown mutex, `io_context::run()` checks whether a joiner
has sealed entry. If entry is still open, it increments `running_workers`
before opening the native queue. That slot covers startup, active work,
sleep and native teardown. A failed startup also releases its slot.
The last worker can exchange its slot for a counted fallback drain under
the same mutex. The [join barrier](../lifecycle.md) waits for both worker
slots and concurrent drains to reach zero before sealing entry.

`awake_workers` tracks native workers outside the sleep handshake. The
publish path compares it with `running_workers` to decide whether to
look for a sleeper (§5).

## 3. The fetch path: `fetch_cpu_task()`

The ordinary CPU fetch takes the entire first nonempty batch. A standalone
kqueue context has only a local queue.

```cpp
kqueue_operation_base* kqueue_context::fetch_cpu_task() noexcept {
  if (auto* operations = local_state_.pop_cpu_all()) {
    return operations;
  }
  return global_state_ ? global_state_->pop_cpu_all() : nullptr;
}

bool kqueue_context::run_cpu_batch() noexcept {
  return execute_tasks(fetch_cpu_task());
}
```

`execute_tasks()` saves the next link and clears it before calling each
operation. A callback can release the current operation or reuse its
storage. Work it posts is picked up by a later fetch.

### Optional checks during CPU work

With the default `cpu_batch_interval = 0`, continuous CPU work can starve
timers and queued I/O. Continuous local work can also starve shared CPU
tasks. A positive interval counts consecutive ready passes in which
`run_cpu_batch()` found work. The first batch counts whether it came from
the local or the shared queue. An empty fetch resets the counter.

At the interval the worker resets its counter and checks for stop. If it
can continue, it directly takes one extra shared CPU batch if available,
checks for stop again, then checks timers and I/O independently. The
extra batch, spin checks, sleep rechecks and shutdown drains do not count
towards the next interval. Nothing preempts a callback or splits a batch.
The option offers opportunities to check other sources without bounding
completion latency. See §7 for the I/O queues on each backend.

## 4. Sleep/wake transitions

### 4.1 `begin_wait()` — enter the suspend list

When a worker decides to block in the native poller, it links itself into the
suspend list **before** calling the blocking syscall, so a publisher can find
it there.

```cpp
void kqueue_context::begin_wait() noexcept {
  run_state_.waiting.store(true, std::memory_order_release);
  if (global_state_ == nullptr) return;
  {
    std::lock_guard<std::mutex> guard(global_state_->workers.lock);
    kqueue_link_local_state(global_state_->workers, &local_state_);
  }
  global_state_->awake_workers.fetch_sub(1, std::memory_order_acq_rel);
}
```

### 4.2 `end_wait()` — leave the suspend list

The worker unlinks on every exit from the wait path. It can already
have run CPU callbacks while rechecking work on the suspend list.
The `waiting` flag surrounds the link and unlink operations, so observing
it alone cannot establish that the worker is on the list.

```cpp
void kqueue_context::end_wait() noexcept {
  if (global_state_ != nullptr) {
    {
      std::lock_guard<std::mutex> guard(global_state_->workers.lock);
      kqueue_unlink_local_state(global_state_->workers, &local_state_);
    }
    global_state_->awake_workers.fetch_add(1, std::memory_order_acq_rel);
  }
  run_state_.waiting.store(false, std::memory_order_release);
}
```

### 4.3 Lock ordering

Publishers take `submit_lock` before the suspend-list lock when waking a
worker. No worker takes `submit_lock` while holding the list lock. Phase 2
publishes `stopping` under `submit_lock` and releases it before broadcasting.
Linux shared wake drains use only `submit_lock`. The kqueue broadcast walk
uses only the list lock. `request_stop()` takes neither lock.

## 5. Directed wakeup: `wake_one_sleeping()`

The shared `wake_channel_` carries the Phase-1 stop request and, inside the
backend `wake_all_sleeping()` of §5.1, the Phase-2 shared stop write; it also
serves as the fallback when nobody is suspended. Both backends expose that
Phase-2 wake as `kqueue_task_queue_state::wake_all_sleeping()` (BSD) and
`io_uring_task_queue_state::wake_all_sleeping()` (Linux), and
`io_context::complete_stop()` calls it unconditionally. On kqueue that stop
write is only a best-effort hint, not a reliable broadcast: every worker
registers the same read fd with `EVFILT_READ | EV_CLEAR`, so the first worker
to drain the pipe can cause another sleeper's pending `EV_CLEAR` event to be
dropped when its `kevent()` returns to an empty pipe. The authoritative
kqueue stop broadcast is the directed part of `wake_all_sleeping()` (§5.1),
which Phase 2 calls after publishing `stopping`; on io_uring the shared write
alone is the whole broadcast. The shared channel is also written by the
native contexts' own cross-thread publication path:
`kqueue_context::notify_one_waiter()` / `io_uring_context::signal_eventfd()`
(`post()`/`publish_io()` from a foreign thread) write the shared channel
directly, targeting every suspended worker rather than just one; a publish
only needs one worker to drain the queue, so best-effort delivery is
sufficient there. Directed wakeup targets the `io_context`-level publish paths
(`publish_cpu()`, `publish_io()`, their deferred variants, timer wakeups),
where exactly one sleeping worker is enough. Each worker bound to shared
state therefore listens to **two** wake sources:

1. The **per-worker** `wake_channel_` carries directed wakes and the kqueue
   Phase-2 broadcast.
2. The **shared** `wake_channel_` carries the stop hint, the Linux Phase-2
   broadcast, fallback writes and native `notify_one_waiter` calls.

On kqueue both fds are registered with `EVFILT_READ | EV_CLEAR` in
`enter_run()` and distinguished by their `udata` sentinel in
`process_event()`. On io_uring both fds get an `IORING_POLL_ADD` SQE with
separate user-data sentinels.

```cpp
bool kqueue_task_queue_state::wake_one_sleeping() noexcept {
  kqueue_worker_state_list& suspend = workers;
  std::lock_guard<std::mutex> guard(suspend.lock);

  // Validate the cursor is still in the list, else restart from the head.
  kqueue_local_task_queue_state* start = suspend.head;
  if (suspend.cursor != nullptr) {
    kqueue_local_task_queue_state* scan = start;
    while (scan != nullptr && scan != suspend.cursor) scan = scan->next;
    if (scan != nullptr) start = suspend.cursor;
    else suspend.cursor = nullptr;
  }
  if (start == nullptr) return false;

  (void)start->wake_channel_.wake();   // directed: only this worker wakes
  suspend.cursor = start->next;        // rotate for fairness
  return true;
}
```

`io_context::wake_one_sleeping_locked()` (called from `publish_cpu()`,
`publish_io()`, and timer wakeups) prefers the directed wake and falls back to
the shared wake channel only when nobody is suspended:

```cpp
void io_context::wake_one_sleeping_locked() noexcept {
  if (!accepts_shared_work()) {
    return;
  }

  // Skip the list lookup when the counts indicate no sleepers.
  if (global_state_.awake_workers.load(std::memory_order_acquire) >=
      global_state_.running_workers.load(std::memory_order_acquire)) {
    return;
  }

  if (!global_state_.wake_one_sleeping()) {
    wake_locked();   // no directed target, try the shared channel
  }
}
```

The two loads give an advisory estimate. A worker entering the native
loop already has a slot, so startup can cause an extra list lookup. A
worker entering sleep may still count as awake. It rechecks the queues
after decrementing the count and before blocking.

The directed write is safe against the worker's destruction because the
worker unregisters under the suspend list lock before its context is
destroyed: `wake_one_sleeping()` holds that lock for the whole write, so it
can never write a channel that is about to be closed.

### 5.1 Stop broadcast: `wake_all_sleeping()`

Both backends expose the stop broadcast on their shared backend state:
`kqueue_task_queue_state::wake_all_sleeping()` (BSD) and
`io_uring_task_queue_state::wake_all_sleeping()` (Linux).
`io_context::complete_stop()` calls it unconditionally after publishing
`stopping`; only the implementations differ.

The authoritative stop broadcast on kqueue is directed. Its implementation
writes the shared channel first as a hint, then holds the suspend list lock
and writes every sleeping worker's per-worker channel exactly once:

```cpp
void kqueue_task_queue_state::wake_all_sleeping() noexcept {
  // The shared write is only a hint on kqueue; directed writes are
  // authoritative.
  (void)wake_channel_.wake();
  // The list lock also guards node lifetime, so a write cannot race a
  // channel close/destroy.
  std::lock_guard<std::mutex> guard(workers.lock);
  for (kqueue_local_task_queue_state* node = workers.head; node != nullptr;
       node = node->next) {
    (void)node->wake_channel_.wake();
  }
}
```

The kqueue broadcast takes only `workers.lock`. Phase 2 has already
released `submit_lock` after storing `stopping`. The walk starts at
`workers.head` and leaves `workers.cursor` unchanged so the next directed
wake keeps its place in the rotation. A full pipe already contains a
wake, so `EAGAIN` needs no retry.

Phase 1 (`request_stop()`) writes only the shared channel to stay
lock-free and async-signal-safe. A worker that receives the hint can
drive Phase 2. The winner of the `life_state` CAS sends the per-worker
wakes above, including to sleepers that missed the shared hint.

On Linux, Phase 2 writes the shared eventfd once, outside `submit_lock`.
All rings watch one counter. One write can notify several installed polls,
but one successful read clears the whole accumulated count.

With SQPOLL, `io_uring_submit()` may return before the kernel installs a
worker's `IORING_POLL_ADD`. That worker may already have checked for stop
and entered `io_uring_enter`. If a peer reads the last wake first, the
late poll sees an empty counter and the worker can block indefinitely.

`drain_shared_wake()` therefore holds `submit_lock` across the terminal
state check **and the read**. This gives two possible orders.

- The reader runs first. It finishes reading before `complete_stop()` can
  publish `stopping` and issue the final write.
- The publisher runs first. A worker seeing `stopping` skips both the read
  and the re-arm. The counter stays readable for late polls.

Checking before taking the lock would leave a gap between the check and
the read. While holding it the reader only inspects `life_state`. Calling
`should_finish()` here could drive Phase 2 and try to take the same lock
again. At `none` and `aborting`, re-arming happens after unlocking.
Directed wake handling and `request_stop()` take no additional locks.

### 5.2 Timer wakeups: `wake_one_if_all_workers_sleeping()`

Timer deadlines are delivered by each worker's blocking timeout: a worker
blocked in `io_uring_enter` / `kevent()` with a timeout wakes itself when its
deadline arrives. So a new or earlier timer deadline only needs to wake a
worker when **every** worker is already blocked (their armed timeouts would
fire too late). An awake worker is responsible for checking the heap before
it sleeps.

A Linux worker counts as awake while setting up its wake polls. If that
setup fails or a later ring error ends the loop, the worker may leave
without arming the new deadline. After its final drain,
`leave_awake_worker()` decrements the count. On the transition to zero
with an active timer service, it wakes one sleeper under `submit_lock`.
This pairs with the publisher's check below. A publisher that already
relied on the departing worker is covered by the handoff. A later publisher
sees the updated count. As in ordinary publication, the suspend-list lock
comes second and no timer lock is held. Phase 2 handles its own wakeups.

```cpp
void io_context::wake_one_if_all_workers_sleeping() noexcept {
  std::lock_guard<std::mutex> guard(global_state_.submit_lock);
  if (global_state_.awake_workers.load(std::memory_order_acquire) != 0) {
    return;
  }
  wake_one_sleeping_locked();
}
```

One worker can install the earlier deadline or collect the ready list.
Timer mutations request this check when the next deadline becomes earlier
or cancellation stages completions. Starting a wait on an inactive timer
or with an already stopped token also makes work ready immediately, even
though the heap deadline stays the same.

## 6. Lifecycle: unregister

```cpp
void kqueue_context::unregister_local_state() noexcept {
  if (global_state_ == nullptr) return;
  // Unlink from the suspend list if the worker is still linked there (a
  // run() that exits through the normal wait path already unlinked in
  // end_wait()).
  std::lock_guard<std::mutex> guard(global_state_->workers.lock);
  if (kqueue_local_state_in_list(global_state_->workers, &local_state_)) {
    kqueue_unlink_local_state(global_state_->workers, &local_state_);
  }
}
```

`unregister_local_state()` runs after the run loop exits, **before** the
native context (and its `local_state_`) is destroyed. This ordering is the
foundation of the UAF guarantee: any thread holding the suspend list lock is
either before unregister (node alive) or after it (node already unlinked and
no longer reachable).

## 7. I/O handling

A worker publishes local I/O when running a callback on its own context.
Other publishers use the shared queue. Each pop transfers an entire batch.

| Backend | I/O source order per pass |
|---|---|
| io_uring | SQ-full retry slot, local, shared. Stop collecting when a batch leaves an unprepared remainder. |
| kqueue, default | First nonempty queue, local first. |
| kqueue, periodic checks | Local, then shared. |

Before switching sources after a nonempty batch, both backends
[recheck stop](../lifecycle.md#why-both-consume-loops-refuse-new-io-past-the-stop-observation).
If a stop is observed the next queue stays available for cancellation.
Neither worker steals another worker's local batch.

The defer scheduler bypasses this locality by construction: operations
initiated through `io_context::get_defer_scheduler()` — `schedule()` and every
I/O factory — publish through `io_context::publish_cpu_deferred()` /
`io_context::publish_io_deferred()`, which never take the worker-local fast
path even when the caller runs on the worker's own run-loop thread; they
always enqueue on the shared queue inside the `submit_lock` critical section.
The wakeup protocol is unchanged: the global publication is paired with
`io_context::wake_one_sleeping_locked()`, which directs a wake to exactly one
sleeping worker through its per-worker wake channel and falls back to the
shared wake channel when nobody is suspended.

Standalone kqueue contexts have only local queues. Their owner can still
receive `stop()` from another thread. While the worker advertises a wait,
`stop()` triggers its registered user event. Otherwise it writes the
private pipe so an early signal survives until the read filter is installed.
The queues themselves remain single-threaded.

The io_uring backend has no standalone mode. When the submission queue is
full, `consume_io_tasks()` stashes the operations it could not prepare in a
retry slot owned by the run-loop thread (`pending_io_retry_`), so the next
run-loop pass retries them before popping any queue instead of retrying inline
or pushing them back onto the local I/O queue. Note the ordering consequence:
the retry slot takes strict priority over I/O published after the SQ filled —
with the old local-queue parking, operations pushed onto the local queue behind
the parked batch would have been handled first.

The retry-slot contract on submit failure: a failed submit fails only the
operations that took part in it. Operations already prepared into SQEs inherit
the submit's errno through `fail_io_list()`; the unprepared remainder never
reached an SQE, so it must not be handed an errno it did nothing to produce.
The remainder keeps its retry-slot turn whenever the submit error is one the
next pass can plausibly clear — `EINTR`, `EAGAIN`, `EBUSY`, or `ENOMEM` (the
transient submit errors of `io_uring_enter(2)`). Any other submit error fails
the remainder with the same errno instead of re-queueing it: a ring that
rejects every submit would otherwise spin the retry slot forever without ever
reaching the fatal-error routing.

## 8. Why the structure is shaped this way

- **Lock and list head in one struct.** Every traversal is
  `lock(list) { walk list }` — there is no invariant that depends on which
  other list the same node might also be in.
- **One list instead of two.** The run list existed only for work stealing;
  without stealing, a worker's local state is never touched by remote threads
  while it runs, so only sleeping workers need to be reachable. A single
  suspend list halves the lock traffic on every sleep/wake transition.
- **Doubly-linked with a per-list lock.** Unlinking a node is O(1) given the
  `prev` link, which matters for `begin_wait()`/`end_wait()`/unregister on a
  per-publish or per-wake path.
- **Round-robin fairness via cursor.** The suspend list keeps a `cursor` so
  `wake_one_sleeping()` resumes after the last woken worker. Head insertion
  never invalidates it (existing node addresses do not move), and the cursor's
  validation scan handles the only invalidation case — the cursor's node being
  unregistered.
- **Non-atomic local queue.** Because no remote thread ever reads the local
  CPU queue, its head is a plain pointer. Push and pop are single
  read-modify-write of one pointer with no atomics or fences.

## 9. Run-loop integration

A ready pass first collects native completions. It then tries the CPU
fetch and [optional periodic checks](#optional-checks-during-cpu-work).
After an empty CPU fetch the worker checks timers, then queued I/O in the
order described in §7. Finding work returns it to the ready phase. With
no work it checks for shutdown before spinning or sleeping.

The worker calls `begin_wait()` before its final checks so publishers can
find it. It can collect events, run a CPU batch or prepare I/O while still
linked. It also takes a [final timer snapshot](../timer.md) to choose the
native timeout. New work or a stop can end the wait path before the
blocking call. In either case `end_wait()` removes the worker from the
list before the next phase.

On an interrupted blocking `kevent()`, the worker checks for shutdown,
including a stop requested by a signal handler. An unbounded wait can
retry in place if the worker must keep running. A finite wait returns
to the ready phase to [recompute its timeout](../timer.md#passive-deadline-integration).

For shutdown, see [the I/O batch boundary](../lifecycle.md#why-both-consume-loops-refuse-new-io-past-the-stop-observation)
and the rules for delivering queued and inflight work.

### 9.1 Wake-poll re-arm policy and the no-unbounded-block invariant

`arm_wake_poll(fd, user_data, pending_flag)` returns 1 for a submitted or
already pending poll, 0 when native stop prevents submission, and a negative
errno on failure. A pending poll may still be in the submission queue.
`enter_run()` submits both polls. CQE collection normally re-arms each poll
after draining its channel, except for the terminal shared wake described
in §5.1. The worker checks both submissions again before blocking.

There is no inline retry anywhere: `arm_wake_poll()` returns as soon as
submission fails. Every failure in the wait path is classified at the single
policy point in `wait_for_io_work()` (a re-arm failure while collecting an
eventfd CQE is deliberately not terminal there — it is re-handled by that same
point, so transient pressure never half-closes the context):

- `-EAGAIN` is transient SQ pressure (typically SQPOLL, where only the kernel
  poll thread frees SQ slots): the poll is not armed, so the worker never
  blocks — it returns to the ready-tasks phase and a later pass re-arms
  successfully.
- Any other negative return is a fatal re-arm failure (e.g. a closed wake
  channel) and routes through the finish drain, which aborts and delivers
  every operation before the loop exits.
- A `0` (poll skipped because the context is stopping) permits blocking only
  under graceful-stop semantics — inflight kernel operations whose CQEs will
  wake the worker, or a bounded timeout. `should_finish()` is re-evaluated
  after the re-arms so a completion racing the stop transition can never leave
  the worker parked without a wake source.

On Linux, an unbounded `io_uring_enter` wait needs a submitted wake poll
whose notification remains observable or an inflight operation that can
complete during graceful stop.
