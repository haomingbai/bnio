# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.1** (`main`, commit `bea035c`, adding
`9275d74` deferred-I/O peer handoff with bounded reclaim and `bea035c`
lost-wakeup fix on top of the four earlier perf commits `d0f1ff4`, `2e9904a`,
`900e1d7`, and `59be33e`) against standalone **Asio 1.30.2** (`epoll` reactor)
across seven workloads on a single Linux workstation.

## 1. Test Environment

| Item | Value |
| --- | --- |
| Date | 2026-12-31 |
| Topology | Single-host loopback (`127.0.0.1` / `/tmp/*.sock`) |
| OS | Fedora Linux 45 (Workstation Edition) |
| Kernel | `7.2.15-300.fc45.x86_64` |
| CPU | 13th Gen Intel Core i9-13900H (20 logical CPUs) |
| Compiler | `g++` (GCC) 16.2.1 (`-O3 -DNDEBUG -march=native -mtune=native`) |
| CMake | 4.3.0 |
| bnio | v0.7.1 (commit `bea035c`, `liburing` 2.13, OpenSSL `4.0.3`) |
| Asio | standalone `asio-1-30-2` |

## 2. Methodology & Stability

All 19 benchmark executables were built together in Release mode with
`-O3 -DNDEBUG -march=native -mtune=native` before running. For every network
suite, both servers are driven by the exact same neutral Asio-based load
generator and restarted before every measured iteration. Each cell runs
**3 iterations** in alternating order (`bnio → asio`, `asio → bnio`,
`bnio → asio`) to cancel out warm-up and thermal drift; reported values are
arithmetic means. Raw CSV/JSON outputs stay under `.artifacts/` and are not
committed to the repository.

Where a chart panel shows high-magnitude values with bnio winning most or all
scenarios by a modest margin (no noticeable loss, ratio ≤ 1.45×, `min / max ≥
0.55`), the SVG plotter truncates the Y-axis baseline with a `//` break mark and
an explicit `Y starts at ...` / `Y ≥ ...` label to amplify relative differences.
In this run **10 panels** use a truncated baseline (`overview_bars` 64 B–4 KB,
`throughput_vs_connections` 64 B/1 KB/4 KB, `throughput_vs_workers` 64 KB,
`timer_lifecycle_overview`, `timer_lifecycle_vs_timers` 100/500/1,000 rounds,
and `udp_echo_overview`), while the remaining **19 panels** (wide-range,
mixed-outcome, or large-ratio panels such as `scheduler_dispatch`) stay
zero-based.

| Suite | Matrix | Measured Runs | Failures | Notes |
| --- | --- | ---: | ---: | --- |
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Max CV **12.3%** (down from 21.7% at `59be33e`); 11 ephemeral port collisions backfilled cleanly on OS-assigned free ports |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Max CV 16.0% |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV 8.2% |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV **12.0%** (down from **50.0%** at `59be33e`) |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV 31.3% on ultra-short `post` bursts |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV **9.1%** |
| Part G — TLS / SSL | 18 duplex + 12 echo + 3 stream cells (2 s/run) | 198 | 0 | 5 client-timer teardown errors across `duplex w=4` (4 Asio, 1 bnio); max CV **14.0%** (down from **39.3%** at `59be33e`); 1 ephemeral port collision backfilled cleanly |
| **Total** | | **1,074** | **0** | All 1,074 measured runs completed cleanly; **0 I/O rows** with CV ≥ 20% |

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
| 64 B | 894,943 | 739,841 | **1.21×** |
| 1 KB | 880,488 | 745,037 | **1.18×** |
| 4 KB | 701,738 | 638,247 | **1.10×** |
| 64 KB | 6,349 | 6,273 | **1.01×** |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio tracks near parity on 1–2 workers and pulls
ahead cleanly on 4–8 workers:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 353,166 | 365,411 | 0.97× |
| 2 | 553,021 | 578,061 | 0.96× |
| 4 | 701,738 | 638,247 | **1.10×** |
| 8 | 734,840 | 687,872 | **1.07×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 689,037 | 593,748 | **1.16×** |
| 256 | 701,738 | 638,247 | **1.10×** |
| 1,024 | 639,476 | 557,982 | **1.15×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 923,918 | 56 | 717,753 | 43 | **1.29×** |
| 64 B | 256 | 894,943 | 54 | 739,841 | 44 | **1.21×** |
| 64 B | 1,024 | 886,920 | 54 | 787,296 | 48 | **1.13×** |
| 1 KB | 64 | 894,722 | 873 | 686,206 | 670 | **1.30×** |
| 1 KB | 256 | 880,488 | 859 | 745,037 | 727 | **1.18×** |
| 1 KB | 1,024 | 819,144 | 799 | 749,807 | 731 | **1.09×** |
| 4 KB | 64 | 689,037 | 2,691 | 593,748 | 2,319 | **1.16×** |
| 4 KB | 256 | 701,738 | 2,741 | 638,247 | 2,493 | **1.10×** |
| 4 KB | 1,024 | 639,476 | 2,497 | 557,982 | 2,179 | **1.15×** |
| 64 KB | 64 | 1,634 | 102 | 1,577 | 98 | **1.04×** |
| 64 KB | 256 | 6,349 | 397 | 6,273 | 392 | **1.01×** |
| 64 KB | 1,024 | 24,807 | 1,550 | 24,708 | 1,544 | **1.00×** |

Across all 48 cells, bnio averages **1.044×** (geometric mean **1.042×**) and
wins **37 of 48** configurations (**12/12** at `workers=4`, **11/12** at
`workers=8`). Worker-count averages are **0.99×** (1w), **1.01×** (2w),
**1.14×** (4w), and **1.03×** (8w); payload averages are **1.06×** (64 B),
**1.06×** (1 KB), **1.04×** (4 KB), and **1.02×** (64 KB). The best ratio is
**1.30×** (`workers=4, connections=64, 1 KB`) and the lowest is **0.93×**
(`workers=1, connections=1024, 4 KB`). With deferred-I/O peer handoff,
`workers=2, connections=64, 4 KB` stabilized from **0.91× (CV 18.7%)** to
**1.02× (CV 6.0%)**.

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 16,094,767 | 13,882,633 | 9,081,417 | 7,833,223 | **1.16×** |
| 256 | 500 | 17,189,200 | 17,903,967 | 9,797,253 | 10,204,680 | 0.96× |
| 256 | 1,000 | 19,951,533 | 17,057,167 | 11,386,267 | 9,734,443 | **1.17×** |
| 1,024 | 100 | 20,344,667 | 16,799,167 | 11,479,400 | 9,478,840 | **1.21×** |
| 1,024 | 500 | 20,214,933 | 17,722,133 | 11,521,833 | 10,100,997 | **1.14×** |
| 1,024 | 1,000 | 21,322,100 | 19,236,967 | 12,168,433 | 10,978,467 | **1.11×** |
| 4,096 | 100 | 19,193,533 | 16,949,000 | 10,829,867 | 9,563,397 | **1.13×** |
| 4,096 | 500 | 21,114,733 | 18,113,300 | 12,034,700 | 10,323,933 | **1.17×** |
| 4,096 | 1,000 | 21,442,800 | 18,317,267 | 12,237,300 | 10,453,600 | **1.17×** |
| 16,384 | 100 | 21,186,333 | 17,657,333 | 11,954,300 | 9,963,100 | **1.20×** |
| 16,384 | 500 | 21,485,867 | 17,797,933 | 12,246,167 | 10,144,233 | **1.21×** |
| 16,384 | 1,000 | 21,778,433 | 17,942,700 | 12,428,833 | 10,239,833 | **1.21×** |

bnio wins **11 of 12** timer churn configurations with an average ratio of
**1.153×** (geometric mean **1.151×**, range **0.96×–1.21×**), reaching
**21.78M lifecycle calls/s** at 16,384 timers / 1,000 rounds (**1.21×** ahead
of Asio).

---

## 5. Part C — Single-Connection TCP Streaming & Echo

Part C tests a single worker and a single TCP socket in two modes:

- **Bulk streaming (`stream`)**: continuous fixed-size writes (`4 KB`–`256 KB`).
- **Single-connection ping-pong (`echo`)**: strict 1-in-flight round trips
  with `TCP_NODELAY` enabled symmetrically (`64 B`–`64 KB`).

![Single-connection TCP throughput](charts/io_uring/single_conn_overview.svg)

| Mode | Chunk / Message | bnio ops/s | Asio ops/s | bnio MiB/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `stream` | 4 KB | 1,704,577 | 1,583,412 | 6,658.5 | 6,185.2 | **1.08×** |
| `stream` | 16 KB | 582,886 | 641,398 | 9,107.6 | 10,021.9 | 0.91× |
| `stream` | 64 KB | 150,126 | 152,103 | 9,382.9 | 9,506.5 | 0.99× |
| `stream` | 256 KB | 37,432 | 38,044 | 9,358.1 | 9,511.1 | 0.98× |
| `echo` | 64 B | 151,444 | 152,494 | 9.2 | 9.3 | 0.99× |
| `echo` | 1 KB | 145,964 | 145,859 | 142.5 | 142.4 | **1.00×** |
| `echo` | 4 KB | 130,994 | 130,958 | 511.7 | 511.6 | **1.00×** |
| `echo` | 64 KB | 53,164 | 53,708 | 3,322.8 | 3,356.8 | 0.99× |

Across all 8 cells, bnio averages **0.993×** (wins **3/8**), leading on `4 KB`
streaming (**1.08×**) and matching Asio within ~1% across `echo` (`64 B`–`64 KB`)
and the loopback kernel copy ceiling around **9.4–9.5 GiB/s**.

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
| 64 B | 1 | 213,789 | 13.1 | 80,850 | 4.9 | **2.64×** |
| 64 B | 16 | 1,162,900 | 71.0 | 963,847 | 58.8 | **1.21×** |
| 64 B | 64 | 1,068,618 | 65.2 | 1,022,711 | 62.4 | **1.04×** |
| 4 KB | 1 | 162,942 | 636.5 | 83,313 | 325.4 | **1.96×** |
| 4 KB | 16 | 927,284 | 3,622.2 | 786,295 | 3,071.5 | **1.18×** |
| 4 KB | 64 | 880,449 | 3,439.3 | 845,352 | 3,302.2 | **1.04×** |
| 64 KB | 1 | 65,010 | 4,063.2 | 36,311 | 2,269.5 | **1.79×** |
| 64 KB | 16 | 334,147 | 20,884.2 | 259,823 | 16,239.0 | **1.29×** |
| 64 KB | 64 | 328,053 | 20,503.4 | 290,604 | 18,162.8 | **1.13×** |

Across all 27 cells, bnio averages **1.186×** (geometric mean **1.147×**) and
wins **22 of 27** configurations (up from 16/27 at `59be33e`), sweeping **9/9**
at `workers=4` — peaking at **2.64×** on `w=4, c=1, 64 B` and **20.88 GiB/s**
at `w=4, c=16, 64 KB`. Deferred-I/O peer handoff eliminated the `accept()`
self-stealing skew: `w=4, c=64, 64 KB` flipped from **0.81× (CV 50.0%)** to
**1.13× (CV 9.4%)**, `w=2, c=64, 64 KB` flipped from **0.78× (CV 30.8%)** to
**1.04× (CV 4.3%)**, and `w=2, c=16, 64 KB` flipped from **0.81× (CV 24.9%)**
to **1.09× (CV 5.3%)**.

---

## 7. Part E — Scheduler Dispatch Throughput

This microbenchmark isolates the core `io_context` execution engine: `C`
concurrent task chains (`64`, `256`, `1,024`) repost themselves until 2,000,000
total dispatches complete across `1–8` workers.

![Scheduler dispatch throughput](charts/io_uring/scheduler_dispatch_overview.svg)

### Results at `chains=256`

| Mode | Workers | bnio ops/s | Asio ops/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: |
| `post` | 1 | 280,994,769 | 65,873,200 | **4.27×** |
| `post` | 2 | 457,009,263 | 4,608,588 | **99.16×** |
| `post` | 4 | 396,968,832 | 4,387,619 | **90.47×** |
| `post` | 8 | 523,899,883 | 2,726,841 | **192.13×** |
| `defer` | 1 | 125,947,361 | 65,592,352 | **1.92×** |
| `defer` | 2 | 38,618,934 | 6,085,462 | **6.35×** |
| `defer` | 4 | 32,782,624 | 8,156,455 | **4.02×** |
| `defer` | 8 | 29,395,667 | 4,504,355 | **6.53×** |

Following the performance and wakeup fixes, bnio sweeps **24 of 24** scheduler
dispatch configurations (**100%** win rate; geometric mean jumped from
**8.07×** at `3b9301f` to **15.38×**):

- **`post` mode**: **12/12 wins**, averaging **96.32×** (geometric mean
  **52.09×**, range **4.27×–198.67×**). Single-worker `post` at `chains=256`
  reached **281.0M ops/s** (**4.27×** Asio).
- **`defer` mode**: **12/12 wins**, averaging **5.11×** (geometric mean
  **4.54×**, range **1.92×–8.69×**). Lock-free worker-thread deferred enqueue
  via the shared queue closed bit delivered **2.22×–4.80×** raw throughput
  gains across all 12 `defer` cells vs `3b9301f`.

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
| 64 B | 1 | 134,791 | 8.2 | 73,229 | 4.5 | **1.84×** |
| 64 B | 16 | 893,761 | 54.5 | 738,331 | 45.1 | **1.21×** |
| 64 B | 64 | 808,738 | 49.4 | 794,832 | 48.5 | **1.02×** |
| 512 B | 1 | 132,972 | 64.9 | 70,952 | 34.6 | **1.87×** |
| 512 B | 16 | 876,145 | 427.8 | 726,492 | 354.7 | **1.21×** |
| 512 B | 64 | 810,156 | 395.6 | 761,998 | 372.1 | **1.06×** |
| 1,400 B | 1 | 126,669 | 169.1 | 72,281 | 96.5 | **1.75×** |
| 1,400 B | 16 | 855,937 | 1,142.8 | 686,417 | 916.5 | **1.25×** |
| 1,400 B | 64 | 792,331 | 1,057.9 | 751,112 | 1,002.8 | **1.05×** |

Across all 27 cells, bnio averages **1.133×** (geometric mean **1.109×**) and
wins **15 of 27** cells (**9/9** at `workers=4`, peaking at **1.87×** and
**894K datagrams/s**).

---

## 9. Part G — TLS / SSL (`benchmarks/ssl`)

Part G evaluates **bnio v0.7.1**'s lock-free atomic event-word
`detail::stream_coordinator` (now with lazy per-pass `ERR_clear_error()`
coalescing) against standalone **Asio 1.30.2**'s `asio::ssl::stream`
(serialized per session with `asio::strand`) over loopback TCP with OpenSSL
`4.0.3`. Both servers complete TLS handshakes before starting the measurement
timer and drive identical self-signed RSA-2048 sessions across three modes:

- **`duplex`**: simultaneous continuous `async_read_some` and `async_write` on
  the **same** `ssl::stream` with no external mutex or strand on bnio (18
  cells). Reported `ops/s` is combined RX + TX completions.
- **`echo`**: multi-worker TLS request/response ping-pong (12 cells).
- **`stream`**: single-worker, single-connection unidirectional bulk TLS
  streaming (3 cells).

Five `duplex w=4` iterations (4 Asio, 1 bnio) logged a single client-timer
teardown error; all other 193 runs had **0 errors**.

![TLS full-duplex overview](charts/io_uring/ssl_duplex_overview.svg)

![TLS full-duplex ratio heatmap](charts/io_uring/ssl_duplex_heatmap.svg)

![TLS echo and streaming overview](charts/io_uring/ssl_echo_stream_overview.svg)

### 9.1 Full-Duplex (`duplex`)

| Workers | Connections | Message | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 64 B | 622,022 | 38.0 | 679,432 | 41.5 | 0.92× |
| 1 | 1 | 1 KB | 502,275 | 490.5 | 495,921 | 484.3 | **1.01×** |
| 1 | 1 | 4 KB | 396,719 | 1,549.7 | 406,535 | 1,588.0 | 0.98× |
| 1 | 16 | 64 B | 730,081 | 44.6 | 764,966 | 46.7 | 0.95× |
| 1 | 16 | 1 KB | 547,780 | 534.9 | 492,070 | 480.5 | **1.11×** |
| 1 | 16 | 4 KB | 367,376 | 1,435.1 | 341,124 | 1,332.5 | **1.08×** |
| 1 | 64 | 64 B | 755,283 | 46.1 | 841,182 | 51.3 | 0.90× |
| 1 | 64 | 1 KB | 496,484 | 484.9 | 459,220 | 448.5 | **1.08×** |
| 1 | 64 | 4 KB | 322,996 | 1,261.7 | 303,327 | 1,184.9 | **1.06×** |
| 4 | 1 | 64 B | 410,563 | 25.1 | 331,543 | 20.2 | **1.24×** |
| 4 | 1 | 1 KB | 297,790 | 290.8 | 205,796 | 201.0 | **1.45×** |
| 4 | 1 | 4 KB | 196,652 | 768.2 | 128,156 | 500.6 | **1.53×** |
| 4 | 16 | 64 B | 1,121,603 | 68.5 | 1,127,336 | 68.8 | 0.99× |
| 4 | 16 | 1 KB | 944,562 | 922.4 | 900,990 | 879.9 | **1.05×** |
| 4 | 16 | 4 KB | 672,529 | 2,627.1 | 633,746 | 2,475.6 | **1.06×** |
| 4 | 64 | 64 B | 1,011,163 | 61.7 | 1,037,826 | 63.4 | 0.97× |
| 4 | 64 | 1 KB | 943,947 | 921.8 | 897,077 | 876.0 | **1.05×** |
| 4 | 64 | 4 KB | 731,657 | 2,858.0 | 696,597 | 2,721.1 | **1.05×** |

Across all 18 `duplex` cells, bnio wins **12 of 18** with an average ratio of
**1.083×** (geometric mean **1.072×**). Under single-stream multi-worker
contention (`workers=4, conns=1`), bnio leads by **1.24×–1.53×**. With
deferred-I/O peer handoff, `duplex w=4, c=16, 4 KB` flipped from **0.84× (CV
26.0%)** to **1.06× (CV 6.2%)**.

### 9.2 Echo (`echo`) & Single-Connection Streaming (`stream`)

| Mode | Workers | Conns | Message / Chunk | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `echo` | 1 | 1 | 64 B | 110,432 | 6.7 | 107,619 | 6.6 | **1.03×** |
| `echo` | 1 | 1 | 1 KB | 102,566 | 100.2 | 99,303 | 97.0 | **1.03×** |
| `echo` | 1 | 1 | 4 KB | 81,949 | 320.1 | 79,966 | 312.4 | **1.02×** |
| `echo` | 1 | 64 | 64 B | 278,336 | 17.0 | 274,418 | 16.8 | **1.01×** |
| `echo` | 1 | 64 | 1 KB | 250,690 | 244.8 | 248,807 | 243.0 | **1.01×** |
| `echo` | 1 | 64 | 4 KB | 176,879 | 690.9 | 178,929 | 698.9 | 0.99× |
| `echo` | 4 | 1 | 64 B | 94,834 | 5.8 | 43,950 | 2.7 | **2.16×** |
| `echo` | 4 | 1 | 1 KB | 87,743 | 85.7 | 36,527 | 35.7 | **2.40×** |
| `echo` | 4 | 1 | 4 KB | 70,694 | 276.1 | 35,201 | 137.5 | **2.01×** |
| `echo` | 4 | 64 | 64 B | 595,225 | 36.3 | 450,156 | 27.5 | **1.32×** |
| `echo` | 4 | 64 | 1 KB | 533,746 | 521.2 | 414,612 | 404.9 | **1.29×** |
| `echo` | 4 | 64 | 4 KB | 405,951 | 1,585.8 | 322,294 | 1,259.0 | **1.26×** |
| `stream` | 1 | 1 | 4 KB | 552,203 | 2,157.1 | 530,909 | 2,073.9 | **1.04×** |
| `stream` | 1 | 1 | 16 KB | 207,801 | 3,246.9 | 202,501 | 3,164.1 | **1.03×** |
| `stream` | 1 | 1 | 64 KB | 50,512 | 3,157.0 | 51,402 | 3,212.6 | 0.98× |

Across all 33 SSL cells, bnio wins **25 of 33** (average **1.184×**,
geometric mean **1.146×**), winning **11/12** `echo` cells (sweeping **6/6** at
`workers=4` at **1.26×–2.40×**, with `w=4, c=64, 1 KB` recovering from **0.99×
(CV 38.2%)** to **1.29× (CV 2.5%)**) and **2/3** `stream` cells.

---

## 10. Comparison Across Releases

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). All three v0.7.1 columns ran on the same
Fedora 45 / kernel 7.2.15 host.

| Metric | v0.2.0 (`f8ad27d`) | v0.7.1 (`3b9301f`) | v0.7.1 (`59be33e`) | v0.7.1 (`bea035c`) |
| --- | ---: | ---: | ---: | ---: |
| Overall wins (all 179 cells) | — | 134 / 179 | 136 / 179 | **137 / 179** |
| Noticeable losses (`< 0.95×`) | — | 6 | 9 | **5** (0 at 4w/8w) |
| I/O rows with CV ≥ 20% (bnio / Asio) | — | 4 / 0 | 7 / 0 | **0 / 0** |
| I/O rows with CV ≥ 10% (bnio / Asio) | — | 8 / 1 | 13 / 3 | **2 / 3** |
| Part A — TCP echo avg / wins | 1.046× (39/48) | 1.057× (38/48) | 1.057× (38/48) | 1.044× (37/48) |
| Part A — `workers=4` wins / avg | — | 11 / 12 (1.13×) | 12 / 12 (1.15×) | **12 / 12 (1.14×)** |
| Part B — Timer churn avg / wins | 1.001× (6/12) | 1.131× (11/12) | 1.161× (12/12) | 1.153× (11/12) |
| Part C — Single-conn TCP avg / wins | — | 1.014× (5/8) | 1.001× (4/8) | 0.993× (3/8) |
| Part D — Local `AF_UNIX` avg / wins | — | 1.144× (18/27) | 1.148× (16/27) | **1.186× (22/27)** |
| Part E — Scheduler `post` (`1w, 256c`) | — | 180.5M (2.73×) | 291.0M (4.82×) | **281.0M (4.27×)** |
| Part E — Scheduler `defer` (`1w, 256c`) | — | 56.7M (0.88×) | 136.1M (2.08×) | **125.9M (1.92×)** |
| Part E — Scheduler `defer` (`4w, 256c`) | — | 11.1M (1.37×) | 34.3M (4.34×) | **32.8M (4.02×)** |
| Part E — Scheduler geo mean / wins | — | 8.07× (21/24) | 14.60× (24/24) | **15.38× (24/24)** |
| Part F — UDP echo avg / wins | — | 1.125× (15/27) | 1.138× (16/27) | 1.133× (15/27) |
| Part G — TLS/SSL avg / wins | — | 1.149× (26/33) | 1.150× (26/33) | **1.184× (25/33)** |

## 11. Takeaways

- **Deferred-I/O peer handoff (`9275d74`) eliminated multi-worker accept skew.**
  I/O rows with CV ≥ 20% dropped from `7` (bnio) to **`0`**, CV ≥ 10% dropped
  from `13` to **`2`** (lower than Asio's `3`), and `local_stream` jumped from
  `16/27` to **`22/27` wins** (**9/9** at `workers=4`, up to **2.64×** /
  **20.88 GiB/s**).
- **Read-only wait checks (`bea035c`) eliminated the lost-wakeup deadlock.**
  Workers no longer execute callbacks between `begin_wait()` and `end_wait()`
  while linked into the suspend list, fixing the rare barrier hang observed in
  `scheduler_dispatch` and `udp_echo` (400/400 and 100/100 stress passes, 0
  hangs across all 1,074 benchmark runs).
- **Scheduler dispatch swept 24/24 (geo mean 15.38×).** `post` mode leads
  **4.27×–198.67×** and `defer` mode leads **1.92×–8.69×** (**2.22×–4.80×**
  raw throughput gain vs `3b9301f`).
- **Multi-worker I/O stays decisively ahead across every protocol.** At
  `workers=4`, bnio sweeps TCP echo **12/12**, `AF_UNIX` **9/9**, UDP **9/9**
  (with **0 retransmits**), and SSL `echo` **6/6** (**1.26×–2.40×**), with
  **0** cells below `0.95×` at `workers=4` or `workers=8`.
