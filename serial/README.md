# Native Serial owner

`serial` provides the original 30-function Serial C ABI through
`<serial.h>`. It owns port handles, metadata snapshots, event sets and the
per-handle receive/transmit queues. The implementation uses the POSIX or Windows
backend selected at build time, plus the native Core, Platform and Concurrency
owners. It does not require CMeta, CSTL, CFlow, TinyMock or libserialport.

## Source layout

- `include/serial.h`: public C/C++ API, installed as `<serial.h>`.
- `src/serial.c`: handle ownership, queues and asynchronous pump.
- `src/serial_internal.h`: private storage and backend contracts.
- `src/backend_posix.c`, `src/backend_win32.c`: mutually exclusive native backends.
- `test/`: formal module tests and test-only injection support.
- `examples/`: six public-API example programs.

Only `include/` is exposed to build-tree consumers. Internal tests receive
`src/` privately; the internal header is not installed.

## Build and consume

Use the [Slate environment](../README.md#quick-start) from the SaltsBase root.

```sh
slate build --preset release --target serial
slate test --preset tests --filter serial_
slate install --preset release --components runtime,dev --prefix out/stage
```

Slate builds `serial.lib` with MSVC and `libserial.a` with other compilers.
The test archive uses the same native backend. The POSIX profiles also
register the pseudo-terminal test.

Depend on `serial` in the source tree. For an installed SDK, import
`share/slate/serial/pkg.json` via the Salts provider. The manifest records
the archive, Core and the platform link dependencies. If you link manually,
link Core and, on Windows, `setupapi`, `cfgmgr32` and `advapi32`.
Rebuild applications that linked the shared Serial library.
[SDK linking instructions](../README.md#link-the-installed-sdk)

## Ownership and byte behavior

Create a handle with `serial_create`, open/configure it with
`serial_open`, and release it with `serial_destroy`. Destruction
stops the async pump, closes the port and releases the handle-owned queues.
`serial_close` permits a later reopen and is idempotent while closed.

The receive and transmit paths carry bytes, including NUL and bytes that are
not valid UTF-8. A configured power-of-two queue size reserves one sentinel
slot, so size 8 has capacity 7. Successful buffered operations may accept only
part of a request; callers must inspect the returned byte count. An empty read
or full write reports `SALTS_SERIAL_WOULD_BLOCK` with a zero count.

For a CR/LF-delimited protocol, scan the returned range with
`scan_to_any2(buf, buf + bytes_read, '\r', '\n')`. A result equal to
`buf + bytes_read` means the chunk ended before a delimiter. Keep the partial
frame in the caller's buffer and complete it with subsequent reads.
[Core scan API](../core/include/core/scan.h)

Async operation has one pump thread, one application receive consumer and one
application transmit producer. Applications must synchronize additional
readers or writers. Blocking port I/O cannot run while the pump is active.
The adapter helpers `serial_buffer_rx` and
`serial_drain_tx_buffer` also require a stopped pump.

Port metadata belongs to its `serial_port_list_t` snapshot. All six
optional strings are owned copies; `NULL` metadata remains distinct from an
allocated empty string. Views expire when the snapshot is destroyed. Windows
keeps the original UTF-16/UTF-8 conversion path; serial payloads do not pass
through that conversion.

An event set borrows opened port handles. Destroy the event set before closing
or destroying those handles. Event waits report the first ready port's mask;
a timeout returns `SALTS_SERIAL_WOULD_BLOCK`. The original POSIX blocking-read
timeout instead returns `SALTS_SERIAL_OK` with a zero byte count.

## Validation scope

The formal tests in `test/` cover the public ABI, handle/configuration behavior,
injected backend failures and asynchronous pump behavior, and private storage
ownership. The registered names are `serial_original_c11`,
`serial_public_abi`, `serial_original_fixes`,
`serial_backend_contract` and `serial_storage_ownership`.
Unix builds also register `serial_posix_pty`.

The native POSIX test uses a private pseudo-terminal pair. It exercises real
backend I/O, readiness, timeout, async startup/teardown, byte preservation and
peer-close errors without opening a physical serial device. Physical UART/USB
serial configuration, flow control and disconnect behavior require hardware
fixtures and remain pending. This owner does not close the repository's frozen
full-migration gate.
