# bnio ABI Compatibility

## Scope

This policy covers the Linux x86_64 shared-library packages built by the release
workflow: glibc systems, io_uring backend, `BUILD_SHARED_LIBS=ON`, and hidden
symbol visibility. macOS/BSD kqueue builds and musl builds are source-build
targets and are outside the packaged ABI baseline described here.

## Policy

**Same-version builds are ABI compatible by default.** Two artifacts built from
the same bnio source version are ABI compatible when their dependencies
meet the following requirements.

- Compile each translation unit with the same header-only bexec version.
- Match the OpenSSL ABI. `libssl.so.3` and `libssl.so.4` use different
  symbol versions.
- Use a liburing runtime exporting the symbol versions required by the
  particular build.
- Check the C++ runtime and glibc versions required by the artifact with
  `readelf --version-info`.

ABI compatibility is therefore primarily a property of the dependency set, not
of the bnio version number alone. The dependency floors in this document were
verified across the tested distribution matrix: builds made on the Debian 12
and Ubuntu 24.04 baselines installed, linked, and ran consumers on the
supported targets listed below without rebuilding on the target.

**Different bnio versions are not ABI compatible by default.** Before `1.0.0`,
any version change may alter exported symbols, class layouts, and inline or
template behavior. Rebuild and re-verify every dependent library and
application when changing the bnio version. The SONAME is `libbnio.so.0`; it
does not encode the minor or patch version, so two bnio versions cannot be
installed side by side. An unchanged SONAME is **not** an ABI promise.

**From `1.0.0` onward, SemVer applies.** Incompatible ABI changes require a
major-version bump and a SONAME major-version bump.

### Relationship to CMake `SameMajorVersion`

`bnioConfigVersion.cmake` is generated with `COMPATIBILITY SameMajorVersion`.
In the `0.x` series every release has major version `0`, so a request such as
`find_package(bnio <version>)` is accepted by any later `0.y` package. That
acceptance only means the CMake package and its target definitions were found;
it is not an ABI promise and does not inspect exported symbols, layouts, or
compiler-generated code.

Consumers that need a specific build should request an exact version
(`find_package(bnio <version> EXACT)`) or build bnio and its dependencies from
source. CMake configure-time acceptance must not be read as permission to swap
versions in a deployed binary.

## ABI unit: bnio + bexec + binary dependencies

bnio does not have a self-contained ABI. Its public headers expose types from
the header-only **bexec** library directly in the public API:

- execution concepts — `bexec::scheduler`, `bexec::sender` — constrain the
  public customization-point interfaces;
- receiver CPOs — `bexec::set_value`, `bexec::set_stopped`, `bexec::get_env`,
  `bexec::get_stop_token` — appear in the signatures of the async operation
  states that consumers instantiate;
- consumers drive every bnio operation through `bexec::connect` / `bexec::start`.

Because bexec is header-only, all of its code is compiled into the consumer's
translation units. The ABI unit is therefore:

> **bnio version + exact bexec version + binary dependency ABI set**

The native request bases and concrete request types are defined in headers.
The platform namespace and request type are part of a connected operation's
C++ type. Moving them into `async_io::linux_native` and
`async_io::bsd_native` changes those template names even when the shared
library exports and context layouts are unchanged. Rebuild all translation
units that exchange senders or operation states. Private include paths have
no compatibility guarantee.

The Linux accept, connect and single-buffer operation templates embed a request
through `io_uring_raw_request_operation`. Their base classes and member
offsets can change even when their constructor signatures stay the same.
Recompile code that stores or passes these states across library boundaries.
The cancellation helpers live in the worker's implementation file and
add no members to the exported context.

The TLS class template is defined in `bnio::ssl`. The 0.6.x spelling
`bnio::ssl::tcp::stream` imports `bnio::ssl::stream` with a using-declaration,
so both spellings denote the same type in current headers. The defining
namespace affects mangled names in consumer code. Rebuild libraries and
applications that exchange TLS streams or their operation states together,
even if the exported symbols of `libbnio.so` are unchanged.

The inline storage in `bnio/common/manual_storage.h` uses only the C++
standard library. It contributes no exported functions. TLS child operation
types still depend on the public bexec sender and receiver interfaces.
Keep their template instantiations consistent across translation units
and rebuild consumers when changing the implementation of these types.

Pin the exact bexec version used to build bnio; any bexec change — including a
patch release — is an ABI change and requires rebuilding and re-verifying bnio
and its consumers. The build system pins the version used by the release
(`cmake/bexec.cmake`), enforces a lower bound for consumers, and does not enforce
an upper bound; consumers must pin it themselves.

The bnio development packages declare a `bexec` dependency. Install the
matching bexec development package before installing them. For a source
build, a local checkout or a CMake installation also works.

## Dependency requirements

| Dependency | Requirement | Notes |
|---|---|---|
| bexec | Exact version pinned by `cmake/bexec.cmake`; any change is an ABI change | Header-only; compiled into every consumer |
| OpenSSL | Release packages use the OpenSSL 3 ABI: `libssl.so.3`, `OPENSSL_3.0.0` symbols | OpenSSL 4 (`libssl.so.4`) is a separate ABI unit. Build against the oldest OpenSSL ABI you intend to support. Fedora 45 provides OpenSSL 3 compatibility libraries as `openssl3-libs`. |
| liburing | 2.1 or newer for source builds. Inspect `LIBURING_*` requirements for prebuilt packages. | Builds with 2.1–2.3 enable rings through `io_uring_register`. Builds with 2.4 or newer link `io_uring_enable_rings` and require the corresponding export at runtime. Synchronous cancellation uses a liburing helper from 2.3 onward. |
| glibc / libstdc++ | Check the artifact with `readelf --version-info` | The Ubuntu 24.04 GCC 13.3 build requires `GLIBC_2.34` and `GLIBCXX_3.4.30`. Newer compilers may require newer runtimes. |
| Compiler (consumer) | C++20; GCC 12 or newer recommended | GCC 11.5 (the default on EL9, Amazon Linux 2023, and Ubuntu 22.04) cannot compile the pinned bexec headers; use gcc-toolset. openSUSE Leap 15.6's default GCC 7.5 is too old and needs gcc13. Clang 18 and newer build the library and examples. |
| libc | glibc only | Alpine/musl is not covered by the DEB/RPM artifacts; build from source with the musl toolchain. |

## Inspecting a build

The ABI unit is the built artifact, not a fixed symbol count or BuildID. For a
given `libbnio.so`:

```sh
readelf -d libbnio.so | grep -E 'SONAME|NEEDED'
readelf --version-info libbnio.so | grep -oE '(GLIBC|GLIBCXX|CXXABI|LIBURING|OPENSSL)_[0-9.]+' | sort -Vu
nm -D --defined-only libbnio.so | wc -l
ldd -r libbnio.so
```

Record the SONAME, NEEDED entries, required symbol versions, and exported symbol
count in the release metadata; do not compare against a hard-coded number from
an older report. `ldd -r` must report no missing symbols on a supported target.

Also compare the size and alignment of exported context types when changing
inline helpers. Linux file requests compiled in a consumer consult the
library's current worker pointer. The NOWAIT hint lives in the private
fields of that `io_uring_context`. Moving it to a header-defined thread-local
variable could change the class layout and give a hidden-visibility shared
library and its consumer separate copies. Exercise the nested-worker probe
test against the shared build as well as the static build.

## Release artifacts and package verification

The release workflow produces two components per package format:

| Format | Runtime package | Development package | File-name pattern |
|---|---|---|---|
| DEB | `libbnio0` | `libbnio-dev` | `bnio-<version>-Linux-{runtime,development}.deb` |
| RPM | `bnio` | `bnio-devel` | `bnio-<version>-Linux-{runtime,development}.rpm` |

The workflow publishes unsigned packages with `SHA256SUMS.deb` and
`SHA256SUMS.rpm`. A system may reject an unsigned RPM even when its binary
dependencies match. See [release packages](release-packages.md) for checksum
verification and Fedora 45's signature policy.

The release workflow also checks that the pushed tag matches `BNIO_VERSION`
before building, so package versions cannot silently diverge from the tag.

## Verification scope and limits

The dependency baseline was verified with Release builds made on the Debian 12
and Ubuntu 24.04 baselines (OpenSSL 3.0, liburing 2.3/2.5) and installed across
a glibc-only matrix: Ubuntu 24.04 and 26.04, Debian 13, Fedora 43/44/45, Rocky
Linux 10, and openSUSE Leap 16.1. The Debian 12 baseline covered the Debian/
Ubuntu targets; the Ubuntu 24.04 baseline covered the RPM targets. The packages
installed, linked against the distribution's native toolchain, and ran timer
and TCP loopback consumers on every supported target.

Known limits, all dependency-driven rather than bnio-version-specific:

- Debian 12 (stock liburing 2.3), openSUSE Leap 15.6 and Ubuntu 22.04
  (liburing 2.1) lack the `io_uring_enable_rings` export. A prebuilt
  package requiring `LIBURING_2.4` needs a compatible runtime or a rebuild.
  For a source build check `pkg-config --modversion liburing`. Ubuntu
  22.04's `liburing-dev` 2.1-2build1 reports 2.0 there, so CMake rejects it.
  Use a liburing installation advertising 2.1 or later.
- On EL9 and Amazon Linux 2023, verify the libstdc++ symbol versions as
  well as glibc before using a package. The default GCC 11.5 cannot
  compile the pinned bexec headers. Use gcc-toolset-14 or newer for
  consumers. openSUSE Leap 15.6 also needs gcc13.
- Alpine/musl is not covered by the glibc-linked packages.

Earlier version-specific reports remain available in git history. This document
is the current policy and deliberately does not pin itself to a bnio release
version; the version being released is identified by the tag, `BNIO_VERSION`,
and the packaged artifact itself.

## Recommendation: build from source

The most reliable way to consume bnio at this stage is to compile it together
with the pinned bexec version in your own build — via CMake `FetchContent` /
`add_subdirectory`, or a source install of both — using the same dependency ABI
set described above. Prebuilt DEB/RPM artifacts are provided for the tested
glibc targets and carry no cross-version ABI guarantee before `1.0.0`. Whenever
bnio or bexec changes, rebuild all dependent code.
