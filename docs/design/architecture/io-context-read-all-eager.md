# Read and write operations

## Shared control flow

`async_read_some` and `async_write_some` issue a single request.
`async_read` and `async_write` drive these steps sequentially via
`transfer_operation` in the
[shared operation](../../../include/bnio/detail/posix/io_context/transfer_all.h),
which owns the state and active child in `manual_lifetime` storage
(`transfer_loop()` remains available for unit tests and sender composition). The caller owns the buffer and descriptor.
The buffer type selects the direction. The handle and factory select the
request, including socket flags or the starting file offset.

Each step requests the remaining bytes. A full step finishes the transfer.
A positive short step advances the buffer and, for positioned files, the
offset. Only that case starts another step, so `transferred == 0` identifies
the first step. Only the first step can use the optional eager probe.
An empty transfer succeeds with zero bytes unless the token already requested
stop. A zero-byte read ends at EOF. A zero-byte write with bytes remaining
reports `broken_pipe`. An error returns the count transferred so far.

`finish_step` rejects a count larger than the remaining window with
`protocol_error`. Otherwise it adds the count even when that step reports an
error, then passes the status and total to `transfer_traits<Handle, Writing>`.
The default returns the status unchanged. Only the [local stream write
specialization](../../../include/bnio/detail/posix/io_context/native_io.h)
maps `not_connected` or `connection_reset` to `broken_pipe` when the total
is positive. Single requests never apply this whole-transfer policy.

The same socket flags apply to every step. A stream read-all requires
each successful step to consume the bytes it stores. Peeking can read the
same prefix twice and discarding can report bytes the buffer never received.
Use a single receive for `MSG_PEEK`. `MSG_TRUNC` is also outside the
stream read-all contract. Datagram receives never enter this loop.

## Admission and delivery

The [shared sender](../../../include/bnio/detail/posix/io_context/native_io_sender.h)
checks the stop token and context before a native call. A stopped request
skips the call. An immediate result or cancellation uses the CPU queue.
Otherwise the request enters the I/O queue. Phase 2 can reject publication,
in which case the starting thread delivers the result. A successfully
published operation may already have been destroyed by the receiver.
See [stop-channel arbitration](../lifecycle.md#stop-channel-arbitration).

`enable_immediate_io` is immutable and defaults to `false` on Linux
`io_uring` and `true` on BSD `kqueue`. It applies to all scheduler kinds.
`defer` selects the shared queue even on a worker. It does not disable an
optional probe.

## Platform requests

| Request | With a probe | When the optional probe is skipped |
| --- | --- | --- |
| Linux socket transfer | One nonblocking call | Submit an SQE |
| Linux file transfer | Try NOWAIT and fall back on unsupported operations or would-block | Submit an SQE |
| Linux connect, accept or poll | Submit an SQE | Submit an SQE |
| BSD socket transfer or accept | One nonblocking attempt, then wait if needed | Wait for readiness before the first attempt |
| BSD connect | Issue connect, check SO_ERROR after readiness if needed | Same |
| BSD file transfer | Validate and issue the first call, wait only on a nonregular stream that would block | Same |
| BSD poll | Register the requested filters | Same |

On Linux, `EOPNOTSUPP` on a file probe makes the current worker skip up
to 31 further optional probes for that descriptor number and direction.
Each skipped probe takes the ordinary SQE path. A different descriptor or
direction on the next probe clears the hint, as does queue initialization.
A reused descriptor can therefore miss an optimization, but gets its own
kernel request. The worker stores no file handle, data or result. Outside
a worker there is no hint. Transient errors such as `EAGAIN` never arm it.
The request calls `try_skip_nowait_probe()` only after offset validation
and the eager check. Only `record_nowait_unsupported()` starts a new skip
budget. Both helpers use the worker currently running on this thread.

The shared sender inherits [`io_uring_request_operation`](../../../include/bnio/async_io/linux/io_uring_operations/request_operation.h)
or [`kqueue_request_operation`](../../../include/bnio/async_io/bsd/kqueue_operations/request_operation.h)
through the `native_request_operation` alias. Its `try_complete` call asks
the selected base whether the request already has a terminal result.
Both validate explicit file offsets before any transfer, even when the
optional probe is disabled. Only a streaming request can use the Linux
current-position sentinel. A BSD regular-file call can block in `start()`.

The table describes the scheduler path. The Linux
[raw request adapter](async-io-layer.md#raw-linux-socket-and-file-operations)
always calls `try_complete(false)` for a live operation. Even a ready
socket waits for the worker and a file request consumes no NOWAIT skip.
