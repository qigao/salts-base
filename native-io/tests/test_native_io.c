#include <native_io.h>
#include <native_io_accept.h>
#include <native_io_sharded.h>
#include <native_io_socket.h>
#include <native_ipc.h>
#include <core/error_codes.h>
#include <tinytest.h>
#include <stdint.h>

static native_io_backend_kind native_backend(void) {
#if defined(_WIN32)
  return NATIVE_IO_BACKEND_IOCP;
#elif defined(__APPLE__)
  return NATIVE_IO_BACKEND_KQUEUE;
#elif defined(__linux__)
  return NATIVE_IO_BACKEND_EPOLL;
#else
  return (native_io_backend_kind)0;
#endif
}

spec("NativeIO backend lifecycle") {
  it("uses the platform native backend without fallback") {
    native_io_backend backend = {0};
    native_io_backend_stats stats = {0};
    native_io_backend_config config = { native_backend(), 2u, 4u, 2u };
    native_io_sharded_endpoint none = {0};
    int status;

    /* A new native platform must implement its owner; never pass vacuously. */
    check(config.kind != 0);
    check(native_io_backend_kind_supported(config.kind));
    check(native_io_backend_kind_model(config.kind) != NATIVE_IO_MODEL_NONE);

    check(!native_io_endpoint_valid((native_io_endpoint){0}));
    check(!native_io_request_valid((native_io_request){0}));
    check(!native_io_sharded_endpoint_valid(none));

    status = native_io_backend_init(&backend, &config);
    check(status == SALTS_OK, "native_io_backend_init status=%d", status);
    check(native_io_backend_get_stats(&backend, &stats));
    check(stats.endpoint_capacity == config.endpoint_capacity);
    check(stats.request_capacity == config.request_capacity);
    check(stats.active_requests == 0u);

    status = native_io_backend_close(&backend);
    check(status == SALTS_OK, "native_io_backend_close status=%d", status);

    status = native_io_backend_destroy(&backend);
    check(status == SALTS_OK, "native_io_backend_destroy status=%d", status);
    check(backend.impl == NULL);
  }
}


spec("NativeIO public accept admission") {
  it("clears invalid admission outputs and never transfers invalid ownership") {
    native_io_backend backend = {0};
    native_io_request request = {1u, 2u};
    uintptr_t transport = 123u;
    check_equal(native_io_internal_submit_stream_accept(NULL,
        (native_io_endpoint){0}, &request), SALTS_EINVAL);
    check_equal(request.slot, 0u);
    check_equal(request.generation, 0u);
    check_equal(native_io_internal_submit_stream_accept(&backend,
        (native_io_endpoint){0}, NULL), SALTS_EINVAL);
    request = (native_io_request){1u, 2u};
    check_equal(native_io_internal_submit_pipe_accept(&backend,
        (native_io_endpoint){1u, 2u}, &request), SALTS_EINVAL);
    check_false(native_io_request_valid(request));
    check_equal(native_io_internal_take_stream_accept(&backend,
        (native_io_request){1u, 2u}, &transport), SALTS_EINVAL);
    check_equal(transport, UINTPTR_MAX);
    check_equal(native_io_internal_take_stream_accept(NULL,
        (native_io_request){0}, NULL), SALTS_EINVAL);
  }

#if !defined(_WIN32)
  it("rejects IOCP pipe acceptance on the local backend") {
    native_io_backend backend = {0};
    const native_io_backend_config config = {native_backend(), 1u, 1u, 1u};
    native_io_request request = {1u, 1u};
    ipc_pipe_endpoint instance;
    ipc_pipe_endpoint_init(&instance);
    check_equal(ipc_named_pipe_create_instance("native-io", SALTS_IPC_PIPE_DUPLEX,
        128u, 128u, &instance), SALTS_ENOTSUP);
    check_false(ipc_pipe_endpoint_valid(&instance));
    check_equal(native_io_backend_init(&backend, &config), SALTS_OK);
    check_equal(native_io_internal_submit_pipe_accept(&backend,
        (native_io_endpoint){1u, 1u}, &request), SALTS_ENOTSUP);
    check_false(native_io_request_valid(request));
    check_equal(native_io_backend_close(&backend), SALTS_OK);
    check_equal(native_io_backend_destroy(&backend), SALTS_OK);
  }
#endif
}

typedef struct sharded_same_shard_probe {
  native_io_sharded *runtime;
  int attach_status;
  int release_status;
  int submit_status;
  int admission_status;
  size_t admission_calls;
  size_t finalize_calls;
  uint8_t payload;
} sharded_same_shard_probe;

static void sharded_probe_finalize(void *arg) {
  sharded_same_shard_probe *probe = (sharded_same_shard_probe *)arg;
  ++probe->finalize_calls;
}

static void sharded_probe_admission(native_io_sharded_context *context, int status,
                                    native_io_sharded_request request, void *arg) {
  sharded_same_shard_probe *probe = (sharded_same_shard_probe *)arg;
  (void)context;
  (void)request;
  probe->admission_status = status;
  ++probe->admission_calls;
}

static void sharded_probe_task(native_io_sharded_context *context, void *arg) {
  sharded_same_shard_probe *probe = (sharded_same_shard_probe *)arg;
  uintptr_t sock = UINTPTR_MAX;
  native_io_sharded_endpoint endpoint = {0};
  const native_io_socket_result created = native_io_socket_create_unattached(
      native_io_socket_domain(NATIVE_IO_SOCKET_IPV4), true, &sock);
  if (created.status != SALTS_OK) {
    probe->attach_status = created.status;
    return;
  }
  probe->attach_status = native_io_sharded_context_attach_socket(context, sock, &endpoint);
  (void)native_io_socket_close(sock);
  if (probe->attach_status != SALTS_OK) return;
  probe->release_status = native_io_sharded_context_release_socket(context, endpoint);
  if (probe->release_status != SALTS_OK) return;
  {
    const native_io_sharded_operation stale_op = {
        .kind = NATIVE_IO_OPERATION_STREAM_SEND,
        .endpoint = endpoint,
        .buffer = &probe->payload,
        .length = 1u};
    const native_io_sharded_ownership ownership = {
        .terminal = NULL, .finalize = sharded_probe_finalize, .arg = probe};
    probe->submit_status = native_io_sharded_submit_owned(
        probe->runtime, &stale_op, &ownership, sharded_probe_admission, probe);
  }
}

spec("NativeIO sharded validation and stats") {
  it("validates backend capacities upfront and rejects file operations") {
    native_io_sharded *runtime = (native_io_sharded *)1;
    native_io_sharded_config invalid = {
        .shard_count = 1u,
        .queue_capacity_per_shard = 2u,
        .backend = {native_backend(), 0u, 4u, 2u}};
    uint8_t byte = 0u;
    const native_io_sharded_endpoint valid_ep = {1u, 0u, 0u, {1u, 1u}};
    const native_io_sharded_operation file_read = {
        .kind = NATIVE_IO_OPERATION_FILE_READ_AT,
        .endpoint = valid_ep,
        .buffer = &byte,
        .length = 1u};
    const native_io_sharded_operation file_write = {
        .kind = NATIVE_IO_OPERATION_FILE_WRITE_AT,
        .endpoint = valid_ep,
        .buffer = &byte,
        .length = 1u};
    const native_io_sharded_operation file_flush = {
        .kind = NATIVE_IO_OPERATION_FILE_FLUSH, .endpoint = valid_ep};

    check_equal(native_io_sharded_create(&invalid, &runtime), SALTS_EINVAL);
    check_null(runtime);

    invalid.backend = (native_io_backend_config){native_backend(), 2u, 2u, 4u};
    check_equal(native_io_sharded_create(&invalid, &runtime), SALTS_EINVAL);
    check_null(runtime);

    invalid.backend = (native_io_backend_config){native_backend(), SIZE_MAX, 4u, 2u};
    check_equal(native_io_sharded_create(&invalid, &runtime), SALTS_ERANGE);
    check_null(runtime);

    invalid.backend = (native_io_backend_config){NATIVE_IO_BACKEND_DARWIN_AIO, 2u, 4u, 2u};
    check_equal(native_io_sharded_create(&invalid, &runtime), SALTS_ENOTSUP);
    check_null(runtime);

    check_false(native_io_sharded_operation_valid(&file_read));
    check_false(native_io_sharded_operation_valid(&file_write));
    check_false(native_io_sharded_operation_valid(&file_flush));
  }

  it("tracks rejected owned submissions and executes same-shard owned submissions directly") {
    native_io_sharded *runtime = NULL;
    const native_io_sharded_config config = {
        .shard_count = 1u,
        .queue_capacity_per_shard = 2u,
        .backend = {native_backend(), 2u, 4u, 2u}};
    sharded_same_shard_probe probe = {0};
    const native_io_sharded_ownership ownership = {
        .terminal = NULL, .finalize = sharded_probe_finalize, .arg = &probe};
    const native_io_sharded_operation foreign_op = {
        .kind = NATIVE_IO_OPERATION_STREAM_SEND,
        .endpoint = {UINT64_MAX, 0u, 0u, {1u, 1u}},
        .buffer = &probe.payload,
        .length = 1u};
    native_io_sharded_stats stats = NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;

    check_equal(native_io_network_init(), SALTS_OK);
    check_equal(native_io_sharded_create(&config, &runtime), SALTS_OK);
    check_not_null(runtime);
    probe.runtime = runtime;

    check_equal(native_io_sharded_submit_owned(runtime, NULL, &ownership, NULL, NULL),
                SALTS_EINVAL);
    check_equal(native_io_sharded_submit_owned(runtime, &foreign_op, &ownership, NULL, NULL),
                SALTS_ENOENT);
    check_equal(probe.finalize_calls, (size_t)0u);

    check(native_io_sharded_get_stats(runtime, &stats));
    check_equal(stats.rejected_tasks, UINT64_C(2));

    {
      const native_io_sharded_task task = {.run = sharded_probe_task, .arg = &probe};
      check_equal(native_io_sharded_submit_to(runtime, 0u, &task), SALTS_OK);
      check_equal(native_io_sharded_wait(runtime), SALTS_OK);
    }

    check_equal(probe.attach_status, SALTS_OK);
    check_equal(probe.release_status, SALTS_OK);
    check_equal(probe.submit_status, SALTS_OK);
    check_equal(probe.admission_calls, (size_t)1u);
    check_equal(probe.admission_status, SALTS_ENOENT);
    check_equal(probe.finalize_calls, (size_t)1u);

    stats = (native_io_sharded_stats)NATIVE_IO_SHARDED_STATS_V1_INITIALIZER;
    check(native_io_sharded_get_stats(runtime, &stats));
    check_equal(stats.same_shard_direct_tasks, UINT64_C(1));
    check_equal(stats.queued_dispatches, UINT64_C(1));

    check_equal(native_io_sharded_shutdown(runtime), SALTS_OK);
    check_equal(native_io_sharded_destroy(runtime), SALTS_OK);
    native_io_network_shutdown();
  }
}
