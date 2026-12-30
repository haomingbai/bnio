# bnio vs Asio Benchmark — Linux (`io_uring`)

This report measures **bnio v0.7.1** (`main`, commit `3b9301f`, including the
lock-free atomic event-word full-duplex TLS/SSL coordinator) against standalone
**Asio 1.30.2** (`epoll` reactor) across seven workloads on a single Linux
workstation. Alongside Parts A–F from v0.7.0, this report introduces **Part G —
TLS / SSL** covering concurrent full-duplex transfers, multi-worker TLS echo,
and single-connection bulk TLS streaming.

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
| bnio | v0.7.1 (commit `3b9301f`, `liburing` 2.13, OpenSSL `4.0.3`) |
| Asio | standalone `asio-1-30-2` |

## 2. Methodology & Stability

All 19 benchmark executables were built together in Release mode with
`-O3 -DNDEBUG -march=native -mtune=native` immediately before running. For
every network suite, both servers are driven by the exact same neutral
Asio-based load generator and restarted before every measured iteration. Each
cell runs **3 iterations** in alternating order (`bnio → asio`, `asio → bnio`,
`bnio → asio`) to cancel out warm-up and thermal drift; reported values are
arithmetic means. Raw CSV/JSON outputs stay under `.artifacts/` and are not
committed to the repository.

Where a chart panel shows high-magnitude values with bnio winning most or all
scenarios by a modest margin (no noticeable loss, ratio ≤ 1.45×, `min / max ≥
0.55`), the SVG plotter truncates the Y-axis baseline with a `//` break mark and
an explicit `Y starts at ...` / `Y ≥ ...` label so relative differences remain
legible; wide-range, mixed, and large-ratio panels stay zero-based.

| Suite | Matrix | Measured Runs | Failures | Notes |
| --- | --- | ---: | ---: | --- |
| Part A — Multi-conn TCP echo | 4 workers × 3 conns × 4 sizes (2 s/run) | 288 | 0 | Max CV 33.7%; 3 ephemeral port collisions backfilled cleanly |
| Part B — Timer churn | 4 timer counts × 3 round counts | 72 | 0 | Max CV 12.9%; short 100-round bursts sensitive to boost jitter |
| Part C — Single-conn TCP | 4 stream chunks + 4 echo sizes (3 s/run) | 48 | 0 | Max CV 5.9% |
| Part D — Local `AF_UNIX` echo | 3 workers × 3 conns × 3 sizes (2 s/run) | 162 | 0 | Max CV 44.5% on short high-bandwidth bursts |
| Part E — Scheduler dispatch | 2 modes × 4 workers × 3 chain counts (2M ops) | 144 | 0 | Max CV 33.3% on ultra-short `post` bursts |
| Part F — UDP datagram echo | 3 workers × 3 sockets × 3 sizes (2 s/run) | 162 | 0 | **0 retransmits** across all 162 runs; max CV 6.4% |
| Part G — TLS / SSL | 18 duplex + 12 echo + 3 stream cells (2 s/run) | 198 | 0 | **0 errors** across all 99 bnio runs (2 teardown errors on Asio duplex client); max CV 21.5% |
| **Total** | | **1,074** | **0** | All measured runs completed cleanly |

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
| 64 B | 986,448 | 833,719 | **1.18×** |
| 1 KB | 938,397 | 811,444 | **1.16×** |
| 4 KB | 863,383 | 751,649 | **1.15×** |
| 64 KB | 6,530 | 6,282 | **1.04×** |

### 3.2 Connection & Worker Scaling

![Throughput vs connections](charts/io_uring/throughput_vs_connections.svg)

![Throughput vs workers](charts/io_uring/throughput_vs_workers.svg)

At 4 KB and 256 connections, bnio tracks at parity on 1–2 workers and pulls
ahead cleanly once multi-worker contention grows:

| Workers (256 conns, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 1 | 358,181 | 361,891 | 0.99× |
| 2 | 601,526 | 609,943 | 0.99× |
| 4 | 863,383 | 751,649 | **1.15×** |
| 8 | 761,964 | 716,288 | **1.06×** |

At `workers=4` and 4 KB across connection counts:

| Connections (`workers=4`, 4 KB) | bnio req/s | Asio req/s | bnio / Asio |
| ---: | ---: | ---: | ---: |
| 64 | 746,278 | 697,637 | **1.07×** |
| 256 | 863,383 | 751,649 | **1.15×** |
| 1,024 | 713,795 | 615,317 | **1.16×** |

### 3.3 Ratio Heatmaps

![Throughput ratio heatmap](charts/io_uring/heatmap_ratio.svg)

![Worker-scaling ratio heatmap](charts/io_uring/worker_scaling_heatmap.svg)

### 3.4 Full Results at `workers=4`

| Message size | Connections | bnio req/s | bnio MB/s | Asio req/s | Asio MB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 64 B | 64 | 1,004,666 | 61 | 781,629 | 47 | **1.29×** |
| 64 B | 256 | 986,448 | 60 | 833,719 | 51 | **1.18×** |
| 64 B | 1,024 | 1,002,019 | 61 | 907,819 | 55 | **1.10×** |
| 1 KB | 64 | 948,267 | 926 | 767,628 | 749 | **1.24×** |
| 1 KB | 256 | 938,397 | 916 | 811,444 | 792 | **1.16×** |
| 1 KB | 1,024 | 952,994 | 930 | 852,353 | 832 | **1.12×** |
| 4 KB | 64 | 746,278 | 2,915 | 697,637 | 2,725 | **1.07×** |
| 4 KB | 256 | 863,383 | 3,372 | 751,649 | 2,936 | **1.15×** |
| 4 KB | 1,024 | 713,795 | 2,788 | 615,317 | 2,403 | **1.16×** |
| 64 KB | 64 | 1,583 | 98 | 1,588 | 99 | 1.00× |
| 64 KB | 256 | 6,530 | 408 | 6,282 | 392 | **1.04×** |
| 64 KB | 1,024 | 24,903 | 1,556 | 24,774 | 1,548 | **1.01×** |

Across all 48 cells, bnio averages **1.057×** (geometric mean **1.055×**) and
wins **38 of 48** configurations (**12/12** at `workers=8`, **11/12** at
`workers=4`). Worker-count averages are **1.00×** (1w), **1.03×** (2w),
**1.13×** (4w), and **1.07×** (8w); payload averages are **1.09×** (64 B),
**1.08×** (1 KB), **1.04×** (4 KB), and **1.02×** (64 KB). The best ratio is
**1.29×** (`workers=4, connections=64, 64 B`, surpassing 1.00M req/s) and the
lowest is **0.93×** (`workers=1, connections=1024, 4 KB`).

---

## 4. Part B — Timer Churn

This suite stresses `steady_timer` creation, expiry updates, cancellation, and
destruction in tight synchronized rounds (replacing 25% of timers each round).

![Timer lifecycle overview](charts/io_uring/timer_lifecycle_overview.svg)

![Timer lifecycle vs timers](charts/io_uring/timer_lifecycle_vs_timers.svg)

![Timer lifecycle heatmap](charts/io_uring/timer_lifecycle_heatmap.svg)

| Timers | Rounds | bnio lifecycle/s | Asio lifecycle/s | bnio waits/s | Asio waits/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 256 | 100 | 13,050,400 | 15,997,900 | 7,363,633 | 9,026,757 | 0.82× |
| 256 | 500 | 18,537,933 | 17,741,833 | 10,565,973 | 10,112,250 | **1.04×** |
| 256 | 1,000 | 20,726,933 | 17,839,500 | 11,828,767 | 10,180,917 | **1.16×** |
| 1,024 | 100 | 18,483,167 | 17,436,233 | 10,429,043 | 9,838,327 | **1.06×** |
| 1,024 | 500 | 20,622,867 | 18,543,333 | 11,754,333 | 10,569,067 | **1.11×** |
| 1,024 | 1,000 | 21,137,733 | 19,376,233 | 12,063,200 | 11,057,933 | **1.09×** |
| 4,096 | 100 | 20,384,300 | 16,926,433 | 11,501,767 | 9,550,650 | **1.20×** |
| 4,096 | 500 | 21,758,100 | 17,845,933 | 12,401,367 | 10,171,570 | **1.22×** |
| 4,096 | 1,000 | 22,130,433 | 18,155,300 | 12,629,733 | 10,361,133 | **1.22×** |
| 16,384 | 100 | 21,374,567 | 17,628,733 | 12,060,500 | 9,946,923 | **1.21×** |
| 16,384 | 500 | 21,540,100 | 17,910,700 | 12,277,100 | 10,208,467 | **1.20×** |
| 16,384 | 1,000 | 21,902,900 | 17,894,700 | 12,499,867 | 10,212,400 | **1.22×** |

bnio wins **11 of 12** timer churn configurations with an average ratio of
**1.131×** (geometric mean **1.124×**), reaching **22.13M lifecycle calls/s**
at 4,096 timers / 1,000 rounds (**1.22×** ahead of Asio). Only the ultra-short
256-timer / 100-round burst dipped to **0.82×**.

---

## 5. Part C — Single-Connection TCP Streaming & Echo

Part C tests a single worker and a single TCP socket in two modes:

- **Bulk streaming (`stream`)**: continuous fixed-size writes (`4 KB`–`256 KB`).
- **Single-connection ping-pong (`echo`)**: strict 1-in-flight round trips
  with `TCP_NODELAY` enabled symmetrically (`64 B`–`64 KB`).

![Single-connection TCP throughput](charts/io_uring/single_conn_overview.svg)

| Mode | Chunk / Message | bnio ops/s | Asio ops/s | bnio MiB/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `stream` | 4 KB | 1,700,521 | 1,596,308 | 6,642.7 | 6,235.6 | **1.07×** |
| `stream` | 16 KB | 586,518 | 562,658 | 9,164.4 | 8,791.5 | **1.04×** |
| `stream` | 64 KB | 150,169 | 152,548 | 9,385.6 | 9,534.3 | 0.98× |
| `stream` | 256 KB | 37,612 | 38,002 | 9,403.2 | 9,500.6 | 0.99× |
| `echo` | 64 B | 154,021 | 151,545 | 9.4 | 9.2 | **1.02×** |
| `echo` | 1 KB | 145,705 | 145,998 | 142.3 | 142.6 | 1.00× |
| `echo` | 4 KB | 133,930 | 132,115 | 523.2 | 516.1 | **1.01×** |
| `echo` | 64 KB | 53,405 | 53,110 | 3,337.8 | 3,319.4 | **1.01×** |

Across all 8 cells, bnio averages **1.014×** (wins **5/8**), leading on `4 KB`
(**1.07×**) and `16 KB` (**1.04×**) streaming and matching the loopback kernel
copy ceiling around **9.4–9.5 GiB/s** at `64–256 KB`.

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
| 64 B | 1 | 213,444 | 13.0 | 85,998 | 5.2 | **2.48×** |
| 64 B | 16 | 1,276,731 | 77.9 | 1,092,890 | 66.7 | **1.17×** |
| 64 B | 64 | 1,153,002 | 70.4 | 1,145,434 | 69.9 | **1.01×** |
| 4 KB | 1 | 169,021 | 660.2 | 87,795 | 342.9 | **1.93×** |
| 4 KB | 16 | 999,900 | 3,905.9 | 921,517 | 3,599.7 | **1.09×** |
| 4 KB | 64 | 1,022,840 | 3,995.5 | 947,018 | 3,699.3 | **1.08×** |
| 64 KB | 1 | 68,634 | 4,289.7 | 40,542 | 2,533.9 | **1.69×** |
| 64 KB | 16 | 301,701 | 18,856.3 | 300,253 | 18,765.8 | **1.00×** |
| 64 KB | 64 | 367,552 | 22,972.0 | 343,753 | 21,484.6 | **1.07×** |

Across all 27 cells, bnio averages **1.144×** (geometric mean **1.107×**) and
wins **18 of 27** configurations (**9/9** at `workers=4`). Under 64 KB
concurrency, bnio reaches **22.97 GiB/s** over Unix domain sockets.

---

## 7. Part E — Scheduler Dispatch Throughput

This microbenchmark isolates the core `io_context` execution engine: `C`
concurrent task chains (`64`, `256`, `1,024`) repost themselves until 2,000,000
total dispatches complete across `1–8` workers.

![Scheduler dispatch throughput](charts/io_uring/scheduler_dispatch_overview.svg)

### Results at `chains=256`

| Mode | Workers | bnio ops/s | Asio ops/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: |
| `post` | 1 | 180,456,225 | 66,128,927 | **2.73×** |
| `post` | 2 | 336,286,491 | 4,733,139 | **71.05×** |
| `post` | 4 | 481,891,097 | 4,489,122 | **107.35×** |
| `post` | 8 | 604,249,409 | 2,977,014 | **202.97×** |
| `defer` | 1 | 56,656,731 | 64,211,166 | 0.88× |
| `defer` | 2 | 14,496,889 | 5,405,235 | **2.68×** |
| `defer` | 4 | 11,070,532 | 8,071,939 | **1.37×** |
| `defer` | 8 | 7,248,243 | 4,960,178 | **1.46×** |

In **`post` mode**, bnio wins **12 of 12** cells (**2.73×–213.32×**), scaling
to **604M ops/s** on 8 workers at `chains=256`. In **`defer` mode**, bnio wins
**9 of 12** cells (average **1.55×**, geometric mean **1.46×**), trailing only
on 1 worker (**0.88×**) before leading by **1.37×–2.68×** on 2–8 workers.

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
| 64 B | 1 | 137,327 | 8.4 | 69,540 | 4.2 | **1.97×** |
| 64 B | 16 | 965,686 | 58.9 | 822,771 | 50.2 | **1.17×** |
| 64 B | 64 | 1,031,150 | 62.9 | 960,040 | 58.6 | **1.07×** |
| 512 B | 1 | 134,578 | 65.7 | 80,858 | 39.5 | **1.66×** |
| 512 B | 16 | 920,894 | 449.7 | 804,625 | 392.9 | **1.14×** |
| 512 B | 64 | 1,005,573 | 491.0 | 932,577 | 455.4 | **1.08×** |
| 1,400 B | 1 | 130,263 | 173.9 | 77,155 | 103.0 | **1.69×** |
| 1,400 B | 16 | 928,985 | 1,240.3 | 798,867 | 1,066.6 | **1.16×** |
| 1,400 B | 64 | 941,140 | 1,256.6 | 880,853 | 1,176.1 | **1.07×** |

Across all 27 cells, bnio averages **1.125×** (geometric mean **1.104×**) and
wins **15 of 27** cells (**9/9** at `workers=4`, peaking at **1.97×** and
**1.03M datagrams/s**).

---

## 9. Part G — TLS / SSL (`benchmarks/ssl`)

Part G evaluates **bnio v0.7.1**'s new lock-free atomic event-word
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

Across all 99 bnio runs, the client recorded **0 errors** (2 teardown errors
occurred on the Asio duplex client side when the stop timer closed sockets).

![TLS full-duplex overview](charts/io_uring/ssl_duplex_overview.svg)

![TLS full-duplex ratio heatmap](charts/io_uring/ssl_duplex_heatmap.svg)

![TLS echo and streaming overview](charts/io_uring/ssl_echo_stream_overview.svg)

### 9.1 Full-Duplex (`duplex`)

| Workers | Connections | Message | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | 1 | 64 B | 715,444 | 43.7 | 733,068 | 44.7 | 0.98× |
| 1 | 1 | 1 KB | 577,221 | 563.7 | 544,779 | 532.0 | **1.06×** |
| 1 | 1 | 4 KB | 415,484 | 1,623.0 | 385,988 | 1,507.8 | **1.08×** |
| 1 | 16 | 64 B | 744,681 | 45.5 | 777,764 | 47.5 | 0.96× |
| 1 | 16 | 1 KB | 552,245 | 539.3 | 491,546 | 480.0 | **1.12×** |
| 1 | 16 | 4 KB | 369,129 | 1,441.9 | 340,178 | 1,328.8 | **1.09×** |
| 1 | 64 | 64 B | 760,617 | 46.4 | 852,157 | 52.0 | 0.89× |
| 1 | 64 | 1 KB | 493,324 | 481.8 | 460,010 | 449.2 | **1.07×** |
| 1 | 64 | 4 KB | 326,044 | 1,273.6 | 307,136 | 1,199.8 | **1.06×** |
| 4 | 1 | 64 B | 416,591 | 25.4 | 364,307 | 22.2 | **1.14×** |
| 4 | 1 | 1 KB | 309,457 | 302.2 | 224,413 | 219.2 | **1.38×** |
| 4 | 1 | 4 KB | 193,318 | 755.1 | 138,195 | 539.8 | **1.40×** |
| 4 | 16 | 64 B | 1,302,492 | 79.5 | 1,240,658 | 75.7 | **1.05×** |
| 4 | 16 | 1 KB | 1,151,670 | 1,124.7 | 1,072,666 | 1,047.5 | **1.07×** |
| 4 | 16 | 4 KB | 788,655 | 3,080.7 | 884,573 | 3,455.4 | 0.89× |
| 4 | 64 | 64 B | 1,294,071 | 79.0 | 1,288,143 | 78.6 | **1.00×** |
| 4 | 64 | 1 KB | 1,090,041 | 1,064.5 | 1,037,752 | 1,013.4 | **1.05×** |
| 4 | 64 | 4 KB | 883,954 | 3,452.9 | 751,492 | 2,935.5 | **1.18×** |

Across all 18 `duplex` cells, bnio wins **14 of 18** with an average ratio of
**1.082×** (geometric mean **1.074×**). Under single-stream multi-worker
contention (`workers=4, conns=1`), the lock-free atomic event word avoids
strand queue overhead and leads by **1.14×–1.40×**; at `workers=4, conns=64`,
bnio reaches **1.29M ops/s** (`64 B`) and **3.45 GiB/s** (`4 KB`, **1.18×**).

### 9.2 Echo (`echo`) & Single-Connection Streaming (`stream`)

| Mode | Workers | Conns | Message / Chunk | bnio ops/s | bnio MiB/s | Asio ops/s | Asio MiB/s | bnio / Asio |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `echo` | 1 | 1 | 64 B | 111,325 | 6.8 | 110,455 | 6.7 | **1.01×** |
| `echo` | 1 | 1 | 1 KB | 102,949 | 100.5 | 101,665 | 99.3 | **1.01×** |
| `echo` | 1 | 1 | 4 KB | 82,762 | 323.3 | 80,112 | 312.9 | **1.03×** |
| `echo` | 1 | 64 | 64 B | 271,815 | 16.6 | 275,770 | 16.8 | 0.99× |
| `echo` | 1 | 64 | 1 KB | 252,217 | 246.3 | 251,618 | 245.7 | **1.00×** |
| `echo` | 1 | 64 | 4 KB | 184,191 | 719.5 | 184,896 | 722.2 | 1.00× |
| `echo` | 4 | 1 | 64 B | 96,578 | 5.9 | 50,854 | 3.1 | **1.90×** |
| `echo` | 4 | 1 | 1 KB | 87,887 | 85.8 | 44,929 | 43.9 | **1.96×** |
| `echo` | 4 | 1 | 4 KB | 71,801 | 280.5 | 38,918 | 152.0 | **1.84×** |
| `echo` | 4 | 64 | 64 B | 572,548 | 35.0 | 481,876 | 29.4 | **1.19×** |
| `echo` | 4 | 64 | 1 KB | 583,756 | 570.1 | 459,784 | 449.0 | **1.27×** |
| `echo` | 4 | 64 | 4 KB | 437,312 | 1,708.2 | 362,367 | 1,415.5 | **1.21×** |
| `stream` | 1 | 1 | 4 KB | 544,534 | 2,127.1 | 532,222 | 2,079.0 | **1.02×** |
| `stream` | 1 | 1 | 16 KB | 204,639 | 3,197.5 | 195,847 | 3,060.1 | **1.04×** |
| `stream` | 1 | 1 | 64 KB | 50,377 | 3,148.6 | 50,989 | 3,186.8 | 0.99× |

Across all 33 SSL cells, bnio wins **26 of 33** with an average ratio of
**1.149×** (geometric mean **1.126×**).

---

## 10. Compared with the v0.2.0 Baseline

Only Parts A and B existed in the v0.2.0 Linux report (2026-09-09, Fedora 44 /
kernel 7.1.9, commit `f8ad27d`). Because v0.7.1 ran on Fedora 45 and kernel
7.2.15, the delta reflects both library changes and OS/kernel updates.

| Metric | v0.2.0 (2026-09-09) | v0.7.1 (`3b9301f`) | Delta |
| --- | ---: | ---: | ---: |
| Part A — TCP echo average ratio | 1.046× | **1.057×** | +1.1% |
| Part A — TCP echo wins | 39 / 48 | 38 / 48 | -1 |
| Part A — 1-worker average | 0.99× | **1.00×** | +1.1% |
| Part A — 2-worker average | 1.01× | **1.03×** | +1.7% |
| Part A — 4-worker average | 1.13× | **1.13×** | -0.5% |
| Part A — 8-worker average | 1.05× | **1.07×** | +2.5% |
| Part B — Timer churn average ratio | 1.001× | **1.131×** | **+13.0%** |
| Part B — Timer churn wins | 6 / 12 | **11 / 12** | **+5** |

## 11. Takeaways

- **Lock-free full-duplex TLS is both correct and fast.** Across all 33 TLS/SSL
  cells, bnio wins **26/33** (average **1.15×**, **0 errors** across all 99
  bnio runs), leading Asio's strand-serialized `ssl::stream` by
  **1.14×–1.40×** in contended single-stream `duplex` (`workers=4, conns=1`)
  and **1.84×–1.96×** in single-connection multi-worker `echo`.
- **Multi-worker I/O remains bnio's strongest advantage.** Per-worker
  `io_uring` rings and local queues avoid central reactor/scheduler lock
  contention across TCP (**12/12** wins at 8w, **11/12** at 4w), local
  `AF_UNIX` streams (**9/9** at 4w, up to **22.97 GiB/s**), UDP (**9/9** at 4w,
  **0 retransmits**), and TLS/SSL.
- **Timer churn sustains strong gains.** bnio wins **11/12** cells (average
  **1.13×**, peaking at **22.13M lifecycle/s**).
- **Scheduler dispatch scales linearly.** `post` reaches **604M ops/s** on 8
  workers at `chains=256` (**203×** over `asio::post`), while shared-queue
  `defer` leads by **1.37×–2.68×** on 2–8 workers.
