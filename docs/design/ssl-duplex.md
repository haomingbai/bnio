# Full-Duplex SSL Stream Coordination (Atomic Event Word)

This document describes the lock-free event-word coordinator
(`bnio::ssl::detail::stream_coordinator`) that serializes OpenSSL `SSL*` and
BIO-pair access across concurrent `async_read` / `async_read_some` and
`async_write` / `async_write_some` / `async_shutdown` operations on the same
`bnio::ssl::stream<NextLayer>`.

## Problem Statement and Root Cause

`bnio::ssl::stream<NextLayer>` uses an OpenSSL BIO pair (`read_bio_` for
encrypted input, `write_bio_` for encrypted output) driven by asynchronous
reads and writes on `next_layer()`.

Previously, `io_operation` (via `bexec::repeat_until` and `step_operation`)
and `shutdown_operation` each ran an independent state machine directly against
the shared `SSL*`, `read_bio_`, and `write_bio_`. When a caller started a read
and a write (or shutdown) concurrently on the same stream:

1. **Duplicate `BIO_nread0` sends:** While a write already had an in-flight
   `async_write_some` borrowing the front slice of `write_bio_`, starting a
   concurrent read (or processing a TLS 1.3 `KeyUpdate` inside `SSL_read`)
   called `BIO_nread0(write_bio_, &data)` and received the **exact same**
   unconsumed byte range, issuing a second overlapping transport write.
2. **Duplicate `BIO_nwrite0` receives:** Two concurrent operations seeing
   `SSL_ERROR_WANT_READ` could both call `BIO_nwrite0(read_bio_, &data)` and
   submit overlapping transport reads targeting the same ring window.
3. **Concurrent `SSL*` mutation:** On multi-worker `io_context::run()`, both
   state machines could enter `SSL_read`, `SSL_write`, or `SSL_shutdown` on
   the same `SSL*` simultaneously, violating OpenSSL's per-`SSL` single-thread
   contract.
4. **Lost or misattributed completions:** A `BIO_nread` / `BIO_nwrite` advance
   from one operation corrupted the offered byte count of the other, and a
   write-side transport error or `KeyUpdate` response had no way to track which
   operation owned which queued ciphertext bytes.

## Design Overview: `detail::stream_coordinator`

Each `bnio::ssl::stream<NextLayer>` owns a non-template
`detail::stream_coordinator` member. It replaces the independent per-operation
BIO drivers with a single coordinated state machine that:

- uses **zero heap allocations** via a static 4-pointer vtable (`slot_ops`)
  and an intrusive `slot_node` embedded in each `io_operation` and
  `shutdown_operation`;
- uses **no mutex, no generic wait queue, and no spin-wait**;
- coordinates producers and the single active driver through one
  `std::atomic<std::uint32_t> event_word_{0}` and four fixed, disjoint payload
  slots.

### Event Word Bits

| Bit | Name | Producer | Payload Slot |
|-----|------|----------|--------------|
| `1u << 0` | `k_running` | Driver / producers | Ownership flag indicating one thread is currently executing `drive_loop()` |
| `1u << 1` | `k_read_start` | Single read caller (`async_read` / `async_read_some`) | `slot_node* pending_read_` |
| `1u << 2` | `k_write_start` | Single write/shutdown caller (`async_write` / `async_write_some` / `async_shutdown`) | `slot_node* pending_write_` |
| `1u << 3` | `k_rx_done` | Single in-flight `rx_owner_` child completion | `transport_result rx_result_` |
| `1u << 4` | `k_tx_done` | Single in-flight `tx_owner_` child completion | `transport_result tx_result_` |

### Disjoint Payload Slots

Because `ssl::stream` permits at most one active read operation and at most one
active write-or-shutdown operation, and because the coordinator permits at most
one in-flight transport read (`rx_owner_`) and at most one in-flight transport
write (`tx_owner_`), each of the four event bits maps to a dedicated, disjoint
non-atomic slot:

- `pending_read_`: written solely by the read caller before setting
  `k_read_start`, and copied out by the driver before `deliver()` runs for that
  read.
- `pending_write_`: written solely by the write/shutdown caller before setting
  `k_write_start`, and copied out by the driver before `deliver()` runs for
  that write/shutdown.
- `rx_result_`: written solely by the single in-flight `rx_owner_` completion
  before setting `k_rx_done`, and copied out by the driver before any new
  `rx_owner_` is started.
- `tx_result_`: written solely by the single in-flight `tx_owner_` completion
  before setting `k_tx_done`, and copied out by the driver before any new
  `tx_owner_` is started.

### Zero-Allocation `slot_ops` and `slot_node`

Each operation embeds a `slot_node` holding:

- `const slot_ops* ops`: four `noexcept` function pointers:
  - `step_ssl(slot_node*)`: runs `SSL_read`, `SSL_write` (with coalescing), or
    `SSL_shutdown`;
  - `start_rx(slot_node*, void* data, std::size_t size)`: starts the underlying
    transport read child in the host operation's `rx_child_` storage;
  - `start_tx(slot_node*, const void* data, std::size_t size)`: starts the
    underlying transport write child in the host operation's `tx_child_` storage;
  - `deliver(slot_node*)`: commits buffers (or schedules post-completion for
    `shutdown_operation`) and invokes the downstream receiver **after** the
    coordinator has released `k_running`.
- `bool is_read`: selects the read slot vs write slot.
- `bool is_shutdown`: marks `shutdown_operation` so `drive_loop()` steps
  `SSL_read` before `SSL_shutdown` when both are runnable, allowing unread
  application data to drain before `SSL_shutdown` inspects `close_notify`.
- `op_wait wait`: one of `none`, `need_step`, `wait_rx`, `wait_tx_space`,
  `wait_tx_flush`, or `done`.
- `std::uint64_t tx_target`: highest cumulative encrypted byte offset produced
  by this operation's OpenSSL calls.
- `std::uint64_t seen_rx_epoch`: inbound encrypted epoch observed when this
  operation last stepped, used to wake it immediately if bytes arrived while it
  was flushing its own outbound records.
- `std::error_code ec` and `bool stopped`: staged completion outcome.

## Formal Happens-Before Memory Ordering Proof

### Producer Protocol

Every event producer (`submit_read`, `submit_write`, `on_rx_complete`,
`on_tx_complete`) executes:

1. Plain store to its disjoint payload slot (`pending_read_`, `pending_write_`,
   `rx_result_`, or `tx_result_`).
2. `const std::uint32_t prev = event_word_.fetch_or(bit | k_running, std::memory_order_acq_rel);`
3. If `(prev & k_running) != 0`, return immediately.
4. Otherwise, enter `drive_loop()`.

### Driver Loop Protocol

```cpp
slot_node* done_read = nullptr;
slot_node* done_write = nullptr;
for (;;) {
  const std::uint32_t events =
      event_word_.exchange(k_running, std::memory_order_acq_rel) & ~k_running;
  // 1. Copy out payload slots for set bits in `events`.
  // 2. Process rx_done, tx_done, read_start, write_start, step SSL, update tx_target.
  // 3. Detach ops with (wait == done && rx_owner_ != op && tx_owner_ != op)
  //    into done_read / done_write.
  // 4. Select and assign rx_owner_ / tx_owner_ for any needed transport I/O.
  // 5. Invoke start_rx / start_tx (with k_running still set).
  // 6. Attempt to release k_running:
  std::uint32_t expected = k_running;
  if (event_word_.compare_exchange_strong(
          expected, 0u, std::memory_order_acq_rel, std::memory_order_acquire)) {
    break;
  }
}
// Final access to `this` and `stream` occurred at the successful CAS above.
if (done_read != nullptr) done_read->ops->deliver(done_read);
if (done_write != nullptr) done_write->ops->deliver(done_write);
```

### Proof Obligations

1. **Mutual exclusion of `SSL*`, BIOs, and coordinator state:**
   Only the thread holding `k_running` executes the body of `drive_loop()`.
   A producer acquires `k_running` only if its `fetch_or` observes
   `(prev & k_running) == 0`. While `k_running` is set, `drive_loop()` only
   clears it via the `compare_exchange_strong` from `k_running` to `0`.
   Therefore, at most one thread is inside `drive_loop()` at any instant.

2. **Producer-to-driver synchronization (no data race on payload slots):**
   All atomic read-modify-write operations on `event_word_` belong to its
   modification order and form a release sequence when `fetch_or` / `exchange`
   run with `std::memory_order_acq_rel`.
   - If a producer's `fetch_or` observes `(prev & k_running) == 0`, the producer
     itself becomes the driver, so its plain store to the payload slot is
     sequenced-before its own read inside `drive_loop()`.
   - If a producer's `fetch_or` observes `(prev & k_running) != 0`, its bit
     remains set until the active driver's next `exchange(k_running, acq_rel)`
     (or a subsequent driver's `exchange` after the failing CAS). That
     `exchange` reads the value containing the producer's bit in the
     modification order of `event_word_`, so the producer's `acq_rel`
     `fetch_or` *synchronizes-with* the driver's `acq_rel` `exchange`. Thus the
     producer's plain store *happens-before* the driver's copy-out.

3. **Driver-to-driver synchronization (continuity across handoffs):**
   When driver A releases `k_running` via
   `compare_exchange_strong(k_running, 0, acq_rel, acquire)` and succeeds, the
   next thread B that observes `(prev & k_running) == 0` in its `fetch_or(...,
   acq_rel)` reads the `0` written by A (or a later value in the release
   sequence). Hence A's release *synchronizes-with* B's acquire, so all writes
   performed by A to `active_read_`, `active_write_`, `rx_owner_`, `tx_owner_`,
   `tx_sent_`, `rx_epoch_`, `SSL*`, and both BIOs *happen-before* B touches them.

4. **Slot reuse safety (no write-write or read-write race):**
   - `pending_read_` cannot be written again until the caller submits a new
     read, which is only allowed after the previous read's `deliver()` runs
     (after the driver copied `pending_read_` out and released `k_running`).
   - `pending_write_` follows the identical invariant for the write/shutdown
     slot.
   - `rx_result_` cannot be written again until a new `rx_owner_` is started,
     which only happens in step 5 **after** step 1 copied out the previous
     `rx_result_`.
   - `tx_result_` follows the identical invariant for `tx_owner_`.

5. **Release-time safety and no use-after-free:**
   On a successful `compare_exchange_strong(k_running, 0, ...)`, `event_word_`
   becomes `0`. No thread may touch `this` or `stream` after that CAS returns
   `true`. Completed operations are detached into stack-local pointers
   `done_read` and `done_write` (at most one of each can complete before its
   `deliver()` runs) and delivered strictly **after** breaking out of the loop.
   Because `deliver()` may immediately destroy the operation state—and even the
   `stream` itself on the calling or another thread—keeping delivery after the
   CAS prevents use-after-free.

6. **Lost-wakeup freedom:**
   If any producer sets an event bit after the driver's `exchange(k_running)`
   and before the driver's `compare_exchange_strong`, `event_word_` is no
   longer equal to `k_running`. The CAS fails, loads the new value with
   `std::memory_order_acquire` (synchronizing-with the producer), and the loop
   iterates immediately to consume the newly published bit.

7. **Re-entrancy safety:**
   Because `start_rx` and `start_tx` are invoked in step 5 **while `k_running`
   is still set**, a synchronous/inline transport completion (or a `try_start_child`
   exception publishing a local error) calls `on_rx_complete` / `on_tx_complete`,
   observes `(prev & k_running) != 0`, sets `k_rx_done` / `k_tx_done`, and
   returns immediately without recursing. The active driver's CAS then fails
   and the next loop iteration processes the completion iteratively with
   bounded stack depth.

## Stream, BIO, and Operation Invariants

### Single In-Flight RX and TX

- `BIO_nread0(write_bio_)` is called **only** when `tx_owner_ == nullptr`.
  On TX completion (with `bytes > 0` and no error), `BIO_nread` consumes the
  transferred bytes and advances `tx_sent_ += bytes`.
- `BIO_nwrite0(read_bio_)` is called **only** when `rx_owner_ == nullptr`.
  On RX completion (with `bytes > 0` and no error), `BIO_nwrite` commits the
  received bytes and increments `rx_epoch_`.

### Monotonic `tx_target` Tracking

Define the cumulative queued ciphertext offset:

```cpp
std::uint64_t tx_queued() const noexcept {
  return tx_sent_ + static_cast<std::uint64_t>(BIO_ctrl_pending(write_bio_));
}
```

Before every `SSL_read`, `SSL_write`, or `SSL_shutdown`, the coordinator
records `before = tx_queued()`. After the call, it records `after = tx_queued()`.
If `after > before`, it updates `node.tx_target = after`.

This guarantees:

- An `async_write` / `async_write_some` / `async_shutdown` waits in
  `wait_tx_flush` until `tx_sent_ >= node.tx_target`.
- An `async_read` / `async_read_some` that produces plaintext (`result > 0`)
  finishes **immediately** if `node.tx_target <= tx_sent_`, without stalling
  behind an unrelated concurrent write's in-flight ciphertext. If `SSL_read`
  emitted new ciphertext (such as a TLS 1.3 `KeyUpdate` response),
  `node.tx_target > tx_sent_` holds and the read waits until those bytes are
  flushed.
- For `async_write` (`CompleteBuffer == true`), `step_ssl` loops `SSL_write`
  while `bytes < buffer.size()` and `BIO_ctrl_pending(write_bio_) < 40 * 1024`,
  coalescing small writes into fewer transport submissions. Hitting the
  threshold or `SSL_ERROR_WANT_WRITE` transitions to `wait_tx_space`.
- On `tx_done`, any op in `wait_tx_space` wakes to `need_step` (stepping
  non-shutdown `active_write_` before `active_read_` so a partial OpenSSL
  write retries first, and `active_read_` before shutdown `active_write_` so
  `SSL_read` drains pending application data before `SSL_shutdown`). Any op in
  `wait_tx_flush` with `tx_target <= tx_sent_` becomes `done`. Any op in
  `wait_rx` that has now flushed its own `tx_target <= tx_sent_` wakes to
  `need_step` immediately if `seen_rx_epoch < rx_epoch_`.
- On `rx_done`, any op with `can_start_rx(op)` (`wait == wait_rx &&
  tx_target <= tx_sent_`) wakes to `need_step`.

### Child Ownership and Transport Hosting

A transport TX child is started only when `tx_owner_ == nullptr`,
`BIO_ctrl_pending(write_bio_) > 0`, and at least one active non-`done` op needs
TX (`wait_tx_space`, `wait_tx_flush`, or `tx_target > tx_sent_`). When both
active ops need TX, `active_write_` is preferred as host. A transport RX child
is started only when `rx_owner_ == nullptr` and at least one active op satisfies
`can_start_rx(op)` (`wait == wait_rx && tx_target <= tx_sent_`), so an
operation always flushes its **own** queued output (such as a `ClientHello`,
`KeyUpdate` response, or `close_notify`) before starting a read, without
blocking a concurrent `async_read` behind an unrelated `async_write`. When both
active ops satisfy `can_start_rx`, `active_read_` is preferred as host.

**Critical lifetime invariant:** An operation is **never** detached or
delivered while `rx_owner_ == op || tx_owner_ == op`. If an operation reaches
`op_wait::done` while still hosting an in-flight transport child, it stays
parked in its slot with `wait == done` (without overwriting its staged `ec` or
`stopped` result) until that child completes and clears ownership.

### Error and Cancellation Isolation

- **Stopped RX child:** Do not call `BIO_nwrite`. Mark `rx_owner_` as
  `stopped` and `done`. Another active op still in `wait_rx` stays in
  `wait_rx` and takes over a fresh `rx_child_`.
- **Stopped TX child:** Do not call `BIO_nread`. Mark `tx_owner_` as
  `stopped` and `done`. Another active op still needing TX takes over a fresh
  `tx_child_`.
- **RX transport error (or `bytes == 0` -> `connection_reset`):** Fail **only**
  active ops currently in `wait_rx`.
- **TX transport error (or `bytes == 0` -> `broken_pipe`):** Fail **only**
  active ops needing TX (`wait_tx_space`, `wait_tx_flush`, or
  `tx_target > tx_sent_`). An unaffected `async_read` is not failed by a
  write-side `EPIPE`.
- **`shutdown_operation` post-completion:** Uses the write slot and keeps its
  `post_child_` started from `deliver()` **after** `k_running` is released,
  preserving the error-precedence guarantee that a staged TLS error is never
  overwritten by a cancelled scheduler post.

## Lock-Freedom Caveat

> **Important:** Although `stream_coordinator` itself uses no mutex, no generic
> wait queue, and no spin-wait—and every producer performs a single wait-free
> `fetch_or` when another driver is active—the overall TLS stream state machine
> is **not** strictly lock-free end-to-end. Forward progress depends on:
>
> - OpenSSL's internal library implementation and any user-installed TLS
>   callbacks;
> - the underlying `NextLayer` transport and scheduler making forward progress;
> - the single active driver thread not being preempted or blocked inside
>   `step_ssl`, `start_rx`, or `start_tx`.
>
> The design eliminates mutex overhead and contention on the fast path while
> preserving exact single-writer OpenSSL and BIO-pair semantics.
