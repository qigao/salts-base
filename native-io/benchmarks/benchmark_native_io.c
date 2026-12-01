#include <native_io.h>
#include <native_io_accept.h>
#include <native_io_sharded.h>
#include <native_io_socket.h>
#include <native_io_transport.h>
#include <native_ipc.h>
#include <core/clock.h>
#include <core/error_codes.h>
#include <threads/threads.h>
#include <tinytest.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
  #if defined(interface)
    #undef interface
  #endif
  #include <windows.h>
#else
  #include <errno.h>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <unistd.h>
#endif

enum {
  BENCH_BACKEND_ENDPOINTS = 8,
  BENCH_BACKEND_REQUESTS = 64,
  BENCH_BACKEND_BATCH = 32,
  BENCH_WAIT_TIMEOUT_MS = 5000,

  PING_PONG_BYTES = 64,
  PING_PONG_WARMUP = 32,
  PING_PONG_SAMPLES = 16,
  PING_PONG_ROUNDS = 256,

  STREAM_CHUNK_BYTES = 64 * 1024,
  STREAM_PIPELINE_DEPTH = 4,
  STREAM_WARMUP_CHUNKS = 8,
  STREAM_SAMPLES = 16,
  STREAM_CHUNKS = 64,

  SHARD_TASK_SAMPLES = 20,
  SHARD_TASK_BATCH = 512,
  SHARD_QUEUE_CAPACITY = 1024,

  SHARD_OWNED_BYTES = 64,
  SHARD_OWNED_SAMPLES = 16,
  SHARD_OWNED_BATCH = 128
};

static native_io_backend_kind bench_backend_kind(void) {
#if defined(_WIN32)
  return NATIVE_IO_BACKEND_IOCP;
#elif defined(__linux__)
  return NATIVE_IO_BACKEND_EPOLL;
#elif defined(__APPLE__)
  return NATIVE_IO_BACKEND_KQUEUE;
#else
  return (native_io_backend_kind)0;
#endif
}

typedef struct bench_duplex_channel {
  native_io_backend backend;
  native_io_transport client;
  native_io_transport server;
  native_io_endpoint a_read;
  native_io_endpoint a_write;
  native_io_endpoint b_read;
  native_io_endpoint b_write;
  native_io_operation_kind read_kind;
  native_io_operation_kind write_kind;
#if defined(_WIN32)
  ipc_pipe_endpoint server_pipe;
  native_io_endpoint server_pipe_endpoint;
#endif
} bench_duplex_channel;

static uint8_t tx_storage[STREAM_PIPELINE_DEPTH][STREAM_CHUNK_BYTES];
static uint8_t rx_storage[STREAM_PIPELINE_DEPTH][STREAM_CHUNK_BYTES];

static int bench_observe_request(native_io_backend *backend, native_io_request target,
                                 native_io_completion *out_completion) {
  const uint64_t started = monotonic_ms();
  while (monotonic_ms() - started < BENCH_WAIT_TIMEOUT_MS) {
    native_io_completion events[8];
    size_t count = 0u;
    const int status = native_io_backend_observe(backend, events, 8u, 50u, &count);
    if (status == SALTS_ETIMEDOUT) continue;
    if (status != SALTS_OK) return status;
    for (size_t i = 0u; i < count; ++i) {
      if (events[i].request.slot == target.slot &&
          events[i].request.generation == target.generation) {
        *out_completion = events[i];
        return SALTS_OK;
      }
      return SALTS_EPROTO;
    }
  }
  return SALTS_ETIMEDOUT;
}

static int bench_tcp_channel_open(bench_duplex_channel *ch) {
  const native_io_backend_kind kind = bench_backend_kind();
  const native_io_backend_config cfg = {
      kind, BENCH_BACKEND_ENDPOINTS, BENCH_BACKEND_REQUESTS, BENCH_BACKEND_BATCH};
  native_io_stream_socket_options opts = NATIVE_IO_STREAM_SOCKET_OPTIONS_INIT;
  native_io_socket_address address = {0};
  size_t address_len = 0u;
  uintptr_t listener = UINTPTR_MAX;
  uintptr_t accepted = UINTPTR_MAX;
  native_io_operation connect_op = {0};
  native_io_request connect_req = {0};
  native_io_completion connect_ev = {0};
  int ready = 0;
  int status;

  memset(ch, 0, sizeof(*ch));
  opts.nodelay = 1;
  opts.receive_buffer_bytes = 256 * 1024;
  opts.send_buffer_bytes = 256 * 1024;

  status = native_io_backend_init(&ch->backend, &cfg);
  if (status != SALTS_OK) return status;

  status = native_io_socket_create(kind, native_io_socket_domain(NATIVE_IO_SOCKET_IPV4), false,
                                   &listener)
               .status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_listener_prepare(listener, false).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_transport_parse_bind_address("127.0.0.1", 0u, &address, sizeof(address),
                                                  &address_len);
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_bind(listener, &address, address_len).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_listen(listener, 4u).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_query(listener, false, &address, sizeof(address), &address_len).status;
  if (status != SALTS_OK) goto fail;

  status = native_io_transport_tcp_prepare_connect(&ch->client, &ch->backend, kind, &address,
                                                   address_len, &opts, 1u, &connect_op);
  if (status != SALTS_OK) goto fail;
  status = native_io_backend_submit(&ch->backend, &connect_op, &connect_req);
  if (status != SALTS_OK) goto fail;

  status = native_io_socket_wait(listener, BENCH_WAIT_TIMEOUT_MS, &ready).status;
  if (status != SALTS_OK || !ready) {
    status = status != SALTS_OK ? status : SALTS_ETIMEDOUT;
    goto fail;
  }
  status = native_io_socket_accept(listener, &accepted, NULL, 0u, NULL).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_nonblocking(accepted).status;
  if (status == SALTS_OK) status = native_io_socket_close_on_exec(accepted).status;
  if (status != SALTS_OK) goto fail;

  status = native_io_transport_adopt_tcp(&ch->server, &ch->backend, accepted, &opts);
  accepted = UINTPTR_MAX;
  if (status != SALTS_OK) goto fail;

  status = bench_observe_request(&ch->backend, connect_req, &connect_ev);
  if (status != SALTS_OK || connect_ev.kind != NATIVE_IO_COMPLETION_OK) {
    status = status != SALTS_OK ? status : connect_ev.status;
    goto fail;
  }

  (void)native_io_socket_close(listener);
  ch->a_read = native_io_transport_read_endpoint(&ch->client);
  ch->a_write = native_io_transport_write_endpoint(&ch->client);
  ch->b_read = native_io_transport_read_endpoint(&ch->server);
  ch->b_write = native_io_transport_write_endpoint(&ch->server);
  ch->read_kind = NATIVE_IO_OPERATION_STREAM_RECV;
  ch->write_kind = NATIVE_IO_OPERATION_STREAM_SEND;
  return SALTS_OK;

fail:
  if (accepted != UINTPTR_MAX) (void)native_io_socket_close(accepted);
  if (listener != UINTPTR_MAX) (void)native_io_socket_close(listener);
  if (ch->backend.impl != NULL) {
    (void)native_io_backend_close(&ch->backend);
    native_io_completion events[8];
    size_t count = 0u;
    native_io_backend_stats stats = {0};
    while (native_io_backend_get_stats(&ch->backend, &stats) && stats.active_requests != 0u)
      (void)native_io_backend_observe(&ch->backend, events, 8u, 50u, &count);
    if (native_io_transport_active(&ch->client))
      (void)native_io_transport_close(&ch->client, &ch->backend);
    if (native_io_transport_active(&ch->server))
      (void)native_io_transport_close(&ch->server, &ch->backend);
    (void)native_io_backend_destroy(&ch->backend);
  }
  return status;
}

static int bench_pipe_channel_open(bench_duplex_channel *ch) {
  static atomic_ulong sequence = 0u;
  const native_io_backend_kind kind = bench_backend_kind();
  const native_io_backend_config cfg = {
      kind, BENCH_BACKEND_ENDPOINTS, BENCH_BACKEND_REQUESTS, BENCH_BACKEND_BATCH};
  const unsigned long id = atomic_fetch_add(&sequence, 1u) + 1u;
  int status;

  memset(ch, 0, sizeof(*ch));
#if defined(_WIN32)
  ipc_pipe_endpoint_init(&ch->server_pipe);
#endif
  status = native_io_backend_init(&ch->backend, &cfg);
  if (status != SALTS_OK) return status;

#if defined(_WIN32)
  {
    char short_name[96];
    char full_name[128];
    native_io_request accept_req = {0};
    native_io_completion accept_ev = {0};

    (void)snprintf(short_name, sizeof(short_name), "salts-bench-pipe-%lu-%lu",
                   (unsigned long)GetCurrentProcessId(), id);
    (void)snprintf(full_name, sizeof(full_name), "\\\\.\\pipe\\%s", short_name);

    status = ipc_named_pipe_create_instance(full_name, SALTS_IPC_PIPE_DUPLEX, STREAM_CHUNK_BYTES,
                                            STREAM_CHUNK_BYTES, &ch->server_pipe);
    if (status != SALTS_OK) goto fail;
    status = native_io_backend_attach_pipe(&ch->backend, ch->server_pipe.handle,
                                           ch->server_pipe.native_io_flags,
                                           &ch->server_pipe_endpoint);
    if (status != SALTS_OK) goto fail;
    status = native_io_internal_submit_pipe_accept(&ch->backend, ch->server_pipe_endpoint,
                                                   &accept_req);
    if (status != SALTS_OK) goto fail;
    status = native_io_transport_pipe_connect(&ch->client, &ch->backend, kind, short_name);
    if (status != SALTS_OK) goto fail;
    status = bench_observe_request(&ch->backend, accept_req, &accept_ev);
    if (status != SALTS_OK || accept_ev.kind != NATIVE_IO_COMPLETION_OK) {
      status = status != SALTS_OK ? status : accept_ev.status;
      goto fail;
    }
    ch->a_read = native_io_transport_read_endpoint(&ch->client);
    ch->a_write = native_io_transport_write_endpoint(&ch->client);
    ch->b_read = ch->server_pipe_endpoint;
    ch->b_write = ch->server_pipe_endpoint;
  }
#else
  {
    char dir_template[] = "/tmp/salts-bench-pipe-XXXXXX";
    char base_name[96];
    char rx_path[112];
    char tx_path[112];
    int srv_rx = -1;
    int srv_tx = -1;
    int open_flags = O_RDWR | O_NONBLOCK;
  #if defined(O_CLOEXEC)
    open_flags |= O_CLOEXEC;
  #endif
    (void)id;
    if (mkdtemp(dir_template) == NULL) {
      status = -errno;
      goto fail;
    }
    (void)snprintf(base_name, sizeof(base_name), "%s/ch", dir_template);
    (void)snprintf(rx_path, sizeof(rx_path), "%s.rx", base_name);
    (void)snprintf(tx_path, sizeof(tx_path), "%s.tx", base_name);
    if (mkfifo(rx_path, 0600) != 0) {
      status = -errno;
      (void)rmdir(dir_template);
      goto fail;
    }
    if (mkfifo(tx_path, 0600) != 0) {
      status = -errno;
      (void)unlink(rx_path);
      (void)rmdir(dir_template);
      goto fail;
    }
    /* Server writes to client's .rx FIFO and reads from client's .tx FIFO. */
    srv_tx = open(rx_path, open_flags);
    srv_rx = srv_tx >= 0 ? open(tx_path, open_flags) : -1;
    if (srv_tx < 0 || srv_rx < 0) {
      status = -errno;
      if (srv_tx >= 0) (void)close(srv_tx);
      if (srv_rx >= 0) (void)close(srv_rx);
      (void)unlink(rx_path);
      (void)unlink(tx_path);
      (void)rmdir(dir_template);
      goto fail;
    }
    status = native_io_transport_pipe_connect(&ch->client, &ch->backend, kind, base_name);
    (void)unlink(rx_path);
    (void)unlink(tx_path);
    (void)rmdir(dir_template);
    if (status != SALTS_OK) {
      (void)close(srv_rx);
      (void)close(srv_tx);
      goto fail;
    }
    status = native_io_transport_adopt_pipe(&ch->server, &ch->backend, (uintptr_t)srv_rx,
                                            (uintptr_t)srv_tx);
    if (status != SALTS_OK) {
      (void)close(srv_rx);
      (void)close(srv_tx);
      goto fail;
    }
    ch->a_read = native_io_transport_read_endpoint(&ch->client);
    ch->a_write = native_io_transport_write_endpoint(&ch->client);
    ch->b_read = native_io_transport_read_endpoint(&ch->server);
    ch->b_write = native_io_transport_write_endpoint(&ch->server);
  }
#endif

  ch->read_kind = NATIVE_IO_OPERATION_PIPE_READ;
  ch->write_kind = NATIVE_IO_OPERATION_PIPE_WRITE;
  return SALTS_OK;

fail:
  if (ch->backend.impl != NULL) {
    (void)native_io_backend_close(&ch->backend);
    native_io_completion events[8];
    size_t count = 0u;
    native_io_backend_stats stats = {0};
    while (native_io_backend_get_stats(&ch->backend, &stats) && stats.active_requests != 0u)
      (void)native_io_backend_observe(&ch->backend, events, 8u, 50u, &count);
    if (native_io_transport_active(&ch->client))
      (void)native_io_transport_close(&ch->client, &ch->backend);
    if (native_io_transport_active(&ch->server))
      (void)native_io_transport_close(&ch->server, &ch->backend);
#if defined(_WIN32)
    if (ipc_pipe_endpoint_valid(&ch->server_pipe))
      (void)ipc_pipe_endpoint_close(&ch->server_pipe);
    if (native_io_endpoint_valid(ch->server_pipe_endpoint))
      (void)native_io_backend_release_pipe(&ch->backend, ch->server_pipe_endpoint);
#endif
    (void)native_io_backend_destroy(&ch->backend);
  }
  return status;
}

static void bench_channel_close(bench_duplex_channel *ch) {
  if (ch->backend.impl == NULL) return;
  (void)native_io_backend_close(&ch->backend);
  native_io_completion events[8];
  size_t count = 0u;
  native_io_backend_stats stats = {0};
  while (native_io_backend_get_stats(&ch->backend, &stats) && stats.active_requests != 0u)
    (void)native_io_backend_observe(&ch->backend, events, 8u, 50u, &count);
  if (native_io_transport_active(&ch->client))
    (void)native_io_transport_close(&ch->client, &ch->backend);
  if (native_io_transport_active(&ch->server))
    (void)native_io_transport_close(&ch->server, &ch->backend);
#if defined(_WIN32)
  if (ipc_pipe_endpoint_valid(&ch->server_pipe))
    (void)ipc_pipe_endpoint_close(&ch->server_pipe);
  if (native_io_endpoint_valid(ch->server_pipe_endpoint)) {
    (void)native_io_backend_release_pipe(&ch->backend, ch->server_pipe_endpoint);
    ch->server_pipe_endpoint = (native_io_endpoint){0};
  }
#endif
  (void)native_io_backend_destroy(&ch->backend);
}

static int bench_direct_one_way(bench_duplex_channel *ch, native_io_endpoint tx_ep,
                                const uint8_t *tx_buf, native_io_endpoint rx_ep, uint8_t *rx_buf,
                                size_t total_bytes) {
  enum { TAG_TX = 1u, TAG_RX = 2u };
  size_t tx_done = 0u;
  size_t rx_done = 0u;
  bool tx_inflight = false;
  bool rx_inflight = false;
  native_io_request req = {0};

  while (tx_done < total_bytes || rx_done < total_bytes) {
    if (!rx_inflight && rx_done < total_bytes) {
      const native_io_operation op = {.kind = ch->read_kind,
                                      .endpoint = rx_ep,
                                      .buffer = rx_buf + rx_done,
                                      .length = total_bytes - rx_done,
                                      .user_data = TAG_RX};
      const int status = native_io_backend_submit(&ch->backend, &op, &req);
      if (status != SALTS_OK) return status;
      rx_inflight = true;
    }
    if (!tx_inflight && tx_done < total_bytes) {
      const native_io_operation op = {.kind = ch->write_kind,
                                      .endpoint = tx_ep,
                                      .buffer = (void *)(tx_buf + tx_done),
                                      .length = total_bytes - tx_done,
                                      .user_data = TAG_TX};
      const int status = native_io_backend_submit(&ch->backend, &op, &req);
      if (status != SALTS_OK) return status;
      tx_inflight = true;
    }
    {
      native_io_completion events[8];
      size_t count = 0u;
      const int status =
          native_io_backend_observe(&ch->backend, events, 8u, BENCH_WAIT_TIMEOUT_MS, &count);
      if (status != SALTS_OK) return status;
      for (size_t i = 0u; i < count; ++i) {
        if (events[i].kind != NATIVE_IO_COMPLETION_OK || events[i].bytes == 0u)
          return events[i].status != SALTS_OK ? events[i].status : SALTS_EIO;
        if (events[i].user_data == TAG_TX) {
          tx_done += events[i].bytes;
          tx_inflight = false;
        } else if (events[i].user_data == TAG_RX) {
          rx_done += events[i].bytes;
          rx_inflight = false;
        } else {
          return SALTS_EPROTO;
        }
      }
    }
  }
  return SALTS_OK;
}

static int bench_direct_ping_pong(bench_duplex_channel *ch, size_t rounds) {
  for (size_t r = 0u; r < rounds; ++r) {
    int status = bench_direct_one_way(ch, ch->a_write, tx_storage[0], ch->b_read, rx_storage[0],
                                      PING_PONG_BYTES);
    if (status != SALTS_OK) return status;
    status = bench_direct_one_way(ch, ch->b_write, rx_storage[0], ch->a_read, rx_storage[1],
                                  PING_PONG_BYTES);
    if (status != SALTS_OK) return status;
  }
  return SALTS_OK;
}

typedef struct bench_coro_ctx {
  bench_duplex_channel *ch;
  size_t rounds_or_bytes;
  int status;
  bool done;
} bench_coro_ctx;

static int bench_coro_transfer_exact(native_io_coroutine *co, native_io_operation_kind kind,
                                     native_io_endpoint ep, uint8_t *buf, size_t length) {
  size_t offset = 0u;
  while (offset < length) {
    native_io_completion ev = {0};
    const native_io_operation op = {
        .kind = kind, .endpoint = ep, .buffer = buf + offset, .length = length - offset};
    const int status = native_io_coroutine_await(co, &op, &ev);
    if (status != SALTS_OK) return status;
    if (ev.kind != NATIVE_IO_COMPLETION_OK || ev.bytes == 0u)
      return ev.status != SALTS_OK ? ev.status : SALTS_EIO;
    offset += ev.bytes;
  }
  return SALTS_OK;
}

static void bench_coro_ping_client(native_io_coroutine *co, void *user) {
  bench_coro_ctx *ctx = (bench_coro_ctx *)user;
  for (size_t r = 0u; r < ctx->rounds_or_bytes; ++r) {
    ctx->status = bench_coro_transfer_exact(co, ctx->ch->write_kind, ctx->ch->a_write,
                                            tx_storage[0], PING_PONG_BYTES);
    if (ctx->status != SALTS_OK) break;
    ctx->status = bench_coro_transfer_exact(co, ctx->ch->read_kind, ctx->ch->a_read, rx_storage[1],
                                            PING_PONG_BYTES);
    if (ctx->status != SALTS_OK) break;
  }
  ctx->done = true;
}

static void bench_coro_pong_server(native_io_coroutine *co, void *user) {
  bench_coro_ctx *ctx = (bench_coro_ctx *)user;
  for (size_t r = 0u; r < ctx->rounds_or_bytes; ++r) {
    ctx->status = bench_coro_transfer_exact(co, ctx->ch->read_kind, ctx->ch->b_read, rx_storage[0],
                                            PING_PONG_BYTES);
    if (ctx->status != SALTS_OK) break;
    ctx->status = bench_coro_transfer_exact(co, ctx->ch->write_kind, ctx->ch->b_write,
                                            rx_storage[0], PING_PONG_BYTES);
    if (ctx->status != SALTS_OK) break;
  }
  ctx->done = true;
}

static int bench_coro_ping_pong(bench_duplex_channel *ch, size_t rounds) {
  bench_coro_ctx client_ctx = {ch, rounds, SALTS_OK, false};
  bench_coro_ctx server_ctx = {ch, rounds, SALTS_OK, false};
  native_io_coroutine_task server_task = {0};
  native_io_coroutine_task client_task = {0};
  int status =
      native_io_backend_spawn_coroutine(&ch->backend, bench_coro_pong_server, &server_ctx,
                                        &server_task);
  if (status != SALTS_OK) return status;
  status = native_io_backend_spawn_coroutine(&ch->backend, bench_coro_ping_client, &client_ctx,
                                             &client_task);
  if (status != SALTS_OK) return status;

  while (!client_ctx.done || !server_ctx.done) {
    native_io_completion events[8];
    size_t count = 0u;
    status = native_io_backend_observe(&ch->backend, events, 8u, BENCH_WAIT_TIMEOUT_MS, &count);
    if (status != SALTS_OK) return status;
  }
  if (client_ctx.status != SALTS_OK) return client_ctx.status;
  return server_ctx.status;
}

static int bench_direct_stream(bench_duplex_channel *ch, size_t total_bytes, size_t pipeline) {
  size_t tx_submitted = 0u;
  size_t rx_completed = 0u;
  size_t tx_completed = 0u;
  size_t tx_inflight = 0u;
  bool rx_busy[STREAM_PIPELINE_DEPTH] = {false};
  native_io_request req = {0};

  while (tx_completed < total_bytes || rx_completed < total_bytes) {
    for (size_t slot = 0u; slot < pipeline && rx_completed < total_bytes; ++slot) {
      if (rx_busy[slot]) continue;
      size_t inflight_rx_cap = 0u;
      for (size_t k = 0u; k < pipeline; ++k)
        if (rx_busy[k]) inflight_rx_cap += STREAM_CHUNK_BYTES;
      if (rx_completed + inflight_rx_cap >= total_bytes) break;
      {
        const size_t rem = total_bytes - (rx_completed + inflight_rx_cap);
        const size_t chunk = rem < STREAM_CHUNK_BYTES ? rem : STREAM_CHUNK_BYTES;
        const native_io_operation op = {.kind = ch->read_kind,
                                        .endpoint = ch->b_read,
                                        .buffer = rx_storage[slot],
                                        .length = chunk,
                                        .user_data = 100u + slot};
        const int status = native_io_backend_submit(&ch->backend, &op, &req);
        if (status != SALTS_OK) return status;
        rx_busy[slot] = true;
      }
    }
    while (tx_inflight < pipeline && tx_submitted < total_bytes) {
      const size_t rem = total_bytes - tx_submitted;
      const size_t chunk = rem < STREAM_CHUNK_BYTES ? rem : STREAM_CHUNK_BYTES;
      const size_t slot = tx_inflight % STREAM_PIPELINE_DEPTH;
      const native_io_operation op = {.kind = ch->write_kind,
                                      .endpoint = ch->a_write,
                                      .buffer = tx_storage[slot],
                                      .length = chunk,
                                      .user_data = 1u};
      const int status = native_io_backend_submit(&ch->backend, &op, &req);
      if (status != SALTS_OK) return status;
      tx_submitted += chunk;
      ++tx_inflight;
    }

    {
      native_io_completion events[BENCH_BACKEND_BATCH];
      size_t count = 0u;
      const int status = native_io_backend_observe(&ch->backend, events, BENCH_BACKEND_BATCH,
                                                   BENCH_WAIT_TIMEOUT_MS, &count);
      if (status != SALTS_OK) return status;
      for (size_t i = 0u; i < count; ++i) {
        if (events[i].kind != NATIVE_IO_COMPLETION_OK || events[i].bytes == 0u)
          return events[i].status != SALTS_OK ? events[i].status : SALTS_EIO;
        if (events[i].user_data == 1u) {
          tx_completed += events[i].bytes;
          --tx_inflight;
        } else if (events[i].user_data >= 100u &&
                   events[i].user_data < 100u + STREAM_PIPELINE_DEPTH) {
          const size_t slot = (size_t)(events[i].user_data - 100u);
          rx_completed += events[i].bytes;
          rx_busy[slot] = false;
        } else {
          return SALTS_EPROTO;
        }
      }
    }
  }
  return SALTS_OK;
}

static void bench_coro_stream_writer(native_io_coroutine *co, void *user) {
  bench_coro_ctx *ctx = (bench_coro_ctx *)user;
  size_t sent = 0u;
  while (sent < ctx->rounds_or_bytes) {
    native_io_completion ev = {0};
    const size_t rem = ctx->rounds_or_bytes - sent;
    const size_t chunk = rem < STREAM_CHUNK_BYTES ? rem : STREAM_CHUNK_BYTES;
    const native_io_operation op = {.kind = ctx->ch->write_kind,
                                    .endpoint = ctx->ch->a_write,
                                    .buffer = tx_storage[0],
                                    .length = chunk};
    ctx->status = native_io_coroutine_await(co, &op, &ev);
    if (ctx->status != SALTS_OK) break;
    if (ev.kind != NATIVE_IO_COMPLETION_OK || ev.bytes == 0u) {
      ctx->status = ev.status != SALTS_OK ? ev.status : SALTS_EIO;
      break;
    }
    sent += ev.bytes;
  }
  ctx->done = true;
}

static void bench_coro_stream_reader(native_io_coroutine *co, void *user) {
  bench_coro_ctx *ctx = (bench_coro_ctx *)user;
  size_t received = 0u;
  while (received < ctx->rounds_or_bytes) {
    native_io_completion ev = {0};
    const size_t rem = ctx->rounds_or_bytes - received;
    const size_t chunk = rem < STREAM_CHUNK_BYTES ? rem : STREAM_CHUNK_BYTES;
    const native_io_operation op = {.kind = ctx->ch->read_kind,
                                    .endpoint = ctx->ch->b_read,
                                    .buffer = rx_storage[0],
                                    .length = chunk};
    ctx->status = native_io_coroutine_await(co, &op, &ev);
    if (ctx->status != SALTS_OK) break;
    if (ev.kind != NATIVE_IO_COMPLETION_OK || ev.bytes == 0u) {
      ctx->status = ev.status != SALTS_OK ? ev.status : SALTS_EIO;
      break;
    }
    received += ev.bytes;
  }
  ctx->done = true;
}

static int bench_coro_stream(bench_duplex_channel *ch, size_t total_bytes) {
  bench_coro_ctx writer_ctx = {ch, total_bytes, SALTS_OK, false};
  bench_coro_ctx reader_ctx = {ch, total_bytes, SALTS_OK, false};
  native_io_coroutine_task reader_task = {0};
  native_io_coroutine_task writer_task = {0};
  int status = native_io_backend_spawn_coroutine(&ch->backend, bench_coro_stream_reader,
                                                 &reader_ctx, &reader_task);
  if (status != SALTS_OK) return status;
  status = native_io_backend_spawn_coroutine(&ch->backend, bench_coro_stream_writer, &writer_ctx,
                                             &writer_task);
  if (status != SALTS_OK) return status;

  while (!writer_ctx.done || !reader_ctx.done) {
    native_io_completion events[BENCH_BACKEND_BATCH];
    size_t count = 0u;
    status = native_io_backend_observe(&ch->backend, events, BENCH_BACKEND_BATCH,
                                       BENCH_WAIT_TIMEOUT_MS, &count);
    if (status != SALTS_OK) return status;
  }
  if (writer_ctx.status != SALTS_OK) return writer_ctx.status;
  return reader_ctx.status;
}

suite("NativeIO loopback TCP vs named pipe and coroutine await") {
  before_all() {
    for (size_t s = 0u; s < STREAM_PIPELINE_DEPTH; ++s) {
      for (size_t i = 0u; i < STREAM_CHUNK_BYTES; ++i)
        tx_storage[s][i] = (uint8_t)((i + s * 17u) & 0xffu);
    }
    check_equal(native_io_network_init(), SALTS_OK);
  }

  after_all() {
    native_io_network_shutdown();
  }

  bench("64-byte ping-pong round-trip latency (direct submit/observe vs coroutine await)") {
    bench_duplex_channel tcp;
    bench_duplex_channel pipe_ch;
    int status = SALTS_OK;

    check_equal(bench_tcp_channel_open(&tcp), SALTS_OK);
    check_equal(bench_pipe_channel_open(&pipe_ch), SALTS_OK);

    check_equal(bench_direct_ping_pong(&tcp, PING_PONG_WARMUP), SALTS_OK);
    check_equal(bench_coro_ping_pong(&tcp, PING_PONG_WARMUP), SALTS_OK);
    check_equal(bench_direct_ping_pong(&pipe_ch, PING_PONG_WARMUP), SALTS_OK);
    check_equal(bench_coro_ping_pong(&pipe_ch, PING_PONG_WARMUP), SALTS_OK);

    benchmark_io("TCP ping-pong (direct submit/observe)", PING_PONG_SAMPLES, PING_PONG_ROUNDS,
                 PING_PONG_ROUNDS * 2u * PING_PONG_BYTES) {
      status = bench_direct_ping_pong(&tcp, PING_PONG_ROUNDS);
    }
    check_equal(status, SALTS_OK);
    check_equal(rx_storage[1], tx_storage[0], PING_PONG_BYTES);

    benchmark_io("TCP ping-pong (coroutine await)", PING_PONG_SAMPLES, PING_PONG_ROUNDS,
                 PING_PONG_ROUNDS * 2u * PING_PONG_BYTES) {
      status = bench_coro_ping_pong(&tcp, PING_PONG_ROUNDS);
    }
    check_equal(status, SALTS_OK);
    check_equal(rx_storage[1], tx_storage[0], PING_PONG_BYTES);

    benchmark_io("Named pipe ping-pong (direct submit/observe)", PING_PONG_SAMPLES,
                 PING_PONG_ROUNDS, PING_PONG_ROUNDS * 2u * PING_PONG_BYTES) {
      status = bench_direct_ping_pong(&pipe_ch, PING_PONG_ROUNDS);
    }
    check_equal(status, SALTS_OK);
    check_equal(rx_storage[1], tx_storage[0], PING_PONG_BYTES);

    benchmark_io("Named pipe ping-pong (coroutine await)", PING_PONG_SAMPLES, PING_PONG_ROUNDS,
                 PING_PONG_ROUNDS * 2u * PING_PONG_BYTES) {
      status = bench_coro_ping_pong(&pipe_ch, PING_PONG_ROUNDS);
    }
    check_equal(status, SALTS_OK);
    check_equal(rx_storage[1], tx_storage[0], PING_PONG_BYTES);

    bench_channel_close(&pipe_ch);
    bench_channel_close(&tcp);
  }

  bench("64-KiB streaming throughput (TCP vs named pipe, direct vs coroutine vs pipelined)") {
    const size_t warmup_bytes = (size_t)STREAM_WARMUP_CHUNKS * STREAM_CHUNK_BYTES;
    const size_t sample_bytes = (size_t)STREAM_CHUNKS * STREAM_CHUNK_BYTES;
    bench_duplex_channel tcp;
    bench_duplex_channel pipe_ch;
    int status = SALTS_OK;

    check_equal(bench_tcp_channel_open(&tcp), SALTS_OK);
    check_equal(bench_pipe_channel_open(&pipe_ch), SALTS_OK);

    check_equal(bench_direct_stream(&tcp, warmup_bytes, 1u), SALTS_OK);
    check_equal(bench_coro_stream(&tcp, warmup_bytes), SALTS_OK);
    check_equal(bench_direct_stream(&tcp, warmup_bytes, STREAM_PIPELINE_DEPTH), SALTS_OK);
    check_equal(bench_direct_stream(&pipe_ch, warmup_bytes, 1u), SALTS_OK);
    check_equal(bench_coro_stream(&pipe_ch, warmup_bytes), SALTS_OK);
    check_equal(bench_direct_stream(&pipe_ch, warmup_bytes, STREAM_PIPELINE_DEPTH), SALTS_OK);

    benchmark_io("TCP 64-KiB stream (1x direct submit/observe)", STREAM_SAMPLES, STREAM_CHUNKS,
                 sample_bytes) {
      status = bench_direct_stream(&tcp, sample_bytes, 1u);
    }
    check_equal(status, SALTS_OK);

    benchmark_io("TCP 64-KiB stream (1x coroutine await)", STREAM_SAMPLES, STREAM_CHUNKS,
                 sample_bytes) {
      status = bench_coro_stream(&tcp, sample_bytes);
    }
    check_equal(status, SALTS_OK);

    benchmark_io("TCP 64-KiB stream (4x pipelined submit/observe)", STREAM_SAMPLES, STREAM_CHUNKS,
                 sample_bytes) {
      status = bench_direct_stream(&tcp, sample_bytes, STREAM_PIPELINE_DEPTH);
    }
    check_equal(status, SALTS_OK);

    benchmark_io("Named pipe 64-KiB stream (1x direct submit/observe)", STREAM_SAMPLES,
                 STREAM_CHUNKS, sample_bytes) {
      status = bench_direct_stream(&pipe_ch, sample_bytes, 1u);
    }
    check_equal(status, SALTS_OK);

    benchmark_io("Named pipe 64-KiB stream (1x coroutine await)", STREAM_SAMPLES, STREAM_CHUNKS,
                 sample_bytes) {
      status = bench_coro_stream(&pipe_ch, sample_bytes);
    }
    check_equal(status, SALTS_OK);

    benchmark_io("Named pipe 64-KiB stream (4x pipelined submit/observe)", STREAM_SAMPLES,
                 STREAM_CHUNKS, sample_bytes) {
      status = bench_direct_stream(&pipe_ch, sample_bytes, STREAM_PIPELINE_DEPTH);
    }
    check_equal(status, SALTS_OK);

    bench_channel_close(&pipe_ch);
    bench_channel_close(&tcp);
  }
}

typedef struct sharded_task_bench_state {
  native_io_sharded *runtime;
  size_t target_shard;
  size_t batch;
  atomic_size_t executed;
  atomic_size_t finalized;
  int status;
} sharded_task_bench_state;

static void sharded_leaf_run(native_io_sharded_context *context, void *arg) {
  sharded_task_bench_state *state = (sharded_task_bench_state *)arg;
  (void)context;
  atomic_fetch_add(&state->executed, 1u);
}

static void sharded_leaf_finalize(void *arg) {
  sharded_task_bench_state *state = (sharded_task_bench_state *)arg;
  atomic_fetch_add(&state->finalized, 1u);
}

static void sharded_batch_driver_run(native_io_sharded_context *context, void *arg) {
  sharded_task_bench_state *state = (sharded_task_bench_state *)arg;
  const native_io_sharded_task leaf = {
      .run = sharded_leaf_run, .finalize = sharded_leaf_finalize, .arg = state};
  (void)context;
  state->status = SALTS_OK;
  for (size_t i = 0u; i < state->batch; ++i) {
    const int status = native_io_sharded_submit_to(state->runtime, state->target_shard, &leaf);
    if (status != SALTS_OK) {
      state->status = status;
      break;
    }
  }
}

typedef struct sharded_owned_io_bench {
  native_io_sharded *runtime;
  uintptr_t tx_socket;
  uintptr_t rx_socket;
  native_io_sharded_endpoint tx_endpoint;
  native_io_sharded_endpoint rx_endpoint;
  uint8_t send_payload[SHARD_OWNED_BYTES];
  uint8_t recv_buffer[SHARD_OWNED_BATCH * SHARD_OWNED_BYTES];
  atomic_size_t terminal_count;
  atomic_size_t finalize_count;
  size_t batch;
  int setup_status;
  int submit_status;
  int drain_status;
} sharded_owned_io_bench;

static void sharded_owned_terminal(native_io_sharded_context *context,
                                   const native_io_sharded_completion *completion, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  (void)context;
  if (completion->kind == NATIVE_IO_COMPLETION_OK && completion->bytes == SHARD_OWNED_BYTES)
    atomic_fetch_add(&bench->terminal_count, 1u);
}

static void sharded_owned_finalize(void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  atomic_fetch_add(&bench->finalize_count, 1u);
}

static void sharded_owned_attach_run(native_io_sharded_context *context, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  bench->setup_status =
      native_io_sharded_context_attach_socket(context, bench->tx_socket, &bench->tx_endpoint);
  if (bench->setup_status != SALTS_OK) return;
  bench->setup_status =
      native_io_sharded_context_attach_socket(context, bench->rx_socket, &bench->rx_endpoint);
}

static void sharded_owned_detach_run(native_io_sharded_context *context, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  if (bench->tx_socket != UINTPTR_MAX) {
    (void)native_io_socket_close(bench->tx_socket);
    bench->tx_socket = UINTPTR_MAX;
  }
  if (bench->rx_socket != UINTPTR_MAX) {
    (void)native_io_socket_close(bench->rx_socket);
    bench->rx_socket = UINTPTR_MAX;
  }
  bench->setup_status = native_io_sharded_context_release_socket(context, bench->tx_endpoint);
  if (bench->setup_status == SALTS_OK)
    bench->setup_status = native_io_sharded_context_release_socket(context, bench->rx_endpoint);
}

static int sharded_owned_drain_on_shard0(native_io_sharded_context *context,
                                         sharded_owned_io_bench *bench) {
  const size_t expected_bytes = bench->batch * SHARD_OWNED_BYTES;
  size_t rx_bytes = 0u;
  bool rx_inflight = false;

  while (rx_bytes < expected_bytes ||
         atomic_load(&bench->finalize_count) < bench->batch) {
    if (!rx_inflight && rx_bytes < expected_bytes) {
      native_io_sharded_request req = {0};
      const native_io_sharded_operation recv_op = {.kind = NATIVE_IO_OPERATION_STREAM_RECV,
                                                   .endpoint = bench->rx_endpoint,
                                                   .buffer = bench->recv_buffer + rx_bytes,
                                                   .length = expected_bytes - rx_bytes,
                                                   .user_data = 77u};
      const int status = native_io_sharded_context_submit(context, &recv_op, &req);
      if (status != SALTS_OK) return status;
      rx_inflight = true;
    }
    {
      native_io_sharded_completion events[BENCH_BACKEND_BATCH];
      size_t count = 0u;
      const int status = native_io_sharded_context_observe(context, events, BENCH_BACKEND_BATCH,
                                                           BENCH_WAIT_TIMEOUT_MS, &count);
      if (status != SALTS_OK) return status;
      for (size_t i = 0u; i < count; ++i) {
        if (events[i].kind != NATIVE_IO_COMPLETION_OK || events[i].bytes == 0u)
          return events[i].status != SALTS_OK ? events[i].status : SALTS_EIO;
        if (!events[i].sharded_owned && events[i].user_data == 77u) {
          rx_bytes += events[i].bytes;
          rx_inflight = false;
        }
      }
    }
  }
  return SALTS_OK;
}

static void sharded_owned_same_shard_run(native_io_sharded_context *context, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  const native_io_sharded_ownership ownership = {
      .terminal = sharded_owned_terminal, .finalize = sharded_owned_finalize, .arg = bench};
  const native_io_sharded_operation send_op = {.kind = NATIVE_IO_OPERATION_STREAM_SEND,
                                               .endpoint = bench->tx_endpoint,
                                               .buffer = bench->send_payload,
                                               .length = SHARD_OWNED_BYTES};
  atomic_store(&bench->terminal_count, 0u);
  atomic_store(&bench->finalize_count, 0u);
  bench->submit_status = SALTS_OK;
  for (size_t i = 0u; i < bench->batch; ++i) {
    const int status =
        native_io_sharded_submit_owned(bench->runtime, &send_op, &ownership, NULL, NULL);
    if (status != SALTS_OK) {
      bench->submit_status = status;
      return;
    }
  }
  bench->drain_status = sharded_owned_drain_on_shard0(context, bench);
}

static void sharded_owned_drain_task_run(native_io_sharded_context *context, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  bench->drain_status = sharded_owned_drain_on_shard0(context, bench);
}

static void sharded_owned_cross_shard_run(native_io_sharded_context *context, void *arg) {
  sharded_owned_io_bench *bench = (sharded_owned_io_bench *)arg;
  const native_io_sharded_ownership ownership = {
      .terminal = sharded_owned_terminal, .finalize = sharded_owned_finalize, .arg = bench};
  const native_io_sharded_operation send_op = {.kind = NATIVE_IO_OPERATION_STREAM_SEND,
                                               .endpoint = bench->tx_endpoint,
                                               .buffer = bench->send_payload,
                                               .length = SHARD_OWNED_BYTES};
  const native_io_sharded_task drain_task = {.run = sharded_owned_drain_task_run, .arg = bench};
  (void)context;
  atomic_store(&bench->terminal_count, 0u);
  atomic_store(&bench->finalize_count, 0u);
  bench->submit_status = SALTS_OK;
  for (size_t i = 0u; i < bench->batch; ++i) {
    const int status =
        native_io_sharded_submit_owned(bench->runtime, &send_op, &ownership, NULL, NULL);
    if (status != SALTS_OK) {
      bench->submit_status = status;
      return;
    }
  }
  bench->submit_status = native_io_sharded_submit_to(bench->runtime, 0u, &drain_task);
}

static int bench_make_connected_tcp_sockets(uintptr_t *out_a, uintptr_t *out_b) {
  const native_io_backend_kind kind = bench_backend_kind();
  native_io_stream_socket_options opts = NATIVE_IO_STREAM_SOCKET_OPTIONS_INIT;
  native_io_socket_address address = {0};
  size_t address_len = 0u;
  uintptr_t listener = UINTPTR_MAX;
  uintptr_t client = UINTPTR_MAX;
  uintptr_t server = UINTPTR_MAX;
  int ready = 0;
  int status;

  *out_a = UINTPTR_MAX;
  *out_b = UINTPTR_MAX;
  opts.nodelay = 1;
  opts.receive_buffer_bytes = 256 * 1024;
  opts.send_buffer_bytes = 256 * 1024;

  status = native_io_socket_create(kind, native_io_socket_domain(NATIVE_IO_SOCKET_IPV4), false,
                                   &listener)
               .status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_listener_prepare(listener, false).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_transport_parse_bind_address("127.0.0.1", 0u, &address, sizeof(address),
                                                  &address_len);
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_bind(listener, &address, address_len).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_listen(listener, 4u).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_query(listener, false, &address, sizeof(address), &address_len).status;
  if (status != SALTS_OK) goto fail;

  status = native_io_socket_create(kind, native_io_socket_domain(NATIVE_IO_SOCKET_IPV4), false,
                                   &client)
               .status;
  if (status == SALTS_OK) status = native_io_socket_close_on_exec(client).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_associate(client, &address, address_len).status;
  if (status != SALTS_OK) goto fail;

  status = native_io_socket_wait(listener, BENCH_WAIT_TIMEOUT_MS, &ready).status;
  if (status != SALTS_OK || !ready) {
    status = status != SALTS_OK ? status : SALTS_ETIMEDOUT;
    goto fail;
  }
  status = native_io_socket_accept(listener, &server, NULL, 0u, NULL).status;
  if (status != SALTS_OK) goto fail;
  status = native_io_socket_nonblocking(client).status;
  if (status == SALTS_OK) status = native_io_socket_nonblocking(server).status;
  if (status == SALTS_OK) status = native_io_socket_close_on_exec(server).status;
  if (status == SALTS_OK) status = native_io_transport_apply_stream_socket_options(client, &opts);
  if (status == SALTS_OK) status = native_io_transport_apply_stream_socket_options(server, &opts);
  if (status != SALTS_OK) goto fail;

  (void)native_io_socket_close(listener);
  *out_a = client;
  *out_b = server;
  return SALTS_OK;

fail:
  if (server != UINTPTR_MAX) (void)native_io_socket_close(server);
  if (client != UINTPTR_MAX) (void)native_io_socket_close(client);
  if (listener != UINTPTR_MAX) (void)native_io_socket_close(listener);
  return status;
}

suite("NativeIO sharded same-shard direct vs cross-shard routing") {
  before_all() {
    check_equal(native_io_network_init(), SALTS_OK);
  }

  after_all() {
    native_io_network_shutdown();
  }

  bench("Task dispatch: same-shard direct vs cross-shard vs external caller") {
    native_io_sharded *runtime = NULL;
    const native_io_sharded_config cfg = {
        .shard_count = 2u,
        .queue_capacity_per_shard = SHARD_QUEUE_CAPACITY,
        .backend = {bench_backend_kind(), 4u, 256u, 32u}};
    sharded_task_bench_state state = {0};
    const native_io_sharded_task driver = {.run = sharded_batch_driver_run, .arg = &state};
    const native_io_sharded_task leaf = {
        .run = sharded_leaf_run, .finalize = sharded_leaf_finalize, .arg = &state};
    native_io_sharded_stats before_stats = NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;
    native_io_sharded_stats after_stats = NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;

    check_equal(native_io_sharded_create(&cfg, &runtime), SALTS_OK);
    state.runtime = runtime;
    state.target_shard = 0u;
    state.batch = SHARD_TASK_BATCH;
    atomic_init(&state.executed, 0u);
    atomic_init(&state.finalized, 0u);

    check_equal(native_io_sharded_submit_to(runtime, 0u, &driver), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    check_equal(native_io_sharded_submit_to(runtime, 1u, &driver), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);

    atomic_store(&state.executed, 0u);
    atomic_store(&state.finalized, 0u);
    check(native_io_sharded_get_stats(runtime, &before_stats));

    benchmark_ops("sharded submit_to (same-shard direct 0->0)", SHARD_TASK_SAMPLES,
                  SHARD_TASK_BATCH) {
      (void)native_io_sharded_submit_to(runtime, 0u, &driver);
      (void)native_io_sharded_wait(runtime);
    }
    check_equal(state.status, SALTS_OK);
    check_equal(atomic_load(&state.executed), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);
    check_equal(atomic_load(&state.finalized), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);
    check(native_io_sharded_get_stats(runtime, &after_stats));
    check_equal(after_stats.same_shard_direct_tasks - before_stats.same_shard_direct_tasks,
                (uint64_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);

    atomic_store(&state.executed, 0u);
    atomic_store(&state.finalized, 0u);
    before_stats = after_stats;

    benchmark_ops("sharded submit_to (cross-shard 1->0)", SHARD_TASK_SAMPLES, SHARD_TASK_BATCH) {
      (void)native_io_sharded_submit_to(runtime, 1u, &driver);
      (void)native_io_sharded_wait(runtime);
    }
    check_equal(state.status, SALTS_OK);
    check_equal(atomic_load(&state.executed), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);
    check_equal(atomic_load(&state.finalized), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);
    after_stats = (native_io_sharded_stats)NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;
    check(native_io_sharded_get_stats(runtime, &after_stats));
    check_equal(after_stats.same_shard_direct_tasks, before_stats.same_shard_direct_tasks);

    atomic_store(&state.executed, 0u);
    atomic_store(&state.finalized, 0u);

    benchmark_ops("sharded submit_to (external thread->0)", SHARD_TASK_SAMPLES, SHARD_TASK_BATCH) {
      for (size_t i = 0u; i < SHARD_TASK_BATCH; ++i)
        (void)native_io_sharded_submit_to(runtime, 0u, &leaf);
      (void)native_io_sharded_wait(runtime);
    }
    check_equal(atomic_load(&state.executed), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);
    check_equal(atomic_load(&state.finalized), (size_t)SHARD_TASK_SAMPLES * SHARD_TASK_BATCH);

    check_equal(native_io_sharded_shutdown(runtime), SALTS_OK);
    check_equal(native_io_sharded_destroy(runtime), SALTS_OK);
  }

  bench("Owned TCP I/O routing: same-shard direct submit_owned vs cross-shard submit_owned") {
    native_io_sharded *runtime = NULL;
    const native_io_sharded_config cfg = {
        .shard_count = 2u,
        .queue_capacity_per_shard = SHARD_QUEUE_CAPACITY,
        .backend = {bench_backend_kind(), 4u, 512u, BENCH_BACKEND_BATCH}};
    sharded_owned_io_bench io_bench = {0};
    const native_io_sharded_task attach_task = {.run = sharded_owned_attach_run, .arg = &io_bench};
    const native_io_sharded_task detach_task = {.run = sharded_owned_detach_run, .arg = &io_bench};
    const native_io_sharded_task same_shard_task = {.run = sharded_owned_same_shard_run,
                                                    .arg = &io_bench};
    const native_io_sharded_task cross_shard_task = {.run = sharded_owned_cross_shard_run,
                                                     .arg = &io_bench};
    native_io_sharded_stats before_stats = NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;
    native_io_sharded_stats after_stats = NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;

    io_bench.tx_socket = UINTPTR_MAX;
    io_bench.rx_socket = UINTPTR_MAX;
    io_bench.batch = SHARD_OWNED_BATCH;
    atomic_init(&io_bench.terminal_count, 0u);
    atomic_init(&io_bench.finalize_count, 0u);
    for (size_t i = 0u; i < SHARD_OWNED_BYTES; ++i)
      io_bench.send_payload[i] = (uint8_t)(0x30u + (i & 0x3fu));

    check_equal(native_io_sharded_create(&cfg, &runtime), SALTS_OK);
    io_bench.runtime = runtime;
    check_equal(bench_make_connected_tcp_sockets(&io_bench.tx_socket, &io_bench.rx_socket),
                SALTS_OK);
    check_equal(native_io_sharded_submit_to(runtime, 0u, &attach_task), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    check_equal(io_bench.setup_status, SALTS_OK);

    /* Warmup both paths outside timed blocks. */
    check_equal(native_io_sharded_submit_to(runtime, 0u, &same_shard_task), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    check_equal(io_bench.submit_status, SALTS_OK);
    check_equal(io_bench.drain_status, SALTS_OK);

    check_equal(native_io_sharded_submit_to(runtime, 1u, &cross_shard_task), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    check_equal(io_bench.submit_status, SALTS_OK);
    check_equal(io_bench.drain_status, SALTS_OK);

    check(native_io_sharded_get_stats(runtime, &before_stats));

    benchmark_io("sharded submit_owned 64B TCP (same-shard 0->0)", SHARD_OWNED_SAMPLES,
                 SHARD_OWNED_BATCH, SHARD_OWNED_BATCH * SHARD_OWNED_BYTES) {
      (void)native_io_sharded_submit_to(runtime, 0u, &same_shard_task);
      (void)native_io_sharded_wait(runtime);
    }
    check_equal(io_bench.submit_status, SALTS_OK);
    check_equal(io_bench.drain_status, SALTS_OK);
    check_equal(atomic_load(&io_bench.terminal_count), (size_t)SHARD_OWNED_BATCH);
    check_equal(atomic_load(&io_bench.finalize_count), (size_t)SHARD_OWNED_BATCH);
    check(native_io_sharded_get_stats(runtime, &after_stats));
    check_equal(after_stats.same_shard_direct_tasks - before_stats.same_shard_direct_tasks,
                (uint64_t)SHARD_OWNED_SAMPLES * SHARD_OWNED_BATCH);

    before_stats = after_stats;

    benchmark_io("sharded submit_owned 64B TCP (cross-shard 1->0)", SHARD_OWNED_SAMPLES,
                 SHARD_OWNED_BATCH, SHARD_OWNED_BATCH * SHARD_OWNED_BYTES) {
      (void)native_io_sharded_submit_to(runtime, 1u, &cross_shard_task);
      (void)native_io_sharded_wait(runtime);
    }
    check_equal(io_bench.submit_status, SALTS_OK);
    check_equal(io_bench.drain_status, SALTS_OK);
    check_equal(atomic_load(&io_bench.terminal_count), (size_t)SHARD_OWNED_BATCH);
    check_equal(atomic_load(&io_bench.finalize_count), (size_t)SHARD_OWNED_BATCH);
    after_stats = (native_io_sharded_stats)NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;
    check(native_io_sharded_get_stats(runtime, &after_stats));
    check_equal(after_stats.same_shard_direct_tasks, before_stats.same_shard_direct_tasks);

    check_equal(native_io_sharded_submit_to(runtime, 0u, &detach_task), SALTS_OK);
    check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    check_equal(io_bench.setup_status, SALTS_OK);
    check_equal(native_io_sharded_shutdown(runtime), SALTS_OK);
    check_equal(native_io_sharded_destroy(runtime), SALTS_OK);
  }
}
