# Timer Design

A registered timer lives in one of two containers. The active heap orders
deadlines that have yet to be processed. The inactive list holds timers
already known to be due. A deadline may pass while the worker is busy, so
heap membership alone does not imply that a deadline is still in the future.

The POSIX implementation is shared by Linux and BSD.

- [Timer state](../../src/posix/io_context_timer_state.cpp) maintains the
  intrusive heap and inactive list.
- [Context operations](../../src/posix/io_context_timer.cpp) own admission,
  staging, and the decision to wake a worker.
- [The wait sender](../../include/bnio/detail/posix/io_context/timer_wait.h)
  observes the token at startup and delivers the selected result.

## Goals

- Make starting a wait on an active timer O(1) under the timer mutex.
- Stage an inactive timer's wait on the ready list without using the shared
  CPU queue.
- Keep each registered timer in exactly one intrusive scheduling container.
- Eliminate timer-registry scans, per-timer mutexes, generation counters, and
  atomic timer-operation queues.
- Keep cancellation, expiry replacement, and timer destruction asynchronous:
  receivers are never called while timer state is locked.
- Let native workers consume timer deadlines passively while deciding how long
  to sleep; no timer owns a native timeout submission.

## Timer Slot Layout

Each `steady_timer` owns one `detail::timer_slot`.

| Field | Role |
|---|---|
| `context_` | Atomic owner snapshot, null after detachment. |
| `expiry_ticks_` | Saved absolute deadline in steady-clock ticks. |
| `submitted.head` | First pending active-timer wait. |
| `submitted.size` | Number of pending waits returned when cancellation detaches this batch. |
| `previous`, `child`, `next` | Intrusive heap/list topology links. |
| `active` | `true` only while the slot belongs to the active time heap. |

`timer_state_data::ready` is a separate intrusive list of waits that have
already selected value, canceled, or stopped completion. It is drained by a
native worker's passive timer check, or by a stop drain after Phase 2 has
staged the context-stop aborts.

The topology metadata is three pointers and one Boolean:

```text
active timer:
  previous = parent for the first child, or previous sibling otherwise
  child    = first child
  next     = next sibling

inactive timer:
  previous = previous inactive timer
  child    = null
  next     = next inactive timer
```

The active form is an intrusive pairing min-heap. Its `previous` link lets an
arbitrary slot be cut from its parent/sibling chain in O(1) link updates.
Removing a slot also visits its **d** children, melding adjacent pairs into
one replacement heap in O(d) time. The root can have all other slots as
children. After expiry the same storage forms a doubly linked inactive list.

## Active and Inactive State

| State | `context_` | `active` | Container |
|---|---:|---:|---|
| Active | non-null | `true` | pairing min-heap |
| Inactive | non-null | `false` | inactive list |
| Unregistered | null | `false` | none |

Registration and expiry changes select the container using a snapshot
of the current time (the default `steady_timer(context)` constructor samples
`clock::now()` once and passes that same timestamp into `register_timer()` so
the slot enters the inactive list without a second clock read).

```text
expiry > clock::now()  -> active: insert into time heap
expiry <= clock::now() -> inactive: insert into inactive list
```

Changing an inactive timer to a future expiry first removes it from the
inactive list and then inserts it into the heap. Changing an active timer
removes its exact heap node before re-inserting it at the new deadline.

## Synchronization

`io_context::timers_.mutex` protects heap and list links, registration
transitions, pending waits and the ready list. A mutation releases this
mutex before taking `submit_lock` or waking a worker.

An acquire load of the slot's owner selects the mutex. It does not extend
the context lifetime. The context publishes a null owner with a release
store after its last access during detachment. Atomic ticks keep the saved
expiry readable while detached. They carry no ownership information.

Before sleeping, `before_wait == true` checks the atomic hints with `seq_cst`
ordering (paired with `begin_wait()`'s `awake_workers.fetch_sub(1, seq_cst)`
and producers' `seq_cst` hint stores before checking `awake_workers`), so an
empty heap with no ready waits skips `timers_.mutex` and `clock::now()`
entirely. When timers or ready waits are present, the worker blocks directly on
`timers_.mutex` and therefore always obtains a valid snapshot.
The [pre-sleep check](#passive-deadline-integration) no longer uses a gate
or a 1 ms fallback timeout.

## Waiting

A sender and its connected operation borrow the timer object. Keep it alive
through registration in `start()` and keep the context alive throughout calls
that use it. Serialize mutations of one timer with each other. In particular,
serialize moves, reassignment and destruction with wait startup. Independent
waits may start together and may race context stop.

`connect()` selects the object. `start()` selects its current registration.
After move assignment, a previously connected wait therefore uses the new
owner. Moving from the object leaves it unregistered until it is rebound.
Moves cancel pending waits on the registrations they remove. If the source
was already unregistered there is no registration to transfer. In that case
a newly move-constructed target has the clock epoch as its saved expiry,
and a move-assigned target keeps its previous expiry.

Registration and wait admission check `life_state == none` under the timer
mutex. Phase 1 leaves admission open. Phase 2 takes the same lock to scan,
so every accepted wait is visible to the scan or already has a result.
Construction during or after Phase 2 keeps the expiry without registering.
The token is sampled once before locking.

```text
lock timer mutex
  owner changed or admission closed -> reject and deliver inline after unlock
  token canceled -> stage stopped
  timer inactive -> add this operation to the timer-ready list

  timer active   -> insert operation at submitted head
                    keep no additional state and do not wake a worker
unlock timer mutex
```

Starting a pending wait costs one head insertion under the mutex. It
leaves the heap unchanged. A newly ready wait can be claimed by another
thread as soon as the mutex is released, even before `start()` returns.

## Expiry Replacement and Cancellation

`cancel()` detaches the submitted head and count in one step. It leaves the
expiry and container unchanged. `expires_at()` and `expires_after()` also
unlink the slot, store its new time, and choose the heap or inactive list
again. Each operation returns the number of waits it detached.

A mutation may read a live owner just before Phase 2 detaches the slot.
It rechecks the owner under the timer mutex. If the slot is now detached,
`cancel()` returns zero. An expiry change saves the new time and returns
zero without restoring the registration. Phase 2 owns the pending waits
it took during detachment.

Taking a batch is O(1). Staging its **k** waits is O(k) under the mutex
because each wait receives a completion kind and a link into the ready
list. Rescheduling or destroying an active slot also merges its children
under that lock. User callbacks execute after unlocking.

## Expiry Processing

The worker removes due heap roots and moves each slot to the inactive list,
even if it has no waits. It stages the current waits as successful and takes
the ready list under the same lock. After unlocking it converts that list
to native CPU links. An inactive slot stages later waits directly, without
another heap operation.

## Passive Deadline Integration

`timer_state_data` maintains two atomic hints updated under `timers_.mutex`
with `seq_cst` stores: `has_ready` (whether `ready` is non-empty) and
`next_deadline_rep` (the root heap deadline in native `steady_clock` ticks, or
`k_no_deadline` when empty). On active-loop polls (`!before_wait`),
`try_fetch_timeout_operations()` reads these hints with acquire semantics:
when `has_ready` is false and `next_deadline_rep` is either `k_no_deadline`
(no clock read needed) or still in the future, the worker returns immediately
without touching `timers_.mutex`. Only when work is ready or due does an
ordinary poll take a nonblocking `try_lock()` on `timers_.mutex`.

Before sleeping (`before_wait == true`), the worker registers itself, releases
the suspend-list lock, and runs a Dekker-ordered `seq_cst` check of `has_ready`
and `next_deadline_rep`. If no ready waits exist and the heap is empty, it
returns `time_point::max()` immediately without locking `timers_.mutex` or
calling `clock::now()`. To keep this invariant airtight, `unregister_timer_locked()`
stages canceled waits before unlinking, and `set_timer_expiry()` stages
canceled waits before calling `relink_by_expiry()`, which publishes the heap
deadline only once after re-linking so postponing the sole active timer never
transiently exposes `k_no_deadline`. Otherwise the worker blocks directly on
`timers_.mutex` (a leaf lock; timer mutations release it before acquiring
submission or wake locks) so the built-in hook always returns a valid snapshot.
The worker releases the mutex before running receivers or waiting in the
kernel.

There is no hardcoded 1 ms fallback timeout: if a custom `fetch_before_wait`
hook declines to return a snapshot (`wait_deadline()` returns `false`), the
worker exits `wait_for_io_work()` (calling `end_wait()`) and immediately
re-enters `run_ready_tasks`. A successful empty snapshot allows an unbounded
wait. A finite deadline bounds the native wait and ready operations go to the
local CPU queue.
Both workers [compare the deadline before subtracting](../../src/async_io/wait_deadline.h).
A past deadline, including `time_point::min()`, produces a zero timeout.
The `time_point::max()` sentinel leaves the native wait unbounded. If the
native seconds field is too small, the worker waits for a bounded interval
and checks the heap again.

On BSD, `kevent()` takes a relative timeout. After `EINTR` the worker
leaves a finite wait and checks the heap again before sleeping. It computes
the remaining time from the current earliest absolute deadline. This
also lets it collect timers that expired while the signal was handled.

When a newly registered/rearmed timer becomes the earliest deadline, or a
mutation adds ready completions, the context wakes one worker only if all
published workers are sleeping. Starting a wait on an already active timer
only links the operation; it does not need a wakeup. Removing an earliest
timer does not require a wakeup: the old passive timeout may fire once and the
next loop check will select the new deadline.

If the last awake worker exits on a native error, a timer publisher
may already have relied on it to update the deadline. The exiting worker
[wakes one sleeper](architecture/worker-scheduling.md#52-timer-wakeups-wake_one_if_all_workers_sleeping)
to check the heap again. If no worker remains, the application must run
another worker or shut down the context to deliver pending work.

## Destruction and shutdown

Destruction unlinks a registered timer and cancels its pending waits.
`request_stop()` only records a request and signals the shared channel.
During Phase 2 the elected caller unregisters every slot under the timer
mutex, including inactive slots. It stages pending waits as canceled before
publishing `stopping` under `submit_lock`.

By the time a worker observes `stopping`, each accepted wait has either
been claimed or has a result waiting for delivery. The worker and any
[shutdown drain](lifecycle.md#shared-queue-delivery-after-stop) take disjoint
batches. They preserve results already staged before the scan.

## Completion Kinds and Channels

The wait operation samples its token once at startup. A staged wait keeps
the selected result through delivery, including during a stop drain.

| Kind | Selected when | Delivered as |
|---|---|---|
| `stopped` | The token was already canceled at startup | `set_stopped()` |
| `canceled` | A pending wait is canceled by the timer, a move, destruction or Phase 2 | `set_value(operation_canceled)` |
| `value` | The timer was inactive at startup or the worker processed its expiry | `set_value({})` |

## Unregistered Slots (`context == nullptr`)

Moving from a timer or completing Phase 2 detaches the slot. Constructing
a timer after admission closes also yields an unregistered object.
`has_context()` describes one instant. Keep the registration valid for
`context()`.

| API | Behavior without a registration |
|---|---|
| `expiry()` | Returns the saved expiry. |
| `expires_at()` / `expires_after()` | Updates the saved expiry and returns zero. |
| `cancel()` | Returns zero. |
| `has_context()` | Returns false. |
| `context()` | Requires a registered slot. |
| `async_wait()` | Its `start()` delivers inline because no queue owns the wait. An already canceled token gets `set_stopped()`, otherwise the caller gets `set_value(operation_canceled)`. |

## Invariants

- Every registered timer belongs to exactly one of the active heap or inactive
  list.
- `active == true` means the slot is reachable from `timer_state_data::heap`.
- `active == false` and `context != nullptr` means the slot is reachable from
  `timer_state_data::inactive`.
- An unregistered slot has no container links or pending waits.
- At most one submitted head-linked queue exists per timer.
- Queue `head` and `size` are either both empty/zero or describe the same
  intrusive list.
- The timer mutex protects every queue and topology mutation, including the
  timer-ready list.
- Timer completion is transferred into a local run-loop queue only after the
  timer mutex is released; receiver code is never invoked by heap/list
  maintenance.
- The active-wait path never scans all registered timers.
