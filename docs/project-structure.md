# Project Structure

This repository is a CMake-based C++20 async I/O library.

> Use `<bnio/bnio.h>` for the high-level application API. Native adapters
> can include the platform-specific Layer 2 request headers directly. Paths
> and namespaces under `detail` are private.

## Public Headers (`include/bnio/`)

### Umbrella headers

- `bnio.h` — top-level public umbrella header.
- `base.h` — base-layer umbrella header (Linux: `base/linux/`; BSD: `base/bsd/`).
- `async_io.h` — async-I/O-layer umbrella header.
- `io_context.h` — high-level `io_context` umbrella including `io_context_cpo.h`.
- `io_context_cpo.h` — CPO umbrella for generic scheduler/stream operations.
- `buffer.h` — buffer types umbrella.
- `tcp.h` — TCP socket/acceptor umbrella.
- `udp.h` — UDP socket umbrella plus `make_resolve_query()` helpers.
- `local.h` — local (AF_UNIX) socket/acceptor umbrella.
- `ssl.h` — TLS context, streams, CPOs and handshake-pause helpers. Includes
  `tcp.h` for the 0.6.x default transport.
- `ssl/stream.h` — generic stream entry point independent of the TCP socket
  implementation.
- `ip.h` — IP address/endpoint convenience re-exports and DNS aliases.

### Internal Layer 1 — `bnio::base`

> **This is an internal implementation layer, not part of the public API.**
> Thin system call wrappers. Platform-specific headers under `base/linux/` and
> `base/bsd/`.

- `base/config.h` — base-layer compile-time knobs.
- `base/descriptor.h` — shared POSIX `O_NONBLOCK` setup via `fcntl(2)`.
- `base/socket.h` — local and peer socket address queries.
- `base/wake_channel.h` — selects the Linux eventfd (`base/linux/wake_channel.h`)
  or BSD pipe (`base/bsd/wake_channel.h`) wrapper.
- `base/linux/ring.h` — RAII `io_uring` owner.
- `base/linux/submission_queue_entry.h` — non-owning `io_uring_sqe` view.
- `base/linux/completion_queue_entry.h` — non-owning `io_uring_cqe` view.
- `base/linux/params.h` — `io_uring_params` value type.
- `base/linux/probe.h` — RAII `io_uring_probe` owner.
- `base/linux/liburing.h` — liburing header compatibility and internal
  SQE/CQE user-data helpers.
- `base/linux/setup_flags.h` — compatibility values for the optional
  cooperative task-run, single-issuer and disabled-ring flags.
- `base/bsd/kqueue.h` — RAII `kqueue` fd owner.
- `base/bsd/event.h` — `struct kevent` wrapper.
- `base/bsd/event_list_view.h` — non-owning view over `kevent` arrays.

### Layer 2 — `bnio::async_io`

> `<bnio/async_io.h>` provides the common vocabulary. The native operation
> aggregates expose the platform-specific request contracts used by Layer 3.
> Paths below are relative to `include/bnio/async_io/`.

- `buffer_view.h` — non-owning byte range.
- `descriptor_view.h` — non-owning fd wrapper.
- `random_access_file.h` — non-owning positioned-I/O fd wrapper.
- `socket_view.h` — non-owning socket view family.
- `address.h` — platform-neutral IP address helpers.
- `tcp_endpoint.h` — TCP endpoint type.
- `dns.h` — DNS umbrella.
- `dns/query.h` — DNS query description.
- `dns/result.h` — DNS result storage.
- `dns/resolve.h` — DNS resolution sender.
- `dns/types.h` — DNS low-level types and flags.
- `time.h` — clock, duration, and time_point aliases.
- `detail/receiver_operation.h` — shared startup, stop-token arbitration, and
  raw `(error_code, int, unsigned)` delivery base for native operations and
  poll receivers.
- `detail/task_queue.h` — local and shared intrusive queues, the sleeper
  registry and the detached CPU batch executor. Both native queue states
  inherit `drain_cpu_all()` and `drain_io_stopped()` from this header.
- `stop_transition.h` — `stop_transition` tri-state: `none` (no stop
  transition has started; work is accepted) / `aborting` / `stopping`,
  stored in the shared task-queue `life_state`.
- `config.h` — async_io compile-time knobs.
- `ip/address.h` — IPv4/IPv6 address value type.
- `ip/native_family.h` — translates IP versions to POSIX address families for
  both DNS hints and socket creation.
- `ip/endpoint.h` — address + port value type.
- `ip/tcp.h` — TCP protocol tag.
- `ip/udp.h` — UDP protocol tag.
- `local/endpoint.h` — local (AF_UNIX) endpoint value type and address-form enum.
- `local/protocol.h` — local stream/datagram protocol tags with Asio-style
  discovery typedefs.
- `local/socket_view.h` — non-owning local stream/datagram socket views.
- `linux/io_uring_context.h` — umbrella for the Linux native context.
- `linux/io_uring_context_base.h` — umbrella for context, operation bases, and options.
- `linux/io_uring_context_base/context.h` — `io_uring_context` and its
  worker-local NOWAIT hint. File requests use `try_skip_nowait_probe()` and
  `record_nowait_unsupported()` to access it.
- `linux/io_uring_context_base/operation_base.h` — intrusive CPU/I/O
  operation bases and shared queues with the eventfd initializer
  `open_wake_channel()` and two-phase stop hooks.
- `linux/io_uring_context_base/options.h` — `io_uring_context_options`.
- `linux/io_uring_operations.h` — umbrella for native requests and operations.
- `linux/io_uring_operations/request_operation.h` — public
  `io_uring_request_operation<Request>` base for initial validation,
  optional probes, SQE preparation and retry.
- `linux/io_uring_operations/raw_request_operation.h` —
  `io_uring_raw_request_operation` checks cancellation and arguments, queues
  valid requests and delivers the signed result and CQE flags.
- `linux/io_uring_operations/file_request.h` — `io_uring_read_request`
  and `io_uring_write_request` share offset checks and NOWAIT probing in
  `io_uring_file_request`.
- `linux/io_uring_operations/socket_request.h` — receive, send, receive-from,
  send-to, accept and connect requests in `async_io::linux_native`.
- `linux/io_uring_operations/core.h` — nop, timeout, and internal operations.
- `linux/io_uring_operations/file.h` — aggregate for streaming and positioned
  file read/write operations.
- `linux/io_uring_operations/stream_file.h` — streaming read and write
  adapters and dedicated `readv` and `writev` operations.
- `linux/io_uring_operations/random_access_file.h` — positioned read and write
  adapters and their vectored counterparts.
- `linux/io_uring_operations/poll.h` — descriptor poll operations.
- `linux/io_uring_operations/resolve.h` — DNS resolution operations.
- `linux/io_uring_operations/socket.h` — accept, connect, stream and datagram
  adapters, plus dedicated `recvmsg` and `sendmsg` operations.
- `linux/io_uring_operations/views.h` — view-based I/O operations.
- `linux/io_uring_operations/helpers.h` — operation traits and helpers.
- `linux/socket_address.h` — Linux-native socket address storage and endpoint conversion.
- `linux/detail/io_uring_receiver_operation.h` — receiver-based operation adapter.
- `bsd/kqueue_context.h` — umbrella for the BSD native context.
- `bsd/kqueue_context_base.h` — umbrella for context, operation bases, and options.
- `bsd/kqueue_context_base/context.h` — `kqueue_context` class definition.
- `bsd/kqueue_context_base/operation_base.h` — intrusive CPU/I/O operation
  bases, shared queues, and the two-phase stop hooks. `open_wake_channel()`
  records the shared pipe result in `wake_open_error` for worker startup.
- `bsd/kqueue_context_base/options.h` — `kqueue_context_options`.
- `bsd/kqueue_helper.h` — readiness registration builder used by passive I/O operations.
- `bsd/kqueue_operations.h` — umbrella for native requests and operations.
- `bsd/kqueue_operations/request_operation.h` — public
  `kqueue_request_operation<Request>` base for initial calls, registration
  and retry after readiness.
- `bsd/kqueue_operations/detail/io_request.h` — internal sender and
  receiver adapter for standalone kqueue requests.
- `bsd/kqueue_operations/detail/native_io.h` — shared `bounded_io_size` and
  nonblocking descriptor helpers for kqueue operations.
- `bsd/kqueue_operations/core.h` — post, nop, and raw operations.
- `bsd/kqueue_operations/file.h` — aggregate for streaming and positioned
  file read/write operations.
- `bsd/kqueue_operations/file_common.h` — shared helpers for kqueue file
  read/write operations.
- `bsd/kqueue_operations/stream_file.h` — streaming descriptor read/write
  operations and low-level readiness operations.
- `bsd/kqueue_operations/random_access_file.h` — positioned random-access file
  read/write operations.
- `bsd/kqueue_operations/poll.h` — descriptor poll operations and sender.
- `bsd/kqueue_operations/resolve.h` — DNS resolution operations.
- `bsd/kqueue_operations/socket.h` — objectized nonblocking socket operations and typed senders.
- `bsd/socket_address.h` — BSD-native socket address storage and endpoint conversion.
- `bsd/detail/kqueue_receiver_operation.h` — receiver-based I/O operation adapter.

### Layer 3 — `bnio`

High-level async runtime, stream owners, and buffer types.

- `io_context.h` — public platform-neutral `io_context` umbrella.
- `io_context/config.h` — `BNIO_HAS_IO_CONTEXT*` and `BNIO_HAS_SSL`
  feature-detection macros.
- `common/error_code.h` — shared empty `std::error_code` sentinel for async-I/O
  completion hot paths (internal implementation detail).
- `common/layers.h` — `bnio::get_next_layer` and `bnio::get_lowest_layer`
  forward to the corresponding stream members, preserving references.
- `common/manual_storage.h` — aligned inline storage for immovable child
  operation states in TLS senders and stress tests.
- `common/status_value.h` — `bnio::detail::set_status_value()` helper that
  delivers status-in-value completions by value.
- `detail/posix/io_context/class.h` — the shared `io_context` class definition and
  scheduler surface. The public umbrella supplies CPOs separately.
- `detail/posix/io_context/native_context.h` — selects the native context,
  options, operation bases and task-queue state. `map_native_open_error()`
  translates a failed `queue_init()` for `io_context::run()`.
- `detail/posix/io_context/options.h` — `io_context_options` and the selected native
  context options.
- `detail/posix/io_context/timer_types.h` and `steady_timer.h` — timer operations,
  timer state, slot/heap types, and `steady_timer`.
- `detail/posix/io_context/native_io.h` — shared context/scheduler forwarding
  functions, backend request factory selection and the local stream write
  specialization of `transfer_traits`.
- `detail/posix/io_context/timer_wait.h` implements timer waits.
- `detail/posix/io_context/transfer_all.h` owns whole-buffer progress and
  composes one-step operations for IP and local sockets, streaming
  descriptors and positioned files. The default `transfer_traits<Handle,
  Writing>` passes through the native error.
- `detail/posix/io_context/file_factories.h` — selects the platform file
  request factories under `detail/{linux,bsd}/io_context_native_io/`.
- `detail/posix/io_context/stream_file_io.h` and `random_access_file_io.h` —
  context/scheduler file I/O forwarding definitions, split by access kind.
- `detail/posix/io_context/resolve.h` — CPU-queued POSIX DNS resolution
  sender (`resolve_sender` / `resolve_operation`).
- `detail/posix/io_context/schedule_policy.h` — per-`schedule_kind` dispatch
  to local/shared or deferred publish primitives.
- `detail/posix/io_context/native_io_sender.h` — shared stop checks, queue
  selection and completion for socket, file and poll requests.
- `detail/{linux,bsd}/io_context_native_io/` — adapters from high-level
  arguments to Layer 2 requests. The factories use the public headers in
  `async_io/linux/io_uring_operations/` and `async_io/bsd/kqueue_operations/`.
  The selected `native_request_operation<Request>` supplies the backend
  behavior to the shared sender.
- `ssl/detail/common.h` — BIO window checks and transport sender factories.
  The write factory detects support for a socket flags argument.
- `common/stop_requested.h` — shared query for receiver cancellation.
- `ssl/detail/state_machine.h` — shared SSL operation state machine base.
- `ssl/detail/handshake_concepts.h` — handshake resume-factory concepts.
- `ssl/detail/handshake_pause_table.h` — mapping from OpenSSL pause returns
  to `handshake_pause_reason` values.
- `ssl/detail/handshake_retry.h` — factory-driven TLS handshake operation and
  sender (`handshake_retry_operation` / `handshake_retry_sender`); the
  2-argument handshake uses it with the default factory.
- `ssl/detail/shutdown.h` — TLS shutdown operation.
- `ssl/detail/senders.h` — SSL sender types; the `handshake_sender` alias
  instantiates the retry sender with the default factory, which reports
  callback-driven pauses as `std::errc::operation_not_supported`.
- `ssl/detail/read_write.h` — TLS read/write umbrella.
- `ssl/detail/read_write/state.h` — TLS read/write state.
- `ssl/detail/read_write/step.h` — TLS read/write state machine steps.
- `ssl/detail/read_write/operation.h` — TLS read/write operation.
- `ssl/detail/async_operations.h` — umbrella for SSL async operation
  implementations.
- `detail/socket_sender.h` — shared layer-3 adapter for TCP, UDP and local
  socket owners. It retains the scheduler, buffer and destination, connects
  the child in place, commits reads and adopts successful accepts.
- `buffer/` — buffer types:
  - `basic.h` — `mutable_buffer` and `const_buffer`.
  - `dynamic.h` — generic `basic_dynamic_buffer<Storage>` adapter for
    resizable random-access byte storage.
  - `dynamic_string.h` — `dynamic_string_buffer`.
  - `dynamic_byte_vector.h` — `dynamic_byte_vector_buffer`.
  - `holders.h` — socket and TLS buffer views and dynamic read reservations.
- `tcp/` — TCP stream owners and layers:
  - `socket.h` — `tcp::socket` class (`tcp_socket` compatibility alias).
  - `acceptor.h` — `tcp::acceptor` class (`tcp_acceptor` compatibility alias).
  - `async_operations.h` — TCP async sender factories.
  - `layers.h` — compatibility include for `common/layers.h`.
- `udp/` — UDP datagram owner and sender factories:
  - `resolve.h` — UDP resolution query factory.
  - `socket.h` — `udp::socket` lifecycle and async sender declarations.
  - `async_operations.h` — connected and endpoint-aware UDP senders.
- `local/` — local (AF_UNIX) stream/datagram owners and sender factories:
  - `protocol.h` — local endpoint and protocol owner aliases.
  - `socket.h` — `local::stream_socket` and `local::datagram_socket` lifecycle
    and async sender declarations.
  - `acceptor.h` — `local::stream_acceptor` lifecycle and async sender
    declarations.
  - `async_operations.h` — stream read/write/connect/accept and datagram
    send/receive/send-to/receive-from senders.
- `ssl/` — TLS integration:
  - `base.h` — aggregate for the SSL base layer.
  - `base/errors.h` — OpenSSL error category and error_code helpers.
  - `base/context_base.h` — `ssl::base::context_base` class (RAII `SSL_CTX`
    owner; keeps the configuration/query surface and routes every method to
    the non-owning `view()`; holds no callback storage).
  - `base/context_view.h` — `ssl::base::context_view` non-owning view over a
    native `SSL_CTX` with the configuration/query surface.
  - `base/bio_pair.h` — memory BIO pair assembly facility.
  - `callback.h` — callback result enumerators (`client_hello_result`,
    `cert_result`) and the framework-built proxies (`alert_out`, `sni_out`,
    `cert_out`) passed to user callbacks.
  - `context_view.h` — public `ssl::context_view` alias for the base view.
  - `handshake_pause.h` — public `handshake_pause_reason` enum, pause error
    category, and classification helpers (`is_handshake_pause`,
    `handshake_pause_reason_of`, `make_handshake_pause_error`).
  - `context.h` — `ssl::context` class (composes `base::context_base` with an
    inline `detail::callback_slot`; adds the method selector, forwarding
    configuration methods, the callback-invocability concepts, and the
    `set_alpn_callback`, `set_servername_callback`,
    `set_client_hello_callback`, and `set_cert_callback` closure installers).
  - `detail/callback_slot.h` — `detail::callback_base` destruction interface
    and the inline `detail::callback_slot` owning the context's closures.
  - `detail/owned_callback.h` — shared owned-closure helpers
    (`callback_closure_base`, `bound_invoker`, `make_closure`) and the concrete
    channel closures and trampolines (ALPN, SNI servername, client_hello,
    certificate). Every closure is reached directly through the native
    callback's `void*` argument.
  - `stream_view.h` — `ssl::stream_view` non-owning view over a native SSL
    connection.
  - `stream_class.h` — `ssl::stream<NextLayer>` owns the SSL object, transport
    BIOs and next layer.
  - `stream_operations.h` — stream handshake, read, write and shutdown factories.
  - `stream.h` — aggregates both headers and exposes the same template as
    `ssl::tcp::stream`.
  - `tcp/stream_class.h` and `tcp/stream_operations.h` — forwards for the old
    include paths and namespace.
  - `cpo.h` — SSL CPOs (`async_handshake`, `async_shutdown`).
  - `detail/` — internal SSL async operation implementation (common helpers,
    buffer borrows, state machine, handshake/shutdown/read-write operations,
    sender types).
- `io_context_cpo/` — I/O CPOs and concepts:
  - `instances.h` — CPO object instances.
  - `operation.h` — shared owner and provider forwarding.
  - `datagram.h` — connected and endpoint-aware datagram operations.
  - `concepts.h` — `reads_bytes`, `writes_bytes`, etc.
  - `read.h` — `async_read` / `async_read_some` CPOs.
  - `write.h` — `async_write` / `async_write_some` CPOs.
  - `connection.h` — `async_accept` / `async_connect` CPOs.
  - `poll.h` — `async_poll` CPO.
  - `resolve.h` — `async_resolve` CPO.
- `config.h` — top-level compile-time configuration.
- `config/system.h` — platform detection macros.
- `export.h` — symbol visibility macros.

## Source Files (`src/`)

- `src/CMakeLists.txt` — library target definition.
- `src/base/linux/` — base-layer Linux method implementations:
  - `ring.cpp`, `submission_queue_entry.cpp`, `completion_queue_entry.cpp`,
    `params.cpp`, `probe.cpp`, `wake_channel.cpp`.
- `src/base/bsd/` — base-layer BSD method implementations:
  - `kqueue.cpp`, `event.cpp`, `event_list_view.cpp`, `wake_channel.cpp`.
- `src/async_io/` — internal run-loop helpers shared by Linux and BSD:
  - `cpu_batch.h` — shared worker phase loop (`run_worker`) and periodic
    CPU-batch limiter (`run_cpu_batches`).
  - `io_batch.h` — shared `can_take_next_io_batch()` stop-boundary check.
  - `wait_deadline.h` — shared deadline clamping, timespec conversion, and
    pre-sleep timer snapshot (`wait_deadline`).
- `src/async_io/posix/` — POSIX-shared async_io implementations:
  - `address.cpp` — IP values and bounded parsing for both backends.
  - `tcp_endpoint.cpp`, `local_endpoint.cpp` — IP and local endpoint values.
  - `native_address.h` — selects the native namespace for the configured backend.
  - `dns.cpp`, `socket_address.cpp`, `socket_view.cpp` — DNS resolution,
    checked native address conversion and synchronous socket operations.
- `src/async_io/linux/` — Linux-specific async_io implementations:
  - `io_uring_context.cpp` — lifecycle and queue init/exit.
  - `io_uring_context_cqe.cpp` — CQE dispatch and ring retirement. The
    collector handles synchronous cancellation, individual cancel SQEs and
    completions that race shutdown.
  - `io_uring_context_run_loop.cpp` — main run loop.
  - `io_uring_context_io_tasks.cpp` — run-loop-only local/global I/O queue consumption and SQE preparation.
  - `io_uring_context_task_queue.cpp` — shared CPU/I/O publication, worker suspend-list registry, and wake channel I/O.
  - `io_uring_context_internal.h` — internal context state.
- `src/async_io/bsd/` — BSD-specific async_io implementations:
  - `kqueue_context.cpp` — lifecycle and queue init/exit.
  - `kqueue_context_events.cpp` — readiness collection and completion dispatch.
  - `kqueue_context_io_tasks.cpp` — run-loop-only passive I/O preparation and registration.
  - `kqueue_context_run_loop.cpp` — main run loop.
  - `kqueue_context_task_queue.cpp` — shared CPU/I/O publication, worker suspend-list registry, and per-worker/shared wake channels.
  - `kqueue_context_internal.h` — internal local task queue helpers.
  - `kqueue_helper.cpp` — readiness registration builder implementation.
- `src/posix/io_context.cpp`, `src/posix/io_context_queue.cpp`, `src/posix/io_context_timer.cpp`,
  and `src/posix/io_context_timer_state.cpp` — shared high-level `io_context`
  lifecycle, queue, timer, and timer-state implementations. The shutdown
  fallback calls the selected native queue state's drain methods and
  delivers ready timers from the context's own list.
- `src/posix/tcp.cpp` — TCP socket and acceptor methods.
- `src/posix/local.cpp` — local (AF_UNIX) socket and acceptor methods.
- `src/posix/socket_helpers.h` — private descriptor creation, adoption and
  close helpers shared by TCP, UDP and local socket owners.
- `src/posix/ssl.cpp` — SSL base layer: OpenSSL error category,
  `ssl::base::context_base` ownership, and `ssl::base::context_view`
  operations.
- `src/posix/udp.cpp` — UDP socket methods.

## Tests (`tests/`)

The suite is organized by test weight; GoogleTest targets are registered under
the `basic`, `integration`, and `stress` CTest labels.

- `tests/basic/async_io/` — layer-2 unit tests: address, buffer_view,
  descriptor_view, dns_query, socket_view, tcp_endpoint, time,
  `local_endpoint`, Linux/BSD `socket_address` and `local_socket_address`,
  `cpu_batch`, `io_batch`, `request_operation`, io_uring/kqueue operation
  traits, Linux raw CQE and endpoint delivery, kqueue helper and wait-queue
  tail logic, and header self-containment.
- `tests/basic/base/` — Linux SQE, CQE, params, probe and header tests,
  plus POSIX descriptor tests shared with BSD.
- `tests/basic/base_bsd/` — BSD base-layer header and POSIX descriptor tests.
- `tests/basic/common/` — lifetime, replacement, alignment and exception tests
  for inline storage and independent compilation of all common headers.
- `tests/basic/io_context/` — high-level unit tests: buffer, transfer progress
  and error normalization, sender concepts,
  timer state, stop-state API, header self-containment, SSL callbacks,
  handshake pause/retry and custom transports with and without write flags.
- `tests/integration/async_io/` — io_uring and kqueue run-loop, sender, CQE
  dispatch, EAGAIN re-arm, error routing, SQ-full, submit/teardown ordering,
  I/O batch stop-boundary, UDP, and DNS tests.
- `tests/integration/base/` — Linux ring and wake-channel integration tests.
- `tests/integration/base_bsd/` — BSD kqueue and wake-channel integration
  tests.
- `tests/integration/io_context/` — `io_context` behavior: scheduler, sender
  concepts, accept/connect, read/write, read-all, poll, UDP, TCP, DNS, random
  access files, timers, local-socket stream/datagram/error/lifecycle tests,
  and the full SSL suite (handshake, transfer, ALPN, SNI, ClientHello,
  certificate callback, context switching, error precedence, error-queue
  hygiene, handshake-retry categories, and two TLS layers over a local socket).
  [Scheduler tests](../tests/integration/io_context/io_context_scheduler_test.cpp)
  exercise `bexec::schedule` directly. Without workers, all three policies
  accept external submissions after `request_stop()`. The `stop()` drain
  delivers queued results and later submissions complete inline. Both paths
  give an observed receiver stop token priority over the context's
  `operation_canceled` value. The tests also pass that value through
  `then`, `when_all` and `this_thread::sync_wait`.
  [Defer tests](../tests/integration/io_context/io_context_defer_scheduler_test.cpp)
  verify that a second worker can take a nested submission from the shared queue.
- `tests/integration/io_context/lifecycle/` — join, join/stop race,
  `request_stop()`, Phase-2 transition (`complete_stop()`) races, nested run,
  stop transition/ordering races, submit-after-stop, no-new-I/O-after-stop,
  stop-state API, and operation-leak/abort tests.
- `tests/stress/async_io/` — re-arm/stop stress.
- `tests/stress/base_bsd/` — wake-channel stress.
- `tests/stress/io_context/` — TCP, UDP, read/write, shutdown-submit, timer,
  timer-stop-race, stop-transition race, local peer-close, SSL callback, and
  SSL handshake-retry stress.
- `tests/support/async_io/` — `io_uring_context_test_support.h` and
  `kqueue_context_test_support.h`.
- `tests/support/io_context/` — loopback, runtime, general context, and SSL
  test support headers.
- `tests/support/ring_error.h` — shared ring-availability errno helper for
  Linux tests.
- `tests/packaging/` — `consumer.cpp` plus `source/`, `cmake/`, and
  `pkgconfig/` consumer projects used by packaging tests.

## Examples (`examples/`)

The default build on Linux and BSD includes 13 example directories and
15 executables. Both TLS examples build a server and a client.

- `examples/dns_lookup/` — DNS resolution (`bnio_dns_lookup`).
- `examples/echo_server/` — TCP echo server whose SIGINT/SIGTERM handler
  calls `request_stop()` (`bnio_echo_server`).
- `examples/file_cat/` — asynchronous `cat` over descriptor I/O
  (`bnio_file_cat`).
- `examples/mini_curl/` — full HTTP/HTTPS client with timeout support
  (`bnio_mini_curl`):
  - `mini_curl.cpp` — `main()` and argument parsing.
  - `request.cpp` — HTTP request construction.
  - `mini_curl_client.hpp` — aggregate header for the client components.
  - `mini_curl/` subdirectory — client, connection, receivers, redirect,
    transfer, output, operation_registry, and request headers.
- `examples/poll_fd/` — descriptor polling on stdin (`bnio_poll_fd`).
- [`examples/scheduler_adapter/`](../examples/scheduler_adapter/scheduler_adapter.cpp)
  — `bnio_scheduler_adapter` shows two [application policies](usage/02-scheduling-and-cancellation.md#scheduler-adapters)
  for using bnio schedulers with `bexec::starts_on`, `bexec::on` and
  `bexec::simple_counting_scope::join()`. The wrapper adapts only the
  scheduling step. Direct bnio operations still deliver the status as data.
  The program checks a round trip and rejected scheduling without network I/O.
  See the [run instructions](examples.md#scheduler_adapter).
- `examples/ssl_dynamic_cert/` — per-SNI TLS certificate selection with a
  paused handshake (`bnio_ssl_dynamic_cert_server`,
  `bnio_ssl_dynamic_cert_client`).
- `examples/ssl_tunnel/` — nested TLS chat with a custom stream adapter
  (`bnio_ssl_tunnel_server`, `bnio_ssl_tunnel_client`). The session owns the
  connected operations while the adapter queues bytes for the outer stream.
- `examples/tcp_client/` — TCP client with timeout
  (`bnio_tcp_client`).
- `examples/timer_cancel/` — timer cancellation
  (`bnio_timer_cancel`).
- `examples/timer_chain/` — chained timers, 200ms→100ms→50ms
  (`bnio_timer_chain`).
- `examples/udp_connected/` — connected-mode UDP exchange
  (`bnio_udp_connected`).
- `examples/udp_echo/` — UDP send-and-receive (`bnio_udp_echo`).

## Benchmarks (`benchmarks/`)

- `benchmarks/throughput/` — functionally equivalent bnio and standalone-Asio
  TCP echo servers plus one shared client.
- `benchmarks/timer_churn/` — bnio and standalone-Asio active timer churn
  benchmarks with shared workload parsing and output formatting.
- `benchmarks/single_conn/` — single-worker, single-connection TCP bulk
  streaming and ping-pong echo benchmarks plus one shared client.
- `benchmarks/local_stream/` — `AF_UNIX` local stream echo servers for bnio and
  standalone Asio plus one shared client.
- `benchmarks/scheduler_dispatch/` — in-memory `io_context` scheduler dispatch
  throughput benchmarks (`post` and `defer` modes).
- `benchmarks/udp_echo/` — loopback UDP datagram echo servers for bnio and
  standalone Asio plus one shared client.
- `benchmarks/ssl/` — loopback TLS/SSL full-duplex, echo, and streaming servers
  for bnio and standalone Asio plus one shared client and in-memory test certs.

## Docs (`docs/`)

- `abi-compatibility.md` — ABI policy, dependency baseline, and release
  verification report.
- `release-packages.md` — release package installation and checksum
  verification.
- `maintaince.md` — naming, base-layer rules, layering boundaries, size
  guidelines, testing, documentation, and commit-sync workflow.
- `roadmap.md` — next milestone (QUIC).
- `design/architecture.md` — architecture overview and layer index.
- `design/architecture/layers.md` — layer overview and ownership model.
- `design/architecture/base-layer.md` — Layer 1 documentation.
- `design/architecture/async-io-layer.md` — Layer 2 documentation.
- `design/architecture/io-context-layer.md` — Layer 3 documentation.
- `design/architecture/header-namespace-map.md` — header dependency graph and
  namespace map.
- `design/architecture/io-context-read-all-eager.md` — read-all semantics and
  the eager-optional (immediate-I/O) design for `io_context`.
- `design/architecture/local-socket-split.md` — local (AF_UNIX) type-family
  design and implementation record.
- `design/architecture/worker-scheduling.md` — suspend list, directed wakeup,
  and local-queue scheduling.
- `design/lifecycle.md` — lifetime and ownership rules.
- `design/io_uring-setup.md` — io_uring setup flags and optimization.
- `design/timer.md` — timer subsystem design.
- `usage.md` → redirects to `usage/index.md`.
- `usage/index.md` — usage guide index, learning path, and header map:
  - `usage/01-getting-started.md` — Chapter 1: `io_context`, lazy senders,
    receivers, status-in-value, operation lifetimes, and minimal walkthrough.
  - `usage/02-scheduling-and-cancellation.md` — Chapter 2: schedulers,
    scheduler adapters, cancellation arbitration, options, passive submission,
    and context lifecycle.
  - `usage/03-buffers-and-streams.md` — Chapter 3: buffers, read-all/write-all
    semantics, IP addresses, TCP, AF_UNIX stream sockets, and descriptor
    closing.
  - `usage/04-datagrams-dns-and-files.md` — Chapter 4: UDP, local datagrams,
    DNS, `steady_timer`, `async_poll`, and streaming/positioned file I/O.
  - `usage/05-tls-and-ssl.md` — Chapter 5: OpenSSL TLS configuration,
    transports, error semantics, callbacks, and paused/resumed handshakes.
  - `usage/06-generic-code-coroutines-and-native.md` — Chapter 6: operation
    summary, CPOs and concepts, C++20 coroutine awaiters, and Layer 2 native
    adapters.
- `examples.md` — runnable example walkthrough.
- `build.md` — build, install, consumption, packaging (DEB/RPM), and coverage.
- `benchmark/index.md` — benchmark overview and entry point.
- `benchmark/io_uring.md` — io_uring (Linux) benchmark report.
- `benchmark/kqueue.md` — kqueue (macOS/BSD) benchmark report.
- `benchmark/charts/` — benchmark charts (io_uring/ and kqueue/ subdirectories).

## Build and Scripts

- `CMakeLists.txt` — top-level CMake project.
- `cmake/bexec.cmake` — resolves `bexec` from an installed CMake package, a
  local source tree, or FetchContent.
- `cmake/bnioConfig.cmake.in` — installed CMake package configuration.
- `cmake/bnio.pc.in` — relocatable pkg-config metadata template.
- `cmake/cpack.cmake` — component-based CPack DEB/RPM packaging rules.
- `cmake/googletest.cmake` — test-only GoogleTest dependency resolution.
- `tests/packaging/` — source, installed-CMake, and pkg-config consumers.
- `scripts/` — project helper commands (`format.sh`, `check-format.sh`,
  `check-doc.sh`, `doc_coverage_report.sh`, `test.sh`, `benchmark.sh`,
  `timer_benchmark.sh`, `coverage_summary.py`, `ctest_annotations.py`).
- `scripts/test_examples.sh` — smoke tests for built examples, including
  the scheduler adapter.
