#include <native_io.h>
#include <native_ipc.h>
#include "native_io_win32_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef enum ipc_slot_phase {
  SALTS_IPC_SLOT_FREE = 0,
  SALTS_IPC_SLOT_PENDING,
  SALTS_IPC_SLOT_READY_OK,
  SALTS_IPC_SLOT_READY_CANCELLED,
  SALTS_IPC_SLOT_READY_FAILED
} ipc_slot_phase;

typedef struct ipc_slot {
  ipc_slot_phase phase;
  ipc_request_id request_id;
  uintptr_t handle;
  int status;
  uint32_t native_status;
  OVERLAPPED overlapped;
  HANDLE event;
} ipc_slot;

typedef struct ipc_server_impl {
  ipc_slot *slots;
  WCHAR *wide_name;
  size_t capacity;
  size_t active;
  size_t cursor;
  size_t input_buffer_size;
  size_t output_buffer_size;
  ipc_request_id next_request_id;
  ipc_pipe_direction direction;
  ipc_pipe_accept_fn completion;
  void *completion_user;
  uint64_t submitted;
  uint64_t completed;
  uint64_t cancelled;
  uint64_t failed;
  uint64_t rejected_full;
  bool close_requested;
  bool driver_active;
} ipc_server_impl;

static DWORD ipc_server_access(ipc_pipe_direction direction) {
  if (direction == SALTS_IPC_PIPE_READ) return PIPE_ACCESS_INBOUND;
  if (direction == SALTS_IPC_PIPE_WRITE) return PIPE_ACCESS_OUTBOUND;
  return PIPE_ACCESS_DUPLEX;
}

static HANDLE ipc_windows_create_instance(const WCHAR *wide_name, ipc_pipe_direction direction,
                                          size_t input_buffer_size, size_t output_buffer_size) {
  return CreateNamedPipeW(wide_name, ipc_server_access(direction) | FILE_FLAG_OVERLAPPED,
                          PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                          PIPE_UNLIMITED_INSTANCES, (DWORD)output_buffer_size,
                          (DWORD)input_buffer_size, 0u, NULL);
}

int ipc_platform_named_pipe_create_instance(const char *name, ipc_pipe_direction direction,
                                            size_t input_buffer_size, size_t output_buffer_size,
                                            ipc_pipe_endpoint *out_endpoint) {
  WCHAR *wide_name = NULL;
  HANDLE handle;
  int status = native_io_win32_utf8_to_wide(name, &wide_name);
  if (status != SALTS_OK) return status;
  handle = ipc_windows_create_instance(wide_name, direction, input_buffer_size,
                                       output_buffer_size);
  status = handle == INVALID_HANDLE_VALUE ? native_io_win32_last_error() : SALTS_OK;
  free(wide_name);
  if (status != SALTS_OK) return status;
  *out_endpoint = (ipc_pipe_endpoint){(uintptr_t)handle, NATIVE_IO_PIPE_ENDPOINT_ASYNC_CAPABLE};
  return SALTS_OK;
}

static DWORD ipc_client_access(ipc_pipe_direction direction) {
  DWORD access = 0u;
  if ((direction & SALTS_IPC_PIPE_READ) != 0u) access |= GENERIC_READ;
  if ((direction & SALTS_IPC_PIPE_WRITE) != 0u) access |= GENERIC_WRITE | FILE_READ_ATTRIBUTES;
  return access;
}

static void ipc_slot_release(ipc_slot *slot, bool close_handle) {
  if (close_handle && slot->handle != UINTPTR_MAX) (void)CloseHandle((HANDLE)slot->handle);
  if (slot->event != NULL) (void)CloseHandle(slot->event);
  memset(slot, 0, sizeof(*slot));
  slot->handle = UINTPTR_MAX;
}

static void ipc_slot_poll(ipc_slot *slot) {
  DWORD bytes = 0u;
  DWORD error;
  if (slot->phase != SALTS_IPC_SLOT_PENDING ||
      WaitForSingleObject(slot->event, 0u) != WAIT_OBJECT_0)
    return;
  if (GetOverlappedResult((HANDLE)slot->handle, &slot->overlapped, &bytes, FALSE)) {
    slot->phase = SALTS_IPC_SLOT_READY_OK;
    return;
  }
  error = GetLastError();
  if (error == ERROR_IO_INCOMPLETE) return;
  slot->native_status = error;
  if (error == ERROR_OPERATION_ABORTED) {
    slot->phase = SALTS_IPC_SLOT_READY_CANCELLED;
    slot->status = SALTS_ECANCELED;
  } else {
    slot->phase = SALTS_IPC_SLOT_READY_FAILED;
    slot->status = native_io_win32_error(error);
  }
}

bool ipc_platform_capability_supported(ipc_pipe_capability capability) {
  return capability == SALTS_IPC_WINDOWS_SERVER_ACCEPT ||
         capability == SALTS_IPC_WINDOWS_CLIENT_CONNECT;
}

int ipc_platform_endpoint_close(uintptr_t handle) {
  return CloseHandle((HANDLE)handle) ? SALTS_OK : native_io_win32_last_error();
}

int ipc_platform_server_init(ipc_pipe_server *server,
                                   const ipc_pipe_server_config *config) {
  ipc_server_impl *impl;
  size_t index;
  int status;
  if (config->request_capacity > SIZE_MAX / sizeof(ipc_slot)) return SALTS_ERANGE;
  impl = (ipc_server_impl *)calloc(1u, sizeof(*impl));
  if (impl == NULL) return SALTS_ENOMEM;
  impl->slots = (ipc_slot *)calloc(config->request_capacity, sizeof(*impl->slots));
  if (impl->slots == NULL) {
    free(impl);
    return SALTS_ENOMEM;
  }
  status = native_io_win32_utf8_to_wide(config->name, &impl->wide_name);
  if (status != SALTS_OK) {
    free(impl->slots);
    free(impl);
    return status;
  }
  impl->capacity = config->request_capacity;
  impl->input_buffer_size = config->input_buffer_size;
  impl->output_buffer_size = config->output_buffer_size;
  impl->direction = config->direction;
  impl->completion = config->completion;
  impl->completion_user = config->completion_user;
  impl->next_request_id = 1u;
  for (index = 0u; index < impl->capacity; ++index)
    impl->slots[index].handle = UINTPTR_MAX;
  server->impl = impl;
  return SALTS_OK;
}

int ipc_platform_server_try_accept(ipc_pipe_server *server,
                                         ipc_request_id *out_request_id) {
  ipc_server_impl *impl = (ipc_server_impl *)server->impl;
  ipc_slot *slot = NULL;
  HANDLE handle;
  DWORD error;
  size_t index;
  if (impl->close_requested) return SALTS_ESHUTDOWN;
  if (impl->active == impl->capacity) {
    ++impl->rejected_full;
    return SALTS_ENOBUFS;
  }
  if (impl->next_request_id == 0u) return SALTS_ERANGE;
  for (index = 0u; index < impl->capacity; ++index) {
    if (impl->slots[index].phase == SALTS_IPC_SLOT_FREE) {
      slot = &impl->slots[index];
      break;
    }
  }
  if (slot == NULL) {
    ++impl->rejected_full;
    return SALTS_ENOBUFS;
  }
  slot->event = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (slot->event == NULL) return native_io_win32_last_error();
  memset(&slot->overlapped, 0, sizeof(slot->overlapped));
  slot->overlapped.hEvent = slot->event;
  handle = ipc_windows_create_instance(impl->wide_name, impl->direction, impl->input_buffer_size,
                                       impl->output_buffer_size);
  if (handle == INVALID_HANDLE_VALUE) {
    error = GetLastError();
    ipc_slot_release(slot, false);
    return native_io_win32_error(error);
  }
  slot->handle = (uintptr_t)handle;
  slot->request_id = impl->next_request_id++;
  if (ConnectNamedPipe(handle, &slot->overlapped)) {
    slot->phase = SALTS_IPC_SLOT_READY_OK;
  } else {
    error = GetLastError();
    if (error == ERROR_IO_PENDING) slot->phase = SALTS_IPC_SLOT_PENDING;
    else if (error == ERROR_PIPE_CONNECTED) slot->phase = SALTS_IPC_SLOT_READY_OK;
    else {
      ipc_slot_release(slot, true);
      return native_io_win32_error(error);
    }
  }
  ++impl->active;
  ++impl->submitted;
  *out_request_id = slot->request_id;
  return SALTS_OK;
}

int ipc_platform_server_cancel(ipc_pipe_server *server,
                                     ipc_request_id request_id) {
  ipc_server_impl *impl = (ipc_server_impl *)server->impl;
  size_t index;
  for (index = 0u; index < impl->capacity; ++index) {
    ipc_slot *slot = &impl->slots[index];
    DWORD error;
    if (slot->request_id != request_id || slot->phase == SALTS_IPC_SLOT_FREE) continue;
    ipc_slot_poll(slot);
    if (slot->phase != SALTS_IPC_SLOT_PENDING) return SALTS_EALREADY;
    if (CancelIoEx((HANDLE)slot->handle, &slot->overlapped)) return SALTS_OK;
    error = GetLastError();
    return error == ERROR_NOT_FOUND ? SALTS_OK : native_io_win32_error(error);
  }
  return SALTS_ENOENT;
}

int ipc_platform_server_observe(ipc_pipe_server *server, size_t max_events,
                                      size_t *out_count) {
  ipc_server_impl *impl = (ipc_server_impl *)server->impl;
  size_t visited = 0u;
  if (impl->driver_active) return SALTS_EBUSY;
  impl->driver_active = true;
  while (*out_count < max_events && visited < impl->capacity) {
    ipc_slot *slot = &impl->slots[impl->cursor];
    impl->cursor = (impl->cursor + 1u) % impl->capacity;
    ++visited;
    ipc_slot_poll(slot);
    if (slot->phase == SALTS_IPC_SLOT_READY_OK || slot->phase == SALTS_IPC_SLOT_READY_CANCELLED ||
        slot->phase == SALTS_IPC_SLOT_READY_FAILED) {
      ipc_completion completion = {slot->request_id, SALTS_IPC_COMPLETION_OK, SALTS_OK, 0u};
      ipc_pipe_endpoint endpoint;
      const ipc_slot_phase phase = slot->phase;
      ipc_pipe_endpoint_init(&endpoint);
      if (phase == SALTS_IPC_SLOT_READY_OK) {
        endpoint.handle = slot->handle;
        endpoint.native_io_flags = NATIVE_IO_PIPE_ENDPOINT_ASYNC_CAPABLE;
        slot->handle = UINTPTR_MAX;
      } else if (phase == SALTS_IPC_SLOT_READY_CANCELLED) {
        completion.kind = SALTS_IPC_COMPLETION_CANCELLED;
        completion.status = slot->status;
        completion.native_status = slot->native_status;
        ++impl->cancelled;
      } else {
        completion.kind = SALTS_IPC_COMPLETION_FAILED;
        completion.status = slot->status;
        completion.native_status = slot->native_status;
        ++impl->failed;
      }
      ++impl->completed;
      ipc_slot_release(slot, true);
      --impl->active;
      ++*out_count;
      impl->completion(impl->completion_user, &completion, endpoint);
    }
  }
  impl->driver_active = false;
  return SALTS_OK;
}

int ipc_platform_server_close(ipc_pipe_server *server) {
  ipc_server_impl *impl = (ipc_server_impl *)server->impl;
  size_t index;
  int first_status = SALTS_OK;
  if (impl->driver_active) return SALTS_EBUSY;
  impl->close_requested = true;
  for (index = 0u; index < impl->capacity; ++index) {
    ipc_slot *slot = &impl->slots[index];
    ipc_slot_poll(slot);
    if (slot->phase == SALTS_IPC_SLOT_PENDING) {
      const int status = ipc_platform_server_cancel(server, slot->request_id);
      if (status != SALTS_OK && status != SALTS_EALREADY && first_status == SALTS_OK)
        first_status = status;
    }
  }
  return first_status;
}

int ipc_platform_server_wait_sources(const ipc_pipe_server *server,
                                           uintptr_t *out_handles, size_t capacity,
                                           size_t *out_count, bool *out_ready) {
  const ipc_server_impl *impl = (const ipc_server_impl *)server->impl;
  size_t count = 0u;
  if (impl->driver_active) return SALTS_EBUSY;
  for (size_t index = 0u; index < impl->capacity; ++index) {
    const ipc_slot *slot = &impl->slots[index];
    if (slot->phase == SALTS_IPC_SLOT_PENDING) ++count;
    else if (slot->phase != SALTS_IPC_SLOT_FREE) *out_ready = true;
  }
  *out_count = count;
  if (count > capacity) return SALTS_ENOBUFS;
  count = 0u;
  for (size_t index = 0u; index < impl->capacity; ++index) {
    const ipc_slot *slot = &impl->slots[index];
    if (slot->phase == SALTS_IPC_SLOT_PENDING) out_handles[count++] = (uintptr_t)slot->event;
  }
  return SALTS_OK;
}

bool ipc_platform_server_is_quiescent(const ipc_pipe_server *server) {
  const ipc_server_impl *impl = (const ipc_server_impl *)server->impl;
  return impl->close_requested && impl->active == 0u;
}

bool ipc_platform_server_get_stats(const ipc_pipe_server *server,
                                         ipc_pipe_server_stats *out_stats) {
  const ipc_server_impl *impl = (const ipc_server_impl *)server->impl;
  *out_stats = (ipc_pipe_server_stats){
      impl->capacity,  impl->active, impl->submitted,     impl->completed,
      impl->cancelled, impl->failed, impl->rejected_full, !impl->close_requested};
  return true;
}

int ipc_platform_server_destroy(ipc_pipe_server *server) {
  ipc_server_impl *impl = (ipc_server_impl *)server->impl;
  if (!impl->close_requested || impl->active != 0u || impl->driver_active) return SALTS_EBUSY;
  free(impl->wide_name);
  free(impl->slots);
  free(impl);
  server->impl = NULL;
  return SALTS_OK;
}

int ipc_platform_named_pipe_connect(const char *name, ipc_pipe_direction direction,
                                          ipc_pipe_endpoint *out_endpoint) {
  WCHAR *wide_name = NULL;
  HANDLE handle;
  int status = native_io_win32_utf8_to_wide(name, &wide_name);
  if (status != SALTS_OK) return status;
  handle = CreateFileW(wide_name, ipc_client_access(direction), 0u, NULL, OPEN_EXISTING,
                       FILE_FLAG_OVERLAPPED, NULL);
  free(wide_name);
  if (handle == INVALID_HANDLE_VALUE) {
    DWORD error = GetLastError();
    if (error == ERROR_PIPE_BUSY) return SALTS_EBUSY;
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return SALTS_ENOENT;
    return native_io_win32_error(error);
  }
  /* CreateFile also opens regular files; only a pipe may become an IPC endpoint. */
  if (GetFileType(handle) != FILE_TYPE_PIPE) {
    (void)CloseHandle(handle);
    return SALTS_ENOTSUP;
  }
  out_endpoint->handle = (uintptr_t)handle;
  out_endpoint->native_io_flags = NATIVE_IO_PIPE_ENDPOINT_ASYNC_CAPABLE;
  return SALTS_OK;
}

int ipc_platform_fifo_open(const char *path, ipc_pipe_direction direction,
                                 ipc_pipe_endpoint *out_endpoint) {
  (void)path;
  (void)direction;
  (void)out_endpoint;
  return SALTS_ENOTSUP;
}
