# Native thread runtime verification

## Media extraction and SDK qualification

After Media moved to TurboMedia, [11 profiles failed during Slate doctor](https://github.com/qigao/salts-base/actions/runs/48910710494).
Slate resolves declared external targets even when no remaining target links them.
The unused libyuv provider required pkg-config metadata absent from the cache.
Removing the Media-only providers, manifest dependencies, miniaudio registry and
Linux capture prerequisites restores the Base graph. Android checks the three
remaining project shared libraries for 16 KiB LOAD alignment.

On Windows x64 LLVM-MinGW with Slate 0.1.24 and vcpkg-cache 0.1.9, the tests
graph had 226 targets and all 173 tests passed. The release install exported 27
package manifests without Media dependencies and packaged successfully.

## Slate migration and SDK compatibility

The Slate presets own library builds, tests, benchmarks and SDK staging.
Use `slate test` with the platform's test preset, then stage `runtime,dev`
with `slate install` and compare the SDK on the same toolchain and ABI.
The Windows CI runners need `pkgconf` itself for JPEG metadata. The archive
rules pass response files directly to the archiver. Linux GCC uses GNU
`ar` and macOS uses `llvm-ar` with Apple's compiler.

Slate 0.1.21 generates SDK metadata from library `install` records. The
SaltsBase 0.1.13 release used it to stage and verify all 12 CI SDK profiles.
Windows x64 LLVM-MinGW exported 29 SDK manifests and pkg-config files.

Both parser adapters already installed their headers and archives. Each now
declares `install` so Slate generates the matching SDK metadata and records
the static link closure. The Windows LLVM-MinGW release build and
`slate install --preset release --components runtime,dev` produced both
manifests. The registered YAML adapter and JSON CSerde reader/writer suites
passed using the `tests` preset.

On Windows, a Slate run that prints only its runner status in the terminal
while redirected output contains TinyTest results points to console inheritance.
Core's process launcher shares the parent console when a child inherits a
console standard handle. In a Windows terminal, run
`slate test --preset tests --filter process_spawn_reap` to exercise the
console regression and `slate run --preset benchmark --target benchmark_native_io`
to check TinyTest's benchmark table and colors. Use a Slate binary linked
against the updated SaltsBase SDK.

The benchmark-output PTY test drains the master while the child writes to
the slave. Waiting for child exit before reading can fill the macOS PTY
buffer and time out. At 80 columns the title can wrap between words.
The test accepts that whitespace and still checks the table widths and
column counts. Run `slate test --preset tests --filter native.tinytest_benchmark_output`
to check the renderer and its capture fixture.

The Core SDK removes the public Zstd and regex adapters. Zstd callers must
link a Zstandard implementation directly. Keeping the bounded regex engine
in one parser-owned shared runtime library (`salts_parser_regex`) backed by
PCRE2 (`libpcre2-8` with JIT and bounded interpreter limits) preserves the
JSONPath, YPath and XPath match behavior while encapsulating the external
PCRE2 link input so static parser archives (`json_parser`, `cyaml`,
`xml_parser`) export relocatable SDK manifests without build-machine library
paths. An archive per parser would duplicate the implementation and its
tests. The runtime and dev SDK components must be staged together to keep
`libsalts_parser_regex` and `pcre2` runtime libraries available. Roll back
with a matching, previously qualified SDK in a separate prefix.

The parser target now installs the counted API in `<salts_parser/regex.h>`
and exports `salts_parser_regex/pkg.json`. DataBind uses this package for
pattern validation and matching. A compiled handle owns a copy of its
pattern. Matching borrows its input and each call has independent budgets.
The owner waits for active matches before freeing the handle. The Windows
LLVM-MinGW and MSVC builds both pass `slate test --filter parser.regex`
with their native test presets.

The NativeIO MPSC stdin close test could hit its six-second deadline with
`SALTS_EBUSY` on Linux GCC ARM64 and Linux Clang TSAN. The owner can close
stdin only after pending writes drain. Bound each producer's submissions
and wait for writes from both producers before attempting close. The test
still checks rejection after close. Run the registered
`slate test --preset tests --filter process_async_test` to check the fixture.

Unicode and Media now have their own shared libraries and SDK manifests.
Keeping them separate from Core lets a Core-only consumer avoid loading
Unicode data or native capture dependencies. Their existing public headers
define the DLL exports. Markdown continues to link Unicode, and the Media
backend tests still use their existing test fixtures. Consumers that call
Core functions link Core explicitly. Rebuild static consumers against the
new shared libraries and deploy the matching runtime components. Roll back
using the previous SDK and a matching rebuild.

The standalone clients in `core/tests/compiler` exercise the Windows DLL ABI
with TinyCC. Compile them with TinyCC using `core/include` and
`core/src/threads` as include directories, then pass the matching
`libsalts.dll` path as the sole executable argument. The formal Slate
presets run the native Core tests.

## Serial buffered I/O

When an RX request fits the ring's total free space but straddles its tail,
an exact contiguous claim can fail. The Serial pump previously received one
byte at a time in this case. The `serial_backend_contract` regression seeds a
16-byte ring with four readable bytes and four writable tail bytes. The
baseline requested one byte first. The fixed pump reads the 11 pending
bytes in two calls of four and seven bytes while preserving FIFO order.
Reproduce with `slate test --preset tests --filter serial_backend_contract`.
The Windows x64 Serial and SPSC suites passed. The same backend regression
and the native POSIX PTY test passed on the Android API 35 x64 emulator.

When a POSIX port opens at 115200 after requesting an unmapped baud rate,
check the termios rate mapping before diagnosing the driver. The old default
silently selected 115200. The `serial_posix_pty` regression sets the PTY
to 9600, expects two open attempts at 12345 to return
`SALTS_SERIAL_INVALID_VALUE`, and reads both speeds back as 9600.
The supported-rate path reads both speeds back as 19200.

## Android capture verification

OpenSL ES can invoke buffer queue callbacks on both stop and clear. For
capture restart, close callback admission and destroy the recorder before
resetting the slot order or reusing its PCM buffers. AImageReader deletion
stops its callback looper while holding the reader lock. Disable image access
and drain callbacks that already entered before deleting the reader.
[OpenSL ES buffer queues](https://developer.android.com/ndk/guides/audio/opensl/android-extensions)
and [AImageReader implementation](https://android.googlesource.com/platform/frameworks/av/+/refs/heads/main/media/ndk/NdkImageReader.cpp).

Build the existing test with NDK 28.2/API 26 and the restored matching
Android SDK selected by `ANDROID_NDK_TOOLCHAIN_DIR` and
`SALTS_BUILD_ANDROID_VCPKG_INSTALLED_DIR`.

```sh
slate build --preset tests --platform android-x64 --target capture_android_test
```

Slate runs host tests on a cross-build. To run the target test, stage
`capture_android_test`, the matching `libsalts.so` and `libmedia.so`, and the
NDK's `libc++_shared.so` in `/data/local/tmp/salts-capture-backends`. In the
API 35 x64 emulator shell, the Salts and Android framework libraries share
the `libmedia.so` SONAME. Loading only the Salts copy through
`LD_LIBRARY_PATH` caused `libmediandk.so` to fail symbol resolution for
`IMediaHTTPService`. Load the two unmodified libraries by absolute path,
with the framework library first.

```sh
cd /data/local/tmp/salts-capture-backends
chmod 755 capture_android_test
LD_LIBRARY_PATH="$PWD" \
  LD_PRELOAD="/system/lib64/libmedia.so:$PWD/libmedia.so" \
  ./capture_android_test
```

The API 35 x64 run passed 6 tests and 23 assertions. The arm64 test target
also cross-linked. Stereo input and MediaProjection frame delivery require
a device or app with the corresponding permissions.

## Slate platform matrix

The Windows x64 Slate suite has 116 tests. `slate test --preset release`
passed all 116 with both `--compiler llvm-mingw` and `--compiler msvc`.
Use an x64 Visual Studio developer shell and
`--compiler msvc` for MSVC's `x64-windows` SDK. The platform selects the ABI
triplet, and module paths select the matching libraries and runtime DLLs for
the build configuration.

Windows ARM64 LLVM-MinGW Debug and Release cross-build the libraries and
target tests with the restored Flowie ARM64 SDK. Android x64 and arm64 use NDK
28.2 at API 26 and cross-link the complete graph, including the Media capture
and Serial PTY tests. These target binaries require their corresponding
runner. Linux and macOS require native validation. This machine's Visual
Studio returns an x64 compiler in its ARM64 developer shell, and the
generator rejects the mismatch before emitting Ninja rules.
The generator tasks use the restored re2c and Lemon packages specified by
the repository locks. Use `SALTS_BUILD_RE2C_ROOT` and
`SALTS_BUILD_LEMON_ROOT` to select a different location for those packages.
Native Windows ARM64 CI uses the published Slate ARM64 archive selected by
`SLATE_VERSION`. Slate 0.1.21 generates package metadata from each library's
`install` record. The SDK workflow checks for Core's package manifest before
archiving the stage. The
LLVM-MinGW thread benchmark imports WinPthreads. Its manifest stages the
target architecture's `libwinpthread-1.dll` next to the executable so it can
start without resolving a different architecture's DLL from `PATH`.
Run `slate exec unicode-sync` to prepare the pinned Unicode 17 data and
`slate exec unicode-verify` to verify the cache offline. CI uses both tools
before publishing shared inputs. Slate 0.1.21 runs multi-step tools through
`slate exec`, so fixture preparation tasks use `slate env` to pass the resolved
cache directory, filename and stamp path to the checksum tool.
The restored Windows re2c SDK has CRLF in its Unicode tables. The
`unicode-verify-release` tool stages LF copies for the pinned SHA-256 check
before accepting the re2c version and writing the lexer build stamp.

`slate exec vcpkg-sync` checks the infrastructure checkout before calling the
shared restore CLI. For a repeated sync, the CLI needs `--reuse` to accept the
versioned destination after validating the existing receipt against the lock.

XML links the private `salts_cxml` archive transitively in the Ninja graph.

LLVM-MinGW keeps the timestamp of an unchanged import library after relinking
its DLL. The Ninja link rule uses `restat` so a stale timestamp on that import
library alone does not trigger repeated links.

Use a fresh Slate `--build-dir` for each benchmark variant copied into a
Windows worktree. `Copy-Item` preserved the Unicode sources' timestamps, so
the first scalar control for `unicode_ascii_benchmark` reused an older
grapheme object. A clean build measured 23.8 us for the 64 KiB scalar control
and the inlined SIMDe path measured 2.9 us on Windows x64 LLVM-MinGW.

The Core manifest selects the Windows, Linux, Darwin, or Android sources.
A targeted Android arm64 cross-build with NDK 28.2 at API 26 linked Core,
Serial and the C11 thread suite using the restored `arm64-android` SDK.
Android and Linux shared libraries declare a SONAME so dependent binaries
record `libsalts.so` instead of a build-machine path.

An LLVM-MinGW C++ test that exits with `0xc0000135` before reporting assertions
needs its runtime DLLs. The migrated C++ targets declare `libc++.dll` and
`libunwind.dll` as runtime inputs. Ninja stages them beside the executables, so
`slate test` can run with the stock shell environment.

### Current module manifests and installation

The module manifests use canonical target kinds, structured linker flags and
explicit public header mappings. `third_party/module.json` owns the vcpkg
declarations. SIMDe and miniaudio use the installed file lists, and JPEG uses
`libjpeg.pc` for the selected triplet and configuration. Keep `vcpkg/info`
beside the triplet directory when restoring a tree.

The libyuv prebuilt follows the Windows import library or the Linux/Android
static archive selected by the published SDK. Keep pthread linkage scoped to
the POSIX backends and the MinGW thread comparison benchmark.

If a restored SDK path contains spaces, quoted `${pcfiledir}` expansions in
the vendor `.pc` files can produce doubled escapes. The updated generator
queries pkgconf from the triplet directory with relative search paths. The
Windows Media exposure test passed with a space-containing SDK path and the
original libjpeg metadata.

`slate install --target salts --components runtime,dev --prefix out/stage/core`
installs the Core SDK with relocatable Salts Build and pkg-config metadata.
Keep Core's `install.version` aligned with the SaltsBase release version.
The full runtime and development install also stages the JUnit-to-HTML
dashboard and declared license files.

## Reproducing short thread handoffs on ARM64

- ARM64 untimed condition waiters can park on a native SRW lock and condition
  variable scoped to the selected waiter. Compare the Salts and direct SRW/CV
  rows over four alternating pairs at each affinity. The earlier keyed-event
  rows below provide the pre-change reference. The delayed handoff and pthread
  rows still run once at each affinity.
- In the same test job, `placement=shared` lets both threads run on the two
  CPUs allowed by the process mask. `placement=split` pins the two threads to
  separate logical CPUs from that same mask. Use the four `trace=0` runs for
  throughput and percentile comparisons. The `trace=1` runs instrument one
  trip in eight, with sample pages committed before warmup. The phase
  percentile bands use instrumented trips and report their sample counts.
  Request and reply intervals partition the trip. The call
  phases are clipped to that trip and can overlap across threads. The
  condition wait phase includes rescheduling and predicate mutex reacquisition.
  The start row identifies the active workload if the benchmark stops before its summary.
- The ARM64 predicate-mutex auto-reset event experiment passed the full matrix.
  On the same two-CPU split workload, the LLVM-MinGW median P99.9 rose from
  19.1 µs to 13.0 ms while MSVC dropped from 7.05 ms to 28.0 µs. The experiment
  was reverted. The mutex continues to use keyed events, and the measured tail
  interval still includes the native condition wait and mutex reacquisition.
  [Keyed baseline](https://github.com/qigao/salts-base/actions/runs/44757625305)
  and [auto-reset event experiment](https://github.com/qigao/salts-base/actions/runs/44759495028).
- On Windows, count the initiating thread's committed keyed waits separately
  from notifications observed before parking. Use consecutive reply marks
  under the caller mutex to define a complete trip. Time one in eight trips
  separately from the counter-only runs, and select the P98.5–P99.5 band by
  full-trip duration before averaging phase times. A mean over all samples
  above P99 also includes rare scheduler stalls. The process affinity mask
  specifies the allowed logical processors for both threads.
- With two allowed processors and immediate replies, 91.8% and 94.4% of
  initiator waits committed to the kernel in two ARM64 jobs. In the second
  job, 278 sampled trips fell in the near-P99 band over three runs. Medians
  of the per-run means were 14.52 µs per trip, including 8.59 µs in the
  keyed wait, 4.01 µs releasing the peer's key, 0.35 µs in
  `SwitchToThread`, and 0.04 µs reacquiring the caller mutex. These are
  elapsed intervals on the initiating thread. With one allowed processor,
  the counter-only runs yielded to a runnable thread almost every time and
  almost all notifications arrived before parking.
  [First Windows log](https://github.com/qigao/salts-base/actions/runs/44275841956/job/134704399346)
  and [repeat with phase samples](https://github.com/qigao/salts-base/actions/runs/44277383560/job/134709248330).
- In three paired runs without per-trip probes, increasing ARM64 pre-yield
  acquire loads from 128 to 512, 2,048 and 8,192 gave two-processor P99
  medians of 13.9, 14.4, 17.8 and 13.7 µs. P99.9 rose from 17.3 µs at
  128 loads to 14.0 ms at 8,192. The one-processor P99 rose from 1.8 to
  6.7 µs. Keep these controls when evaluating future changes to parking.
- To reproduce the diagnostic rows, use verification revision
  [3a372d7](https://github.com/qigao/salts-base/commit/3a372d7) with the
  archived workflow and its toolchain settings. The verification job keeps
  the temporary counters and alternate policies out of the shipped runtime.

- For Darwin, instrument `dispatch_semaphore_signal` on mutex release and count
  its nonzero results per thread. Read the counters after join. Run the same
  `mtx_lock` / increment / `mtx_unlock` loop with a raw dispatch semaphore,
  a plain C11 mutex, and a pthread mutex. Rotate their order across runs. In
  four two-worker runs of 200,000 acquisitions each, the timed-capable C11
  mutex woke a waiter 378,912 times (47.4%). The median of its per-run means
  was 1,951 ns/acquisition, compared with 1,232 ns for raw dispatch and 43 ns
  for plain C11. Both semaphore cases recorded zero wakes with one worker.
  This isolates contention in ordinary lock/unlock on a timed-capable mutex.
  The benchmark takes no deadline in that loop. [macOS test log](https://github.com/qigao/salts-base/actions/runs/44275841956/job/134704399032)
  and [Apple signal return contract](https://github.com/apple-oss-distributions/libdispatch/blob/main/dispatch/semaphore.h#L90).
  In a second job, the two timed-capable runs with 0.4–3.7% wakes measured
  107–146 ns/acquisition. The two runs with 47–50% wakes measured
  1,915–2,267 ns/acquisition. [Repeat macOS log](https://github.com/qigao/salts-base/actions/runs/44277383560/job/134709247505).

- For the Darwin timed mutex follow-up, compare the same
  `posix_threads_benchmark` on the old and new providers. The
  `Darwin mutex` rows rotate pthread, plain C11 and timed C11 across four
  repeats and sample acquisition latency. `hold=1` sleeps briefly inside
  every sixteenth critical section. `mixed=1` alternates ordinary and timed
  acquisitions. The held-lock workload exercises parking pressure without
  instrumenting the production wake path.
- A dispatch semaphore wait can enter an unbounded drain after an expired
  or zero timeout when a signal has incremented the counter and paused before
  the kernel wake. Darwin timed and platform mutexes now keep ownership in an
  atomic word and reserve at most one Mach semaphore notification. The C11
  facade test pauses between reservation and the native signal to verify that
  try-lock and timeout can complete and the next sleeper can still progress.
  [libdispatch drain](https://github.com/apple-oss-distributions/libdispatch/blob/main/src/semaphore.c#L108).

## Hosted validation and deadline edge cases

The parser registration fix in PR #23 lets the normal presets build the full
graph at that revision. The Windows ARM64 CI lane runs native tests on
`windows-11-arm`. The earlier local results below describe the base revision
and successive handoff experiments.

- Build the Android thread tests with `slate build --tests` for the selected
  Android platform. On the device, stage each target executable and its
  matching `libsalts.so` and propagate the remote exit status. In the earlier
  verification run, on the API 35 x86_64 image, the ARM64 native bridge
  reported a missing `libsalts.so` even with the device directory in
  `LD_LIBRARY_PATH`. Linking the verification executables with
  `-Wl,--enable-new-dtags,-rpath,<device-directory>` let the translated
  linker resolve the same staged library. Keep that device path local to
  verification. The seven Core thread and atomic tests each passed three
  times on API 26 x86_64, API 35 x86_64 and API 35 translated ARM64.

- If only Linux TSan times out in the C11 initializer-exit case, inspect its
  `pthread_once` interceptor. Clang 18 marks completion after the callback
  returns and leaves the flag running on `pthread_exit`. The instrumented
  build uses the same cleanup-aware pthread monitor as Android and Darwin.
  Run `slate test --preset tsan --compiler clang --filter c11_threads_facade`
  to exercise the exiting caller and all subsequent callers.
  [compiler-rt interceptor](https://github.com/llvm/llvm-project/blob/llvmorg-18.1.8/compiler-rt/lib/tsan/rtl/tsan_interceptors_posix.cpp).

- On the dispatch-backed path, a Darwin wait can hang if an expired C11
  deadline at epoch zero is passed to `dispatch_walltime`. Epoch nanoseconds
  zero and one map to the forever sentinel. Use an immediate acquire for those
  dates. Wall times also have a 62-bit nanosecond limit. A larger date can
  decode as the continuous clock. For such dates the dispatch path sleeps on
  its semaphore with a finite timeout and rechecks UTC on expiration. The C11
  threads test covers expiry and a contended year-2262 deadline, and the
  portable timed mutex test covers monotonic durations.
  [libdispatch time encoding](https://github.com/apple-oss-distributions/libdispatch/blob/main/src/shims/time.h)
  and [wall-time conversion](https://github.com/apple-oss-distributions/libdispatch/blob/main/src/time.c).
- A timed Windows mutex waiter that receives the only successful keyed wake
  must attempt ownership before checking the clock again. Otherwise the lock
  can remain free while a second waiter sleeps indefinitely. Exercise a timed
  and an untimed contender on the same held mutex in
  `c11_threads_facade`. The queue guard and user mutex use the same
  acquisition protocol.

## Windows thread runtime verification on 8cb71f1

- The original tree fails configure in `parser/utils` at the missing
  `ini_parser` directory and in `parser/data` at the missing
  `cyaml_json_adapter` target. For thread verification an isolated worktree
  used the complete parent revision's parser registration with subdirectory
  paths updated to the moved modules. It used the original build's verified
  host tool receipts. Copying the receipts into a different binary directory
  fails the shared restore CLI's absolute-root check.
- Verification used the restored triplet SDK and selected Python interpreter.
  It ran the full non-benchmark suite and three runs of
  `win_threads_benchmark` for contention measurements.
- On this x64 host the final non-benchmark run passed 171/171. MSVC x64
  passed six thread tests five times each. Clang-cl x64 passed the same six
  with a temporary MSVC-compatible preset. The Windows ARM64 SDK was absent
  from the local ARM64 preset's installation tree. Native ARM64 execution
  remains unqualified.
- Compare the original and revised Core with the same benchmark executable
  sources, build flags and affinity. The table gives medians across three
  LLVM-MinGW x64 runs. Each mutex workload lasts 350 ms on at most two logical
  processors. Fairness is the least/most successful worker's acquisition count
  ratio. One QPC tick on this host is 100 ns.

| Workload | Previous | Revised |
| --- | ---: | ---: |
| 1 worker, million acquisitions/s | 17.51 | 19.18 |
| 2 workers, million acquisitions/s | 8.22 | 18.45 |
| 8 workers, million acquisitions/s | 7.76 | 15.08 |
| 8 workers, P99 acquisition (µs) | 3.0 | 0.3 |
| 8 workers, context switches | 1,076 | 1,806 |
| 8 workers, fairness ratio | 0.321 | 0.252 |
| Condition round trips/s | 1,542,750 | 2,086,283 |
| Condition exchange P99 (µs) | 0.9 | 7.6 |

- The early-signal path publishes to the waiter's stack record before it
  parks. This avoids making the signaler rendezvous in the kernel with a
  thread still releasing its mutex. The measured private pointer reads were
  1.24 ns with compiler TLS and 2.18 ns with the allocated TEB slot. Keep
  the compiler TLS default. Full percentile, CPU, switch and per-worker
  results, including direct SRW and winpthreads baselines, are in
  `build/winthreads-old-bench.log` and `build/winthreads-final-bench.log`.
- The condition percentiles time the initiating thread's single `exchange`.
  Round trips/s uses both threads' completed loop and the join. In five
  temporary branch-flag runs, 203 of the 205 slowest-one-percent samples
  entered the condition keyed wait or keyed release, versus 4,371/20,275
  other samples. Five separate timestamped runs found that the interval
  inside the condition keyed wait was the longest phase in 173/205 tail
  samples. Reacquisition was longest in 7/205. Instrumentation changes the
  handoff timing. Use these runs for attribution and the uninstrumented
  runs for latency. The historical handoff records both local log paths.
  Only the verification worktree was instrumented.

## Condition handoff after the initial refactor

- Use the same benchmark sources and affinity for both builds. The original
  4,096-sample benchmark timed only the initiating thread's exchange. The
  revised benchmark also timestamps the point under the mutex where the
  initiator observes a reply and issues the next request. Consecutive marks
  include the responder's turn and scheduling gaps between caller exchanges.
  It warms up for 1,024 immediate handoffs and measures 65,536 more per run.
- The baseline below is the initial keyed-event implementation with 32
  interlocked polls. The revised policy checks for an early signal, yields
  once, then polls with acquire loads before committing to the NT wait.
  A thread whose kernel wait crossed a system tick skips that speculation on
  its next untimed wait. The clock is sampled only around a committed untimed
  kernel wait. An unconditional 128-poll policy had increased waiter cycles
  for delayed replies during the experiments.
- Medians of five runs per build on this Windows x64 host (LLVM-MinGW Release).
  The baseline and revised binaries ran in alternating groups with the
  same condition workload. CPU counts are allowed logical processors.

| Immediate reply | 1 CPU baseline | 1 CPU revised | 2 CPUs baseline | 2 CPUs revised |
| --- | ---: | ---: | ---: | ---: |
| Complete round-trip P99 (µs) | 6.0 | 2.1 | 7.0 | 0.6 |
| Complete round-trip P99.9 (µs) | 87.1 | 14.8 | 22.5 | 5.7 |
| Caller exchange P50 (µs) | 3.7 | 1.3 | 0.1 | 0.2 |
| Caller exchange P99 (µs) | 5.9 | 2.1 | 6.9 | 0.5 |
| Round trips/s | 247,037 | 693,253 | 323,821 | 1,363,504 |
| Process cycles/trip | 7,714 | 2,875 | 1,381 | 985 |

- With `Sleep(1)` before each reply (8 warmups, 256 measured trips), the
  median rate was 64 trips/s on both builds at both affinities. Waiting
  thread cycles/trip went from 21,055 to 17,561 on one CPU and from 19,436
  to 19,788 on two. Total process cycles/trip went from 65,166 to 55,839
  and from 65,354 to 71,084 respectively. The delay follows the host timer
  resolution. The benchmark does not establish a latency bound.
- Run the current workload with
  `slate test --preset benchmark --compiler llvm-mingw --filter win_threads_benchmark`.
  The historical local comparison logs are
  `build/cv-tune-delivery-*-base.log` and `build/cv-tune-delivery-*-new.log`.
- After this change the full LLVM-MinGW x64 build passed all 171 non-benchmark
  tests. MSVC and clang-cl x64 each passed all six thread tests five times.
  The checks used the isolated parser registration described above. ARM64
  execution remains unverified.
- For the Windows FIFO contract, record tickets while holding the user mutex
  immediately before re-enrollment. Wait for one reply per signal before
  checking the ticket order. The initial broadcast runs without the user
  mutex so its recipients can re-enroll during notification. In an isolated
  negative control, selecting the queue tail passed the original count-only
  test but returned ticket 5 where the revised test expected 0. Retaining one
  broadcast credit for a future waiter produced one completion before the
  first signal. Both controls are in the local `build/cv-selection-reject-*.log`
  files. Run the permanent regression with
  `slate test --preset tests --compiler llvm-mingw --filter c11_threads_facade`.

# Thread-pool admission investigation

- CHttp #286's deferred CPU gate received HTTP 503, not a lost HTTP success.
  The raw benchmark had waited for an ok body and converted that explicit
  rejection into a timeout. Temporary Server tracing observed matching request/
  response counts, zero handler/protocol errors and one worker admission error.
  Snapshot: ENOBUFS (-4027), queued=1, active=0, capacity=16. The historical handoff records the trace log path. The temporary trace
  code and branch were removed from the product checkout.
- Source evidence: ordinary threadpool_try_submit used Disruptor's one-shot
  publisher try-claim, whose CAS contention returns false just like capacity
  exhaustion. The pool mapped either case to ENOBUFS. Its public contract reserves
  that status for a full queue. Four concurrent producers with one unsettled task
  each and capacity 16 reproduce this in the formal thread-pool suite.
  The regression expected OK and reported -4027.
- Reuse dispatch_mutex for the fixed-size claim/copy/publish transfer. No queue
  wait or callback runs under it. The existing blocking path releases it
  before waiting. Preserve real-full rejection, lifecycle, shutdown and LF
  behavior.
- The historical full run passed 164/165. The default Python lacked the
  declared cmarkgfm oracle. After selecting the test virtual environment with
  the pinned requirements, the remaining oracle check passed in 12.66s.
  For current Slate tests, install the oracle requirements into Slate's
  selected Python environment.

## Historical example and SDK installation verification

- An example-enabled build exposed a stale `<core/cron.h>` include. Cron exposes
  `cron/include/cron.h` as `<cron.h>`. After the include fix, the complete
  example-enabled build passed and the Cron test passed 1/1. The complete
  non-example build passed all 170 tests.
- During SDK installation for `fe1e96c`, a generator could not resolve
  `mib_compiler` on `PATH`. Invoking the declared target's executable directly
  fixed the install. `asn1.mib_generated` then passed 1/1
  (`build/local-sdk-fe1e96c-fixed-install.log`).

The earlier commands and log names are recorded in
`git show 9400cfbdf24e:HANDOFF.MD`.

## ASN.1 SDK removal verification

The parser manifest registers the `asn1` target from `parser/asn1/module.json`.
Stage the dev package in a fresh prefix with
`slate install --preset release --target asn1 --components dev --prefix DIR`.
On Windows x64 LLVM-MinGW, the installed archive and headers passed inspection
for the legacy certificate and random API removal. The archive defines
`asn1_validate` and the Core import library defines `secure_random`.
The seven ASN.1 test targets and all 15 scan benchmark cases passed.

## Windows ARM64 SIMD compile failures

- On MSVC ARM64, SIMDe's SSE fence uses C11 atomics. Include `<stdatomic.h>`
  before the SIMDe SSE2 header in C code. The MSVC presets already pass
  `/experimental:c11atomics`.
- LLVM-MinGW ARM64 can expose the CRC intrinsics on a baseline build. Apply
  Clang's `target("crc")` to the CRC routine. On Windows builds without CRC in
  the compiler baseline, check the processor feature before dispatch.
- MSVC C does not provide `max_align_t`. CSV's slab payload uses Core's
  portable alignment type. Validate with the full `tests-msvc` graph and
  `slate test --preset tests --filter test_csv` on LLVM-MinGW.
- A failed pooled frame copy leaves the output untouched. Initialize the
  output before checking it in `slate test --preset tests --filter test_frame_parser`.
