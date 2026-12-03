/**
 * @file fs.c
 * @brief Salts File System - Synchronous cross-platform I/O, zero dependencies.
 *
 * "Simple, direct, no bullshit."
 * No libuv. Just standard POSIX / Win32 syscalls.
 * Error codes: negative errno values (e.g. -EINVAL, -ENOMEM), mirroring POSIX convention.
 */
#include <file/fs.h>
#ifdef _WIN32
#include <windows.h>
/* Native MSVC CRT has no POSIX ssize_t; use signed pointer width. */
#ifndef _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#define _SSIZE_T_DEFINED
#endif
#endif

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef EOVERFLOW
  #define EOVERFLOW ERANGE
#endif

/* ── Platform headers ─────────────────────────────────────────────────────── */
#ifdef _WIN32
  #include <share.h>
  #include <direct.h>
  #include <fcntl.h>
  #include <io.h>
  #include <sys/stat.h>
  #include <sys/types.h>

  /* POSIX-style open/read/write/close live in <io.h> on MSVC; path ops wrap UTF-8 -> UTF-16 */
  #define native_fs_open    fs_win32_open_utf8
  #define native_fs_read    _read
  #define native_fs_write   _write
  #define native_fs_close   _close
  #define native_fs_lseek   _lseeki64
  #define native_fs_fstat   _fstat64
  #define native_fs_stat_t  struct __stat64
  #define native_fs_ftrunc  _chsize_s
  #define native_fs_fsync   _commit
  #define native_fs_unlink  fs_win32_unlink_utf8
  #define native_fs_chmod   fs_win32_chmod_utf8
  #define native_fs_access  fs_win32_access_utf8

  /* Win32 does not have S_ISxxx macros by default */
  #ifndef S_ISREG
    #define S_ISREG(m)  (((m) & _S_IFMT) == _S_IFREG)
  #endif
  #ifndef S_ISDIR
    #define S_ISDIR(m)  (((m) & _S_IFMT) == _S_IFDIR)
  #endif
  #ifndef S_ISLNK
    #define S_ISLNK(m)  0
  #endif

  /* Time fields: MSVC uses st_atime (time_t), not st_atim (timespec) */
  #define FS_ST_ATIME_SEC(s)  ((s).st_atime)
  #define FS_ST_MTIME_SEC(s)  ((s).st_mtime)
  #define FS_ST_CTIME_SEC(s)  ((s).st_ctime)
  #define FS_ST_XTIME_NSEC    0   /* MSVC stat has no nanosecond field */
  #ifndef SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE
    #define SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE 0x2
  #endif

#else  /* POSIX */
  #include <dirent.h>
  #include <fcntl.h>
  #include <sys/stat.h>
  #include <sys/types.h>
  #include <unistd.h>

  #define native_fs_open    open
  #define native_fs_read    read
  #define native_fs_write   write
  #define native_fs_close   close
  #define native_fs_lseek   lseek
  #define native_fs_fstat   fstat
  #define native_fs_stat_t  struct stat
  #define native_fs_ftrunc  ftruncate
  #define native_fs_fsync   fsync
  #define native_fs_unlink  unlink
  #define native_fs_chmod   chmod
  #define native_fs_access  access

  #if defined(__APPLE__)
    #define FS_ST_ATIME_SEC(s)  ((s).st_atimespec.tv_sec)
    #define FS_ST_MTIME_SEC(s)  ((s).st_mtimespec.tv_sec)
    #define FS_ST_CTIME_SEC(s)  ((s).st_ctimespec.tv_sec)
    #define FS_ST_ATIME_NSEC(s) ((s).st_atimespec.tv_nsec)
    #define FS_ST_MTIME_NSEC(s) ((s).st_mtimespec.tv_nsec)
    #define FS_ST_CTIME_NSEC(s) ((s).st_ctimespec.tv_nsec)
  #else
    #define FS_ST_ATIME_SEC(s)  ((s).st_atim.tv_sec)
    #define FS_ST_MTIME_SEC(s)  ((s).st_mtim.tv_sec)
    #define FS_ST_CTIME_SEC(s)  ((s).st_ctim.tv_sec)
    #define FS_ST_ATIME_NSEC(s) ((s).st_atim.tv_nsec)
    #define FS_ST_MTIME_NSEC(s) ((s).st_mtim.tv_nsec)
    #define FS_ST_CTIME_NSEC(s) ((s).st_ctim.tv_nsec)
  #endif
#endif

struct fs_dir_s {
#ifdef _WIN32
  HANDLE handle;
  WIN32_FIND_DATAW entry;
  char entry_name_utf8[MAX_PATH * 4];
  bool first_pending;
#else
  DIR *handle;
#endif
};

/* Helper: map errno to negative return value */
static inline int err_from_errno(void) { return -errno; }

#ifdef _WIN32
static int err_from_win32(DWORD error) {
  switch (error) {
  case ERROR_FILE_NOT_FOUND:
  case ERROR_PATH_NOT_FOUND:
    return -ENOENT;
  case ERROR_ACCESS_DENIED:
  case ERROR_PRIVILEGE_NOT_HELD:
    return -EACCES;
  case ERROR_ALREADY_EXISTS:
  case ERROR_FILE_EXISTS:
    return -EEXIST;
  case ERROR_INVALID_PARAMETER:
  case ERROR_INVALID_NAME:
  case ERROR_NO_UNICODE_TRANSLATION:
    return -EINVAL;
  case ERROR_DIRECTORY:
    return -ENOTDIR;
  case ERROR_FILENAME_EXCED_RANGE:
    return -ENAMETOOLONG;
  case ERROR_NOT_ENOUGH_MEMORY:
  case ERROR_OUTOFMEMORY:
    return -ENOMEM;
  case ERROR_LOCK_VIOLATION:
  case ERROR_IO_PENDING:
    return -EAGAIN;
  case ERROR_NOT_SAME_DEVICE:
    return -EXDEV;
  default:
    return -EIO;
  }
}

static int fs_utf8_to_wide_rc(const char *path, wchar_t **out_wide) {
  int needed;
  wchar_t *wide;
  if (!path || !out_wide) return -EINVAL;
  *out_wide = NULL;
  needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  if (needed <= 0) return -EINVAL;
  wide = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
  if (!wide) return -ENOMEM;
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, needed) != needed) {
    free(wide);
    return -EINVAL;
  }
  *out_wide = wide;
  return 0;
}

static wchar_t *fs_utf8_to_wide_errno(const char *path) {
  wchar_t *wide = NULL;
  int rc = fs_utf8_to_wide_rc(path, &wide);
  if (rc != 0) {
    errno = -rc;
    return NULL;
  }
  return wide;
}

static int fs_win32_open_utf8(const char *path, int flags, int mode) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int fd = _wopen(wpath, flags, mode);
  int saved = errno;
  free(wpath);
  errno = saved;
  return fd;
}

static int fs_win32_stat64_utf8(const char *path, native_fs_stat_t *st) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _wstat64(wpath, st);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static int fs_win32_unlink_utf8(const char *path) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _wunlink(wpath);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static int fs_win32_chmod_utf8(const char *path, int mode) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _wchmod(wpath, mode);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static int fs_win32_access_utf8(const char *path, int mode) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _waccess(wpath, mode);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static int fs_win32_mkdir_utf8(const char *path) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _wmkdir(wpath);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static int fs_win32_rmdir_utf8(const char *path) {
  wchar_t *wpath = fs_utf8_to_wide_errno(path);
  if (!wpath) return -1;
  int rc = _wrmdir(wpath);
  int saved = errno;
  free(wpath);
  errno = saved;
  return rc;
}

static uint64_t filetime_to_unix_us(const FILETIME *ft) {
  ULARGE_INTEGER t;
  t.LowPart = ft->dwLowDateTime;
  t.HighPart = ft->dwHighDateTime;
  if (t.QuadPart < 116444736000000000ULL) {
    return 0;
  }
  return (t.QuadPart - 116444736000000000ULL) / 10ULL;
}
#endif

static void fs_stat_from_native(const native_fs_stat_t *st, fs_stat_t *out) {
  out->size = (uint64_t)st->st_size;
  out->mode = (int)st->st_mode;
  out->is_file = S_ISREG(st->st_mode) ? true : false;
  out->is_directory = S_ISDIR(st->st_mode) ? true : false;
  out->is_symlink = S_ISLNK(st->st_mode) ? true : false;

#ifdef _WIN32
  out->atime = (uint64_t)st->st_atime * 1000000ULL;
  out->mtime = (uint64_t)st->st_mtime * 1000000ULL;
  out->ctime = (uint64_t)st->st_ctime * 1000000ULL;
#else
  out->atime = (uint64_t)FS_ST_ATIME_SEC(*st) * 1000000ULL + (uint64_t)FS_ST_ATIME_NSEC(*st) / 1000;
  out->mtime = (uint64_t)FS_ST_MTIME_SEC(*st) * 1000000ULL + (uint64_t)FS_ST_MTIME_NSEC(*st) / 1000;
  out->ctime = (uint64_t)FS_ST_CTIME_SEC(*st) * 1000000ULL + (uint64_t)FS_ST_CTIME_NSEC(*st) / 1000;
#endif
}

#ifdef _WIN32
static int fs_lstat_win32(const char *path, fs_stat_t *out) {
  wchar_t *wpath = NULL;
  int rc = fs_utf8_to_wide_rc(path, &wpath);
  if (rc != 0) {
    return rc;
  }
  WIN32_FIND_DATAW data;
  HANDLE find = FindFirstFileW(wpath, &data);
  DWORD err = GetLastError();
  free(wpath);
  if (find == INVALID_HANDLE_VALUE) {
    return err_from_win32(err);
  }
  FindClose(find);

  memset(out, 0, sizeof(*out));
  out->size = ((uint64_t)data.nFileSizeHigh << 32) | (uint64_t)data.nFileSizeLow;
  out->is_directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  out->is_file = !out->is_directory;
  out->is_symlink = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                    data.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
  out->mode = out->is_directory ? _S_IFDIR : _S_IFREG;
  out->mode |= _S_IREAD;
  if ((data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) == 0) {
    out->mode |= _S_IWRITE;
  }
  out->atime = filetime_to_unix_us(&data.ftLastAccessTime);
  out->mtime = filetime_to_unix_us(&data.ftLastWriteTime);
  out->ctime = filetime_to_unix_us(&data.ftCreationTime);
  return 0;
}
#endif

#ifdef _WIN32
#define FS_POSITION_LOCK_SHARDS 64U
static SRWLOCK g_fs_position_locks[FS_POSITION_LOCK_SHARDS];

static inline SRWLOCK *fs_position_lock_for(file_t fd) {
  return &g_fs_position_locks[((unsigned int)fd) & (FS_POSITION_LOCK_SHARDS - 1U)];
}

static inline void fs_lock_position(file_t fd) {
  AcquireSRWLockExclusive(fs_position_lock_for(fd));
}

static inline void fs_unlock_position(file_t fd) {
  ReleaseSRWLockExclusive(fs_position_lock_for(fd));
}
#endif

static inline size_t fs_io_chunk(size_t len) {
  return len > (size_t)INT_MAX ? (size_t)INT_MAX : len;
}

static inline int fs_stream_len_ok(size_t len) {
  return len > (size_t)INT_MAX ? -EOVERFLOW : 0;
}

static ssize_t fs_read_once(file_t fd, char *buf, size_t len) {
  size_t chunk = fs_io_chunk(len);
  for (;;) {
#ifdef _WIN32
    fs_lock_position(fd);
    ssize_t n = native_fs_read(fd, buf, (unsigned int)chunk);
    int e = errno;
    fs_unlock_position(fd);
    errno = e;
#else
    ssize_t n = native_fs_read(fd, buf, chunk);
#endif
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return n;
  }
}

static ssize_t fs_write_once(file_t fd, const char *data, size_t len) {
  size_t chunk = fs_io_chunk(len);
  for (;;) {
#ifdef _WIN32
    fs_lock_position(fd);
    ssize_t n = native_fs_write(fd, data, (unsigned int)chunk);
    int e = errno;
    fs_unlock_position(fd);
    errno = e;
#else
    ssize_t n = native_fs_write(fd, data, chunk);
#endif
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return n;
  }
}

static int fs_write_all(file_t fd, const char *data, size_t len) {
  size_t total = 0;
  while (total < len) {
    ssize_t n = fs_write_once(fd, data + total, len - total);
    if (n < 0) {
      return err_from_errno();
    }
    if (n == 0) {
      return -EIO;
    }
    total += (size_t)n;
  }
  return 0;
}

static int fs_offset_ok(int64_t offset, size_t len) {
  if (offset < 0) {
    return -EINVAL;
  }
  if (len > (size_t)(INT64_MAX - offset)) {
    return -EOVERFLOW;
  }
  return 0;
}

#ifndef _WIN32
static int fs_offset_to_off_t(int64_t offset, off_t *out) {
  off_t converted = (off_t)offset;
  if ((int64_t)converted != offset) {
    return -EOVERFLOW;
  }
  *out = converted;
  return 0;
}
#endif

static ssize_t fs_pread_once(file_t fd, char *buf, size_t len, int64_t offset) {
  size_t chunk = fs_io_chunk(len);
#ifdef _WIN32
  fs_lock_position(fd);
  int64_t saved = _lseeki64(fd, 0, SEEK_CUR);
  if (saved < 0) {
    int e = errno;
    fs_unlock_position(fd);
    errno = e;
    return -1;
  }
  if (_lseeki64(fd, offset, SEEK_SET) < 0) {
    int e = errno;
    _lseeki64(fd, saved, SEEK_SET);
    fs_unlock_position(fd);
    errno = e;
    return -1;
  }
  ssize_t n = native_fs_read(fd, buf, (unsigned int)chunk);
  int e = errno;
  if (_lseeki64(fd, saved, SEEK_SET) < 0 && n >= 0) {
    e = errno;
    n = -1;
  }
  fs_unlock_position(fd);
  errno = e;
  return n;
#else
  off_t pos;
  int rc = fs_offset_to_off_t(offset, &pos);
  if (rc != 0) {
    errno = -rc;
    return -1;
  }
  for (;;) {
    ssize_t n = pread(fd, buf, chunk, pos);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return n;
  }
#endif
}

static ssize_t fs_pwrite_once(file_t fd, const char *data, size_t len,
                                    int64_t offset) {
  size_t chunk = fs_io_chunk(len);
#ifdef _WIN32
  fs_lock_position(fd);
  int64_t saved = _lseeki64(fd, 0, SEEK_CUR);
  if (saved < 0) {
    int e = errno;
    fs_unlock_position(fd);
    errno = e;
    return -1;
  }
  if (_lseeki64(fd, offset, SEEK_SET) < 0) {
    int e = errno;
    _lseeki64(fd, saved, SEEK_SET);
    fs_unlock_position(fd);
    errno = e;
    return -1;
  }
  ssize_t n = native_fs_write(fd, data, (unsigned int)chunk);
  int e = errno;
  if (_lseeki64(fd, saved, SEEK_SET) < 0 && n >= 0) {
    e = errno;
    n = -1;
  }
  fs_unlock_position(fd);
  errno = e;
  return n;
#else
  off_t pos;
  int rc = fs_offset_to_off_t(offset, &pos);
  if (rc != 0) {
    errno = -rc;
    return -1;
  }
  for (;;) {
    ssize_t n = pwrite(fd, data, chunk, pos);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    return n;
  }
#endif
}

static int fs_pwrite_all(file_t fd, const char *data, size_t len, int64_t offset) {
  size_t total = 0;
  int rc = fs_offset_ok(offset, len);
  if (rc != 0) {
    return rc;
  }
  while (total < len) {
    ssize_t n = fs_pwrite_once(fd, data + total, len - total, offset + (int64_t)total);
    if (n < 0) {
      return err_from_errno();
    }
    if (n == 0) {
      return -EIO;
    }
    total += (size_t)n;
  }
  return 0;
}

/* ── Flag translation: SALTS_FS_O_* → native O_* ─────────────────────────── */
static int fs_flags_to_native(int flags) {
  int native = 0;

  /* Access mode: exactly one of RDONLY / WRONLY / RDWR must be set */
  if (flags & SALTS_FS_O_RDWR)
    native |= O_RDWR;
  else if (flags & SALTS_FS_O_WRONLY)
    native |= O_WRONLY;
  else
    native |= O_RDONLY;

  if (flags & SALTS_FS_O_CREAT)
    native |= O_CREAT;
  if (flags & SALTS_FS_O_TRUNC)
    native |= O_TRUNC;
  if (flags & SALTS_FS_O_APPEND)
    native |= O_APPEND;

#ifdef _WIN32
  /* Windows: always open in binary mode to avoid CRLF surprises */
  native |= O_BINARY;
#endif

  return native;
}

/* ── Synchronous File Operations ─────────────────────────────────────────── */

int fs_read_file(const char *path, fs_buf_t *buf) {
  if (!path || !buf) {
    return -EINVAL;
  }

  int fd = native_fs_open(path, O_RDONLY
#ifdef _WIN32
                   | O_BINARY
#endif
                   , 0);
  if (fd < 0) {
    return err_from_errno();
  }

  native_fs_stat_t st;
  if (native_fs_fstat(fd, &st) != 0) {
    int e = err_from_errno();
    native_fs_close(fd);
    return e;
  }
  if (S_ISDIR(st.st_mode)) {
    native_fs_close(fd);
    return -EISDIR;
  }
  if (st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)(SIZE_MAX - 1U)) {
    native_fs_close(fd);
    return -EOVERFLOW;
  }

  size_t cap = st.st_size > 0 ? (size_t)st.st_size : 4096U;
  if (cap > SIZE_MAX - 1U) cap = SIZE_MAX - 1U;
  char *base = (char *)malloc(cap + 1U);
  if (!base) {
    native_fs_close(fd);
    return -ENOMEM;
  }

  size_t total = 0;
  int rc = 0;
  for (;;) {
    if (total == cap) {
      /* Probe one byte first so exact-sized files hit EOF without doubling. */
      if (st.st_size > 0 && total == (size_t)st.st_size) {
        char probe = 0;
        ssize_t pn = fs_read_once(fd, &probe, 1U);
        if (pn < 0) {
          rc = err_from_errno();
          break;
        }
        if (pn == 0) {
          break;
        }
        if (cap >= SIZE_MAX - 1U) {
          rc = -EOVERFLOW;
          break;
        }
        size_t next_cap = cap > (SIZE_MAX - 1U) / 2U ? (SIZE_MAX - 1U) : (cap * 2U);
        if (next_cap < 4096U) next_cap = 4096U;
        char *grown = (char *)realloc(base, next_cap + 1U);
        if (!grown) {
          rc = -ENOMEM;
          break;
        }
        base = grown;
        cap = next_cap;
        base[total++] = probe;
        continue;
      }

      if (cap >= SIZE_MAX - 1U) {
        rc = -EOVERFLOW;
        break;
      }
      size_t next_cap = cap > (SIZE_MAX - 1U) / 2U ? (SIZE_MAX - 1U) : (cap * 2U);
      char *grown = (char *)realloc(base, next_cap + 1U);
      if (!grown) {
        rc = -ENOMEM;
        break;
      }
      base = grown;
      cap = next_cap;
    }

    ssize_t n = fs_read_once(fd, base + total, cap - total);
    if (n < 0) {
      rc = err_from_errno();
      break;
    }
    if (n == 0) {
      break;
    }
    total += (size_t)n;
  }

  int close_rc = native_fs_close(fd);
  if (rc != 0) {
    free(base);
    return rc;
  }
  if (close_rc != 0) {
    int e = err_from_errno();
    free(base);
    return e;
  }

  buf->base = base;
  buf->len = total;
  buf->base[total] = '\0';
  return 0;
}

int fs_write_file(const char *path, const fs_buf_t *buf) {
  if (!path || !buf || (!buf->base && buf->len > 0)) {
    return -EINVAL;
  }

  int fd = native_fs_open(path, O_WRONLY | O_CREAT | O_TRUNC
#ifdef _WIN32
                   | O_BINARY
#endif
                   , SALTS_FS_DEFAULT_MODE);
  if (fd < 0) {
    int e = err_from_errno();
    return e;
  }

  int rc = fs_write_all(fd, buf->base, buf->len);
  int close_rc = native_fs_close(fd);
  if (rc != 0) {
    return rc;
  }
  if (close_rc != 0) {
    return err_from_errno();
  }

  return 0;
}

int fs_stat(const char *path, fs_stat_t *stat_out) {
  if (!path || !stat_out) {
    return -EINVAL;
  }

  native_fs_stat_t st;
#ifdef _WIN32
  if (fs_win32_stat64_utf8(path, &st) != 0) {
#else
  if (stat(path, &st) != 0) {
#endif
    int e = err_from_errno();
    return e;
  }

  fs_stat_from_native(&st, stat_out);

  return 0;
}

int fs_lstat(const char *path, fs_stat_t *stat_out) {
  if (!path || !stat_out) {
    return -EINVAL;
  }

#ifdef _WIN32
  int rc = fs_lstat_win32(path, stat_out);
  if (rc != 0) {
    return rc;
  }
#else
  native_fs_stat_t st;
  if (lstat(path, &st) != 0) {
    int e = err_from_errno();
    return e;
  }
  fs_stat_from_native(&st, stat_out);
#endif

  return 0;
}

int fs_chmod(const char *path, int mode) {
  if (!path) {
    return -EINVAL;
  }
  if (native_fs_chmod(path, mode) != 0) {
    return err_from_errno();
  }
  return 0;
}

int fs_access(const char *path, int mode) {
  if (!path) {
    return -EINVAL;
  }

#ifdef _WIN32
  int native = 0;
  if (mode & SALTS_FS_ACCESS_READ) native |= 4;
  if (mode & SALTS_FS_ACCESS_WRITE) native |= 2;
  if ((mode & ~(SALTS_FS_ACCESS_READ | SALTS_FS_ACCESS_WRITE | SALTS_FS_ACCESS_EXEC)) != 0) {
    return -EINVAL;
  }
#else
  int native = F_OK;
  if ((mode & ~(SALTS_FS_ACCESS_READ | SALTS_FS_ACCESS_WRITE | SALTS_FS_ACCESS_EXEC)) != 0) {
    return -EINVAL;
  }
  if (mode != SALTS_FS_ACCESS_EXISTS) {
    native = 0;
    if (mode & SALTS_FS_ACCESS_READ) native |= R_OK;
    if (mode & SALTS_FS_ACCESS_WRITE) native |= W_OK;
    if (mode & SALTS_FS_ACCESS_EXEC) native |= X_OK;
  }
#endif

  if (native_fs_access(path, native) != 0) {
    return err_from_errno();
  }
  return 0;
}

int fs_symlink(const char *target, const char *link_path, int is_directory) {
  if (!target || !link_path) {
    return -EINVAL;
  }

#ifdef _WIN32
  wchar_t *wtarget = NULL;
  wchar_t *wlink = NULL;
  int rc = fs_utf8_to_wide_rc(target, &wtarget);
  if (rc != 0) return rc;
  rc = fs_utf8_to_wide_rc(link_path, &wlink);
  if (rc != 0) {
    free(wtarget);
    return rc;
  }
  DWORD flags = is_directory ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
  flags |= SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
  BOOL ok = CreateSymbolicLinkW(wlink, wtarget, flags);
  DWORD err = GetLastError();
  free(wlink);
  free(wtarget);
  if (!ok) {
    return err_from_win32(err);
  }
  return 0;
#else
  (void)is_directory;
  if (symlink(target, link_path) != 0) {
    return err_from_errno();
  }
  return 0;
#endif
}

int fs_readlink(const char *path, char *buffer, size_t buffer_size) {
  if (!path || !buffer || buffer_size == 0) {
    return -EINVAL;
  }

#ifdef _WIN32
  wchar_t *wpath = NULL;
  int rc = fs_utf8_to_wide_rc(path, &wpath);
  if (rc != 0) {
    return rc;
  }
  HANDLE h = CreateFileW(wpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                         OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
  DWORD open_err = GetLastError();
  free(wpath);
  if (h == INVALID_HANDLE_VALUE) {
    return err_from_win32(open_err);
  }

  DWORD wcap = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (wcap == 0) {
    DWORD err = GetLastError();
    CloseHandle(h);
    return err_from_win32(err);
  }
  wchar_t *wout = (wchar_t *)malloc(((size_t)wcap + 1U) * sizeof(wchar_t));
  if (!wout) {
    CloseHandle(h);
    return -ENOMEM;
  }
  DWORD wn = GetFinalPathNameByHandleW(h, wout, wcap + 1U, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  DWORD err = GetLastError();
  CloseHandle(h);
  if (wn == 0 || wn > wcap) {
    free(wout);
    return wn == 0 ? err_from_win32(err) : -ENAMETOOLONG;
  }
  wout[wn] = L'\0';
  int utf8_needed = WideCharToMultiByte(CP_UTF8, 0, wout, -1, NULL, 0, NULL, NULL);
  if (utf8_needed <= 0) {
    free(wout);
    return -EIO;
  }
  if ((size_t)utf8_needed > buffer_size) {
    free(wout);
    buffer[0] = '\0';
    return -ENAMETOOLONG;
  }
  WideCharToMultiByte(CP_UTF8, 0, wout, -1, buffer, utf8_needed, NULL, NULL);
  free(wout);
  return utf8_needed - 1;
#else
  ssize_t n = readlink(path, buffer, buffer_size - 1);
  if (n < 0) {
    return err_from_errno();
  }
  if ((size_t)n >= buffer_size - 1) {
    buffer[0] = '\0';
    return -ENAMETOOLONG;
  }
  buffer[n] = '\0';
  return (int)n;
#endif
}

int fs_mkdir(const char *path, int mode) {
  if (!path) {
    return -EINVAL;
  }

#ifdef _WIN32
  (void)mode;
  int err = fs_win32_mkdir_utf8(path);
#else
  int err = mkdir(path, (mode_t)mode);
#endif

  if (err != 0) {
    int e = err_from_errno();
    return e;
  }

  return 0;
}

int fs_rmdir(const char *path) {
  if (!path) {
    return -EINVAL;
  }

#ifdef _WIN32
  int err = fs_win32_rmdir_utf8(path);
#else
  int err = rmdir(path);
#endif

  if (err != 0) {
    int e = err_from_errno();
    return e;
  }

  return 0;
}

static bool fs_dirent_is_dot(const char *name) {
  return name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'));
}

#ifdef _WIN32
static fs_dirent_type_t fs_dirent_type_win32(const WIN32_FIND_DATAW *entry) {
  if ((entry->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
      entry->dwReserved0 == IO_REPARSE_TAG_SYMLINK) {
    return SALTS_FS_DIRENT_SYMLINK;
  }
  if ((entry->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return SALTS_FS_DIRENT_DIRECTORY;
  }
  return SALTS_FS_DIRENT_FILE;
}
#else
#ifdef DT_UNKNOWN
static fs_dirent_type_t fs_dirent_type_posix(unsigned char type) {
#ifdef DT_REG
  if (type == DT_REG) {
    return SALTS_FS_DIRENT_FILE;
  }
#endif
#ifdef DT_DIR
  if (type == DT_DIR) {
    return SALTS_FS_DIRENT_DIRECTORY;
  }
#endif
#ifdef DT_LNK
  if (type == DT_LNK) {
    return SALTS_FS_DIRENT_SYMLINK;
  }
#endif
#ifdef DT_UNKNOWN
  if (type == DT_UNKNOWN) {
    return SALTS_FS_DIRENT_UNKNOWN;
  }
#endif
  return SALTS_FS_DIRENT_OTHER;
}
#endif
#endif

int fs_opendir(const char *path, fs_dir_t **dir_out) {
  if (!dir_out) {
    return -EINVAL;
  }
  *dir_out = NULL;
  if (!path || path[0] == '\0') {
    return -EINVAL;
  }

  fs_dir_t *dir = (fs_dir_t *)calloc(1, sizeof(*dir));
  if (!dir) {
    return -ENOMEM;
  }

#ifdef _WIN32
  size_t path_len = strlen(path);
  bool needs_separator = path[path_len - 1] != '\\' && path[path_len - 1] != '/';
  if (path_len > SIZE_MAX - (needs_separator ? 3u : 2u)) {
    free(dir);
    return -ENAMETOOLONG;
  }

  size_t pattern_size = path_len + (needs_separator ? 3u : 2u);
  char *pattern = (char *)malloc(pattern_size);
  if (!pattern) {
    free(dir);
    return -ENOMEM;
  }
  memcpy(pattern, path, path_len);
  size_t pos = path_len;
  if (needs_separator) {
    pattern[pos++] = '\\';
  }
  pattern[pos++] = '*';
  pattern[pos] = '\0';

  wchar_t *wpattern = NULL;
  int wrc = fs_utf8_to_wide_rc(pattern, &wpattern);
  free(pattern);
  if (wrc != 0) {
    free(dir);
    return wrc;
  }

  dir->handle = FindFirstFileW(wpattern, &dir->entry);
  DWORD error = GetLastError();
  free(wpattern);
  if (dir->handle == INVALID_HANDLE_VALUE) {
    free(dir);
    return err_from_win32(error);
  }
  dir->first_pending = true;
#else
  dir->handle = opendir(path);
  if (!dir->handle) {
    int error = errno;
    free(dir);
    return -error;
  }
#endif

  *dir_out = dir;
  return 0;
}

int fs_readdir(fs_dir_t *dir, fs_dirent_t *entry_out) {
  if (!dir || !entry_out) {
    return -EINVAL;
  }

#ifdef _WIN32
  for (;;) {
    if (dir->first_pending) {
      dir->first_pending = false;
    } else if (!FindNextFileW(dir->handle, &dir->entry)) {
      DWORD error = GetLastError();
      return error == ERROR_NO_MORE_FILES ? 0 : err_from_win32(error);
    }

    int utf8_len = WideCharToMultiByte(CP_UTF8, 0, dir->entry.cFileName, -1,
                                       dir->entry_name_utf8, (int)sizeof(dir->entry_name_utf8),
                                       NULL, NULL);
    if (utf8_len <= 0) {
      return -EIO;
    }
    if (fs_dirent_is_dot(dir->entry_name_utf8)) {
      continue;
    }
    entry_out->name = dir->entry_name_utf8;
    entry_out->type = fs_dirent_type_win32(&dir->entry);
    return 1;
  }
#else
  for (;;) {
    errno = 0;
    struct dirent *entry = readdir(dir->handle);
    if (!entry) {
      return errno == 0 ? 0 : err_from_errno();
    }
    if (fs_dirent_is_dot(entry->d_name)) {
      continue;
    }
    entry_out->name = entry->d_name;
#ifdef DT_UNKNOWN
    entry_out->type = fs_dirent_type_posix(entry->d_type);
#else
    entry_out->type = SALTS_FS_DIRENT_UNKNOWN;
#endif
    return 1;
  }
#endif
}

int fs_closedir(fs_dir_t *dir) {
  if (!dir) {
    return -EINVAL;
  }

#ifdef _WIN32
  BOOL closed = FindClose(dir->handle);
  DWORD error = closed ? ERROR_SUCCESS : GetLastError();
  free(dir);
  return closed ? 0 : err_from_win32(error);
#else
  int closed = closedir(dir->handle);
  int error = errno;
  free(dir);
  return closed == 0 ? 0 : -error;
#endif
}

int fs_unlink(const char *path) {
  if (!path) {
    return -EINVAL;
  }

  if (native_fs_unlink(path) != 0) {
    int e = err_from_errno();
    return e;
  }

  return 0;
}

/* ── Buffer Utilities ────────────────────────────────────────────────────── */

fs_buf_t fs_buf_init(char *base, size_t len) {
  fs_buf_t buf;
  buf.base = base;
  buf.len  = len;
  return buf;
}

void fs_buf_free(fs_buf_t *buf) {
  if (buf && buf->base) {
    free(buf->base);
    buf->base = NULL;
    buf->len  = 0;
  }
}

int fs_get_tmpdir(char *buffer, size_t buffer_size) {
  if (!buffer || buffer_size == 0) {
    return -EINVAL;
  }

#ifdef _WIN32
  wchar_t wtmp[MAX_PATH + 2];
  DWORD wn = GetTempPathW((DWORD)(sizeof(wtmp) / sizeof(wtmp[0])), wtmp);
  if (wn == 0 || wn >= (DWORD)(sizeof(wtmp) / sizeof(wtmp[0]))) {
    return -ERANGE;
  }
  int utf8_needed = WideCharToMultiByte(CP_UTF8, 0, wtmp, -1, NULL, 0, NULL, NULL);
  if (utf8_needed <= 0 || (size_t)utf8_needed > buffer_size) {
    return -ERANGE;
  }
  WideCharToMultiByte(CP_UTF8, 0, wtmp, -1, buffer, utf8_needed, NULL, NULL);
  size_t n = (size_t)(utf8_needed - 1);
  /* Strip trailing backslash for consistency */
  if (n > 1 && buffer[n - 1] == '\\') {
    buffer[n - 1] = '\0';
  }
#else
  const char *tmp = getenv("TMPDIR");
  if (!tmp) tmp = getenv("TMP");
  if (!tmp) tmp = getenv("TEMP");
  if (!tmp) tmp = "/tmp";

  size_t len = strlen(tmp);
  if (len >= buffer_size) {
    return -ERANGE;
  }
  memcpy(buffer, tmp, len + 1);
#endif

  return 0;
}

/* ── Path Utilities ──────────────────────────────────────────────────────── */

bool fs_path_is_absolute(const char *path) {
  if (!path || path[0] == '\0') {
    return false;
  }
#ifdef _WIN32
  return (path[1] == ':' && (path[2] == '\\' || path[2] == '/')) ||
         (path[0] == '\\' && path[1] == '\\');
#else
  return path[0] == '/';
#endif
}

static inline bool fs_is_path_sep(char c) {
#ifdef _WIN32
  return c == '\\' || c == '/';
#else
  return c == '/';
#endif
}

static size_t fs_path_root_len(const char *path, size_t len) {
#ifdef _WIN32
  if (len >= 2 &&
      ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
      path[1] == ':') {
    return (len >= 3 && fs_is_path_sep(path[2])) ? 3U : 2U;
  }
#endif
  if (len >= 1 && fs_is_path_sep(path[0])) {
    return 1U;
  }
  return 0U;
}

int fs_path_join(char *result, size_t result_size, const char *base, const char *path) {
  if (!result || !base || !path || result_size == 0) {
    return -EINVAL;
  }

  size_t base_len = strlen(base);
  size_t path_len = strlen(path);
  bool need_sep   = (base_len > 0 && !fs_is_path_sep(base[base_len - 1]));
  size_t extra    = (need_sep ? 1U : 0U) + 1U;

  if (base_len > SIZE_MAX - extra || path_len > SIZE_MAX - base_len - extra) {
    return -ENAMETOOLONG;
  }

  size_t required = base_len + path_len + extra;
  if (required > result_size) {
    return -ENAMETOOLONG;
  }

  if (base_len > 0) {
    memcpy(result, base, base_len);
  }
  size_t pos = base_len;
  if (need_sep) {
#ifdef _WIN32
    result[pos++] = '\\';
#else
    result[pos++] = '/';
#endif
  }
  if (path_len > 0) {
    memcpy(result + pos, path, path_len);
    pos += path_len;
  }
  result[pos] = '\0';
  return 0;
}

int fs_path_dirname(const char *path, char *dirname, size_t dirname_size) {
  if (!path || !dirname || dirname_size == 0) {
    return -EINVAL;
  }

  size_t path_len = strlen(path);
  if (path_len == 0) {
    if (dirname_size < 2) return -ENAMETOOLONG;
    memcpy(dirname, ".", 2);
    return 0;
  }

  size_t root_len = fs_path_root_len(path, path_len);
  size_t end = path_len;
  while (end > root_len && fs_is_path_sep(path[end - 1])) {
    --end;
  }

  if (end == root_len && root_len > 0) {
    if (root_len + 1 > dirname_size) return -ENAMETOOLONG;
    memcpy(dirname, path, root_len);
    dirname[root_len] = '\0';
    return 0;
  }

  size_t sep_idx = end;
  while (sep_idx > 0 && !fs_is_path_sep(path[sep_idx - 1])) {
    --sep_idx;
  }

  if (sep_idx == 0) {
#ifdef _WIN32
    if (root_len == 2U) {
      if (dirname_size < 3U) return -ENAMETOOLONG;
      memcpy(dirname, path, 2U);
      dirname[2] = '\0';
      return 0;
    }
#endif
    if (dirname_size < 2) return -ENAMETOOLONG;
    memcpy(dirname, ".", 2);
    return 0;
  }

  size_t dlen = sep_idx - 1U;
  while (dlen > root_len && fs_is_path_sep(path[dlen - 1])) {
    --dlen;
  }
  if (dlen < root_len) {
    dlen = root_len;
  }

  if (dlen + 1 > dirname_size) return -ENAMETOOLONG;
  memcpy(dirname, path, dlen);
  dirname[dlen] = '\0';
  return 0;
}

int fs_path_basename(const char *path, char *basename, size_t basename_size) {
  if (!path || !basename || basename_size == 0) {
    return -EINVAL;
  }

  size_t path_len = strlen(path);
  if (path_len == 0) {
    if (basename_size < 2) return -ENAMETOOLONG;
    memcpy(basename, ".", 2);
    return 0;
  }

  size_t root_len = fs_path_root_len(path, path_len);
  size_t end = path_len;
  while (end > root_len && fs_is_path_sep(path[end - 1])) {
    --end;
  }

  if (end == root_len && root_len > 0) {
#ifdef _WIN32
    if (root_len == 2U) {
      if (basename_size < 2) return -ENAMETOOLONG;
      memcpy(basename, ".", 2);
      return 0;
    }
    char root_sep = path[root_len - 1];
#else
    char root_sep = '/';
#endif
    if (basename_size < 2) return -ENAMETOOLONG;
    basename[0] = root_sep;
    basename[1] = '\0';
    return 0;
  }

  size_t start = end;
  while (start > root_len && !fs_is_path_sep(path[start - 1])) {
    --start;
  }

  size_t base_len = end - start;
  if (base_len + 1 > basename_size) return -ENAMETOOLONG;
  memcpy(basename, path + start, base_len);
  basename[base_len] = '\0';
  return 0;
}

/* ── Streaming File Operations ───────────────────────────────────────────── */

file_t fs_open(const char *path, int flags, int mode) {
  if (!path) {
    return SALTS_INVALID_FILE;
  }

  int native_flags = fs_flags_to_native(flags);
  int fd           = native_fs_open(path, native_flags, mode);

  if (fd < 0) {
    return SALTS_INVALID_FILE;
  }

  return (file_t)fd;
}

int fs_ftruncate(file_t fd, int64_t length) {
  if (fd == SALTS_INVALID_FILE) {
    return -EINVAL;
  }

  if (native_fs_ftrunc(fd, length) != 0) {
    return err_from_errno();
  }
  return 0;
}

int fs_read(file_t fd, char *buf, size_t len) {
  if (fd == SALTS_INVALID_FILE || !buf) {
    return -EINVAL;
  }
  int rc = fs_stream_len_ok(len);
  if (rc != 0) {
    return rc;
  }

  ssize_t n = fs_read_once(fd, buf, len);
  if (n < 0) {
    return err_from_errno();
  }
  return (int)n;
}

int fs_pread(file_t fd, char *buf, size_t len, int64_t offset) {
  if (fd == SALTS_INVALID_FILE || !buf) {
    return -EINVAL;
  }
  int rc = fs_stream_len_ok(len);
  if (rc != 0) return rc;
  rc = fs_offset_ok(offset, len);
  if (rc != 0) return rc;

  ssize_t n = fs_pread_once(fd, buf, len, offset);
  if (n < 0) return err_from_errno();
  return (int)n;
}

int fs_pwrite(file_t fd, const char *data, size_t len, int64_t offset) {
  if (fd == SALTS_INVALID_FILE || !data) {
    return -EINVAL;
  }
  int rc = fs_stream_len_ok(len);
  if (rc != 0) return rc;

  rc = fs_pwrite_all(fd, data, len, offset);
  if (rc != 0) return rc;
  return (int)len;
}

int fs_write(file_t fd, const char *data, size_t len) {
  if (fd == SALTS_INVALID_FILE || !data) {
    return -EINVAL;
  }
  int rc = fs_stream_len_ok(len);
  if (rc != 0) return rc;

  rc = fs_write_all(fd, data, len);
  if (rc != 0) return rc;
  return (int)len;
}

int fs_close(file_t fd) {
  if (fd == SALTS_INVALID_FILE) {
    return -EINVAL;
  }

  if (native_fs_close(fd) != 0) {
    return err_from_errno();
  }
  return 0;
}

int fs_fsync(file_t fd) {
  if (fd == SALTS_INVALID_FILE) {
    return -EINVAL;
  }

  if (native_fs_fsync(fd) != 0) {
    return err_from_errno();
  }
  return 0;
}

int fs_lock(file_t fd, int flags, int64_t offset, uint64_t len) {
  if (fd == SALTS_INVALID_FILE || offset < 0) {
    return -EINVAL;
  }
  bool shared = (flags & SALTS_FS_LOCK_SHARED) != 0;
  bool exclusive = (flags & SALTS_FS_LOCK_EXCLUSIVE) != 0;
  if (shared == exclusive || (flags & ~(SALTS_FS_LOCK_SHARED | SALTS_FS_LOCK_EXCLUSIVE |
                                        SALTS_FS_LOCK_NONBLOCK)) != 0) {
    return -EINVAL;
  }

#ifdef _WIN32
  intptr_t os_handle = _get_osfhandle(fd);
  if (os_handle == -1) {
    return -EBADF;
  }
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  uint64_t uoffset = (uint64_t)offset;
  ov.Offset = (DWORD)(uoffset & 0xffffffffu);
  ov.OffsetHigh = (DWORD)(uoffset >> 32);

  uint64_t lock_len = len == 0 ? UINT64_MAX : len;
  DWORD low = (DWORD)(lock_len & 0xffffffffu);
  DWORD high = (DWORD)(lock_len >> 32);
  DWORD lock_flags = 0;
  if (exclusive) lock_flags |= LOCKFILE_EXCLUSIVE_LOCK;
  if (flags & SALTS_FS_LOCK_NONBLOCK) lock_flags |= LOCKFILE_FAIL_IMMEDIATELY;

  if (!LockFileEx((HANDLE)os_handle, lock_flags, 0, low, high, &ov)) {
    return err_from_win32(GetLastError());
  }
  return 0;
#else
  struct flock fl;
  memset(&fl, 0, sizeof(fl));
  fl.l_type = shared ? F_RDLCK : F_WRLCK;
  fl.l_whence = SEEK_SET;
  int rc = fs_offset_to_off_t(offset, &fl.l_start);
  if (rc != 0) return rc;
  if (len == 0) {
    fl.l_len = 0;
  } else if (len > (uint64_t)INT64_MAX || (uint64_t)(off_t)len != len) {
    return -EOVERFLOW;
  } else {
    fl.l_len = (off_t)len;
  }
  if (fcntl(fd, (flags & SALTS_FS_LOCK_NONBLOCK) ? F_SETLK : F_SETLKW, &fl) != 0) {
    return err_from_errno();
  }
  return 0;
#endif
}

int fs_unlock(file_t fd, int64_t offset, uint64_t len) {
  if (fd == SALTS_INVALID_FILE || offset < 0) {
    return -EINVAL;
  }

#ifdef _WIN32
  intptr_t os_handle = _get_osfhandle(fd);
  if (os_handle == -1) {
    return -EBADF;
  }
  OVERLAPPED ov;
  memset(&ov, 0, sizeof(ov));
  uint64_t uoffset = (uint64_t)offset;
  ov.Offset = (DWORD)(uoffset & 0xffffffffu);
  ov.OffsetHigh = (DWORD)(uoffset >> 32);

  uint64_t lock_len = len == 0 ? UINT64_MAX : len;
  DWORD low = (DWORD)(lock_len & 0xffffffffu);
  DWORD high = (DWORD)(lock_len >> 32);
  if (!UnlockFileEx((HANDLE)os_handle, 0, low, high, &ov)) {
    return err_from_win32(GetLastError());
  }
  return 0;
#else
  struct flock fl;
  memset(&fl, 0, sizeof(fl));
  fl.l_type = F_UNLCK;
  fl.l_whence = SEEK_SET;
  int rc = fs_offset_to_off_t(offset, &fl.l_start);
  if (rc != 0) return rc;
  if (len == 0) {
    fl.l_len = 0;
  } else if (len > (uint64_t)INT64_MAX || (uint64_t)(off_t)len != len) {
    return -EOVERFLOW;
  } else {
    fl.l_len = (off_t)len;
  }
  if (fcntl(fd, F_SETLK, &fl) != 0) {
    return err_from_errno();
  }
  return 0;
#endif
}

int fs_rename(const char *old_path, const char *new_path) {
  if (!old_path || !new_path) {
    return -EINVAL;
  }

#ifdef _WIN32
  wchar_t *wold = NULL;
  wchar_t *wnew = NULL;
  int rc = fs_utf8_to_wide_rc(old_path, &wold);
  if (rc != 0) return rc;
  rc = fs_utf8_to_wide_rc(new_path, &wnew);
  if (rc != 0) {
    free(wold);
    return rc;
  }
  BOOL ok = MoveFileExW(wold, wnew, MOVEFILE_REPLACE_EXISTING);
  DWORD err = GetLastError();
  free(wnew);
  free(wold);
  if (!ok) {
    return err_from_win32(err);
  }
#else
  if (rename(old_path, new_path) != 0) {
    return err_from_errno();
  }
#endif
  return 0;
}

int fs_replace_durable(const char *staging_path,
                             const char *destination_path,
                             fs_replace_state_t *state) {
  file_t staging;
  int rc;
#ifndef _WIN32
  char *parent = NULL;
#endif

  if (state == NULL)
    return -EINVAL;
  *state = SALTS_FS_REPLACE_NOT_PUBLISHED;

  if (staging_path == NULL || destination_path == NULL ||
      staging_path[0] == '\0' || destination_path[0] == '\0' ||
      strcmp(staging_path, destination_path) == 0)
    return -EINVAL;

#ifndef _WIN32
  {
    size_t dest_len = strlen(destination_path);
    if (dest_len > SIZE_MAX - 2U)
      return -ENAMETOOLONG;
    parent = (char *)malloc(dest_len + 2U);
    if (!parent)
      return -ENOMEM;
    rc = fs_path_dirname(destination_path, parent, dest_len + 2U);
    if (rc != 0) {
      free(parent);
      return rc;
    }
  }
#endif

  {
    const int native_flags = fs_flags_to_native(SALTS_FS_O_RDWR);
    const int native_fd = native_fs_open(staging_path, native_flags, 0);
    if (native_fd < 0) {
      int open_err = err_from_errno();
#ifndef _WIN32
      free(parent);
#endif
      return open_err;
    }
    staging = (file_t)native_fd;
  }

  rc = fs_fsync(staging);
  if (rc != 0) {
    (void)fs_close(staging);
#ifndef _WIN32
    free(parent);
#endif
    return rc;
  }
  rc = fs_close(staging);
  if (rc != 0) {
#ifndef _WIN32
    free(parent);
#endif
    return rc;
  }

#ifdef _WIN32
  {
    wchar_t *wstaging = NULL;
    wchar_t *wdest = NULL;
    rc = fs_utf8_to_wide_rc(staging_path, &wstaging);
    if (rc != 0) return rc;
    rc = fs_utf8_to_wide_rc(destination_path, &wdest);
    if (rc != 0) {
      free(wstaging);
      return rc;
    }
    BOOL ok = MoveFileExW(wstaging, wdest,
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    DWORD err = GetLastError();
    free(wdest);
    free(wstaging);
    if (!ok)
      return err_from_win32(err);
  }

  *state = SALTS_FS_REPLACE_PUBLISHED_DURABLE;
  return 0;
#else
  if (rename(staging_path, destination_path) != 0) {
    int ren_err = err_from_errno();
    free(parent);
    return ren_err;
  }

  *state = SALTS_FS_REPLACE_DURABILITY_UNKNOWN;

  {
    int dir_flags = O_RDONLY;
    int parent_fd;
#ifdef O_DIRECTORY
    dir_flags |= O_DIRECTORY;
#endif
    parent_fd = open(parent, dir_flags);
    free(parent);
    if (parent_fd < 0)
      return err_from_errno();

    if (fsync(parent_fd) != 0) {
      const int error = err_from_errno();
      (void)close(parent_fd);
      return error;
    }
    (void)close(parent_fd);
  }

  *state = SALTS_FS_REPLACE_PUBLISHED_DURABLE;
  return 0;
#endif
}

int64_t fs_tell(file_t fd) {
  if (fd == SALTS_INVALID_FILE) {
    return -EINVAL;
  }

#ifdef _WIN32
  fs_lock_position(fd);
#endif
  int64_t pos = native_fs_lseek(fd, 0, SEEK_CUR);
  int e = errno;
#ifdef _WIN32
  fs_unlock_position(fd);
#endif
  errno = e;
  if (pos < 0) return err_from_errno();
  return pos;
}

int64_t fs_seek(file_t fd, int64_t offset, int whence) {
  if (fd == SALTS_INVALID_FILE) {
    return -EINVAL;
  }

#ifdef _WIN32
  fs_lock_position(fd);
#endif
  int64_t pos = native_fs_lseek(fd, offset, whence);
  int e = errno;
#ifdef _WIN32
  fs_unlock_position(fd);
#endif
  errno = e;
  if (pos < 0) return err_from_errno();
  return pos;
}
