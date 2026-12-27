# Header Dependency Graph

```
bnio/bnio.h  (umbrella)
├── bnio/io_context/config.h
├── bnio/io_context.h
│   ├── bnio/io_context/config.h
│   ├── detail/posix/io_context/class.h
│   ├── bnio/io_context_cpo.h
│   │   └── io_context_cpo/{instances, concepts, operation, datagram, read,
│   │                       write, connection, poll, resolve}.h
│   ├── detail/posix/io_context/native_context.h
│   │   ├── async_io/linux/io_uring_operations/{poll, request_operation}.h
│   │   ├── async_io/linux/io_uring_context_base.h
│   │   │   └── async_io/linux/io_uring_context_base/operation_base.h
│   │   │       └── async_io/detail/task_queue.h
│   │   ├── async_io/bsd/kqueue_operations/{poll, request_operation}.h
│   │   └── async_io/bsd/kqueue_context_base.h
│   │       └── async_io/bsd/kqueue_context_base/operation_base.h
│   │           └── async_io/detail/task_queue.h
│   ├── detail/posix/io_context/{options,
│   │                      timer_types, steady_timer}.h
│   └── detail/posix/io_context/native_io.h
│       ├── detail/posix/io_context/{resolve, timer_wait, stream_file_io,
│       │                            random_access_file_io}.h
│       │   └── detail/posix/io_context/file_factories.h  (via stream/random_access_file_io.h)
│       │       └── detail/{linux,bsd}/io_context_native_io/file_factories.h
│       ├── detail/posix/io_context/transfer_all.h
│       ├── async_io/local/socket_view.h
│       ├── detail/posix/io_context/{native_io_sender, schedule_policy}.h
│       ├── detail/linux/io_context_native_io/factories.h
│       │   └── async_io/linux/io_uring_operations/socket_request.h
│       └── detail/bsd/io_context_native_io/factories.h
│           └── async_io/bsd/kqueue_operations/socket.h
├── bnio/ip.h
├── bnio/buffer.h
│   └── buffer/{basic, dynamic, dynamic_string, dynamic_byte_vector, holders}.h
├── bnio/tcp.h
│   └── tcp/{socket, acceptor, async_operations, layers}.h
│       └── common/layers.h  (via tcp/layers.h)
├── bnio/udp.h
│   └── udp/{socket, resolve, async_operations}.h
├── bnio/local.h
│   └── local/{protocol, socket, acceptor, async_operations}.h
├── bnio/ssl.h (when TLS is enabled)
│   ├── bnio/tcp.h  (0.6.x default transport)
│   ├── ssl/{callback, context, context_view, cpo, handshake_pause}.h
│   │   └── ssl/detail/{callback_slot, owned_callback}.h
│   └── ssl/stream.h
│       ├── ssl/stream_class.h
│       │   ├── common/layers.h
│       │   ├── ip.h  (declares tcp_socket)
│       │   ├── ssl/stream_view.h
│       │   └── ssl/base/{bio_pair, context_base, context_view, errors}.h
│       └── ssl/stream_operations.h
│           └── ssl/detail/async_operations.h
│               ├── ssl/detail/common.h
│               └── ssl/detail/{state_machine, handshake_retry, read_write/step}.h
│                   └── common/manual_storage.h
└── bnio/export.h
```

`bnio/ssl/stream.h` can be used with a custom transport without including
`bnio/tcp.h`. The legacy `ssl/tcp/stream_class.h` and
`ssl/tcp/stream_operations.h` forward to their counterparts under `ssl/`.
The old namespace imports the original template with a using-declaration.

The build selects one of the two native branches shown above.
`bnio/async_io.h` exposes the portable vocabulary. The native aggregates
`bnio/async_io/linux/io_uring_operations.h` and
`bnio/async_io/bsd/kqueue_operations.h` expose the corresponding platform's
requests and operation types. The factories also include `bnio/buffer/basic.h`
to convert Layer 3 buffers into borrowed native arguments.

The Linux native aggregate also supplies the passive operations. These
headers share the request types used by the high-level factories above.

```
bnio/async_io/linux/io_uring_operations.h
├── io_uring_operations/socket.h
│   ├── socket_request.h
│   └── raw_request_operation.h
├── io_uring_operations/file.h
│   └── {stream_file,random_access_file}.h
│       ├── file_request.h
│       └── raw_request_operation.h
└── io_uring_operations/raw_request_operation.h
    ├── io_uring_operations/request_operation.h
    └── bnio/async_io/detail/receiver_operation.h
```

```
bnio/base.h
├── base/config.h
├── base/{descriptor,socket}.h  (POSIX)
├── base/linux/{completion_queue_entry,params,probe,ring,
│               setup_flags,submission_queue_entry}.h  (Linux)
└── base/bsd/{event,event_list_view,kqueue}.h  (BSD)
```

## Namespace Map

```
bnio
├── base                                  Layer 1: system call wrappers
│   ├── set_descriptor_nonblocking        POSIX O_NONBLOCK setup
│   ├── peer_address / local_address      native socket address queries
│   ├── Linux:
│   │   ├── ring                          io_uring RAII owner
│   │   ├── submission_queue_entry        io_uring_sqe* non-owning view
│   │   ├── completion_queue_entry        io_uring_cqe* non-owning view
│   │   ├── params                        io_uring_params value type
│   │   ├── io_uring_setup_*              optional setup flag values
│   │   └── probe                         io_uring_probe RAII owner
│   └── BSD:
│       ├── kqueue                        kqueue fd RAII owner
│       ├── event                         struct kevent wrapper
│       └── event_list_view               non-owning kevent array view
├── async_io                              Layer 2: vocabulary types
│   ├── buffer_view                       non-owning byte range
│   ├── descriptor_view                   non-owning fd (streaming I/O)
│   ├── random_access_file                non-owning fd (positioned I/O)
│   ├── socket_view                       non-owning generic socket
│   ├── stream_socket_view                non-owning SOCK_STREAM socket
│   ├── datagram_socket_view              non-owning SOCK_DGRAM socket
│   ├── ip
│   │   ├── address                       IPv4/IPv6 address
│   │   ├── native_family                 IP version to POSIX address family
│   │   ├── endpoint                      address + port
│   │   ├── tcp                           TCP protocol tag
│   │   └── udp                           UDP protocol tag
│   ├── local
│   │   ├── endpoint                      AF_UNIX endpoint (fixed path buffer)
│   │   ├── endpoint_kind                 unspecified / path_name / abstract
│   │   ├── stream_protocol               AF_UNIX SOCK_STREAM tag
│   │   ├── datagram_protocol             AF_UNIX SOCK_DGRAM tag
│   │   ├── stream_socket_view            non-owning local stream socket
│   │   └── datagram_socket_view          non-owning local datagram socket
│   ├── dns_query                         DNS query description
│   ├── dns_result_view                   DNS result storage view
│   ├── detail                            shared backend implementation
│   │   ├── task_queue_state              shared queues, drains, stop and timer hooks
│   │   └── execute_tasks                 execute one detached CPU batch
│   ├── linux_native                      Linux-specific event loop
│   │   ├── socket_address                Linux-native sockaddr storage
│   │   ├── io_uring_context              platform event-loop owner (non-movable)
│   │   │   ├── try_skip_nowait_probe     consume a matching worker-local skip
│   │   │   └── record_nowait_unsupported remember EOPNOTSUPP for one fd and direction
│   │   ├── io_uring_context_options      context configuration
│   │   ├── io_uring_operation_base       intrusive operation node
│   │   ├── io_uring_task_queue_state     shared queues, eventfd and stop hooks
│   │   ├── io_uring_request_operation<R> optional probe and SQE preparation
│   │   ├── io_uring_raw_request_operation<R, Rcv, Abort> passive raw CQE adapter
│   │   ├── io_uring_file_request         offset and NOWAIT policy
│   │   ├── io_uring_*_request            socket, file and poll requests
│   │   └── io_uring_*_operation          concrete I/O operations
│   └── bsd_native                        BSD-specific event loop
│       ├── socket_address                BSD-native sockaddr storage
│       ├── kqueue_context                platform event-loop owner (non-movable)
│       ├── kqueue_context_options        context configuration
│       ├── kqueue_operation_base         intrusive CPU operation node
│       ├── kqueue_io_operation_base      readiness operation node
│       ├── kqueue_request_operation<R>   initial call, registration and retry
│       ├── kqueue_*_request              socket, file and poll requests
│       └── kqueue_task_queue_state       shared queues, pipe open result and stop hooks
├── io_context                            Layer 3: high-level async context
│   ├── operation_base                    intrusive shared-I/O node
│   ├── basic_scheduler<Kind>             dispatch/post/defer scheduler handles
│   ├── schedule_sender<Kind>             scheduler sender types
│   └── join_sender                       shutdown-barrier sender returned by join()
├── detail                                Layer 3 internals
│   ├── empty_error_code                  shared empty std::error_code sentinel
│   ├── set_status_value                  by-value status completion helper
│   ├── stop_requested                    shared receiver stop-token query
│   ├── schedule_kind / schedule_policy   dispatch/post/defer queue-routing policy
│   ├── manual_lifetime<T>                one immovable child in inline storage
│   ├── manual_variant<Ts...>             shared space for mutually exclusive children
│   ├── open_socket / assign_socket / close_socket   private POSIX ownership helpers
│   ├── native_request_operation<R>       selected Layer 2 request base
│   ├── native_task_queue_state           selected native worker group's queue state
│   ├── map_native_open_error             queue_init failure to run() error code
│   ├── timer_state_data                  timer heap/list + passive timeout state
│   ├── transfer_state                    whole-buffer progress and request factory
│   └── transfer_traits                   per-handle, per-direction error policy
├── ip
│   ├── address (= async_io::ip::address)
│   ├── endpoint (= async_io::ip::endpoint)
│   ├── tcp                               protocol tag + socket type aliases
│   └── udp                               protocol tag + UDP socket alias
├── tcp
│   ├── socket                            RAII TCP stream socket owner
│   └── acceptor                          RAII TCP listening socket owner
├── udp
│   ├── socket                            RAII UDP datagram socket owner
│   └── make_resolve_query                UDP-transport dns_query factory
├── local
│   ├── endpoint (= async_io::local::endpoint)
│   ├── stream_protocol                   AF_UNIX stream tag + owner typedefs
│   ├── datagram_protocol                 AF_UNIX datagram tag + owner typedef
│   ├── stream_socket                     RAII AF_UNIX stream socket owner
│   ├── stream_acceptor                   RAII AF_UNIX listening socket owner
│   └── datagram_socket                   RAII AF_UNIX datagram socket owner
├── tcp_socket / tcp_acceptor             compatibility aliases
├── udp_socket                            compatibility alias
├── get_next_layer / get_lowest_layer     stream layer accessors
├── ssl
│   ├── context                           RAII SSL_CTX + owned callback closure slot
│   ├── context_view                      non-owning view over a native SSL_CTX
│   ├── stream_view                       non-owning view over a native SSL connection
│   ├── client_hello_result               ClientHello callback result enumerator
│   ├── cert_result                       certificate callback result enumerator
│   ├── alert_out                         callback proxy for the handshake alert code
│   ├── sni_out                           callback proxy for SNI context switch and alert
│   ├── cert_out                          callback proxy for per-connection identity
│   ├── handshake_pause_reason            stable pause classification enum
│   ├── handshake_pause_category          error category for handshake pauses
│   ├── make_handshake_pause_error        pause-code factory
│   ├── is_handshake_pause                pause-code predicate
│   ├── handshake_pause_reason_of         pause-code classifier
│   ├── stream<NextLayer>                 RAII SSL + BIO + transport owner
│   ├── tcp::stream                       compatibility name for ssl::stream
│   ├── detail
│   │   ├── callback_slot                 inline closure ownership for ssl::context
│   │   ├── bound_invoker                 stored callable plus bound arguments
│   │   ├── alpn_closure                  owned ALPN closure + trampoline
│   │   ├── servername_closure            owned SNI closure + trampoline
│   │   ├── client_hello_closure          owned ClientHello closure + trampoline
│   │   └── cert_closure                  owned certificate closure + trampoline
│   └── base                              OpenSSL-domain base layer
│       ├── context_base                  native SSL_CTX owner base (forwards to context_view)
│       ├── context_view                  non-owning native SSL_CTX view
│       └── bio_pair                      memory BIO pair assembly
├── mutable_buffer                        non-owning mutable byte view
├── const_buffer                          non-owning const byte view
├── dynamic_string_buffer                 dynamic buffer adapter (std::string)
├── dynamic_byte_vector_buffer<A>         dynamic buffer adapter (std::vector<std::byte>)
└── steady_timer                          io_context-bound timer object
```
