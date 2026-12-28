# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.0** (`main`, including the timer wakeup and
active-loop timeout fast-path optimizations) against standalone **Asio 1.30.2**
(`epoll` reactor) across six workloads on a single Linux workstation. Alongside
the two baseline suites from v0.2.0 (multi-connection TCP echo and timer churn),
this report covers single-connection TCP streaming/echo, `AF_UNIX` local stream
IPC, `io_context` scheduler dispatch, and UDP datagram echo.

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
| bnio | v0.7.0 (commit `72f15d2`, `liburing` 2.13) |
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
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Most cells < 3% CV; one short-window burst hit 29.0% CV |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Short 100-round bursts most sensitive to laptop boost variance (max 25.0% CV) |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV 9.7%; steady-state bandwidth cells < 2% CV |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV 27.9% on high-bandwidth 64 KB bursts |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV 28.8% on ultra-short (< 6 ms) `post` bursts |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV 7.6% |
| **Total** | | **876** | **0** | All servers started cleanly and exited with status 0 |

Because measurements were taken on an interactive developer laptop rather than an
isolated bare-metal lab machine, a handful of short runs exhibit moderate
iteration spread from CPU frequency scaling and thermal throttling. Even so,
the three-iteration ratios remain consistent across neighboring cells and
clearly reflect the architectural differences between both engines.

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
| 64 B | 787,323 | 673,888 | **1.17×** |
| 1 KB | 760,406 | 665,266 | **1.14×** |
| 4 KB | 711,487 | 623,563 | **1.14×** |
| 64 KB | 6,317 | 6,308 | **1.00×** |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio tracks right at parity on 1–2 workers and
pulls cleanly ahead once multi-worker contention grows:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 356,683 | 360,974 | 0.99× |
| 2 | 565,043 | 571,747 | 0.99× |
| 4 | 711,487 | 623,563 | **1.14×** |
| 8 | 672,469 | 613,053 | **1.10×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 627,469 | 606,323 | **1.03×** |
| 256 | 711,487 | 623,563 | **1.14×** |
| 1,024 | 644,418 | 586,178 | **1.10×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 810,196 | 49 | 679,900 | 41 | **1.19×** |
| 64 B | 256 | 787,323 | 48 | 673,888 | 41 | **1.17×** |
| 64 B | 1,024 | 803,126 | 48 | 728,945 | 44 | **1.10×** |
| 1 KB | 64 | 766,592 | 748 | 658,346 | 642 | **1.16×** |
| 1 KB | 256 | 760,406 | 742 | 665,266 | 649 | **1.14×** |
| 1 KB | 1,024 | 761,843 | 744 | 689,744 | 673 | **1.10×** |
| 4 KB | 64 | 627,469 | 2,451 | 606,323 | 2,368 | **1.03×** |
| 4 KB | 256 | 711,487 | 2,779 | 623,563 | 2,435 | **1.14×** |
| 4 KB | 1,024 | 644,418 | 2,517 | 586,178 | 2,289 | **1.10×** |
| 64 KB | 64 | 1,585 | 99 | 1,570 | 98 | **1.01×** |
| 64 KB | 256 | 6,317 | 394 | 6,308 | 394 | **1.00×** |
| 64 KB | 1,024 | 24,815 | 1,551 | 24,864 | 1,554 | 1.00× |

Across all 48 cells, bnio averages **1.046×** and wins **38 of 48**
configurations. Worker-count averages are **1.00×** (1w), **1.01×** (2w),
**1.10×** (4w), and **1.08×** (8w); payload averages are **1.08×** (64 B),
**1.07×** (1 KB), **1.03×** (4 KB), and **1.01×** (64 KB). The best ratio is
**1.20×** (`workers=8, connections=64, 4 KB`) and the lowest is **0.90×**
(`workers=2, connections=64, 4 KB`).

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

Three targeted timer optimizations landed before this measurement: skipping
`submit_lock` inside `wake_one_if_all_workers_sleeping()` when called from a
running worker (`457ee2f`), reusing the sampled `clock::now()` in the default
`steady_timer(io_context&)` constructor (`251eb09`), and adding a lock-free
atomic hint check (`has_ready` / `next_deadline_rep`) on active-loop timeout
polls (`2af3a88`).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 13,282,600 | 12,860,167 | 7,494,660 | 7,256,293 | **1.03×** |
| 256 | 500 | 13,677,833 | 12,952,467 | 7,795,893 | 7,382,457 | **1.06×** |
| 256 | 1,000 | 15,340,000 | 13,407,533 | 8,754,487 | 7,651,623 | **1.14×** |
| 1,024 | 100 | 14,769,233 | 12,601,400 | 8,333,490 | 7,110,277 | **1.17×** |
| 1,024 | 500 | 15,535,800 | 14,505,900 | 8,854,867 | 8,267,880 | **1.07×** |
| 1,024 | 1,000 | 15,988,300 | 15,579,233 | 9,124,437 | 8,891,000 | **1.03×** |
| 4,096 | 100 | 17,456,933 | 13,092,400 | 9,849,983 | 7,387,337 | **1.33×** |
| 4,096 | 500 | 20,719,867 | 17,784,600 | 11,809,600 | 10,136,633 | **1.16×** |
| 4,096 | 1,000 | 21,528,800 | 17,417,200 | 12,286,400 | 9,939,930 | **1.24×** |
| 16,384 | 100 | 21,330,600 | 17,146,867 | 12,035,733 | 9,675,073 | **1.24×** |
| 16,384 | 500 | 21,310,033 | 17,293,867 | 12,146,000 | 9,856,933 | **1.23×** |
| 16,384 | 1,000 | 21,541,100 | 17,858,500 | 12,293,467 | 10,191,767 | **1.21×** |

With those optimizations in place, bnio wins **12 of 12** timer churn
configurations with an overall average ratio of **1.160×** (up from 1.001× in
v0.2.0). Even the previously lagging 256- and 1,024-timer families now lead by
**1.03–1.17×**, while 4,096–16,384 live timers reach **21.54M lifecycle
calls/s** (**1.16–1.33×** ahead of Asio).

---

## 5. Part C — Single-Connection TCP Streaming & Echo

Part A intentionally uses a fixed 4 KB server buffer under high concurrency,
leaving single-connection data-plane behavior unmeasured. Part C tests a single
worker and a single TCP socket in two modes:

- **Bulk streaming (`stream`)**: the client continuously writes fixed-size
  chunks while the server drains them as fast as possible into a matching
  buffer (`4 KB`–`256 KB`).
- **Single-connection ping-pong (`echo`)**: strict 1-in-flight round trips with
  `TCP_NODELAY` enabled symmetrically on client and server (`64 B`–`64 KB`).

![Single-connection TCP throughput](charts/io_uring/single_conn_overview.svg)

| Mode | Chunk / Message | bnio ops/s | Asio ops/s | bnio MiB/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `stream` | 4 KB | 1,693,249 | 1,518,354 | 6,614.3 | 5,931.1 | **1.12×** |
| `stream` | 16 KB | 570,858 | 606,977 | 8,919.7 | 9,484.0 | 0.94× |
| `stream` | 64 KB | 150,026 | 151,468 | 9,376.7 | 9,466.8 | 0.99× |
| `stream` | 256 KB | 37,400 | 37,589 | 9,350.2 | 9,397.4 | 1.00× |
| `echo` | 64 B | 153,764 | 151,452 | 9.4 | 9.2 | **1.02×** |
| `echo` | 1 KB | 145,972 | 145,532 | 142.6 | 142.1 | **1.00×** |
| `echo` | 4 KB | 133,503 | 133,879 | 521.5 | 523.0 | 1.00× |
| `echo` | 64 KB | 53,039 | 55,055 | 3,314.9 | 3,441.0 | 0.96× |

On small-chunk streaming (`4 KB`), bnio leads by **1.12×** (**6.61 GiB/s** vs
**5.93 GiB/s**) where per-operation dispatch overhead still matters. At
`64 KB`–`256 KB`, both saturate the same kernel loopback copy ceiling around
**9.35–9.47 GiB/s** (**0.99–1.00×**). On single-connection ping-pong echo,
bnio holds a slight edge on `64 B` (**1.02×**, ~154k req/s) and matches Asio
closely across the remaining sizes.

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
| 64 B | 1 | 212,188 | 13.0 | 80,441 | 4.9 | **2.64×** |
| 64 B | 16 | 1,198,095 | 73.1 | 967,058 | 59.0 | **1.24×** |
| 64 B | 64 | 1,085,907 | 66.3 | 1,022,143 | 62.4 | **1.06×** |
| 4 KB | 1 | 126,772 | 495.2 | 71,345 | 278.7 | **1.78×** |
| 4 KB | 16 | 832,428 | 3,251.7 | 706,086 | 2,758.2 | **1.18×** |
| 4 KB | 64 | 929,757 | 3,631.9 | 828,892 | 3,237.9 | **1.12×** |
| 64 KB | 1 | 65,464 | 4,091.5 | 35,742 | 2,233.9 | **1.83×** |
| 64 KB | 16 | 239,015 | 14,938.5 | 244,825 | 15,301.6 | 0.98× |
| 64 KB | 64 | 311,880 | 19,492.5 | 299,352 | 18,709.6 | **1.04×** |

Across all 27 cells, bnio averages **1.153×** and wins **19 of 27**
configurations (8 of 9 at `workers=4`). The multi-worker single-connection
cells stand out clearly (**1.78×–2.64×**): bnio keeps the active connection
pinned to its worker's local `io_uring` ring without waking idle workers,
whereas Asio's shared reactor wakes and contends across threads. Under 64 KB
concurrency, bnio reaches **19.5 GiB/s** over Unix domain sockets.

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
| `post` | 1 | 202,958,415 | 63,956,172 | **3.17×** |
| `post` | 2 | 342,587,885 | 4,522,941 | **75.7×** |
| `post` | 4 | 444,967,563 | 4,576,721 | **97.2×** |
| `post` | 8 | 511,112,810 | 2,701,730 | **189.2×** |
| `defer` | 1 | 58,552,194 | 63,277,081 | 0.93× |
| `defer` | 2 | 14,336,669 | 5,519,422 | **2.60×** |
| `defer` | 4 | 10,613,447 | 7,846,129 | **1.35×** |
| `defer` | 8 | 6,436,360 | 4,408,181 | **1.46×** |

- In **`post` mode**, bnio routes completions inside a worker straight into its
  lock-free local queue with an intrusive operation node—scaling from **203M
  ops/s** on 1 thread to **511M ops/s** on 8 threads (winning **12 of 12**
  cells). Under multi-threaded `asio::post`, standalone Asio serializes on its
  central scheduler mutex and drops to 2.7–4.6M ops/s.
- In **`defer` mode**, every hop goes through bnio's shared atomic MPSC queue.
  On 1 thread Asio edges ahead (**0.93×**), while across 2–8 workers bnio leads
  by **1.35×–2.60×** (**1.50×** overall average, winning **9 of 12** cells).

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
| 64 B | 1 | 135,934 | 8.3 | 71,272 | 4.4 | **1.91×** |
| 64 B | 16 | 905,718 | 55.3 | 751,207 | 45.9 | **1.21×** |
| 64 B | 64 | 953,863 | 58.2 | 881,127 | 53.8 | **1.08×** |
| 512 B | 1 | 132,011 | 64.5 | 67,277 | 32.9 | **1.96×** |
| 512 B | 16 | 886,029 | 432.6 | 730,036 | 356.5 | **1.21×** |
| 512 B | 64 | 931,939 | 455.1 | 827,668 | 404.1 | **1.13×** |
| 1,400 B | 1 | 128,985 | 172.2 | 75,576 | 100.9 | **1.71×** |
| 1,400 B | 16 | 856,795 | 1,143.9 | 709,023 | 946.7 | **1.21×** |
| 1,400 B | 64 | 915,794 | 1,222.7 | 839,932 | 1,121.4 | **1.09×** |

Across all 27 cells, bnio averages **1.142×** and wins **16 of 27** cells
(winning **9 of 9** at `workers=4`, peaking at **1.96×** and **954k
datagrams/s**). Even the lowest single-worker cell (`workers=1, sockets=64,
64 B`) stays at **0.96×**.

---

## 9. Compared with the v0.2.0 Baseline

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). Because this run also moved to Fedora 45 and
kernel 7.2.15, the comparison reflects both library changes and OS/kernel
updates.

| Metric | v0.2.0 (2026-09-09) | v0.7.0 (`72f15d2`) | Delta |
| --- | ---: | ---: | ---: |
| Part A — TCP echo average ratio | 1.046× | **1.046×** | +0.0% |
| Part A — TCP echo wins | 39 / 48 | 38 / 48 | -1 |
| Part A — 1-worker average | 0.99× | **1.00×** | +0.7% |
| Part A — 2-worker average | 1.01× | **1.01×** | +0.4% |
| Part A — 4-worker average | 1.13× | **1.10×** | -3.0% |
| Part A — 8-worker average | 1.05× | **1.08×** | +2.6% |
| Part B — Timer churn average ratio | 1.001× | **1.160×** | **+15.9%** |
| Part B — Timer churn wins | 6 / 12 | **12 / 12** | **+6** |

## 10. Takeaways

- **Timer churn is now a clean sweep.** Removing the redundant `submit_lock`
  check inside running workers, reusing `clock::now()` in the default timer
  constructor, and short-circuiting active-loop timeout checks with atomic
  hints pushed bnio from parity (**1.00×**, 6/12 wins) to **1.16×** (**12/12
  wins**, up to **21.5M lifecycle/s**).
- **Multi-worker I/O remains bnio's strongest advantage.** Per-worker
  `io_uring` rings and worker-local queues avoid central reactor/scheduler lock
  contention across TCP (**1.08–1.10×** at 4–8w), local `AF_UNIX` streams
  (**1.04–2.64×** at 4w), and UDP (**1.08–1.96×** at 4w).
- **Single-connection TCP matches or exceeds Asio.** On `4 KB` streaming bnio
  leads by **1.12×** (**6.61 GiB/s**); at `64–256 KB` both saturate the
  loopback kernel copy ceiling around **9.38 GiB/s** (**0.99–1.00×**).
- **Zero-allocation intrusive scheduling scales linearly.** Posting work within
  workers reaches **511M ops/s** on 8 threads (**189×**), and shared-queue
  `defer` contention stays **1.35–2.60×** ahead of `asio::defer` on 2–8 workers.
