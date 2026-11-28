/* Real kernel completion/cancellation, one owner and no fabricated events.
 * Readiness cancellation wins before reading the byte; IOCP cannot revoke
 * an already-dequeued successful completion. Both retain the old request
 * and endpoint until the original terminal is returned to the caller. */
#include "native_io_kernel_test.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
typedef int addr_length_t;
#define INVALID_FD INVALID_SOCKET
#define CLOSE_FD closesocket
#define NATIVE_BACKEND NATIVE_IO_BACKEND_IOCP
static socket_t open_socket(void) {
  return WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED);
}
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
typedef int socket_t;
typedef socklen_t addr_length_t;
#define INVALID_FD (-1)
#define CLOSE_FD close
#if defined(__APPLE__)
#define NATIVE_BACKEND NATIVE_IO_BACKEND_KQUEUE
#else
#define NATIVE_BACKEND NATIVE_IO_BACKEND_EPOLL
#endif
static socket_t open_socket(void) { return socket(AF_INET, SOCK_STREAM, 0); }
#endif

enum { NORMAL = 0, CANCEL_AT_KERNEL = 1, CANCEL_BEFORE_PEER = 2, ROUNDS = 12 };
static struct {
  native_io_backend *owner;
  native_io_endpoint endpoint;
  native_io_request request;
  unsigned armed, hits;
  int cancel_status, retained_status;
} gate;

static void cancel_at_kernel(io_impl *owner) {
  assert(gate.owner != NULL && gate.owner->impl == owner);
  assert(++gate.hits == 1u);
  gate.cancel_status = native_io_backend_cancel(gate.owner, gate.request);
  gate.retained_status = native_io_backend_release_socket(gate.owner, gate.endpoint);
}
#if defined(_WIN32)
void salts_native_io_test_before_iocp_dispatch(io_impl *owner, native_io_request request) {
  if (!gate.armed) return;
  assert(request.slot == gate.request.slot && request.generation == gate.request.generation);
  cancel_at_kernel(owner);
}
#else
void salts_native_io_test_before_ready_dispatch(io_impl *owner,
                                               const io_ready_event *events, size_t count) {
  if (!gate.armed) return;
  const uint64_t token = ((uint64_t)gate.endpoint.generation << 32u) | gate.endpoint.slot;
  for (size_t i = 0; i < count; ++i) {
    if ((events[i].interests & SALTS_IO_READY_READ) == 0u) continue;
    assert(events[i].token == token);
    cancel_at_kernel(owner);
  }
}
#endif

static void make_pair(socket_t *receiver, socket_t *peer) {
  struct sockaddr_in address = {0};
  addr_length_t length = (addr_length_t)sizeof(address);
  socket_t listener = open_socket();
  assert(listener != INVALID_FD);
  address.sin_family = AF_INET;
  assert(inet_pton(AF_INET, "127.0.0.1", &address.sin_addr) == 1);
  address.sin_port = 0;
  assert(bind(listener, (const struct sockaddr *)&address, length) == 0);
  assert(listen(listener, 1) == 0);
  assert(getsockname(listener, (struct sockaddr *)&address, &length) == 0);
  *receiver = open_socket();
  assert(*receiver != INVALID_FD);
  assert(connect(*receiver, (const struct sockaddr *)&address, length) == 0);
  *peer = accept(listener, NULL, NULL);
  assert(*peer != INVALID_FD);
  assert(CLOSE_FD(listener) == 0);
}

int main(void) {
#if defined(_WIN32)
  WSADATA wsa;
  assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
#endif
  native_io_backend backend = {0};
  const native_io_backend_config config = {NATIVE_BACKEND, 1u, 1u, 1u};
  native_io_endpoint previous_endpoint = {0};
  native_io_request previous_request = {0};
  assert(native_io_backend_init(&backend, &config) == SALTS_OK);

  for (unsigned round = 0; round < ROUNDS; ++round) {
    const unsigned mode = round % 3u;
    socket_t receiver, peer;
    native_io_endpoint endpoint = {0};
    native_io_request request = {0};
    native_io_completion terminal = {0};
    unsigned char byte = 0xe5u;
    const char sent = (char)('A' + round);
    size_t count = 0;
    native_io_backend_stats stats = {0};

    make_pair(&receiver, &peer);
    assert(native_io_backend_attach_socket(&backend, (uintptr_t)receiver, &endpoint) == SALTS_OK);
    if (round != 0u) {
      assert(endpoint.slot == previous_endpoint.slot);
      assert(endpoint.generation != previous_endpoint.generation);
      assert(native_io_backend_release_socket(&backend, previous_endpoint) == SALTS_ENOENT);
    }
    const native_io_operation operation = {
      .kind = NATIVE_IO_OPERATION_STREAM_RECV, .endpoint = endpoint,
      .buffer = &byte, .length = 1u, .user_data = (uintptr_t)(round + 1u)
    };
    assert(native_io_backend_submit(&backend, &operation, &request) == SALTS_OK);
    if (round != 0u) {
      assert(request.slot == previous_request.slot);
      assert(request.generation != previous_request.generation);
      assert(native_io_backend_cancel(&backend, previous_request) == SALTS_ENOENT);
    }
    assert(native_io_backend_release_socket(&backend, endpoint) == SALTS_EBUSY);
    memset(&gate, 0, sizeof(gate));
    gate.owner = &backend;
    gate.endpoint = endpoint;
    gate.request = request;
    gate.armed = mode == CANCEL_AT_KERNEL;
    if (mode == CANCEL_BEFORE_PEER) {
      assert(native_io_backend_cancel(&backend, request) == SALTS_OK);
      assert(native_io_backend_release_socket(&backend, endpoint) == SALTS_EBUSY);
    } else {
      /* No bytes exist until after submit: observe must reach the real OS. */
      assert(send(peer, &sent, 1, 0) == 1);
    }
    assert(native_io_backend_observe(&backend, &terminal, 1u, 5000u, &count) == SALTS_OK);
    assert(count == 1u && terminal.request.slot == request.slot);
    assert(terminal.request.generation == request.generation);
    assert(terminal.endpoint.slot == endpoint.slot && terminal.endpoint.generation == endpoint.generation);
    assert(terminal.user_data == operation.user_data);
    assert(gate.hits == (mode == CANCEL_AT_KERNEL ? 1u : 0u));
    if (mode == CANCEL_AT_KERNEL) {
      assert(gate.retained_status == SALTS_EBUSY);
#if defined(_WIN32)
      assert(gate.cancel_status == SALTS_EALREADY);
#else
      assert(gate.cancel_status == SALTS_OK);
#endif
    }
#if defined(_WIN32)
    const bool cancelled = mode == CANCEL_BEFORE_PEER;
#else
    const bool cancelled = mode != NORMAL;
#endif
    if (cancelled) {
      assert(terminal.kind == NATIVE_IO_COMPLETION_CANCELLED && terminal.status == SALTS_ECANCELED);
      assert(terminal.bytes == 0u && byte == 0xe5u);
    } else {
      assert(terminal.kind == NATIVE_IO_COMPLETION_OK && terminal.status == SALTS_OK);
      assert(terminal.bytes == 1u && byte == (unsigned char)sent);
    }
    gate.armed = 0u;
    assert(native_io_backend_cancel(&backend, request) == SALTS_ENOENT);
    count = 99u;
    assert(native_io_backend_observe(&backend, &terminal, 1u, 0u, &count) == SALTS_ETIMEDOUT);
    assert(count == 0u);
    assert(native_io_backend_get_stats(&backend, &stats));
    assert(stats.active_requests == 0u && stats.submitted == round + 1u && stats.completed == round + 1u);
    assert(CLOSE_FD(receiver) == 0);
    assert(native_io_backend_release_socket(&backend, endpoint) == SALTS_OK);
    assert(CLOSE_FD(peer) == 0);
    previous_endpoint = endpoint;
    previous_request = request;
  }
  assert(native_io_backend_close(&backend) == SALTS_OK);
  assert(native_io_backend_destroy(&backend) == SALTS_OK);
#if defined(_WIN32)
  assert(WSACleanup() == 0);
#endif
  puts("12 real native kernel dispatch/cancellation rounds: one original terminal, safe request/endpoint reuse");
  return 0;
}
