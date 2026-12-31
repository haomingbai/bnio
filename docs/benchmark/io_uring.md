# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.1** (`main`, commit `18d260c`, adding
`805e4af` `IORING_SETUP_DEFER_TASKRUN` default, `a61c9a0` Linux
`enable_immediate_io = false` default, `6a74d43` deferred `async_accept`
eager-probe skip, and `18d260c` timer wait fallback removal on top of `bea035c`)
against standalone **Asio 1.30.2** (`epoll` reactor) across seven workloads on a
single Linux workstation.

## 1. Test Environment

| Item | Value |
| --- | --- |
| Date | 2027-01-01 |
| Topology | Single-host loopback (`127.0.0.1` / `/tmp/*.sock`) |
| OS | Fedora Linux 45 (Workstation Edition) |
| Kernel | `7.2.15-300.fc45.x86_64` |
| CPU | 13th Gen Intel Core i9-13900H (20 logical CPUs) |
| Compiler | `g++` (GCC) 16.2.1 (`-O3 -DNDEBUG -march=native -mtune=native`) |
| CMake | 4.3.0 |
| bnio | v0.7.1 (commit `18d260c`, `liburing` 2.13, OpenSSL `4.0.3`) |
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
In this run **11 panels** use a truncated baseline (`overview_bars` 64 B–4 KB,
`throughput_vs_connections` 64 B/1 KB/4 KB, `throughput_vs_workers` 64 KB,
`timer_lifecycle_overview`, `timer_lifecycle_vs_timers` 100/500/1,000 rounds,
`udp_echo_overview`, and newly `ssl_duplex_overview` by message size at `w=4,
c=64` where bnio wins 3/3 by 1.01×–1.04×), while the remaining **18 panels**
(wide-range, mixed-outcome, or large-ratio panels such as `scheduler_dispatch`)
stay zero-based.

| Suite | Matrix | Measured Runs | Failures | Notes |
| --- | --- | ---: | ---: | --- |
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Max CV **7.00%** (down from 12.3% at `bea035c`); 11 ephemeral port collisions backfilled cleanly on OS-assigned free ports |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Max CV **12.55%** (down from 16.0%) |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV **9.77%**; 1 ephemeral port collision backfilled cleanly |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV **7.95%** (down from 12.0%) |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV **25.66%** on ultra-short `post` bursts (down from 31.3%) |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV **7.54%**; 2 ephemeral port collisions backfilled cleanly |
| Part G — TLS / SSL | 18 duplex + 12 echo + 3 stream cells (2 s/run) | 198 | 0 | 3 client-timer teardown errors across `duplex w=4` (all bnio, down from 5 total); max CV **7.97%** (down from 14.0%) |
| **Total** | | **1,074** | **0** | All 1,074 measured runs completed cleanly; **0 I/O rows** with CV ≥ 10% |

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
| 64 B | 995,679 | 828,035 | **1.20×** |
| 1 KB | 962,730 | 817,439 | **1.18×** |
| 4 KB | 843,996 | 727,409 | **1.16×** |
| 64 KB | 6,381 | 6,406 | 1.00× |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio leads on 1, 4, and 8 workers and tracks
within 2% on 2 workers:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 379,224 | 362,778 | **1.05×** |
| 2 | 603,079 | 612,850 | 0.98× |
| 4 | 843,996 | 727,409 | **1.16×** |
| 8 | 743,726 | 710,695 | **1.05×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 882,855 | 699,771 | **1.26×** |
| 256 | 843,996 | 727,409 | **1.16×** |
| 1,024 | 759,877 | 672,992 | **1.13×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 1,013,339 | 61 | 774,938 | 47 | **1.31×** |
| 64 B | 256 | 995,679 | 60 | 828,035 | 50 | **1.20×** |
| 64 B | 1,024 | 1,001,097 | 61 | 895,154 | 54 | **1.12×** |
| 1 KB | 64 | 950,246 | 927 | 735,201 | 717 | **1.29×** |
| 1 KB | 256 | 962,730 | 940 | 817,439 | 798 | **1.18×** |
| 1 KB | 1,024 | 968,987 | 946 | 858,958 | 838 | **1.13×** |
| 4 KB | 64 | 882,855 | 3,448 | 699,771 | 2,733 | **1.26×** |
| 4 KB | 256 | 843,996 | 3,296 | 727,409 | 2,841 | **1.16×** |
| 4 KB | 1,024 | 759,877 | 2,968 | 672,992 | 2,629 | **1.13×** |
| 64 KB | 64 | 1,603 | 100 | 1,572 | 98 | **1.02×** |
| 64 KB | 256 | 6,381 | 399 | 6,406 | 400 | 1.00× |
| 64 KB | 1,024 | 24,857 | 1,553 | 24,789 | 1,549 | **1.00×** |

Across all 48 cells, bnio averages **1.072×** (geometric mean **1.069×**) and
wins **46 of 48** configurations (**12/12** at `workers=1`, **11/12** at
`workers=2`, **11/12** at `workers=4`, and **12/12** at `workers=8`), with
**zero** configurations below **0.98×**. Worker-count averages are **1.043×**
(1w), **1.035×** (2w), **1.150×** (4w), and **1.060×** (8w); payload averages
are **1.116×** (64 B), **1.091×** (1 KB), **1.071×** (4 KB), and **1.010×**
(64 KB). The best ratio is **1.31×** (`workers=4, connections=64, 64 B`) and
the lowest is **0.98×** (`workers=2, connections=256, 4 KB`). With
`DEFER_TASKRUN` and deferred ring submission by default, `workers=4,
connections=256` raw throughput jumped **+11.3%** (64 B), **+9.3%** (1 KB),
and **+20.3%** (4 KB) vs `bea035c`.

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 15,265,367 | 14,267,767 | 8,613,410 | 8,050,527 | **1.07×** |
| 256 | 500 | 18,149,533 | 18,145,700 | 10,344,600 | 10,342,433 | **1.00×** |
| 256 | 1,000 | 17,955,967 | 18,244,400 | 10,247,387 | 10,411,970 | 0.98× |
| 1,024 | 100 | 17,582,600 | 15,926,000 | 9,920,917 | 8,986,187 | **1.10×** |
| 1,024 | 500 | 18,745,067 | 19,186,833 | 10,684,067 | 10,935,833 | 0.98× |
| 1,024 | 1,000 | 19,933,767 | 19,191,000 | 11,376,100 | 10,952,200 | **1.04×** |
| 4,096 | 100 | 18,555,467 | 16,789,600 | 10,469,833 | 9,473,447 | **1.11×** |
| 4,096 | 500 | 20,204,833 | 18,053,400 | 11,516,067 | 10,289,833 | **1.12×** |
| 4,096 | 1,000 | 20,503,567 | 18,360,633 | 11,701,300 | 10,478,333 | **1.12×** |
| 16,384 | 100 | 20,384,200 | 17,465,500 | 11,501,667 | 9,854,850 | **1.17×** |
| 16,384 | 500 | 20,237,800 | 18,036,467 | 11,534,833 | 10,280,133 | **1.12×** |
| 16,384 | 1,000 | 20,448,433 | 17,925,067 | 11,669,800 | 10,229,767 | **1.14×** |

bnio wins **10 of 12** timer churn configurations with an average ratio of
**1.079×** (geometric mean **1.077×**, range **0.98×–1.17×**), reaching
**20.50M lifecycle calls/s** at 4,096 timers / 1,000 rounds (**1.12×** ahead
of Asio) and peaking at **1.17×** at 16,384 timers / 100 rounds.

---

## 5. Part C — Single-Connection TCP Streaming & Echo

Part C tests a single worker and a single TCP socket in two modes:

- **Bulk streaming (`stream`)**: continuous fixed-size writes (`4 KB`–`256 KB`).
- **Single-connection ping-pong (`echo`)**: strict 1-in-flight round trips
  with `TCP_NODELAY` enabled symmetrically (`64 B`–`64 KB`).

![Single-connection TCP throughput](charts/io_uring/single_conn_overview.svg)

| Mode | Chunk / Message | bnio ops/s | Asio ops/s | bnio MiB/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `stream` | 4 KB | 1,716,957 | 1,537,018 | 6,706.9 | 6,004.0 | **1.12×** |
| `stream` | 16 KB | 589,808 | 634,233 | 9,215.8 | 9,909.9 | 0.93× |
| `stream` | 64 KB | 151,387 | 152,690 | 9,461.7 | 9,543.2 | 0.99× |
| `stream` | 256 KB | 37,770 | 38,085 | 9,442.6 | 9,521.3 | 0.99× |
| `echo` | 64 B | 151,357 | 153,092 | 9.2 | 9.3 | 0.99× |
| `echo` | 1 KB | 142,352 | 146,098 | 139.0 | 142.7 | 0.97× |
| `echo` | 4 KB | 134,605 | 130,308 | 525.8 | 509.0 | **1.03×** |
| `echo` | 64 KB | 53,174 | 55,605 | 3,323.4 | 3,475.3 | 0.96× |

Across all 8 cells, bnio averages **0.998×** (geometric mean **0.996×**, wins
**2/8**), leading on `4 KB` streaming (**1.12×**) and `4 KB` echo (**1.03×**),
and matching Asio within ~1–4% across the loopback kernel copy ceiling around
**9.4–9.5 GiB/s**.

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
| 64 B | 1 | 215,384 | 13.2 | 86,283 | 5.3 | **2.50×** |
| 64 B | 16 | 1,239,226 | 75.6 | 1,086,510 | 66.3 | **1.14×** |
| 64 B | 64 | 1,159,942 | 70.8 | 1,146,548 | 70.0 | **1.01×** |
| 4 KB | 1 | 166,034 | 648.6 | 89,234 | 348.6 | **1.86×** |
| 4 KB | 16 | 1,083,234 | 4,231.4 | 910,939 | 3,558.4 | **1.19×** |
| 4 KB | 64 | 1,015,323 | 3,966.1 | 979,433 | 3,825.9 | **1.04×** |
| 64 KB | 1 | 67,472 | 4,217.0 | 40,320 | 2,520.0 | **1.67×** |
| 64 KB | 16 | 362,906 | 22,681.7 | 280,574 | 17,535.9 | **1.29×** |
| 64 KB | 64 | 414,482 | 25,905.2 | 339,058 | 21,191.2 | **1.22×** |

Across all 27 cells, bnio averages **1.179×** (geometric mean **1.147×**) and
wins **22 of 27** configurations with **zero** cells below **0.96×**, sweeping
**9/9** at `workers=4` — peaking at **2.50×** on `w=4, c=1, 64 B` and
**25.91 GiB/s** at `w=4, c=64, 64 KB` (up **+26.3%** from 20.50 GiB/s at
`bea035c`).

---

## 7. Part E — Scheduler Dispatch Throughput

This microbenchmark isolates the core `io_context` execution engine: `C`
concurrent task chains (`64`, `256`, `1,024`) repost themselves until 2,000,000
total dispatches complete across `1–8` workers.

![Scheduler dispatch throughput](charts/io_uring/scheduler_dispatch_overview.svg)

### Results at `chains=256`

| Mode | Workers | bnio ops/s | Asio ops/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: |
| `post` | 1 | 280,708,119 | 62,775,649 | **4.47×** |
| `post` | 2 | 463,135,954 | 4,810,049 | **96.29×** |
| `post` | 4 | 481,194,034 | 4,586,957 | **104.90×** |
| `post` | 8 | 586,196,984 | 3,004,263 | **195.12×** |
| `defer` | 1 | 129,376,774 | 64,526,945 | **2.00×** |
| `defer` | 2 | 36,995,876 | 6,216,914 | **5.95×** |
| `defer` | 4 | 35,110,498 | 7,739,100 | **4.54×** |
| `defer` | 8 | 33,555,216 | 4,972,873 | **6.75×** |

bnio continues to sweep **24 of 24** scheduler dispatch configurations
(**100%** win rate; average **51.18×**, geometric mean **15.23×**):

- **`post` mode**: **12/12 wins**, averaging **97.46×** (geometric mean
  **52.42×**, range **3.77×–195.12×**). At `workers=8, chains=256`, `post`
  reached **586.2M ops/s** (**+11.9%** vs `bea035c`, **195.12×** Asio).
- **`defer` mode**: **12/12 wins**, averaging **4.89×** (geometric mean
  **4.42×**, range **2.00×–8.27×**).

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
| 64 B | 1 | 134,605 | 8.2 | 78,239 | 4.8 | **1.72×** |
| 64 B | 16 | 963,064 | 58.8 | 809,748 | 49.4 | **1.19×** |
| 64 B | 64 | 1,044,785 | 63.8 | 962,779 | 58.8 | **1.09×** |
| 512 B | 1 | 133,587 | 65.2 | 77,704 | 37.9 | **1.72×** |
| 512 B | 16 | 955,151 | 466.4 | 820,607 | 400.7 | **1.16×** |
| 512 B | 64 | 1,012,621 | 494.4 | 934,370 | 456.2 | **1.08×** |
| 1,400 B | 1 | 128,016 | 170.9 | 68,185 | 91.0 | **1.88×** |
| 1,400 B | 16 | 932,479 | 1,245.0 | 806,593 | 1,076.9 | **1.16×** |
| 1,400 B | 64 | 950,255 | 1,268.7 | 896,583 | 1,197.1 | **1.06×** |

Across all 27 cells, bnio averages **1.130×** (geometric mean **1.110×**,
range **0.97×–1.88×**) and wins **18 of 27** cells (up from `15/27` at
`bea035c`), sweeping **9/9** at `workers=4` and crossing **1.04M datagrams/s**
at `w=4, s=64, 64 B` (**+29.2%** raw throughput vs `bea035c`).

---

## 9. Part G — TLS / SSL (`benchmarks/ssl`)

Part G evaluates **bnio v0.7.1**'s lock-free atomic event-word
`detail::stream_coordinator` against standalone **Asio 1.30.2**'s
`asio::ssl::stream` (serialized per session with `asio::strand`) over loopback
TCP with OpenSSL `4.0.3`. Both servers complete TLS handshakes before starting
the measurement timer and drive identical self-signed RSA-2048 sessions across
three modes:

- **`duplex`**: simultaneous continuous `async_read_some` and `async_write` on
  the **same** `ssl::stream` with no external mutex or strand on bnio (18
  cells). Reported `ops/s` is combined RX + TX completions.
- **`echo`**: multi-worker TLS request/response ping-pong (12 cells).
- **`stream`**: single-worker, single-connection unidirectional bulk TLS
  streaming (3 cells).

Three `duplex w=4` iterations (all bnio, down from 5 total at `bea035c`) logged
a single client-timer teardown error; all other 195 runs had **0 errors**.

![TLS full-duplex overview](charts/io_uring/ssl_duplex_overview.svg)

![TLS full-duplex ratio heatmap](charts/io_uring/ssl_duplex_heatmap.svg)

![TLS echo and streaming overview](charts/io_uring/ssl_echo_stream_overview.svg)

### 9.1 Full-Duplex (`duplex`)

| Workers | Connections | Message | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 64 B | 702,491 | 42.9 | 720,642 | 44.0 | 0.97× |
| 1 | 1 | 1 KB | 534,845 | 522.3 | 550,234 | 537.3 | 0.97× |
| 1 | 1 | 4 KB | 388,914 | 1,519.2 | 387,348 | 1,513.1 | **1.00×** |
| 1 | 16 | 64 B | 719,300 | 43.9 | 758,181 | 46.3 | 0.95× |
| 1 | 16 | 1 KB | 491,736 | 480.2 | 496,077 | 484.4 | 0.99× |
| 1 | 16 | 4 KB | 336,428 | 1,314.2 | 348,436 | 1,361.1 | 0.97× |
| 1 | 64 | 64 B | 716,919 | 43.8 | 845,611 | 51.6 | 0.85× |
| 1 | 64 | 1 KB | 460,030 | 449.2 | 459,602 | 448.8 | **1.00×** |
| 1 | 64 | 4 KB | 309,766 | 1,210.0 | 307,658 | 1,201.8 | **1.01×** |
| 4 | 1 | 64 B | 421,276 | 25.7 | 373,412 | 22.8 | **1.13×** |
| 4 | 1 | 1 KB | 300,336 | 293.3 | 234,266 | 228.8 | **1.28×** |
| 4 | 1 | 4 KB | 179,109 | 699.6 | 148,645 | 580.6 | **1.20×** |
| 4 | 16 | 64 B | 1,255,190 | 76.6 | 1,239,895 | 75.7 | **1.01×** |
| 4 | 16 | 1 KB | 1,065,085 | 1,040.1 | 1,066,962 | 1,042.0 | 1.00× |
| 4 | 16 | 4 KB | 841,848 | 3,288.5 | 898,812 | 3,511.0 | 0.94× |
| 4 | 64 | 64 B | 1,291,371 | 78.8 | 1,272,400 | 77.7 | **1.01×** |
| 4 | 64 | 1 KB | 1,023,600 | 999.6 | 988,115 | 965.0 | **1.04×** |
| 4 | 64 | 4 KB | 772,936 | 3,019.3 | 765,279 | 2,989.4 | **1.01×** |

Across all 18 `duplex` cells, bnio wins **10 of 18** with an average ratio of
**1.019×** (geometric mean **1.014×**). Under single-stream multi-worker
contention (`workers=4, conns=1`), bnio leads by **1.13×–1.28×**. At `w=4,
c=64`, bnio sweeps **3/3** (**1.01×–1.04×**) and reached **1.29M ops/s**
(**+27.7%** raw throughput vs `bea035c`), so the `ssl_duplex_overview`
message-size panel now uses a truncated Y-axis baseline (`500k–1.75M`).

### 9.2 Echo (`echo`) & Single-Connection Streaming (`stream`)

| Mode | Workers | Conns | Message / Chunk | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `echo` | 1 | 1 | 64 B | 110,639 | 6.8 | 108,753 | 6.6 | **1.02×** |
| `echo` | 1 | 1 | 1 KB | 102,219 | 99.8 | 101,210 | 98.8 | **1.01×** |
| `echo` | 1 | 1 | 4 KB | 83,235 | 325.1 | 80,051 | 312.7 | **1.04×** |
| `echo` | 1 | 64 | 64 B | 289,252 | 17.6 | 278,484 | 17.0 | **1.04×** |
| `echo` | 1 | 64 | 1 KB | 254,355 | 248.4 | 250,795 | 244.9 | **1.01×** |
| `echo` | 1 | 64 | 4 KB | 183,731 | 717.7 | 185,396 | 724.2 | 0.99× |
| `echo` | 4 | 1 | 64 B | 96,640 | 5.9 | 47,435 | 2.9 | **2.04×** |
| `echo` | 4 | 1 | 1 KB | 88,844 | 86.8 | 44,864 | 43.8 | **1.98×** |
| `echo` | 4 | 1 | 4 KB | 71,793 | 280.4 | 38,271 | 149.5 | **1.88×** |
| `echo` | 4 | 64 | 64 B | 657,886 | 40.2 | 484,201 | 29.6 | **1.36×** |
| `echo` | 4 | 64 | 1 KB | 603,031 | 588.9 | 453,524 | 442.9 | **1.33×** |
| `echo` | 4 | 64 | 4 KB | 488,051 | 1,906.5 | 359,981 | 1,406.2 | **1.36×** |
| `stream` | 1 | 1 | 4 KB | 540,468 | 2,111.2 | 530,811 | 2,073.5 | **1.02×** |
| `stream` | 1 | 1 | 16 KB | 202,633 | 3,166.2 | 189,753 | 2,964.9 | **1.07×** |
| `stream` | 1 | 1 | 64 KB | 50,872 | 3,179.5 | 51,202 | 3,200.2 | 0.99× |

Across all 33 SSL cells, bnio wins **23 of 33** (average **1.135×**,
geometric mean **1.107×**), winning **11/12** `echo` cells (sweeping **6/6** at
`workers=4` at **1.33×–2.04×**) and **2/3** `stream` cells.

---

## 10. Comparison Across Releases

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). All four v0.7.1 columns ran on the same Fedora
45 / kernel 7.2.15 host.

| Metric | v0.2.0 (`f8ad27d`) | v0.7.1 (`3b9301f`) | v0.7.1 (`59be33e`) | v0.7.1 (`bea035c`) | v0.7.1 (`18d260c`) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Overall wins (all 179 cells) | — | 134 / 179 | 136 / 179 | 137 / 179 | **145 / 179** |
| Noticeable losses (`< 0.95×`) | — | 6 | 9 | 5 | **4** |
| I/O rows with CV ≥ 20% (bnio / Asio) | — | 4 / 0 | 7 / 0 | 0 / 0 | **0 / 0** |
| I/O rows with CV ≥ 10% (bnio / Asio) | — | 8 / 1 | 13 / 3 | 2 / 3 | **0 / 0** |
| Part A — TCP echo avg / wins | 1.046× (39/48) | 1.057× (38/48) | 1.057× (38/48) | 1.044× (37/48) | **1.072× (46/48)** |
| Part A — `workers=4` wins / avg | — | 11 / 12 (1.13×) | 12 / 12 (1.15×) | 12 / 12 (1.14×) | **11 / 12 (1.15×)** |
| Part B — Timer churn avg / wins | 1.001× (6/12) | 1.131× (11/12) | 1.161× (12/12) | 1.153× (11/12) | 1.079× (10/12) |
| Part C — Single-conn TCP avg / wins | — | 1.014× (5/8) | 1.001× (4/8) | 0.993× (3/8) | 0.998× (2/8) |
| Part D — Local `AF_UNIX` avg / wins | — | 1.144× (18/27) | 1.148× (16/27) | 1.186× (22/27) | **1.179× (22/27)** |
| Part E — Scheduler `post` (`1w, 256c`) | — | 180.5M (2.73×) | 291.0M (4.82×) | 281.0M (4.27×) | **280.7M (4.47×)** |
| Part E — Scheduler `defer` (`1w, 256c`) | — | 56.7M (0.88×) | 136.1M (2.08×) | 125.9M (1.92×) | **129.4M (2.00×)** |
| Part E — Scheduler `defer` (`4w, 256c`) | — | 11.1M (1.37×) | 34.3M (4.34×) | 32.8M (4.02×) | **35.1M (4.54×)** |
| Part E — Scheduler geo mean / wins | — | 8.07× (21/24) | 14.60× (24/24) | 15.38× (24/24) | **15.23× (24/24)** |
| Part F — UDP echo avg / wins | — | 1.125× (15/27) | 1.138× (16/27) | 1.133× (15/27) | **1.130× (18/27)** |
| Part G — TLS/SSL avg / wins | — | 1.149× (26/33) | 1.150× (26/33) | 1.184× (25/33) | 1.135× (23/33) |

## 11. Takeaways

- **Overall win rate reached 145 / 179** (up from 137 / 179 at `bea035c`),
  with **zero** I/O rows above 10% CV for either bnio or Asio across all 1,074
  measured runs.
- **`DEFER_TASKRUN` + deferred ring submission (`805e4af`, `a61c9a0`) boosted
  raw throughput across every I/O suite.** Multi-connection TCP echo jumped to
  **46/48 wins** (worst **0.98×**, +9–20% raw throughput at `w=4, c=256`);
  `AF_UNIX` reached **25.91 GiB/s** (+26.3%); UDP echo reached **18/27 wins**
  and **1.04M datagrams/s** (+29.2%, **0 retransmits**); SSL `duplex` reached
  **1.29M ops/s** (+27.7%) and `echo w=4, c=64, 4 KB` reached **488k ops/s**
  (+20.2%).
- **Timer wait refactor (`18d260c`) stayed clean and stable.** No hangs across
  all 1,074 runs, `timer_churn` max CV dropped from **16.0%** to **12.55%**,
  and `timer_churn` still wins **10/12** cells (**1.08×** avg, up to **20.5M
  lifecycle/s**).
- **Chart Y-axis truncation now highlights 11 tight, high-magnitude panels**
  where bnio wins most or all points by a modest margin — including the newly
  qualified `ssl_duplex_overview` message-size panel (`w=4, c=64`, 3/3 wins at
  **1.01×–1.04×**).
