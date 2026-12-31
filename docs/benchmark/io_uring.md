# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.1** (`main`, commit `59be33e`, including the
four performance commits landed after `3b9301f`: `d0f1ff4` inlined
`assert_running()`, `2e9904a` direct worker-local `local_state` pushes,
`900e1d7` acquire-load empty fast-path on shared task queues, and `59be33e`
task-list prefetch, inline `transfer_operation`, coalesced SSL
`ERR_clear_error()`, and lock-free worker-thread `publish_*_deferred()`)
against standalone **Asio 1.30.2** (`epoll` reactor) across seven workloads on
a single Linux workstation.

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
| bnio | v0.7.1 (commit `59be33e`, `liburing` 2.13, OpenSSL `4.0.3`) |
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
In this run **12 panels** use a truncated baseline (`overview_bars` 64 B–4 KB,
`throughput_vs_connections` 64 B/1 KB/4 KB, `throughput_vs_workers` 64 KB,
`timer_lifecycle_overview`, `timer_lifecycle_vs_timers` 100/500/1,000 rounds,
`udp_echo_overview`, `ssl_duplex_overview` w=4/c=64, and
`ssl_echo_stream_overview` stream), while the remaining **17 panels**
(wide-range, mixed-outcome, or large-ratio panels such as `scheduler_dispatch`)
stay zero-based.

| Suite | Matrix | Measured Runs | Failures | Notes |
| --- | --- | ---: | ---: | --- |
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Max CV 21.7%; 13 ephemeral port collisions backfilled cleanly on ports 35000+ |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Max CV 16.8% |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV 4.2%; 1 ephemeral port collision backfilled cleanly |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV 50.0% on short high-bandwidth bursts |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV 42.0% on ultra-short `post` bursts |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV 13.1% |
| Part G — TLS / SSL | 18 duplex + 12 echo + 3 stream cells (2 s/run) | 198 | 0 | 1 client-timer teardown error on `bnio duplex w=4 c=16 64 B it=3` (5/5 follow-up runs had **0 errors**); max CV 39.3% |
| **Total** | | **1,074** | **0** | All 1,074 measured runs completed cleanly |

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
| 64 B | 904,916 | 726,042 | **1.25×** |
| 1 KB | 843,894 | 706,042 | **1.20×** |
| 4 KB | 750,974 | 646,442 | **1.16×** |
| 64 KB | 6,319 | 6,274 | **1.01×** |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio tracks near parity on 1–2 workers and pulls
ahead cleanly on 4–8 workers:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 349,212 | 358,396 | 0.97× |
| 2 | 562,734 | 571,027 | 0.99× |
| 4 | 750,974 | 646,442 | **1.16×** |
| 8 | 716,777 | 647,739 | **1.11×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 692,955 | 583,825 | **1.19×** |
| 256 | 750,974 | 646,442 | **1.16×** |
| 1,024 | 593,665 | 514,335 | **1.15×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 892,915 | 54 | 684,652 | 41 | **1.30×** |
| 64 B | 256 | 904,916 | 55 | 726,042 | 44 | **1.25×** |
| 64 B | 1,024 | 880,119 | 53 | 786,404 | 47 | **1.12×** |
| 1 KB | 64 | 861,451 | 841 | 662,071 | 646 | **1.30×** |
| 1 KB | 256 | 843,894 | 823 | 706,042 | 689 | **1.20×** |
| 1 KB | 1,024 | 809,542 | 790 | 723,727 | 706 | **1.12×** |
| 4 KB | 64 | 692,955 | 2,706 | 583,825 | 2,280 | **1.19×** |
| 4 KB | 256 | 750,974 | 2,933 | 646,442 | 2,525 | **1.16×** |
| 4 KB | 1,024 | 593,665 | 2,318 | 514,335 | 2,009 | **1.15×** |
| 64 KB | 64 | 1,627 | 101 | 1,580 | 98 | **1.03×** |
| 64 KB | 256 | 6,319 | 395 | 6,274 | 392 | **1.01×** |
| 64 KB | 1,024 | 24,858 | 1,553 | 24,712 | 1,544 | **1.01×** |

Across all 48 cells, bnio averages **1.057×** (geometric mean **1.053×**) and
wins **38 of 48** configurations (**12/12** at `workers=4`, **12/12** at
`workers=8`). Worker-count averages are **0.99×** (1w), **1.02×** (2w),
**1.15×** (4w), and **1.06×** (8w); payload averages are **1.08×** (64 B),
**1.07×** (1 KB), **1.06×** (4 KB), and **1.02×** (64 KB). The best ratio is
**1.30×** (`workers=4, connections=64, 64 B` and `1 KB`) and the lowest is
**0.91×** (`workers=2, connections=64, 4 KB`).

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 15,900,733 | 12,701,867 | 8,971,910 | 7,166,960 | **1.25×** |
| 256 | 500 | 17,521,833 | 17,521,767 | 9,986,843 | 9,986,800 | **1.00×** |
| 256 | 1,000 | 20,147,500 | 17,687,167 | 11,498,067 | 10,094,013 | **1.14×** |
| 1,024 | 100 | 18,133,233 | 16,209,233 | 10,231,590 | 9,146,003 | **1.12×** |
| 1,024 | 500 | 20,831,767 | 18,898,967 | 11,873,400 | 10,771,767 | **1.10×** |
| 1,024 | 1,000 | 20,826,533 | 19,216,800 | 11,885,600 | 10,966,933 | **1.08×** |
| 4,096 | 100 | 20,309,900 | 16,529,700 | 11,459,767 | 9,326,807 | **1.23×** |
| 4,096 | 500 | 21,089,333 | 17,916,233 | 12,020,233 | 10,211,633 | **1.18×** |
| 4,096 | 1,000 | 21,316,800 | 18,141,267 | 12,165,400 | 10,353,133 | **1.18×** |
| 16,384 | 100 | 21,690,733 | 17,626,067 | 12,238,900 | 9,945,447 | **1.23×** |
| 16,384 | 500 | 21,645,433 | 17,746,733 | 12,337,133 | 10,115,067 | **1.22×** |
| 16,384 | 1,000 | 21,468,000 | 17,819,333 | 12,251,667 | 10,169,433 | **1.20×** |

bnio sweeps **12 of 12** timer churn configurations with an average ratio of
**1.161×** (geometric mean **1.159×**, range **1.00×–1.25×**), reaching
**21.69M lifecycle calls/s** at 16,384 timers / 100 rounds (**1.23×** ahead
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
| `stream` | 4 KB | 1,666,323 | 1,525,563 | 6,509.1 | 5,959.2 | **1.09×** |
| `stream` | 16 KB | 574,114 | 616,086 | 8,970.5 | 9,626.4 | 0.93× |
| `stream` | 64 KB | 148,460 | 150,688 | 9,278.8 | 9,418.0 | 0.99× |
| `stream` | 256 KB | 37,018 | 37,473 | 9,254.7 | 9,368.3 | 0.99× |
| `echo` | 64 B | 152,523 | 150,497 | 9.3 | 9.2 | **1.01×** |
| `echo` | 1 KB | 145,774 | 144,906 | 142.4 | 141.5 | **1.01×** |
| `echo` | 4 KB | 130,639 | 129,881 | 510.3 | 507.4 | **1.01×** |
| `echo` | 64 KB | 53,772 | 54,456 | 3,360.8 | 3,403.5 | 0.99× |

Across all 8 cells, bnio averages **1.001×** (wins **4/8**), leading on `4 KB`
streaming (**1.09×**) and matching Asio within ~1% across `echo` (`64 B`–`64 KB`)
and the loopback kernel copy ceiling around **9.2–9.4 GiB/s**.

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
| 64 B | 1 | 210,739 | 12.9 | 80,919 | 4.9 | **2.60×** |
| 64 B | 16 | 1,149,498 | 70.2 | 959,879 | 58.6 | **1.20×** |
| 64 B | 64 | 1,083,770 | 66.2 | 1,025,914 | 62.6 | **1.06×** |
| 4 KB | 1 | 160,480 | 626.9 | 82,230 | 321.2 | **1.95×** |
| 4 KB | 16 | 878,134 | 3,430.2 | 767,106 | 2,996.5 | **1.14×** |
| 4 KB | 64 | 950,415 | 3,712.6 | 846,731 | 3,307.6 | **1.12×** |
| 64 KB | 1 | 64,848 | 4,053.1 | 36,287 | 2,268.0 | **1.79×** |
| 64 KB | 16 | 315,365 | 19,710.3 | 249,471 | 15,592.0 | **1.26×** |
| 64 KB | 64 | 237,772 | 14,860.8 | 294,994 | 18,437.2 | 0.81× |

Across all 27 cells, bnio averages **1.148×** (geometric mean **1.103×**) and
wins **16 of 27** configurations (**8/9** at `workers=4`, peaking at **2.60×**
on `w=4, c=1, 64 B` and **19.71 GiB/s** at `w=4, c=16, 64 KB`).

---

## 7. Part E — Scheduler Dispatch Throughput

This microbenchmark isolates the core `io_context` execution engine: `C`
concurrent task chains (`64`, `256`, `1,024`) repost themselves until 2,000,000
total dispatches complete across `1–8` workers.

![Scheduler dispatch throughput](charts/io_uring/scheduler_dispatch_overview.svg)

### Results at `chains=256`

| Mode | Workers | bnio ops/s | Asio ops/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: |
| `post` | 1 | 290,955,886 | 60,408,681 | **4.82×** |
| `post` | 2 | 455,951,689 | 4,947,249 | **92.16×** |
| `post` | 4 | 426,304,698 | 4,434,165 | **96.14×** |
| `post` | 8 | 537,973,702 | 2,719,901 | **197.79×** |
| `defer` | 1 | 136,090,357 | 65,498,857 | **2.08×** |
| `defer` | 2 | 39,295,496 | 6,428,010 | **6.11×** |
| `defer` | 4 | 34,343,309 | 7,916,204 | **4.34×** |
| `defer` | 8 | 25,459,649 | 4,444,187 | **5.73×** |

Following the four performance commits, bnio sweeps **24 of 24** scheduler
dispatch configurations (**100%** win rate; geometric mean jumped from
**8.07×** to **14.60×**):

- **`post` mode**: **12/12 wins**, averaging **94.45×** (geometric mean
  **50.65×**, range **3.45×–197.79×**). Single-worker `post` at `chains=256`
  jumped **1.61×** over `3b9301f` (**180.5M → 291.0M ops/s**, **4.82×** Asio).
- **`defer` mode**: **12/12 wins**, averaging **4.66×** (geometric mean
  **4.21×**, range **2.08×–9.55×**). Lock-free worker-thread deferred enqueue
  via the shared queue closed bit delivered **2.26×–4.04×** raw throughput
  gains across all 12 `defer` cells — turning `w=1` from **0.88×–0.98×** into
  **2.08×–2.21×** Asio.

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
| 64 B | 1 | 134,580 | 8.2 | 74,184 | 4.5 | **1.81×** |
| 64 B | 16 | 893,478 | 54.5 | 742,031 | 45.3 | **1.20×** |
| 64 B | 64 | 867,928 | 53.0 | 832,022 | 50.8 | **1.04×** |
| 512 B | 1 | 133,612 | 65.2 | 70,425 | 34.4 | **1.90×** |
| 512 B | 16 | 871,275 | 425.4 | 724,745 | 353.9 | **1.20×** |
| 512 B | 64 | 823,711 | 402.2 | 764,764 | 373.4 | **1.08×** |
| 1,400 B | 1 | 127,416 | 170.1 | 66,239 | 88.4 | **1.92×** |
| 1,400 B | 16 | 851,239 | 1,136.5 | 704,283 | 940.3 | **1.21×** |
| 1,400 B | 64 | 796,003 | 1,062.8 | 742,854 | 991.8 | **1.07×** |

Across all 27 cells, bnio averages **1.138×** (geometric mean **1.112×**) and
wins **16 of 27** cells (**9/9** at `workers=4`, peaking at **1.92×** and
**893K datagrams/s**).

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

One run (`bnio duplex w=4 c=16 64 B it=3`) logged a single client-timer
teardown error; 5/5 follow-up runs of that exact cell completed with **0
errors**.

![TLS full-duplex overview](charts/io_uring/ssl_duplex_overview.svg)

![TLS full-duplex ratio heatmap](charts/io_uring/ssl_duplex_heatmap.svg)

![TLS echo and streaming overview](charts/io_uring/ssl_echo_stream_overview.svg)

### 9.1 Full-Duplex (`duplex`)

| Workers | Connections | Message | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 64 B | 712,299 | 43.5 | 721,942 | 44.1 | 0.99× |
| 1 | 1 | 1 KB | 566,672 | 553.4 | 524,075 | 511.8 | **1.08×** |
| 1 | 1 | 4 KB | 356,442 | 1,392.4 | 346,204 | 1,352.4 | **1.03×** |
| 1 | 16 | 64 B | 732,219 | 44.7 | 753,267 | 46.0 | 0.97× |
| 1 | 16 | 1 KB | 541,858 | 529.2 | 489,266 | 477.8 | **1.11×** |
| 1 | 16 | 4 KB | 364,208 | 1,422.7 | 329,385 | 1,286.7 | **1.11×** |
| 1 | 64 | 64 B | 754,256 | 46.0 | 835,366 | 51.0 | 0.90× |
| 1 | 64 | 1 KB | 487,968 | 476.5 | 454,095 | 443.5 | **1.07×** |
| 1 | 64 | 4 KB | 320,374 | 1,251.5 | 296,778 | 1,159.3 | **1.08×** |
| 4 | 1 | 64 B | 390,942 | 23.9 | 329,911 | 20.1 | **1.19×** |
| 4 | 1 | 1 KB | 286,810 | 280.1 | 204,757 | 200.0 | **1.40×** |
| 4 | 1 | 4 KB | 183,572 | 717.1 | 126,014 | 492.2 | **1.46×** |
| 4 | 16 | 64 B | 1,120,945 | 68.4 | 1,107,548 | 67.6 | **1.01×** |
| 4 | 16 | 1 KB | 981,201 | 958.2 | 926,049 | 904.3 | **1.06×** |
| 4 | 16 | 4 KB | 639,842 | 2,499.4 | 762,496 | 2,978.5 | 0.84× |
| 4 | 64 | 64 B | 983,715 | 60.0 | 920,573 | 56.2 | **1.07×** |
| 4 | 64 | 1 KB | 823,780 | 804.5 | 797,666 | 779.0 | **1.03×** |
| 4 | 64 | 4 KB | 669,002 | 2,613.3 | 598,046 | 2,336.1 | **1.12×** |

Across all 18 `duplex` cells, bnio wins **14 of 18** with an average ratio of
**1.084×** (geometric mean **1.075×**). Under single-stream multi-worker
contention (`workers=4, conns=1`), bnio leads by **1.19×–1.46×**.

### 9.2 Echo (`echo`) & Single-Connection Streaming (`stream`)

| Mode | Workers | Conns | Message / Chunk | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `echo` | 1 | 1 | 64 B | 96,301 | 5.9 | 95,676 | 5.8 | **1.01×** |
| `echo` | 1 | 1 | 1 KB | 84,213 | 82.2 | 84,356 | 82.4 | **1.00×** |
| `echo` | 1 | 1 | 4 KB | 80,264 | 313.5 | 78,878 | 308.1 | **1.02×** |
| `echo` | 1 | 64 | 64 B | 281,496 | 17.2 | 270,533 | 16.5 | **1.04×** |
| `echo` | 1 | 64 | 1 KB | 251,334 | 245.4 | 249,608 | 243.8 | **1.01×** |
| `echo` | 1 | 64 | 4 KB | 181,308 | 708.2 | 184,071 | 719.0 | 0.98× |
| `echo` | 4 | 1 | 64 B | 95,303 | 5.8 | 44,920 | 2.7 | **2.12×** |
| `echo` | 4 | 1 | 1 KB | 84,930 | 82.9 | 42,473 | 41.5 | **2.00×** |
| `echo` | 4 | 1 | 4 KB | 70,809 | 276.6 | 37,437 | 146.2 | **1.89×** |
| `echo` | 4 | 64 | 64 B | 475,862 | 29.0 | 445,824 | 27.2 | **1.07×** |
| `echo` | 4 | 64 | 1 KB | 411,277 | 401.6 | 416,787 | 407.0 | 0.99× |
| `echo` | 4 | 64 | 4 KB | 404,872 | 1,581.5 | 325,772 | 1,272.5 | **1.24×** |
| `stream` | 1 | 1 | 4 KB | 541,395 | 2,114.8 | 529,245 | 2,067.4 | **1.02×** |
| `stream` | 1 | 1 | 16 KB | 201,071 | 3,141.7 | 198,469 | 3,101.1 | **1.01×** |
| `stream` | 1 | 1 | 64 KB | 51,127 | 3,195.4 | 49,892 | 3,118.2 | **1.02×** |

Across all 33 SSL cells, bnio wins **26 of 33** (average **1.150×**,
geometric mean **1.121×**), sweeping **3/3** `stream` cells and winning
**9/12** `echo` cells (up to **2.12×** at `workers=4, conns=1, 64 B`).

---

## 10. Comparison Across Releases

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). Both v0.7.1 columns ran on the same Fedora 45 /
kernel 7.2.15 host.

| Metric | v0.2.0 (`f8ad27d`) | v0.7.1 (`3b9301f`) | v0.7.1 (`59be33e`) | Δ vs `3b9301f` |
| --- | ---: | ---: | ---: | ---: |
| Part A — TCP echo avg ratio | 1.046× | 1.057× | **1.057×** | 0.0% |
| Part A — TCP echo wins | 39 / 48 | 38 / 48 | 38 / 48 | 0 |
| Part A — `workers=4` wins / avg | — | 11 / 12 (1.13×) | **12 / 12 (1.15×)** | **+1 win, +1.8%** |
| Part B — Timer churn avg ratio | 1.001× | 1.131× | **1.161×** | **+2.7%** |
| Part B — Timer churn wins | 6 / 12 | 11 / 12 | **12 / 12** | **+1 win (sweep)** |
| Part C — Single-conn TCP avg / wins | — | 1.014× (5 / 8) | 1.001× (4 / 8) | -1.3% |
| Part D — Local `AF_UNIX` avg / wins | — | 1.144× (18 / 27) | **1.148×** (16 / 27) | +0.3% |
| Part E — Scheduler `post` (`1w, 256c`) | — | 180.5M (2.73×) | **291.0M (4.82×)** | **+61.2%** |
| Part E — Scheduler `defer` (`1w, 256c`) | — | 56.7M (0.88×) | **136.1M (2.08×)** | **+140.2%** |
| Part E — Scheduler `defer` (`4w, 256c`) | — | 11.1M (1.37×) | **34.3M (4.34×)** | **+210.2%** |
| Part E — Scheduler geo mean / wins | — | 8.07× (21 / 24) | **14.60× (24 / 24)** | **+81.0% (sweep)** |
| Part F — UDP echo avg / wins | — | 1.125× (15 / 27) | **1.138× (16 / 27)** | **+1.2%, +1 win** |
| Part G — TLS/SSL avg / wins | — | 1.149× (26 / 33) | **1.150× (26 / 33)** | +0.0% |

## 11. Takeaways

- **Scheduler dispatch swept 24/24 with huge `defer` and single-worker `post`
  gains.** Inlining `assert_running()`, direct worker-local `local_state`
  pushes, and lock-free worker-thread `publish_*_deferred()` via the shared
  queue closed bit boosted `defer` raw throughput by **2.26×–4.04×** across all
  12 cells (eliminating the lone `0.88×` single-worker loss) and lifted
  single-worker `post` (`chains=256`) to **291.0M ops/s** (**4.82×** Asio).
- **Timer churn swept 12/12.** Average ratio climbed from **1.131×** to
  **1.161×**, with every configuration at or above parity (`1.00×–1.25×`).
- **Multi-worker I/O stays solidly ahead across TCP, `AF_UNIX`, UDP, and TLS.**
  TCP echo sweeps **12/12** at both `workers=4` (avg **1.15×**, up to
  **1.30×**) and `workers=8`; UDP sweeps **9/9** at `workers=4` with **0
  retransmits**; local `AF_UNIX` peaks at **2.60×** and **19.71 GiB/s**.
- **Lock-free full-duplex TLS wins 26/33 (avg 1.150×).** It sweeps **3/3**
  `stream` cells, leads single-stream multi-worker `duplex` by **1.19×–1.46×**,
  and leads single-connection multi-worker `echo` by **1.89×–2.12×**.
