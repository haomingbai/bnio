# io_uring Setup Optimizations

This page documents the io_uring setup flags applied by
`bnio::async_io::linux_native::io_uring_context`.

## Default Setup Flags

Modern Linux kernels support `IORING_SETUP_DEFER_TASKRUN`,
`IORING_SETUP_COOP_TASKRUN`, and `IORING_SETUP_SINGLE_ISSUER`.
`DEFER_TASKRUN` keeps kernel task work deferred until the owning thread enters
the kernel to fetch events (avoiding IPIs and involuntary wakeups), while
`SINGLE_ISSUER` lets each single-thread-submitted ring avoid kernel-side
submission locking. `bnio` combines `SINGLE_ISSUER` with
`IORING_SETUP_R_DISABLED` so that ring construction and issuer selection do not
have to happen on the same thread.

### `IORING_SETUP_DEFER_TASKRUN`

| Property | Value |
|---|---|
| Kernel requirement | Linux ≥ 6.1 (requires `IORING_SETUP_SINGLE_ISSUER`, incompatible with `IORING_SETUP_SQPOLL`) |
| What it does | Defers all kernel task_work execution until the application explicitly enters the kernel to get events (`io_uring_get_events` / `io_uring_enter`). |
| Why it helps | Keeps completions off unrelated syscall returns and cuts kernel/CPU overhead per operation; `ring::consume_ready_cqes()` flushes `IORING_SQ_TASKRUN` / `IORING_SQ_CQ_OVERFLOW` when `cq_ready() == 0`. |
| Configuration | Controlled by `io_uring_context_options::enable_defer_taskrun` (default `true`). Upgrades `COOP_TASKRUN` to `DEFER_TASKRUN | TASKRUN_FLAG` when `SINGLE_ISSUER` is enabled and `SQPOLL` is disabled; `setup_flags = 0` stays unrestricted. |
| Compatibility fallback | Stripped (together with `TASKRUN_FLAG`) when `SQPOLL` is enabled; falls back to `IORING_SETUP_COOP_TASKRUN` (retaining `TASKRUN_FLAG`) on `-EINVAL`, then bare flags. |

### `IORING_SETUP_COOP_TASKRUN`

| Property | Value |
|---|---|
| Kernel requirement | Linux ≥ 5.19 |
| What it does | Lets the kernel defer task_work execution until the application explicitly enters the kernel to wait for CQEs. Fewer involuntary context switches. |
| Why it helps | Reduces redundant `io_uring_enter` calls and keeps the CPU on the application's run loop longer. |
| Compatibility fallback | Stripped when `SQPOLL` is enabled; same staged retry-on-EINVAL strategy. |

### `IORING_SETUP_SINGLE_ISSUER`

| Property | Value |
|---|---|
| Kernel requirement | Linux ≥ 6.0 |
| What it does | Declares that only one task submits requests to the ring. |
| Why it helps | Removes submission-side kernel locking that is unnecessary for bnio's one-thread-one-ring model. |
| Compatibility fallback | Retained under `SQPOLL` unless rejected; same staged retry-on-EINVAL strategy. |

### `IORING_SETUP_R_DISABLED`

When `SINGLE_ISSUER` is requested, `queue_init()` also requests
`R_DISABLED`. A disabled ring accepts no submissions. At the start of
`io_uring_context::run()`, the run-loop thread calls `ring::enable()`
(`io_uring_enable_rings()` on liburing ≥ 2.4, or `io_uring_register` with
`IORING_REGISTER_ENABLE_RINGS` on 2.1–2.3) before preparing or submitting any
SQE. Under the kernel issuer rules, that enabling thread becomes the
designated issuer.

This handoff matters for every lazily registered high-level worker:
`io_context` can be constructed on one thread and `run()` can later create and
run a ring on another. Each worker ring follows the same lifecycle, keeping
the rule uniform without a construction-time primary context.

### Default Value

`io_uring_context_options::setup_flags` defaults to:

```cpp
IORING_SETUP_COOP_TASKRUN |
    IORING_SETUP_SINGLE_ISSUER |
    IORING_SETUP_R_DISABLED
```

`<bnio/base/linux/setup_flags.h>` exposes the five bits as
`bnio::base::io_uring_setup_coop_taskrun`,
`bnio::base::io_uring_setup_single_issuer`,
`bnio::base::io_uring_setup_defer_taskrun`,
`bnio::base::io_uring_setup_taskrun_flag` and
`bnio::base::io_uring_setup_r_disabled`. Each constant is zero when the
system headers omit the flag. The context includes the disabled bit in
its defaults only when the single-issuer bit is available.

When `enable_defer_taskrun` is `true` (default), `prepare_queue_params()`
upgrades `SINGLE_ISSUER` rings without `SQPOLL` from `COOP_TASKRUN` to
`DEFER_TASKRUN | TASKRUN_FLAG` when `io_uring_setup_defer_taskrun != 0`
(setting `TASKRUN_FLAG` so the kernel publishes `IORING_SQ_TASKRUN` in
`sq.kflags`). Setting `enable_defer_taskrun = false` keeps `COOP_TASKRUN`.
Setting `setup_flags = 0` preserves the old unrestricted-submitter behaviour
(no `SINGLE_ISSUER`, so `DEFER_TASKRUN` and `TASKRUN_FLAG` are not injected).

## Kernel Feature Probing

`queue_init()` calls `ring_.queue_init_params()` instead of
`ring_.queue_init()`. After a successful init, `params.features()` is saved
and exposed via `io_uring_context::kernel_features()` (e.g. for testing
`IORING_FEAT_NODROP` or `IORING_FEAT_FAST_POLL`).

## SQPOLL Option

`io_uring_context_options` exposes SQPOLL fields alongside other tuning knobs:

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

  /// When true (default), upgrades SINGLE_ISSUER rings without SQPOLL from
  /// COOP_TASKRUN to IORING_SETUP_DEFER_TASKRUN | IORING_SETUP_TASKRUN_FLAG.
  /// Falls back to COOP_TASKRUN on older kernels (-EINVAL).
  bool enable_defer_taskrun = true;

  /// When true, adds IORING_SETUP_SQPOLL to setup_flags.
  /// A kernel thread polls the SQ ring, eliminating io_uring_enter syscalls
  /// for submission.  Costs one dedicated CPU core.
  bool enable_sqpoll = false;

  /// CPU affinity hint for the SQPOLL kernel thread (0 = no preference).
  unsigned sqpoll_thread_cpu = 0;

  /// SQPOLL idle timeout in milliseconds before the kernel thread parks.
  unsigned sqpoll_idle_ms = 1000;

  /// Retained for source compatibility. The worker uses its own eventfd
  /// and the shared eventfd opened by the task queue state.
  int event_fd = -1;

  /// Zero keeps CPU priority until an empty batch.
  unsigned cpu_batch_interval = 0;
};
```

SQPOLL is opt-in because it burns a CPU core permanently.  It is most
beneficial for dedicated server processes where submission latency matters
more than CPU efficiency.

## Backward Compatibility

When `IORING_SETUP_SQPOLL` is requested (via `enable_sqpoll` or `setup_flags`),
`prepare_queue_params()` strips `IORING_SETUP_DEFER_TASKRUN`,
`IORING_SETUP_COOP_TASKRUN`, and `IORING_SETUP_TASKRUN_FLAG` before calling
`io_uring_setup`.

On `-EINVAL`, `init_ring_params()` retries in two stages:
1. If `IORING_SETUP_DEFER_TASKRUN` was set, replace it with
   `IORING_SETUP_COOP_TASKRUN` (keeping `TASKRUN_FLAG`, `SINGLE_ISSUER`, and
   `R_DISABLED`).
2. If setup still fails with `-EINVAL`, strip `DEFER_TASKRUN`, `COOP_TASKRUN`,
   `TASKRUN_FLAG`, `SINGLE_ISSUER`, and `R_DISABLED` while retaining
   `IORING_SETUP_SQPOLL` if requested.

Native `queue_init()` returns the final negative errno, including SQPOLL
permission failures. The high-level `io_context::run()` maps a failed ring open
to `not_enough_memory`. Failures enabling the ring or installing wake polls
occur later and keep their errno.
