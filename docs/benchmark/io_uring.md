# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.0** (Linux `io_uring` backend) against
standalone **Asio 1.30.2** (`epoll` reactor) across six workloads on a single
Linux workstation. Alongside the two baseline suites from v0.2.0 (multi-connection
TCP echo and timer churn), this cycle adds single-connection TCP streaming/echo,
`AF_UNIX` local stream IPC, `io_context` scheduler dispatch, and UDP datagram
echo.

## 1. Test Environment

| Item | Value |
| --- | --- |
| Date | 2026-12-28 |
| Topology | Single-host loopback (`127.0.0.1` / `/tmp/*.sock`) |
| OS | Fedora Linux 45 (Workstation Edition) |
| Kernel | `7.2.15-300.fc45.x86_64` |
| CPU | 13th Gen Intel Core i9-13900H (20 logical CPUs) |
| Compiler | `g++` (GCC) 16.2.1 (`-O3 -DNDEBUG -march=native -mtune=native`) |
| CMake | 4.3.0 |
| bnio | v0.7.0 (commit `36fe136`, `liburing` 2.13) |
| Asio | standalone `asio-1-30-2` |

## 2. Methodology & Stability

All benchmarks were built together in Release mode with
`-march=native -mtune=native` immediately before running. For every network
suite, both servers are driven by the exact same neutral Asio-based load
generator and restarted before every measured iteration. Each cell runs **3
iterations** in alternating order (`bnio → asio`, `asio → bnio`, `bnio → asio`)
to cancel out warm-up and thermal drift; reported values are arithmetic means.
Raw CSV/JSON outputs stay under `.artifacts/` and are not committed to the
repository.

| Suite | Matrix | Measured Runs | Failures | Notes |
| --- | --- | ---: | ---: | --- |
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Most cells < 3% CV; isolated short-window cells up to 28.5% CV |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Short 256-timer bursts most sensitive to laptop boost variance (max 19.9% CV) |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV 12.7%; steady-state bandwidth cells < 2% CV |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV 26.8% on single high-bandwidth 64 KB burst |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV 25.7% on ultra-short (< 6 ms) `post` bursts |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV 8.0% |
| **Total** | | **876** | **0** | All servers started cleanly and exited with status 0 |

Because measurements were taken on an interactive developer laptop rather than an
isolated bare-metal lab machine, a handful of very short runs show moderate
iteration spread from CPU frequency scaling and background activity. Even so,
the three-iteration means are highly consistent with the earlier v0.2.0
measurements and clear across neighboring matrix cells.

---

## 3. Part A — Multi-Connection TCP Echo Throughput

Both servers run the same C++20 coroutine echo loop with a 4 KB session buffer
(`bnio_throughput_benchmark` uses `defer` for `async_accept` and `post` for
session I/O; `asio_throughput_benchmark` uses `asio::co_spawn` on a shared
`io_context`).

### 3.1 Overview (`workers=4, connections=256`)

![TCP echo overview](charts/io_uring/overview_bars.svg)

| Message size | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 B | 985,389 | 817,361 | **1.21×** |
| 1 KB | 971,907 | 808,615 | **1.20×** |
| 4 KB | 888,735 | 752,910 | **1.18×** |
| 64 KB | 6,351 | 6,278 | **1.01×** |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio starts right at parity on 1–2 workers and
pulls ahead sharply once multi-worker contention grows:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 361,020 | 365,012 | 0.99× |
| 2 | 592,261 | 607,469 | 0.98× |
| 4 | 888,735 | 752,910 | **1.18×** |
| 8 | 821,269 | 727,690 | **1.13×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 861,885 | 690,752 | **1.25×** |
| 256 | 888,735 | 752,910 | **1.18×** |
| 1,024 | 796,720 | 681,815 | **1.17×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 1,011,303 | 61 | 798,355 | 48 | **1.27×** |
| 64 B | 256 | 985,389 | 60 | 817,361 | 49 | **1.21×** |
| 64 B | 1,024 | 953,500 | 58 | 870,343 | 53 | **1.10×** |
| 1 KB | 64 | 963,380 | 940 | 775,420 | 757 | **1.24×** |
| 1 KB | 256 | 971,907 | 949 | 808,615 | 789 | **1.20×** |
| 1 KB | 1,024 | 955,201 | 933 | 857,030 | 837 | **1.11×** |
| 4 KB | 64 | 861,885 | 3,366 | 690,752 | 2,698 | **1.25×** |
| 4 KB | 256 | 888,735 | 3,471 | 752,910 | 2,941 | **1.18×** |
| 4 KB | 1,024 | 796,720 | 3,112 | 681,815 | 2,663 | **1.17×** |
| 64 KB | 64 | 1,603 | 100 | 1,574 | 98 | **1.02×** |
| 64 KB | 256 | 6,351 | 396 | 6,278 | 392 | **1.01×** |
| 64 KB | 1,024 | 24,847 | 1,552 | 24,731 | 1,545 | **1.00×** |

Across all 48 cells, bnio averages **1.061×** and wins **42 of 48**
configurations. Worker-count averages are **1.00×** (1w), **1.04×** (2w),
**1.15×** (4w), and **1.06×** (8w); payload averages are **1.09×** (64 B),
**1.08×** (1 KB), **1.05×** (4 KB), and **1.03×** (64 KB). The best ratio is
**1.27×** (`workers=4, connections=64, 64 B`) and the lowest is **0.90×**
(`workers=1, connections=1,024, 4 KB`).

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 13,852,833 | 14,377,867 | 7,816,397 | 8,112,653 | 0.96× |
| 256 | 500 | 15,782,233 | 17,308,233 | 8,995,330 | 9,865,083 | 0.91× |
| 256 | 1,000 | 16,751,067 | 17,552,833 | 9,559,767 | 10,017,343 | 0.95× |
| 1,024 | 100 | 15,541,333 | 17,353,400 | 8,769,143 | 9,791,567 | 0.90× |
| 1,024 | 500 | 17,635,133 | 18,392,900 | 10,051,417 | 10,483,333 | 0.96× |
| 1,024 | 1,000 | 17,931,567 | 18,847,900 | 10,233,467 | 10,756,400 | 0.95× |
| 4,096 | 100 | 16,841,833 | 16,873,033 | 9,502,930 | 9,520,527 | 1.00× |
| 4,096 | 500 | 18,961,833 | 17,673,733 | 10,807,600 | 10,073,437 | **1.07×** |
| 4,096 | 1,000 | 19,265,633 | 18,201,200 | 10,994,833 | 10,387,333 | **1.06×** |
| 16,384 | 100 | 18,802,767 | 17,879,200 | 10,609,367 | 10,088,267 | **1.05×** |
| 16,384 | 500 | 18,977,433 | 17,990,233 | 10,816,500 | 10,253,800 | **1.05×** |
| 16,384 | 1,000 | 18,866,033 | 17,895,300 | 10,766,767 | 10,212,767 | **1.05×** |

Overall timer churn sits at **0.994×** (statistical parity, 5/12 wins). The
crossover stays crisp: Asio edges slightly ahead on small heaps (256–1,024
timers, ~0.94×), while bnio's intrusive timer heap pulls cleanly ahead at
4,096–16,384 live timers (**1.04–1.07×**, peaking at **19.27M lifecycle
calls/s**).

---

## 5. Part C — Single-Connection TCP Streaming & Echo

Part A intentionally uses a fixed 4 KB server buffer under high concurrency,
which leaves single-connection data-plane behavior unmeasured. Part C fills that
gap on a single worker and a single TCP socket in two modes:

- **Bulk streaming (`stream`)**: the client continuously writes fixed-size
  chunks while the server drains them as fast as possible into a matching
  buffer (`4 KB`–`256 KB`).
- **Single-connection ping-pong (`echo`)**: strict 1-in-flight round trips with
  `TCP_NODELAY` enabled symmetrically on client and server (`64 B`–`64 KB`).

![Single-connection TCP throughput](charts/io_uring/single_conn_overview.svg)

| Mode | Chunk / Message | bnio ops/s | Asio ops/s | bnio MiB/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `stream` | 4 KB | 1,708,444 | 1,738,454 | 6,673.6 | 6,790.8 | 0.98× |
| `stream` | 16 KB | 564,756 | 584,399 | 8,824.3 | 9,131.3 | 0.97× |
| `stream` | 64 KB | 149,710 | 151,092 | 9,356.9 | 9,443.3 | 0.99× |
| `stream` | 256 KB | 37,402 | 37,860 | 9,350.6 | 9,465.1 | 0.99× |
| `echo` | 64 B | 155,283 | 152,155 | 9.5 | 9.3 | **1.02×** |
| `echo` | 1 KB | 147,405 | 144,954 | 144.0 | 141.6 | **1.02×** |
| `echo` | 4 KB | 134,247 | 134,518 | 524.4 | 525.5 | 1.00× |
| `echo` | 64 KB | 53,479 | 53,939 | 3,342.5 | 3,371.2 | 0.99× |

Both implementations track within 1–3% across the entire single-connection
curve. On bulk streaming, both saturate the kernel loopback copy ceiling around
**9.36–9.47 GiB/s** (`64 KB`–`256 KB`), where almost all CPU time is spent
inside kernel socket memory copies. On latency-sensitive single-connection
ping-pong echo, bnio edges ahead at `64 B` and `1 KB` (**1.02×**, ~155k
round trips/s) thanks to its zero-allocation receiver state machine and eager
non-blocking fast path.

---

## 6. Part D — Local (`AF_UNIX`) Stream Echo Throughput

`bnio::local::stream_socket` and `bnio::local::stream_acceptor` are compared
against `asio::local::stream_protocol` with matching 64 KB session buffers
across 1–4 workers, 1–64 concurrent connections, and `64 B` / `4 KB` / `64 KB`
messages.

![AF_UNIX local stream overview](charts/io_uring/local_stream_overview.svg)

![AF_UNIX local stream scaling](charts/io_uring/local_stream_scaling.svg)

### 6.1 Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MiB/s | Asio req/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 1 | 215,109 | 13.1 | 86,380 | 5.3 | **2.49×** |
| 64 B | 16 | 1,271,554 | 77.6 | 1,095,559 | 66.9 | **1.16×** |
| 64 B | 64 | 1,174,880 | 71.7 | 1,138,139 | 69.5 | **1.03×** |
| 4 KB | 1 | 168,788 | 659.3 | 92,243 | 360.3 | **1.83×** |
| 4 KB | 16 | 935,500 | 3,654.3 | 918,065 | 3,586.2 | **1.02×** |
| 4 KB | 64 | 1,119,777 | 4,374.1 | 971,938 | 3,796.6 | **1.15×** |
| 64 KB | 1 | 67,631 | 4,227.0 | 38,719 | 2,420.0 | **1.75×** |
| 64 KB | 16 | 379,959 | 23,747.5 | 297,361 | 18,585.1 | **1.28×** |
| 64 KB | 64 | 366,722 | 22,920.1 | 359,450 | 22,465.7 | **1.02×** |

Across all 27 cells, bnio averages **1.151×** and wins **17 of 27**
configurations (including **9 of 9** at `workers=4`). The multi-worker single-
connection cells are especially revealing (**1.75×–2.49×**): when a single
active connection runs inside a 4-worker pool, bnio keeps that connection pinned
to its worker's local `io_uring` ring without waking idle workers, whereas
Asio's shared reactor/scheduler wakes and contends across threads. Under full
64 KB concurrency, bnio reaches **23.7 GiB/s** over Unix domain sockets.

---

## 7. Part E — Scheduler Dispatch Throughput

This microbenchmark isolates the core `io_context` execution engine: `C`
concurrent task chains (`64`, `256`, `1,024`) repost themselves until 2,000,000
total dispatches complete across `1–8` workers, with zero hot-path atomic
counters and zero heap allocations per hop. Both backends are tested in two
modes:

- **`post`**: `bnio::io_context::get_post_scheduler()` vs `asio::post(ctx, ...)`
  (normal worker-affine task posting).
- **`defer`**: `bnio::io_context::get_defer_scheduler()` vs
  `asio::defer(ctx, ...)` (shared-queue / cross-worker handoff).

![Scheduler dispatch throughput](charts/io_uring/scheduler_dispatch_overview.svg)

### Results at `chains=256`

| Mode | Workers | bnio ops/s | Asio ops/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: |
| `post` | 1 | 212,599,672 | 66,609,600 | **3.19×** |
| `post` | 2 | 347,938,499 | 4,647,063 | **74.9×** |
| `post` | 4 | 362,855,076 | 4,561,390 | **79.5×** |
| `post` | 8 | 563,411,841 | 2,984,249 | **188.8×** |
| `defer` | 1 | 60,489,311 | 60,811,264 | 0.99× |
| `defer` | 2 | 14,595,186 | 5,595,456 | **2.61×** |
| `defer` | 4 | 10,867,844 | 7,966,317 | **1.36×** |
| `defer` | 8 | 7,212,748 | 4,916,006 | **1.47×** |

The architectural difference shows up cleanly here:

- In **`post` mode**, bnio routes completions from inside a worker straight into
  that worker's lock-free local queue with an intrusive operation node—no mutex,
  no handler wrapper allocation—scaling from **213M ops/s** on 1 thread to
  **563M ops/s** on 8 threads (winning **12 of 12** cells). Under multi-threaded
  `asio::post`, standalone Asio serializes on its central scheduler mutex,
  collapsing to 3–5M ops/s once more than one worker runs.
- In **`defer` mode**, every hop goes through bnio's shared atomic MPSC queue
  on purpose. Even under full cross-worker contention, bnio matches Asio on 1
  thread (**0.99×**) and leads by **1.36×–2.61×** across 2–8 workers (**1.53×**
  overall average, winning **9 of 12** cells).

---

## 8. Part F — UDP Datagram Echo Throughput

Both servers bind `S` UDP sockets (`1`, `16`, `64`) on sequential loopback ports
and echo every datagram with `async_receive_from` / `async_send_to` across 1–4
workers and `64 B`, `512 B`, and `1,400 B` payloads. Across all 162 measured
runs, the client recorded **0 retransmits**.

![UDP datagram echo overview](charts/io_uring/udp_echo_overview.svg)

![UDP datagram echo scaling](charts/io_uring/udp_echo_scaling.svg)

### 8.1 Results at `workers=4`

| Payload | Sockets | bnio msg/s | bnio MiB/s | Asio msg/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 1 | 136,081 | 8.3 | 74,076 | 4.5 | **1.84×** |
| 64 B | 16 | 966,192 | 59.0 | 833,552 | 50.9 | **1.16×** |
| 64 B | 64 | 1,030,680 | 62.9 | 968,031 | 59.1 | **1.06×** |
| 512 B | 1 | 133,986 | 65.4 | 75,533 | 36.9 | **1.77×** |
| 512 B | 16 | 959,491 | 468.5 | 827,552 | 404.1 | **1.16×** |
| 512 B | 64 | 1,014,203 | 495.2 | 950,156 | 463.9 | **1.07×** |
| 1,400 B | 1 | 131,483 | 175.6 | 71,982 | 96.1 | **1.83×** |
| 1,400 B | 16 | 933,028 | 1,245.7 | 808,135 | 1,079.0 | **1.15×** |
| 1,400 B | 64 | 983,203 | 1,312.7 | 927,469 | 1,238.3 | **1.06×** |

Across all 27 cells, bnio averages **1.129×** and wins **15 of 27** cells
(winning **9 of 9** at `workers=4` and peaking at **1.03M datagrams/s**). Even
the lowest single-worker cell (`workers=1, sockets=64, 64 B`) stays at **0.96×**.

---

## 9. Compared with the v0.2.0 Baseline

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). Note that this run also moved to Fedora 45 and
kernel 7.2.15, so the comparison reflects both library changes and OS/kernel
updates.

| Metric | v0.2.0 (2026-09-09) | v0.7.0 (2026-12-28) | Delta |
| --- | ---: | ---: | ---: |
| Part A — TCP echo average ratio | 1.046× | **1.061×** | +1.4% |
| Part A — TCP echo wins | 39 / 48 | **42 / 48** | +3 |
| Part A — 1-worker average | 0.99× | **1.00×** | +0.7% |
| Part A — 2-worker average | 1.01× | **1.04×** | +3.0% |
| Part A — 4-worker average | 1.13× | **1.15×** | +1.4% |
| Part A — 8-worker average | 1.05× | **1.06×** | +0.9% |
| Part B — Timer churn average ratio | 1.001× | **0.994×** | -0.7% |
| Part B — Timer churn wins | 6 / 12 | 5 / 12 | -1 |

Despite the substantial feature additions between v0.2.0 and v0.7.0 (local
sockets, TLS decoupling and callbacks, status-in-value completion refactor,
`io_uring` raw request consolidation, and stricter stop/join synchronization),
multi-connection TCP throughput actually improved slightly across every worker
count, while timer churn stayed squarely at parity.

## 10. Takeaways

- **Multi-worker I/O is bnio's sweet spot.** Per-worker `io_uring` rings and
  worker-local queues eliminate the central reactor/scheduler lock bottleneck,
  producing consistent multi-worker gains across TCP (**1.15×** at 4w), local
  `AF_UNIX` streams (**1.02–2.49×** at 4w), and UDP (**1.06–1.84×** at 4w).
- **Single-connection throughput has no abstraction tax.** On a single TCP
  socket, bnio saturates the same ~9.36 GiB/s kernel loopback ceiling as Asio
  (**0.98–0.99×**) and edges ahead on small ping-pong messages (**1.02×**).
- **Zero-allocation intrusive scheduling scales cleanly.** Posting work within
  workers reaches **563M ops/s** on 8 threads, and even intentional shared-queue
  `defer` contention stays **1.36–2.61×** ahead of `asio::defer` on 2–8 workers.
- **Timers trade slight small-heap overhead for large-heap scaling.** Below
  1,024 timers bnio trails by ~4–5%; at 4,096–16,384 timers it leads by 5–7%.
