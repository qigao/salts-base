#ifndef SALTS_NATIVE_IO_POSIX_INTERNAL_H
#define SALTS_NATIVE_IO_POSIX_INTERNAL_H

#if !defined(_WIN32)

#include <core/error_codes.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <string.h>

typedef struct native_io_sigpipe_guard {
  sigset_t blocked;
  sigset_t previous;
  bool active;
  bool had_pending;
} native_io_sigpipe_guard;

static inline int native_io_sigpipe_guard_begin(native_io_sigpipe_guard *guard) {
  sigset_t pending;
  int status;
  memset(guard, 0, sizeof(*guard));
  sigemptyset(&guard->blocked);
  sigaddset(&guard->blocked, SIGPIPE);
  status = pthread_sigmask(SIG_BLOCK, &guard->blocked, &guard->previous);
  if (status != 0) return -status;
  guard->active = true;
  if (sigpending(&pending) == 0) guard->had_pending = sigismember(&pending, SIGPIPE) == 1;
  return SALTS_OK;
}

static inline void native_io_sigpipe_guard_end(native_io_sigpipe_guard *guard) {
  sigset_t pending;
  if (guard == NULL || !guard->active) return;
  if (!guard->had_pending && sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
    int signal_number;
    int status;
    do {
      status = sigwait(&guard->blocked, &signal_number);
    } while (status == EINTR);
  }
  (void)pthread_sigmask(SIG_SETMASK, &guard->previous, NULL);
  guard->active = false;
}

static inline int native_io_posix_set_cloexec(int fd) {
  int flags;
  do {
    flags = fcntl(fd, F_GETFD, 0);
  } while (flags < 0 && errno == EINTR);
  if (flags < 0) return -errno;
  if ((flags & FD_CLOEXEC) != 0) return SALTS_OK;
  while (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) != 0) {
    if (errno != EINTR) return -errno;
  }
  return SALTS_OK;
}

static inline int native_io_posix_set_nonblock_cloexec(int fd) {
  int flags;
  int status;
  do {
    flags = fcntl(fd, F_GETFL, 0);
  } while (flags < 0 && errno == EINTR);
  if (flags < 0) return -errno;
  if ((flags & O_NONBLOCK) == 0) {
    while (fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
      if (errno != EINTR) return -errno;
    }
  }
  status = native_io_posix_set_cloexec(fd);
  return status;
}

#endif /* !defined(_WIN32) */

#endif /* SALTS_NATIVE_IO_POSIX_INTERNAL_H */
