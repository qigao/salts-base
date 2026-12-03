# SaltsBase

[![Native and Android CI](https://github.com/qigao/salts-base/actions/workflows/native-ci.yml/badge.svg)](https://github.com/qigao/salts-base/actions/workflows/native-ci.yml)
[![C11](https://img.shields.io/badge/C-11-A8B9CC?logo=c&logoColor=white)](slate.json)
[![C++17](https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white)](slate.json)
[![License: Apache 2.0](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

A modular C11 foundation for cross-platform applications, with C++17 integration.
Strings, concurrency, native I/O, parsers and Unicode ship in the SaltsBase SDK.

[Features](#features) · [Modules](#modules) · [Quick start](#quick-start) ·
[Usage](#usage) · [Testing](#testing) · [Documentation](#documentation)

## Features

- **Core utilities** — owned `tstr` strings, borrowed `vstr` views, typed formatting,
  logging, buffers, memory pools, filesystem operations and process spawning.
- **Concurrency** — C11 atomics and threads, synchronization extensions, bounded
  queues, thread pools, coroutines and a bounded sharded executor.
- **Native I/O** — completion backends, a standalone readiness reactor, asynchronous
  file and process adapters, IPC and shell integration.
- **Parsers** — JSON, XML, YAML, TOML, INI, dotenv, CSV, TOON, Markdown, URI,
  selectors, date/time and binary protocols, plus format-neutral serialization APIs.
- **Unicode 17.0.0** — strict UTF-8 decoding, character properties, normalization,
  case folding, text segmentation and bidirectional processing.
- **Portable SIMD** — 128-bit vector operations through `simd.h`, with bounded
  scanning shared by Core strings and selected parser paths.
- **Device and media support** — serial ports, audio/video/screen capture and playback.

## Modules

Slate module manifests declare each target and its link dependencies.

| Module | Slate target | Public entry point |
| --- | --- | --- |
| Core | `salts` | [`salts.h`](core/include/salts.h), `<core/...>`, `<atomic/...>`, `<threads/...>`, [`<coro/...>`](core/include/coro/coro.h) |
| Native I/O | `native_io` | [`native_io.h`](native-io/include/native_io.h), `readiness.h`, `fs_file.h` |
| Parsers | `json_parser`, `ini_parser`, `xml_parser`, [and more](parser/) | `json_parser.h`, `ini_parser.h`, `xml_parser/xml_parser.h` |
| Serialization | `cserde` | [`cserde/cserde.h`](cserde/include/cserde/cserde.h) |
| Unicode | `unicode` | [`unicode.h`](unicode/include/unicode.h) |
| ASN.1 BER/DER and MIB/OID tooling | `asn1` | [asn1.h](parser/asn1/include/asn1.h), `asn1_value.h`, [mib_compiler.h](parser/asn1/include/mib_compiler.h) |
| SIMD | `simd` | [`simd.h`](simd/include/simd.h) |
| Serial ports | `serial` | [`serial.h`](serial/include/serial.h) |
| Media | `media` | [`capture.h`](media/include/capture.h), `playback.h` |
| Scheduling | `cron` | [`cron.h`](cron/include/cron.h) |
| Tests and benchmarks | `tinytest` | [`tinytest.h`](tinytest/include/tinytest.h), `tinytest.hpp` |

Core, Unicode and Media build as shared libraries. NativeIO and Serial build
as static libraries. `<salts.h>` is the Core umbrella. Other modules expose
their own headers.

## Quick start

Build from the repository root with [Slate 0.1.24](https://github.com/qigao/slates-build/releases/tag/v0.1.24),
Ninja, Git, Python 3.12+, curl, pkgconf and the compiler for the target
platform. Slate exports SDK metadata from each library's `install` record.
For Linux Media system dependencies, see the package installation
step in the [CI workflow](.github/workflows/native-ci.yml).

Copy [`.env.example`](.env.example) to `.env` and fill in the paths for your
platform. Slate reads `.env` from the project root and gives process
environment values precedence. Set the matching SDK root to the receipt
from [dependency restoration](#upstream-dependency-versions). Keep
`vcpkg/info` alongside the triplet directory.

Set `SALTS_BUILD_RE2C_ROOT` and `SALTS_BUILD_LEMON_ROOT` to the roots from
restoring the [locked host tools](slates/dependencies). The restore command
for each package is in the [CI workflow](.github/workflows/native-ci.yml).
Set `SALTS_UNICODE_DATA_DIR` to the [Unicode 17.0.0 cache](unicode/data/README.md)
and run `slate exec unicode-sync` to prepare data for the conformance tests.
Install the pinned [Markdown oracle requirements](parser/markdown/tests/oracle-requirements.txt)
into the Python environment used by Slate (`python` on Windows and `python3`
elsewhere).

### Upstream dependency versions

Set `VCPKG_CACHE_VERSION` without a `v` prefix and point
`VCPKG_CACHE_REPOSITORY_ROOT` to the matching vcpkg-cache tag checkout.
Set `VCPKG_TARGET_TRIPLET` to the selected compiler and platform's descriptor name
under `slates/dependencies/`, without `.lock.json`. Slate reads these values from
`.env` or the process environment. Set `GH_TOKEN` or `GITHUB_TOKEN` in the
calling environment for the release resolver.

```sh
slate exec vcpkg-sync
```

Slate checks the checkout tag and tracked changes, then invokes the shared
restore CLI to resolve the published SHA-256 and install the locked SDK.
An existing installation is reused when its receipt matches the resolved lock.
Use the `root` from `build/dependencies/<triplet>-<version>/receipt.json` for
the SDK environment variable selected by the build platform.

### Build on Windows x64

LLVM-MinGW is the default Windows x64 compiler. Set `LLVM_MINGW_ROOT` and
`VCPKG_INSTALLED_DIR` for the `qigao-x64-windows-llvm-mingw` triplet.

```sh
slate doctor
slate build --preset release
slate test --preset tests
slate install --preset release --components runtime,dev --prefix out/stage
```

For MSVC, set `SALTS_BUILD_MSVC_VCPKG_INSTALLED_DIR` for the `x64-windows`
triplet and `VSDEVCMD_BAT` to the Visual Studio developer environment script.

```powershell
slate doctor --compiler msvc --preset release-msvc
slate build --compiler msvc --preset release-msvc
slate test --compiler msvc --preset tests-msvc
slate install --compiler msvc --preset release-msvc --components runtime,dev --prefix out/stage-msvc
```

### Build on Linux or macOS

Set `SALTS_BUILD_POSIX_VCPKG_INSTALLED_DIR` for the host triplet and select
the compiler used for that SDK. This example uses Clang.

```sh
slate doctor --compiler clang --preset release
slate build --compiler clang --preset release
slate test --compiler clang --preset tests
slate install --compiler clang --preset release --components runtime,dev --prefix out/stage
```

Use `--preset debug` to build with debug symbols and no optimization.
`--preset debug-tests` runs the debug test suite. Keep the same compiler
selection for each command. For MSVC Debug, run from a Visual Studio
developer shell for the target architecture.

### Cross-platform Slate profiles

Select a platform with `--platform` and its compiler with `--compiler`.
See the [platform definitions](slates/Platforms.json) for exact triplets.

| Platform | Compiler | Installed SDK root variable |
| --- | --- | --- |
| `windows-x64` | `llvm-mingw` / `msvc` | `VCPKG_INSTALLED_DIR` / `SALTS_BUILD_MSVC_VCPKG_INSTALLED_DIR` |
| `windows-arm64` | `llvm-mingw` / `msvc` | `SALTS_BUILD_LLVM_MINGW_ARM64_VCPKG_INSTALLED_DIR` / `SALTS_BUILD_MSVC_ARM64_VCPKG_INSTALLED_DIR` |
| `linux-x64`, `linux-arm64` | `gcc` / `clang` | `SALTS_BUILD_POSIX_VCPKG_INSTALLED_DIR` |
| `macos-x64`, `macos-arm64` | `clang` | `SALTS_BUILD_POSIX_VCPKG_INSTALLED_DIR` |
| `android-x64`, `android-arm64` | NDK `clang` | `SALTS_BUILD_ANDROID_VCPKG_INSTALLED_DIR` |

Each root contains the matching vcpkg triplet directory. Linux and macOS
profiles use a native compiler on the indicated architecture. The macOS x64
profile requires an existing `x64-osx` SDK. The checked-in macOS release
descriptor covers ARM64. Linux Media
uses the system PipeWire, SPA, X11 and Xext development libraries. Set
`SALTS_BUILD_PIPEWIRE_INCLUDE_DIR` and `SALTS_BUILD_SPA_INCLUDE_DIR` to the
installed header directories. macOS Media uses
the Xcode SDK's AVFoundation and ScreenCaptureKit frameworks.

For Android, point `ANDROID_NDK_TOOLCHAIN_DIR` to
`toolchains/llvm/prebuilt/<host-tag>` in the NDK. For Windows ARM64 MSVC use
a Visual Studio developer shell that targets ARM64, with the ARM64 C++ tools
installed. The Windows x64 LLVM-MinGW tools can cross-compile Windows ARM64.

```sh
slate build --platform android-arm64 --compiler clang --preset release
slate install --platform android-arm64 --compiler clang --preset release --components runtime,dev --prefix out/stage-android-arm64
```

Cross builds use the configured host-tool roots for re2c and Lemon. Use
`slate build --tests` to compile target tests for a device or runner.

CI builds and installs the complete graph, runs the formal suite on native
runners and checks 16 KiB ELF load alignment for the Android Core, Unicode
and Media shared libraries.
The Linux x64 Clang ThreadSanitizer job tests with `tsan` and stages its
instrumented SDK with `tsan-release`. Its software audio-monitor test requires
PulseAudio and its utilities. The job archives the staged SDK as a workflow
artifact. [Native CI workflow](.github/workflows/native-ci.yml)

## Usage

### Link the installed SDK

Install the `runtime` and `dev` components together. Core's `salts` target
exports `share/slate/salts/pkg.json` and `lib/pkgconfig/salts.pc`. Set
`SALTS_SDK_ROOT` to the installed SDK prefix in the downstream project's
`.env` or process environment and load the package in `slate.json`.

```json
{
  "env": ["SALTS_SDK_ROOT"],
  "libraries": ["${envPath:SALTS_SDK_ROOT}/share/slate/salts/pkg.json"]
}
```

Add `salts` to the consumer's `private.deps` or `public.deps`. Libraries with
an `install` record export `share/slate/<target>/pkg.json`, including Unicode,
Media, Serial, Coroutine, NativeIO, ASN.1, SIMD, URI and TinyTest.
Consumers can also import the `cyaml_json_adapter` and
`json_cserde_adapter` SDK packages. Their static package manifests include
their parser and serialization link dependencies. Rebuild applications that
previously linked the Unicode or Media static archive and deploy the matching
shared libraries with them. Use a matching compiler ABI and build configuration.
Make required shared libraries available on the application's runtime search path.

Applications using Zstandard link it directly.

### Bounded regular expressions

JSONPath, YPath, XPath and other consumers share the `salts_parser_regex`
runtime library. Import `share/slate/salts_parser_regex/pkg.json` from the installed
Base prefix, depend on `salts_parser_regex` and include
`<salts_parser/regex.h>`. Consumers migrating from Core's `<core/re.h>` use
the explicit-length API from this header.

`re_compile_n` copies the pattern and returns an owned, immutable handle.
Matching borrows the text for the duration of the call and reports byte
offsets and lengths. Multiple callers can match the same handle with separate
outputs. The owner calls `re_destroy` after all matching calls return.
Each call uses explicit limits or the defaults. Invalid patterns, exhausted
budgets and a valid search with no match have distinct status codes.

```c
#include <salts_parser/regex.h>

re_status_t find_tag(const char *text, size_t length, re_match_result_t *match) {
    static const char expression[] = "[A-Z]+";
    re_t pattern;
    re_status_t status =
        re_compile_n(expression, sizeof(expression) - 1, NULL, &pattern);
    if (status != RE_STATUS_OK) return status;
    status = re_matchn(pattern, text, length, NULL, match);
    re_destroy(pattern);
    return status;
}
```

### Strings and borrowed views

```c
#include <core/tstr.h>

int main(void) {
    tstr message = tstr_dup("Hello");
    if (!message) return 1;

    if (!tstr_append(&message, VSTR_LIT(", Salts!"))) {
        tstr_free(message);
        return 1;
    }

    const size_t position = vstr_find(tstr_view(message), VSTR_LIT("Salts"));
    tstr_free(message);
    return position == 7u ? 0 : 1;
}
```

`tstr` owns its storage; `vstr` borrows it. Mutation or reallocation can invalidate
existing views. The owner-handle helpers update the string pointer when storage
moves. Include `<core/fmt.h>` for typed formatting and `<core/tlog.h>` for logging.

### Parse an INI document

```c
#include <ini_parser.h>

int main(void) {
    const char config[] = "[server]\nport=8080\n";
    ini_t *ini = ini_parse(config, sizeof(config) - 1u);
    if (!ini) return 1;

    const int port = ini_get_int(ini, "server", "port", 80);
    ini_free(ini);
    return port == 8080 ? 0 : 1;
}
```

The parser reads exactly the supplied byte count. Returned strings belong to the
parsed document and expire when `ini_free()` releases it.

### API boundaries

- Include `<threads/threads.h>` for the C11 `thrd_*`, `mtx_*`, `cnd_*`, `tss_*`
  and `call_once` operations, plus the `sync_*` extensions. Use the matching
  Core thread types and runtime throughout the program.
- Include `<atomic/atomic.h>` for the compiled atomic ABI and C11 helpers.
  C++ clients use `<atomic>` for native C++ atomic objects.
- Use `<file/fs.h>` for Core filesystem operations and `<fs_file.h>` with
  `native_io` for asynchronous file operations. The readiness reactor owns
  its background thread; completion backends use caller-driven submit/observe.
- UUIDs are 16-byte `uuid_t` arrays from `<core/uuid.h>`, with `uuid_*`
  operations and `uuid_parse_text()`. Wall-clock values use `wall_time_t`.

When migrating from the earlier header layout or symbol names, update includes
and rebuild consumers together with their dependencies.

## Downstream SDK rollout

The [Downstream SDK rollout workflow](.github/workflows/sdk-rollout.yml)
reconciles the repositories after a stable SaltsBase SDK is published. It also
runs hourly to pick up downstream releases. This lets each repository qualify
an SDK change in its own PR and keeps the dependency selection reproducible
across CI runs.

```text
SaltsBase → SaltsCNet → CMeta → SaltsUtils → CHttp and TurboDB → TurboRaft
```

CMeta qualifies against SaltsCNet in CI. CHttp and TurboDB can proceed
independently, and TurboRaft starts once both have published matching releases.
The workflow checks the latest stable SDK release manifests for exact version
composition, including the vcpkg-cache selected by SaltsBase. It opens a PR
updating the downstream CI defaults and `.env.example`. The repository's
existing PR CI checks its platforms and tests. Merging and publishing a new
SDK version remain the responsibility of the package maintainer. A failure or
pending release leaves consumers of that SDK waiting.

Run **Downstream SDK rollout** manually for a read-only plan. Leave
`base_version` blank for the newest stable Base release. Select **apply** on
the default branch to open PRs once the App is configured. The run summary
shows matching releases, pending dependencies, and links to existing PRs and
their failing CI. Closing an upgrade PR stops automatic proposals for that
exact set of pins. To revert a merged upgrade, revert its pin commit in the
affected repository and run that repository's CI.

To enable writes, register a private GitHub App and install it on
`salts-cnet`, `cmeta`, `salts-utils`, `chttp`, `turbodb`, and `turboraft`.
Grant repository permissions **Actions: Read**, **Contents: Read and write**,
**Pull requests: Read and write**, and **Workflows: Read and write**.
The workflow permission allows the App to edit version defaults in existing
CI files. Store the App's client ID in the SaltsBase Actions variable
`SDK_ROLLOUT_APP_CLIENT_ID` and its private key in the Actions secret
`SDK_ROLLOUT_APP_PRIVATE_KEY`. Set the variable after the secret to enable
automatic PR creation. Remove the variable to return scheduled runs to
read-only mode.

## Testing

List or select tests by name substring or exact label.

```sh
slate test --preset tests --list
slate test --preset tests --label core
slate test --preset tests --filter test_ini_
```

The benchmark preset registers Core, NativeIO, ASN.1, parser and Unicode benchmarks.
Use `benchmark-msvc` with `--compiler msvc` for MSVC.

```sh
slate test --preset benchmark --label benchmark
```

Use the registered test name with `slate test --filter` and the executable
target with `slate run --target`. For NativeIO, run either command below.

```sh
slate test --preset benchmark --filter native_io_benchmark
slate run --preset benchmark --target benchmark_native_io
```

Benchmark results depend on the compiler, CPU and workload.

## Documentation

- [Public Core umbrella](core/include/salts.h) and [Slate project manifest](slate.json)
- [NativeIO backends, lifetime and progress contracts](native-io/README.md)
- [Unicode API and pinned data](unicode/README.md)
- [ASN.1 BER/DER reader and owned values](parser/asn1/README.md)
- [Portable SIMD API](simd/README.md)
- [Markdown](parser/markdown/README.md), [XML](parser/data/xml_parser/README.md),
  [YAML](parser/data/cyaml/README.md), [TOML](parser/utils/toml/README.md) and [TOON](parser/utils/toon/README.md)
- [Serial ports](serial/README.md), [Cron](cron/README.md) and [TinyTest](tinytest/README.md)
- [Dependency restoration](#upstream-dependency-versions) and [hosted CI](.github/workflows/native-ci.yml)

## License

SaltsBase is licensed under [Apache License 2.0](LICENSE).
Bundled third-party components retain their upstream licenses; dependency
licenses are also installed with the SDK.

## Choosing a C11 mutex

Use `mtx_plain` for ordinary locking and for a predicate shared with a
condition variable. Both `cnd_wait` and `cnd_timedwait` accept a plain mutex.
Check the predicate under that mutex after every wake. For a timed wait,
reuse the same absolute UTC deadline throughout the loop and check the
predicate again under the reacquired mutex before acting on a timeout.

Choose `mtx_timed` when a caller needs `mtx_timedlock` to put a deadline on
acquiring the mutex itself. Add `mtx_recursive` when the same thread needs
to acquire the mutex recursively.

## Windows thread runtime

Core owns the Windows implementation of the C11 mutex, condition and once
operations and their Salts synchronization counterparts. The installed C and
C++ object layouts and the UTC seconds/nanoseconds ABI stay compatible. The
Windows backend resolves `NtWaitForKeyedEvent`, `NtReleaseKeyedEvent` and
`NtWaitForSingleObject` from ntdll once. Initialization reports an
unsupported backend if a required export is absent. A non-alertable wait on the default keyed
event matches one release in the same process. An unexpected status after a
waiter has registered is a broken rendezvous and terminates the process.

The two private keyed-event `NTAPI` declarations take a null event handle, an aligned
key, a false alertable flag and an optional signed 100 ns timeout. The
upstream inventory also includes section, handle, memory and error handling
imports for mcfgthread's runtime. Salts uses the object wait for durable
event notifications with absolute UTC or monotonic remaining time.
Its private x64 and ARM64 accessors read the SDK's TEB fields for OS-owned
TLS slots, including the expansion array beyond the first 64. The slot
owner must keep the index live until every reader has finished.
[Upstream import inventory](https://github.com/lhmouse/mcfgthread/blob/006e1860d90f0a3a4bfa2bbdbe3f275c627c6a8c/mcfgthread/src/ntdll.def.in)
and [upstream architecture accessors](https://github.com/lhmouse/mcfgthread/blob/006e1860d90f0a3a4bfa2bbdbe3f275c627c6a8c/mcfgthread/teb.h).

- A mutex stores ownership and the number of registered sleepers in one
  interlocked word. A contender spins briefly while there are no registered
  sleepers, then parks. Unlock publishes availability and pairs with at most
  one sleeper. An awakened thread competes for the lock. This permits barging
  and gives no FIFO or starvation bound. Shared/exclusive `sync_rwlock_*`
  continues to use the Windows SRW policy, which also has no writer fairness
  guarantee.
- A timed mutex uses the original deadline across retries, registration and
  kernel waits. It needs no blocking admission guard. UTC deadlines and the
  private monotonic duration API retain separate clock semantics. On timeout
  the waiter removes its own registration without waiting for a releaser.
  If release precedes kernel registration, the releaser makes finite wake
  offers while the mutex is free and registered sleepers remain.
  A waiter that has paired with a release claims an available mutex before
  retiring its registration. This lets a second sleeper make progress if
  the first waiter's deadline passes as the kernel wakes it.
- An untimed condition waiter lends one aligned stack record to its condition's FIFO
  before releasing the associated mutex. Signal selects the first registered
  waiter. Broadcast selects the current queue under the same lock. Each
  selection publishes one notification to that waiter. On an untimed wait,
  the thread can yield once to a runnable peer and briefly poll its stack
  record. A parked ARM64 waiter uses its own native SRW lock and condition
  variable. Salts still selects the FIFO waiter, and the private lock keeps
  the stack record live through notification. On x64 a parked waiter pairs
  with the notifier through a keyed event. After a kernel wait crosses a Windows clock tick, the
  same thread tries parking directly on its next untimed wait. A short
  handoff restores polling. A timed waiter shares an event record with the
  queue. Timeout and notification compete for its eligibility. The waiter
  can retire its reference at the original deadline even if the notifier is
  paused. A queue operation or quiescent destroy reclaims expired records.
  A contended queue guard posts a durable wake on release. Returning from
  a wait includes reacquiring the user mutex and restoring its depth.
- Once keeps the four-byte flag. Normal completion publishes the callback's
  writes to all waiters. On `thrd_exit` each active initializer hands execution
  to one registered caller or resets its flag for a later caller. This also
  applies to nested initializers and precedes C11 TSS destructor delivery.
- The x64 and ARM64 private TEB accessors support thread identity and reads
  from an OS-allocated TLS slot. The benchmark compares both operations
  with compiler TLS and compares pointer reads with TLS and FLS. Thread
  identity and writable state use compiler TLS by default. Public TSS
  retains its FLS exit hook and bounded destructor
  passes. After all participating threads and callbacks have finished, an
  explicit DLL unload releases the native hook. Join or otherwise establish
  quiescence before destroying objects or unloading Core. Asynchronous
  termination of a thread inside a wait cannot complete its rendezvous.

The Core tests exercise recursive reacquisition, timed contention,
once publication, signal and broadcast, foreign threads, and repeated DLL
loads. On Windows with LLVM-MinGW, run
`slate test --preset benchmark --filter win_threads_benchmark` to measure
acquisition latency percentiles, throughput, process CPU time, context switches,
failed first attempts, and
the least/most successful worker ratio. The workload uses one, two and eight
workers on at most two logical processors. It pools bounded per-worker latency
samples. The condition benchmark restricts both threads to one and then two
available logical processors. It reports single-exchange latency, the interval
between successive requests under the mutex (one full round trip), and CPU
cycles per trip. A delayed responder exercises the cost of parking. SRW and,
on pthread-enabled toolchains, direct pthread calls use the same critical
section for the immediate-response comparison. To roll back the Windows
implementation, rebuild Core from the preceding revision and replace it after
normal process shutdown.

A separate 350 ms workload records reader and writer acquisition counts and
the longest observed writer wait with seven concurrent readers. The readers
stop independently so the measurement can finish even if the writer makes
no progress during the window.

The design references are [Windows runtime #17](https://github.com/qigao/salts-base/issues/17),
[mcfgthread synchronization](https://github.com/lhmouse/mcfgthread), and
[Microsoft's SRW contract](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks).

## POSIX C11 thread runtime

C11 timed mutex and condition operations take an absolute UTC deadline. The
Salts platform duration API measures elapsed monotonic time. Linux uses
pthread timed mutex and condition operations with the corresponding clock.
C11 mutexes on Android use pthreads directly. The older Bionic platform
duration API uses a nonblocking semaphore-mode eventfd and waits for readiness
with the remaining monotonic budget. Darwin uses pthreads for ordinary C11
mutexes. Its timed and platform mutexes keep ownership in one atomic state
and allocate a Mach semaphore to park contenders. An uncontended acquisition
and release update the atomic state. A timed caller can withdraw its own
registration while a release notification is pending. Each native timed
wait uses the remaining budget from the caller's original clock and deadline.

Conditions paired with native pthread mutexes release and reacquire them
through pthreads. Conditions paired with the Darwin timed/platform mutexes
and the older Bionic platform mutexes enroll each waiter in an open group.
The first signal seals that group. New waiters then join
a new group, while remaining members of the sealed group retain priority.
A signal grants one permit and broadcast grants the current outstanding permits
in both groups. Timeout withdraws eligibility atomically. Each waiting call
keeps its group alive until it returns. At most two groups remain attached
to a condition, and no per-thread queue node is needed.

A recursive mutex records its owner and depth. A condition wait releases
all levels and restores them before returning, including on timeout. A caller
must recheck its predicate after each wake. An expired condition deadline can
return later while another thread owns the mutex.

Linux uses `pthread_once` with the existing four-byte flag. Darwin, Android
and ThreadSanitizer builds use a pthread condition while another thread runs
the initializer. The TSan interceptor publishes its once flag only when
the initializer returns.
If that initializer exits, its cleanup handler makes the flag available again.
POSIX threads use pthread keys for TSS. A detached thread retains its live
worker reference through return or `thrd_exit`. Synchronize outstanding key
users and callbacks before releasing their data, and quiesce users before
destroying synchronization objects.

Run the POSIX Core thread benchmark with
`slate test --preset benchmark --filter posix_threads_benchmark`. The POSIX comparison reports elapsed and
CPU time for mutex acquisition with one and two workers, condition round trips
and timed waits. It measures plain and timed-capable C11 mutexes separately.
The long-initializer benchmark measures the waiting thread's
CPU time separately. Darwin provides a direct pthread baseline for conditions
and untimed mutex acquisition.

## Thread-pool callback identity and admission

`<threads/thread_pool.h>` exposes `threadpool_is_current(pool)` for consumers
that must reject a synchronous wait on their current pool. It returns 1 during
that pool's run/cancel/finalize callback and 0 for other live pools, outside
callbacks or for NULL. It borrows the pool for the call and performs no work
submission or ownership transfer. The existing Core thread-local owner remains
the sole authority across linked DSOs.

The unified Leader/Followers bounded pool (`threadpool_create_leader_followers`)
serializes admission, shutdown, queue occupancy and Disruptor slot publication
under its monitor while releasing the monitor before invoking `run`, `cancel`
or `finalize` callbacks. Successor election precedes callback execution so
independent workers progress concurrently.
