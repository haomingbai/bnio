# Layer 1: `bnio::base` — Thin System Call Wrappers

Namespace `bnio::base`. Linux headers in `include/bnio/base/linux/`, BSD
headers in `include/bnio/base/bsd/`.

On Linux, maps the `liburing` C API to C++ objects with RAII where appropriate.
Method names drop the `io_uring_` prefix (e.g. `io_uring_submit` →
`ring::submit()`).

On BSD, maps the `kqueue`/`kevent` C API to C++ objects following the same
pattern: `base::kqueue` owns the kqueue fd, and `base::event` wraps `struct
kevent`.

### POSIX descriptor flags and socket queries

`<bnio/base.h>` includes `base/descriptor.h` and `base/socket.h` on both
POSIX backends. `base::set_descriptor_nonblocking(fd)` reads the current
file status flags with `fcntl(2)`. The overload taking `(fd, flags)` accepts
an existing `F_GETFL` result, including a failure with `errno` still set.
It preserves other flags, skips `F_SETFL` when already nonblocking and
returns zero or negative `errno`. Both overloads borrow the descriptor.

`base::peer_address` and `base::local_address` wrap `getpeername(2)` and
`getsockname(2)`. Layer 2 converts the native address to an endpoint.
Layer 3 socket owners handle closing and replacing descriptors.

### Linux setup flag values

`base/linux/setup_flags.h` exposes `io_uring_setup_coop_taskrun`,
`io_uring_setup_single_issuer`, `io_uring_setup_defer_taskrun`,
`io_uring_setup_taskrun_flag` and `io_uring_setup_r_disabled` in `bnio::base`.
Each equals the matching liburing flag or zero when system headers omit it.
Layer 2 chooses the [default flags and retry policy](../io_uring-setup.md).

### `ring` — io_uring Instance Owner

RAII wrapper around `struct io_uring`. **The sole owner of an `io_uring`
instance.**

```cpp
class ring {
public:
    ring() noexcept;
    ~ring() noexcept;                   // calls queue_exit()

    ring(const ring&) = delete;
    ring& operator=(const ring&) = delete;
    ring(ring&& other) noexcept;
    ring& operator=(ring&& other) noexcept;

    int queue_init(unsigned entries, unsigned flags = 0) noexcept;
    int queue_init_params(unsigned entries, params& p) noexcept;
    int enable() noexcept;
    void queue_exit() noexcept;

    int register_sync_cancel(io_uring_sync_cancel_reg& request) noexcept;
    int sqring_wait() noexcept;
    int submit() noexcept;
    int submit_and_wait(unsigned wait_nr) noexcept;
    int get_events() noexcept;
    [[nodiscard]] unsigned cq_ready() const noexcept;
    [[nodiscard]] bool cq_needs_flush() const noexcept;

    [[nodiscard]] submission_queue_entry get_sqe() noexcept;
    int peek_cqe(completion_queue_entry& cqe) noexcept;
    int wait_cqe(completion_queue_entry& cqe) noexcept;
    int wait_cqe_timeout(completion_queue_entry& cqe,
                         __kernel_timespec* timeout) noexcept;
    void cqe_seen(completion_queue_entry cqe) noexcept;

    template <class Handler>
    unsigned consume_ready_cqes(unsigned max_count,
                                Handler&& handler) noexcept;
    // Guards !open_ and max_count == 0; calls get_events() when
    // cq_ready() == 0 && cq_needs_flush() so DEFER_TASKRUN work drains.

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] int native_fd() const noexcept;
};
```

### `submission_queue_entry` — Non-owning SQE View

Wraps `io_uring_sqe*`. The SQE memory lives in the ring's submission queue.
Copying this object copies only the pointer. Valid until `ring::submit()`
consumes the entry.

### `completion_queue_entry` — Non-owning CQE View

Wraps `io_uring_cqe*`. The CQE slot is recycled after `ring::cqe_seen()`.
Read all needed fields **before** calling `cqe_seen()`.

### `kqueue` — kqueue Descriptor Owner

RAII wrapper around a native kqueue fd. **The sole owner of the kqueue
instance.** Available under `bnio::base` on BSD platforms.

```cpp
class kqueue {
public:
    kqueue() noexcept;
    ~kqueue() noexcept;                   // calls close()

    kqueue(const kqueue&) = delete;
    kqueue& operator=(const kqueue&) = delete;
    kqueue(kqueue&& other) noexcept;
    kqueue& operator=(kqueue&& other) noexcept;

    int open() noexcept;
    void close() noexcept;
    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] int native_fd() const noexcept;

    int control(const event* changelist, int nchanges,
                event* eventlist, int nevents,
                const timespec* timeout) noexcept;
};
```

### `event` — `struct kevent` Wrapper

Wraps `struct kevent` construction and field access. Non-owning by default;
caller manages the underlying storage.

### `event_list_view` — Non-owning kevent Array View

Wraps a caller-owned array of `struct kevent` for use with
`kqueue::control()`.

### Design Rules

Per [`maintaince.md`](../../maintaince.md):

- Return semantics mirror the underlying system calls: ≥ 0 on success, negative
  `errno` on failure.
- No exceptions thrown.
- No executors, coroutines, schedulers, or higher-level async models.
- Base layer does **not** own fd, buffer, address, path, or message lifetimes
  unless a type explicitly documents ownership.

---
