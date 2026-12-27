# Layer Overview

```mermaid
graph TB
    subgraph L3["Layer 3 — bnio::io_context"]
        C3_ctx["io_context<br/>(event loop + scheduler factory)"]
        C3_tcp["tcp_socket / tcp_acceptor<br/>(RAII fd owners)"]
        C3_udp["udp::socket<br/>(RAII fd owner)"]
        C3_local["local::stream_socket / stream_acceptor / datagram_socket<br/>(RAII AF_UNIX fd owners)"]
        C3_ssl["ssl::context / ssl::stream<br/>(RAII SSL owners)"]
        C3_buf["mutable_buffer / const_buffer<br/>dynamic_string_buffer<br/>(non-owning views / adapters)"]
    end

    subgraph L2["Layer 2 — bnio::async_io"]
        C2_buf["buffer_view<br/>(non-owning)"]
        C2_desc["descriptor_view<br/>(non-owning)"]
        C2_stream["stream_socket_view<br/>(non-owning)"]
        C2_datagram["datagram_socket_view<br/>(non-owning)"]
        C2_local["local::stream_socket_view / datagram_socket_view<br/>(non-owning AF_UNIX)"]
        C2_ip["address / endpoint<br/>(value types)"]
        C2_native["linux_native::io_uring_*<br/>bsd_native::kqueue_*"]
    end

    subgraph L1["Layer 1 — bnio::base"]
        C1_linux["Linux: ring, submission_queue_entry<br/>completion_queue_entry, probe, params, setup flags"]
        C1_bsd["BSD: kqueue, event, event_list_view"]
        C1_posix["POSIX descriptor flags and socket address queries"]
    end

    subgraph SYS["System"]
        S1["Linux: liburing / io_uring"]
        S2["BSD: kqueue / kevent"]
        S3["POSIX socket API"]
        S4["OpenSSL"]
    end

    L1 --> SYS
    L2 --> L1
    L3 --> L2
    C3_tcp -.->|"view()"| C2_stream
    C3_udp -.->|"view()"| C2_datagram
    C3_local -.->|"view()"| C2_local
    C3_ssl -.->|"next_layer() can be"| C3_tcp
    C3_ssl -.->|"next_layer() can be"| C3_local
    C3_buf -.->|"view()"| C2_buf
```

Layer 1 exposes the native calls and their results. Layer 2 owns the
platform rules for initiation, readiness, retries and submission. Layer 3
converts high-level buffers and views at the factory boundary, then shares
stop checks, queue selection, result delivery and multi-step transfers.
The factory passes a Layer 2 request by value. A Layer 3 operation derives
from `linux_native::io_uring_request_operation<Request>` or
`bsd_native::kqueue_request_operation<Request>` through the platform alias
in `native_context.h`. These public bases let the scheduler use one
[initiation and delivery sequence](io-context-read-all-eager.md) while the
worker retains its own submission or readiness protocol.

On Linux, [raw socket and file operations](async-io-layer.md#raw-linux-socket-and-file-operations)
share validation and SQE preparation with Layer 3. Their adapter passes
the signed CQE result and flags to the receiver. Layer 3 chooses whether
to try immediate I/O and asks the request to convert the result to a
byte count, descriptor or status.

## The Ownership Dimension

Each layer is further characterized by whether its types **own** resources or
are **non-owning references**:

| Layer | Non-owning Views | RAII Owners |
|-------|-----------------|-------------|
| Layer 1 (`base`) | `submission_queue_entry`, `completion_queue_entry`, `event`, `event_list_view` | `ring`, `probe`, `kqueue` |
| Layer 2 (`async_io`) | `buffer_view`, `descriptor_view`, `random_access_file`, `stream_socket_view`, `datagram_socket_view`, `local::stream_socket_view`, `local::datagram_socket_view` | `linux_native::io_uring_context`, `bsd_native::kqueue_context` |
| Layer 3 (`io_context`) | `mutable_buffer`, `const_buffer`, `dynamic_string_buffer`, `dynamic_byte_vector_buffer` | `tcp::socket`, `tcp::acceptor`, `udp::socket`, `local::stream_socket`, `local::stream_acceptor`, `local::datagram_socket`, `ssl::context`, `ssl::stream`, `io_context` |

Layer 2 provides non-owning views and value types. Each native worker of
`io_context` owns a Layer 2 event loop for its platform. Layer 3 socket owners
use private helpers in `src/posix/socket_helpers.h` for descriptor creation,
adoption and cleanup. These helpers call `base::set_descriptor_nonblocking`
to set `O_NONBLOCK` on adopted descriptors. BSD requests and the BSD wake
pipe use the same Layer 1 operation.

`ssl::stream<NextLayer>` owns a stream by value. Each TLS layer exchanges
ciphertext through the immediate stream's read-some and write-some senders.
The transport can be a TCP or local stream socket, a custom byte stream,
or another `ssl::stream`. Handshake from the socket toward the application
and shut down in reverse order. The [stream interface](io-context-layer.md#ssl-use-of-the-same-pattern)
describes the optional flags argument.

`async_io::ip::native_family` converts an IP version to a POSIX address
family. DNS uses `AF_UNSPEC` to allow either version. A socket owner given
an unspecified IP protocol reports `EAFNOSUPPORT` before creating an fd.

## Layer Dependency Graph

```mermaid
graph LR
    L3["io_context"] -->|"uses"| L2["async_io"]
    L2 -->|"uses"| L1["base"]
    L1 -->|"uses"| LIB["liburing / kqueue / POSIX"]
    L3 -->|"uses"| SSL["OpenSSL"]
    L2 -->|"uses"| LIB2["Linux: liburing<br/>(linux_native operations)"]
    L2 --> BSD["BSD: kqueue<br/>(bsd_native operations)"]
```

## Platform Native Backends

The primary implementation is Linux with `io_uring`. The library uses a
**one-thread-one-uring** model: each thread calling `io_context::run()` owns its
own lazily created `io_uring_context` instance. `concurrency_hint` is advisory.
Workers share separate CPU and I/O task queues. The worker that dequeues I/O
owns SQE preparation, submission, and CQ collection for its ring.

The high-level context owns a single native task queue state. Its Layer 2
base holds the queue heads, stop transition and callbacks into the Layer 3
timer heap and shutdown logic. During shutdown Layer 3 can drain CPU and
queued I/O batches through that state without traversing native links.

On both platforms `begin_wait()` links the worker into the suspend list
so a publisher can wake it. `end_wait()` removes it when it resumes.

BSD kqueue base wrappers (`base::kqueue`, `base::event`,
`base::event_list_view`), the passive `kqueue_context`, and high-level
`io_context` integration are implemented. Layer-2 kqueue request objects own
all native nonblocking socket calls and retry them after the corresponding
filter fires. Positioned regular-file requests run in `start()` and post only
their completion. The shared timer heap root becomes the passive blocking
timeout for whichever worker is about to call `kevent()`.

---
