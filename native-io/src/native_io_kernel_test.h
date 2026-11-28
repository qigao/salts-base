#ifndef SALTS_NATIVE_IO_KERNEL_TEST_H
#define SALTS_NATIVE_IO_KERNEL_TEST_H

/* PRIVATE test-only source linkage. Callbacks execute synchronously on
 * the single NativeIO Owner after a genuine OS wait/dequeue and before
 * terminal dispatch. The test may call cancel and inspect retention;
 * it must not reenter observe or destroy the backend. No production ABI. */
#ifndef SALTS_NATIVE_IO_KERNEL_TEST_HOOK
#error "Kernel dispatch hook is private to instrumented test builds"
#endif
#include "native_io_internal.h"

#if defined(_WIN32)
void salts_native_io_test_before_iocp_dispatch(io_impl *owner, native_io_request request);
#else
#include "native_io_readiness.h"
void salts_native_io_test_before_ready_dispatch(io_impl *owner,
                                               const io_ready_event *events,
                                               size_t count);
#endif
#endif
