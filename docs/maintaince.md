# Maintenance Notes

## Naming

- Public types, methods, and free functions use `snake_case`.
- Class member variables use Google Style trailing underscores, such as `ring_`
  and `sqe_`.
- Wrapper method names should align with the `liburing` C API and usually drop
  the `io_uring_` prefix, such as `io_uring_submit` to `ring::submit()`.

## liburing Baseline

- The project depends on `liburing >= 2.1` with compatibility workarounds for
  older headers where feasible.
- Avoid adding wrappers for newer or niche helpers unless the version baseline is
  intentionally raised.

## Base Layer Rules

- `bnio::base` is a thin C API to C++ object mapping.
- On Linux, public wrapper headers declare API; method implementations live under
  `src/base/linux/` and are compiled into `bnio`.
- On BSD, wrapper headers live in `include/bnio/base/bsd/` and implementations
  in `src/base/bsd/`.
- Keep system call return semantics: successful values are non-negative and
  failures are negative `errno` values.
- **I1 — no stranded operations.** Every operation handed to a context
  (`post()` / `publish_io()`) eventually reaches a terminal receiver call
  (`set_value` with an error, or `set_stopped`), regardless of ring/wake-channel
  errors or which thread shuts down. Terminal delivery is performed by a
  worker's `run()` / `finish()` path, by `stop()`'s no-worker fallback, by the
  last worker leaving `run()` after it completes the stop transition, or by
  `join()` (which drives the transition itself). A Phase-1 `request_stop()`
  alone only requests the stop and does not deliver anything. Fatal run-loop
  errors route through the finish drain (drain → abort → deliver), and
  `queue_exit()` completes any pending stop transition and delivers aborted
  completions instead of discarding them.
- **I3 — no unbounded block without a wake source.** The run loop never enters
  an unbounded `io_uring_enter` without a submitted eventfd poll or inflight
  operations that will wake it during graceful stop. Under SQPOLL, keep the
  final shared wake readable until destruction because registration can lag
  submission. A full SQ delays re-arming until the next pass. After a
  wake poll has been prepared, retry only the original SQ and route a
  persistent submit failure through the finish drain.
- Base-layer zero-logic transparency audits continue to pass: `bnio::base`
  remains a pure liburing/kqueue wrapper with no scheduling or error policy —
  the run-loop guarantees above are implemented entirely in the async_io layer.
- Do not throw exceptions from base wrapper calls.
- Do not add executors, coroutines, schedulers, or higher-level async models to
  the base layer.
- The base layer does not own file descriptor, buffer, address, path, or message
  lifetimes unless a type explicitly documents ownership.

## Adding Wrappers

- Prefer direct wrappers around stable system call APIs.
- Keep ownership explicit: `ring`, `probe`, and `kqueue` own resources, while
  SQE, CQE, and `event` wrappers are non-owning views.
- Match existing method shape before introducing a new abstraction.
- On Linux, add declarations to `include/bnio/base/linux/` and definitions to
  `src/base/linux/`.
- On BSD, add declarations to `include/bnio/base/bsd/` and definitions to
  `src/base/bsd/`.
- Keep `bnio` buildable as both a static and shared library with
  `BUILD_SHARED_LIBS`.

## Doxygen

- Every public method in a wrapper header should have a Doxygen comment.
- Each wrapper method should include an `@see` reference to the corresponding C
  API or C structure.
- Run `scripts/check-doc.sh` before submitting documentation changes.

## Hot-path error code handling

- Do not default-construct `std::error_code` on async-I/O completion hot paths
  (`std::error_code{}`, `std::error_code()`, or a default-initialized member
  or local variable). libstdc++'s default constructor calls
  `system_category()`, which is visible under profiling. Reuse a shared empty
  error code (`bnio::detail::empty_error_code`) for success completions and
  initialize operation-state members and hot-path locals from it; it is
  initialized once with the same category as the default constructor, so no
  per-completion category lookup is needed.
- Construct real error codes only when an error is being reported, for example
  `std::error_code(-errno, std::generic_category())` or
  `std::make_error_code(std::errc::...)`.

## Tests

- Write runtime tests as focused GoogleTest `TEST` cases and register them with
  the shared `bnio_add_gtest` CMake helper.
- Use `GTEST_SKIP()` when a supported backend is unavailable on the host.
  Use the shared `context_available()` helper for tests requiring a worker.
  `io_context::is_open()` precedes native worker startup. On Linux the
  helper probes a small ring once per process and recognizes only
  `-ENOSYS`, `-EPERM` and `-EACCES` as unavailable. Other errors fail
  the test. Tests of already queued validation results can exercise the
  no-worker `stop()` drain on hosts where rings are unavailable.
- Exercise production defaults in behavioral regression tests. Do not clear
  setup flags or weaken concurrency merely to make a test pass; a test that
  intentionally targets a non-default mode must name and assert that mode.
- Run allocation tests with optimization enabled as well as in debug builds.
  Calibrate the counter with a direct call to the replaced allocation function.
  The compiler can elide a matching new-expression and delete-expression
  even if the replacement updates a counter. Check the calibration before
  interpreting a zero count.
- Keep base-layer Linux tests under `tests/basic/base/` and
  `tests/integration/base/`.
- Keep base-layer BSD tests under `tests/basic/base_bsd/`,
  `tests/integration/base_bsd/`, and `tests/stress/base_bsd/`.
- Ensure each public base header can be included independently.
- Cover runtime `ring + nop` behavior where the host supports `io_uring`.
- Treat expected unavailable-host errors such as `-ENOSYS`, `-EPERM`, and
  `-EACCES` as covered error paths.
- Add compile coverage for new `prep_*` wrappers without submitting those SQEs
  to the kernel.
