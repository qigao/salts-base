#ifndef SALTS_NATIVE_IO_WIN32_INTERNAL_H
#define SALTS_NATIVE_IO_WIN32_INTERNAL_H

#if defined(_WIN32)

#include <core/error_codes.h>

#if defined(interface)
  #undef interface
#endif
#include <winsock2.h>
#include <windows.h>
#include <winternl.h>

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>

enum { SALTS_WIN32_FILE_MODE_INFORMATION_CLASS = 16 };

typedef struct salts_win32_file_mode_information {
  ULONG mode;
} salts_win32_file_mode_information;

typedef NTSTATUS(NTAPI *salts_win32_query_file_fn)(
    HANDLE file, PIO_STATUS_BLOCK status, PVOID information, ULONG length,
    FILE_INFORMATION_CLASS information_class);

static inline int native_io_win32_error(DWORD error) {
  if (error == ERROR_SUCCESS || error > (DWORD)INT_MAX) return SALTS_EIO;
  return -(int)error;
}

static inline int native_io_win32_last_error(void) {
  return native_io_win32_error(GetLastError());
}

static inline int native_io_win32_wsa_error(void) {
  return native_io_win32_error((DWORD)WSAGetLastError());
}

static inline int native_io_win32_disable_handle_inherit(HANDLE handle) {
  return SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0u)
             ? SALTS_OK
             : native_io_win32_last_error();
}

static inline int native_io_win32_utf8_to_wide(const char *utf8, WCHAR **out_wide) {
  int count;
  WCHAR *wide;
  if (out_wide == NULL) return SALTS_EINVAL;
  *out_wide = NULL;
  if (utf8 == NULL || utf8[0] == '\0') return SALTS_EINVAL;
  count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
  if (count <= 0) return native_io_win32_last_error();
  if ((size_t)count > SIZE_MAX / sizeof(*wide)) return SALTS_ERANGE;
  wide = (WCHAR *)calloc((size_t)count, sizeof(*wide));
  if (wide == NULL) return SALTS_ENOMEM;
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, count) <= 0) {
    const int status = native_io_win32_last_error();
    free(wide);
    return status;
  }
  *out_wide = wide;
  return SALTS_OK;
}

static inline int native_io_win32_validate_async_handle(HANDLE native_handle) {
  HMODULE native_library;
  salts_win32_query_file_fn query_file;
  IO_STATUS_BLOCK query_status = {0};
  salts_win32_file_mode_information mode = {0};
  NTSTATUS status;
  /* Win32 exposes no public query for the synchronous-open mode retained by a handle. */
  native_library = GetModuleHandleW(L"ntdll.dll");
  if (native_library == NULL) return SALTS_ENOTSUP;
  query_file = (salts_win32_query_file_fn)(void *)GetProcAddress(
      native_library, "NtQueryInformationFile");
  if (query_file == NULL) return SALTS_ENOTSUP;
  status = query_file(native_handle, &query_status, &mode, (ULONG)sizeof(mode),
                      (FILE_INFORMATION_CLASS)SALTS_WIN32_FILE_MODE_INFORMATION_CLASS);
  if (status < 0) return SALTS_EIO;
  if ((mode.mode & (FILE_SYNCHRONOUS_IO_ALERT | FILE_SYNCHRONOUS_IO_NONALERT)) != 0u)
    return SALTS_ENOTSUP;
  return SALTS_OK;
}

static inline int native_io_win32_validate_pipe_handle(HANDLE native_handle) {
  DWORD pipe_flags = 0u;
  if (native_handle == NULL || native_handle == INVALID_HANDLE_VALUE) return SALTS_EINVAL;
  if (GetFileType(native_handle) != FILE_TYPE_PIPE) return SALTS_EINVAL;
  if (!GetNamedPipeInfo(native_handle, &pipe_flags, NULL, NULL, NULL)) {
    const DWORD error = GetLastError();
    if (error != ERROR_ACCESS_DENIED) return native_io_win32_error(error);
  } else if ((pipe_flags & PIPE_TYPE_MESSAGE) != 0u) {
    return SALTS_EINVAL;
  }
  return native_io_win32_validate_async_handle(native_handle);
}

#endif /* defined(_WIN32) */

#endif /* SALTS_NATIVE_IO_WIN32_INTERNAL_H */
