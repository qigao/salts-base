# NativeIO real kernel dispatch test

Tracks #25. The native test builds the actual NativeIO implementation in a
private static target with `SALTS_NATIVE_IO_KERNEL_TEST_HOOK=1`. The shipping
archive is unchanged: no hook implementation or export, new ABI, shared
mutable instrumentation state or alternate backend. The two private
callbacks run on the same NativeIO owner inside its real observe call.

- epoll/kqueue: observe returns actual readable endpoint tokens before
  NativeIO attempts the receive. The hook cancels the original admitted
  request, confirms endpoint release is BUSY and verifies the cancelled
  completion preserves the receive buffer.
- IOCP: after actual GetQueuedCompletionStatus has returned a request's
  OVERLAPPED, the hook attempts cancel and endpoint release. CancelIoEx
  reports EALREADY for the already-dequeued success; the original success
  must still be delivered exactly once. Before-reply cancellation separately
  verifies ERROR_OPERATION_ABORTED semantics.
- Each run exercises twelve real loopback TCP rounds, including ordinary
  success, cancellation before data, and cancellation after kernel
  observation. A one-slot endpoint/request capacity proves reuse with
  different generations, stale token rejection, and no duplicate terminal.

The test does not permit concurrent owner operations; only the same owner
cancels from the private seam. It does not claim downstream RTSP or
full-source TSan evidence until those integration cases are qualified.
