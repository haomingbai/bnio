# Benchmarks

This directory tracks head-to-head benchmarks comparing **bnio** against
standalone [Asio](https://think-async.com/Asio/) (`asio-1-30-2`).

> **Scope note (experimental limitations):** Because we do not currently have a
> macOS test machine available for this cycle, **only the Linux (`io_uring`)
> report has been updated for bnio v0.7.0** (including the four new benchmark
> suites). The macOS (`kqueue`) report still reflects the earlier **v0.2.0**
> measurements across the original two suites and will be refreshed once macOS
> hardware is available again.

## Reports

| Backend | Platform | bnio Version | Summary |
| --- | --- | --- | --- |
| [io_uring (Linux)](io_uring.md) | Linux | **v0.7.0** | TCP echo **1.06×** (42/48 wins); timer churn **0.99×** (parity, up to 1.07× at 4K–16K); single-conn TCP **0.98–1.02×** (9.36 GiB/s); local AF_UNIX **1.15×**; scheduler dispatch **3.2–189×** (`post`) / **1.53×** (`defer`); UDP echo **1.13×** (0 retransmits) |
| [kqueue (macOS/BSD)](kqueue.md) | macOS | v0.2.0 *(not updated)* | Historical v0.2.0 baseline only: TCP echo 1.03×; timer churn 1.02× |

## Benchmark Suites

The benchmark suite covers six complementary workloads under
[`benchmarks/`](../../benchmarks):

- **Part A — Multi-Connection TCP Echo (`benchmarks/throughput`):** Loopback TCP
  ping-pong echo scaling across worker counts (1–8), concurrent connections
  (64–1,024), and payload sizes (64 B–64 KB).
- **Part B — Timer Churn (`benchmarks/timer_churn`):** Tight lifecycle rounds
  that cancel, destroy, recreate, re-arm, and reset `steady_timer` instances
  across 256–16,384 live timers.
- **Part C — Single-Connection TCP Streaming & Echo (`benchmarks/single_conn`):**
  Single-worker, single-socket performance in two modes: unidirectional bulk
  streaming (4 KB–256 KB chunks, measuring data-plane MiB/s) and serial
  ping-pong echo (64 B–64 KB, measuring single-connection req/s).
- **Part D — Local (`AF_UNIX`) Stream Echo (`benchmarks/local_stream`):**
  Unix-domain stream IPC echo across 1–4 workers, 1–64 connections, and
  64 B–64 KB payloads.
- **Part E — Scheduler Dispatch (`benchmarks/scheduler_dispatch`):** Pure
  in-memory task scheduling throughput across 1–8 workers and 64–1,024 active
  reposting chains, testing both worker-local (`post`) and shared-queue
  (`defer`) paths.
- **Part F — UDP Datagram Echo (`benchmarks/udp_echo`):** Loopback UDP
  `async_receive_from` / `async_send_to` echo across 1–4 workers, 1–64 sockets,
  and 64 B–1,400 B payloads with retransmit tracking.

## Fairness Controls

Every comparison matches functionally equivalent bnio and standalone Asio
programs:

- Both binaries are compiled in **Release** mode with
  `-march=native -mtune=native` right before measurement.
- Network suites drive both servers with the **same neutral Asio-based client**
  and restart the server process before every measured run.
- Each configuration runs **3 iterations**, alternating backend order
  (`bnio → asio`, `asio → bnio`, `bnio → asio`) so thermal or warm-up drift
  does not consistently favor one side. Reported figures are arithmetic means.
- Raw per-iteration CSV/JSON outputs stay outside the repository under
  `.artifacts/` (ignored by git); only the reports and generated SVG charts are
  committed.

## Charts

Vector charts (SVG) are stored under:

- `charts/io_uring/` — Linux `io_uring` charts (v0.7.0, generated with
  [`scripts/plot_benchmarks_svg.js`](../../scripts/plot_benchmarks_svg.js))
- `charts/kqueue/` — macOS `kqueue` charts (historical v0.2.0)

To regenerate the Linux SVG charts from a local benchmark summary JSON:

```sh
node scripts/plot_benchmarks_svg.js \
  --input .artifacts/bench-v0.7.0/summary.json \
  --out-dir docs/benchmark/charts/io_uring
```

## Building and Running Locally

Configure with `-DBNIO_BUILD_BENCHMARKS=ON` (standalone Asio is fetched
automatically if not installed):

```sh
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS="-march=native -mtune=native" \
  -DBNIO_BUILD_BENCHMARKS=ON
cmake --build build-bench
```

Quick commands for individual suites:

```sh
# Part A: Multi-connection TCP echo
scripts/benchmark.sh --build-dir build-bench

# Part B: Timer churn
scripts/timer_benchmark.sh --build-dir build-bench

# Part C: Single-connection TCP streaming or echo (port, mode, chunk_size)
./build-bench/benchmarks/single_conn/bnio_single_conn_benchmark 8092 stream 65536
./build-bench/benchmarks/single_conn/single_conn_benchmark_client 8092 stream 3 65536

# Part D: AF_UNIX local stream echo (socket_path, workers, buf_size)
./build-bench/benchmarks/local_stream/bnio_local_stream_benchmark /tmp/bnio.sock 4 65536
./build-bench/benchmarks/local_stream/local_stream_benchmark_client /tmp/bnio.sock 64 3 4096 4

# Part E: Scheduler dispatch (--mode post|defer)
./build-bench/benchmarks/scheduler_dispatch/bnio_scheduler_dispatch_benchmark \
  --mode post --workers 4 --chains 256 --ops 2000000

# Part F: UDP datagram echo (base_port, sockets, workers)
./build-bench/benchmarks/udp_echo/bnio_udp_echo_benchmark 9100 16 4
./build-bench/benchmarks/udp_echo/udp_echo_benchmark_client 9100 16 3 1400 4
```
