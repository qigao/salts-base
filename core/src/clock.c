#include <core/clock.h>
#include <threads/threads.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <windows.h>
  #include <atomic/atomic.h>
#else
  #include <time.h>
#endif

#ifdef _WIN32
uint64_t hrtime(void) {
  /* QueryPerformanceFrequency is stable, but publishing through a volatile
   * global was still a C data race. Use our ONE Platform Atomic provider.
   * Never fall back to native compiler _Atomic or unsynchronized writes.
   */
  static atomic64 frequency = {0};
  uint64_t f = 0, expected = 0;
  int exchanged = 0;
  LARGE_INTEGER counter;

  if (atomic64_load(&frequency, SALTS_MEMORY_ACQUIRE, &f) != SALTS_OK)
    return 0;
  if (f == 0) {
    LARGE_INTEGER candidate;
    if (!QueryPerformanceFrequency(&candidate) || candidate.QuadPart <= 0)
      return 0;
    if (atomic64_cas(&frequency, &expected,
          (uint64_t)candidate.QuadPart,
          SALTS_MEMORY_ACQ_REL, SALTS_MEMORY_ACQUIRE, &exchanged) != SALTS_OK)
      return 0;
    f = exchanged ? (uint64_t)candidate.QuadPart : expected;
  }

  if (!QueryPerformanceCounter(&counter) || f == 0) return 0;

  uint64_t ticks = (uint64_t)counter.QuadPart;
  uint64_t whole = (ticks / f) * 1000000000ULL;
  uint64_t part = (ticks % f) * 1000000000ULL / f;
  return whole + part;
}

uint64_t realtime_ms(void) {
  FILETIME ft;
  ULARGE_INTEGER value;

  GetSystemTimeAsFileTime(&ft);
  value.LowPart = ft.dwLowDateTime;
  value.HighPart = ft.dwHighDateTime;
  return (value.QuadPart - 116444736000000000ULL) / 10000ULL;
}
#else
uint64_t hrtime(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t realtime_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}
#endif

uint64_t monotonic_ms(void) { return ns_to_ms(hrtime()); }

uint64_t uptime_ms(void) {
  /* Benign race: worst case two threads choose nearly identical start times. */
  static volatile uint64_t start_time = 0;
  uint64_t st = start_time;
  if (st == 0) {
    st = hrtime();
    start_time = st;
  }
  return ns_to_ms(hrtime() - st);
}

// =============================================================================
// Native timer backends
// =============================================================================

static SALTS_THREAD_LOCAL native_timer_t *g_current_timer_callback = NULL;

#ifdef _WIN32
// Windows implementation using CreateTimerQueueTimer (WT_EXECUTEONLYONCE re-arming)

struct native_timer_s {
  SRWLOCK lock;
  CONDITION_VARIABLE cond;
  HANDLE timer_handle;
  native_timer_cb callback;
  void *data;
  uint64_t timeout;
  uint64_t repeat;
  uint64_t due_ms;
  uint64_t generation;
  int active;
  int destroying;
  int deferred_free;
  int callbacks_inflight;
};

static VOID CALLBACK native_timer_callback_win32(PVOID lpParameter, BOOLEAN TimerOrWaitFired) {
  (void)TimerOrWaitFired;
  native_timer_t *timer = (native_timer_t *)lpParameter;
  native_timer_cb cb = NULL;
  uint64_t gen = 0;
  uint64_t repeat = 0;
  uint64_t scheduled_due_ms = 0;
  HANDLE finished_h = NULL;

  if (!timer) {
    return;
  }

  AcquireSRWLockExclusive(&timer->lock);
  finished_h = timer->timer_handle;
  timer->timer_handle = NULL;
  if (finished_h) {
    (void)DeleteTimerQueueTimer(NULL, finished_h, NULL);
  }
  if (!timer->destroying && timer->active && timer->callback != NULL) {
    cb = timer->callback;
    gen = timer->generation;
    repeat = timer->repeat;
    scheduled_due_ms = timer->due_ms;
    if (repeat == 0U) {
      timer->active = 0;
      timer->due_ms = 0U;
    }
    timer->callbacks_inflight++;
  }
  ReleaseSRWLockExclusive(&timer->lock);

  if (!cb) {
    return;
  }

  native_timer_t *prev_cb = g_current_timer_callback;
  g_current_timer_callback = timer;
  cb(timer);
  g_current_timer_callback = prev_cb;

  int do_free = 0;
  AcquireSRWLockExclusive(&timer->lock);
  if (!timer->destroying && timer->active && timer->generation == gen && repeat > 0U &&
      timer->timer_handle == NULL) {
    uint64_t now_ms = monotonic_ms();
    uint64_t next_due_ms = scheduled_due_ms + repeat;
    if (next_due_ms <= now_ms) {
      uint64_t skipped = ((now_ms - scheduled_due_ms) / repeat) + 1U;
      next_due_ms = scheduled_due_ms + skipped * repeat;
    }
    uint64_t delay_ms = next_due_ms > now_ms ? (next_due_ms - now_ms) : 0U;
    if (delay_ms > (uint64_t)UINT32_MAX) {
      delay_ms = (uint64_t)UINT32_MAX;
    }
    timer->due_ms = next_due_ms;
    if (!CreateTimerQueueTimer(&timer->timer_handle, NULL, native_timer_callback_win32, timer,
                               (DWORD)delay_ms, 0, WT_EXECUTEONLYONCE)) {
      timer->timer_handle = NULL;
      timer->active = 0;
    }
  }
  timer->callbacks_inflight--;
  if (timer->deferred_free && timer->callbacks_inflight == 0) {
    do_free = 1;
  } else if (timer->destroying && timer->callbacks_inflight == 0) {
    WakeAllConditionVariable(&timer->cond);
  }
  ReleaseSRWLockExclusive(&timer->lock);

  if (do_free) {
    free(timer);
  }
}

native_timer_t *native_timer_create(void *loop) {
  (void)loop;
  native_timer_t *timer = (native_timer_t *)calloc(1, sizeof(native_timer_t));
  if (!timer) {
    return NULL;
  }

  InitializeSRWLock(&timer->lock);
  InitializeConditionVariable(&timer->cond);
  return timer;
}

void native_timer_destroy(native_timer_t *timer) {
  if (!timer) {
    return;
  }

  native_timer_stop(timer);

  AcquireSRWLockExclusive(&timer->lock);
  timer->destroying = 1;
  timer->active = 0;
  timer->callback = NULL;
  if (g_current_timer_callback == timer) {
    timer->deferred_free = 1;
    ReleaseSRWLockExclusive(&timer->lock);
    return;
  }
  while (timer->callbacks_inflight > 0) {
    SleepConditionVariableSRW(&timer->cond, &timer->lock, INFINITE, 0);
  }
  ReleaseSRWLockExclusive(&timer->lock);

  free(timer);
}

int native_timer_start(native_timer_t *timer, native_timer_cb cb, uint64_t timeout, uint64_t repeat) {
  if (!timer || !cb || timeout > (uint64_t)UINT32_MAX || repeat > (uint64_t)UINT32_MAX) {
    return -1;
  }

  native_timer_stop(timer);

  AcquireSRWLockExclusive(&timer->lock);
  if (timer->destroying) {
    ReleaseSRWLockExclusive(&timer->lock);
    return -1;
  }
  timer->callback = cb;
  timer->timeout = timeout;
  timer->repeat = repeat;
  timer->due_ms = monotonic_ms() + timeout;
  timer->generation++;
  timer->active = 1;

  if (!CreateTimerQueueTimer(&timer->timer_handle, NULL, native_timer_callback_win32,
                             timer, (DWORD)timeout, 0, WT_EXECUTEONLYONCE)) {
    timer->timer_handle = NULL;
    timer->active = 0;
    ReleaseSRWLockExclusive(&timer->lock);
    return -1;
  }
  ReleaseSRWLockExclusive(&timer->lock);
  return 0;
}

int native_timer_stop(native_timer_t *timer) {
  HANDLE h = NULL;

  if (!timer) {
    return 0;
  }

  AcquireSRWLockExclusive(&timer->lock);
  timer->active = 0;
  timer->due_ms = 0U;
  timer->generation++;
  h = timer->timer_handle;
  timer->timer_handle = NULL;
  ReleaseSRWLockExclusive(&timer->lock);

  if (h) {
    HANDLE completion = (g_current_timer_callback == timer) ? NULL : INVALID_HANDLE_VALUE;
    (void)DeleteTimerQueueTimer(NULL, h, completion);
  }
  return 0;
}

#else
// POSIX implementation using a process-local timer manager thread.
//
// Rationale:
// timer_delete(2) specifies that treatment of any pending notification is
// unspecified. The old SIGEV_THREAD backend could therefore free the timer
// object while glibc still had a callback thread pending, which produced
// intermittent use-after-free reports during socket shutdown under ASan/LSan.
//
// The manager below owns all armed POSIX timers, tracks due times with
// CLOCK_MONOTONIC, and spawns a detached worker thread for each firing. This
// preserves the "callback runs off-thread" contract without relying on the
// unspecified lifetime semantics of timer_delete().

  #include <time.h>

struct native_timer_s {
  native_timer_cb callback;
  void *data;
  uint64_t timeout;
  uint64_t repeat;
  uint64_t due_ms;
  int active;
  int destroying;
  int deferred_free;
  int queued;
  int callbacks_inflight;
  sync_mutex_t lock;
  sync_cond_t cond;
  struct native_timer_s *next;
};

typedef struct {
  sync_mutex_t lock;
  sync_cond_t cond;
  native_timer_t *head;
  int initialized;
  int init_failed;
} posix_timer_manager_t;

typedef struct {
  native_timer_t *timer;
  native_timer_cb callback;
} posix_timer_task_t;

static posix_timer_manager_t g_posix_timer_manager;
static sync_once_t g_posix_timer_manager_once = SALTS_ONCE_INIT;

static void posix_timer_queue_remove_locked(native_timer_t *timer) {
  native_timer_t **cursor;

  if (timer == NULL || !timer->queued) {
    return;
  }

  cursor = &g_posix_timer_manager.head;
  while (*cursor != NULL) {
    if (*cursor == timer) {
      *cursor = timer->next;
      timer->next = NULL;
      timer->queued = 0;
      return;
    }
    cursor = &(*cursor)->next;
  }
}

static void posix_timer_queue_insert_locked(native_timer_t *timer) {
  native_timer_t **cursor;

  if (timer == NULL) {
    return;
  }

  posix_timer_queue_remove_locked(timer);
  cursor = &g_posix_timer_manager.head;
  while (*cursor != NULL && (*cursor)->due_ms <= timer->due_ms) {
    cursor = &(*cursor)->next;
  }
  timer->next = *cursor;
  *cursor = timer;
  timer->queued = 1;
}

static void posix_timer_finish_callback(native_timer_t *timer) {
  int do_free = 0;

  if (timer == NULL) {
    return;
  }

  sync_mutex_lock(&timer->lock);
  timer->callbacks_inflight--;
  if (timer->deferred_free && timer->callbacks_inflight == 0) {
    do_free = 1;
  } else if (timer->destroying && timer->callbacks_inflight == 0) {
    sync_cond_signal(&timer->cond);
  }
  sync_mutex_unlock(&timer->lock);

  if (do_free) {
    sync_cond_destroy(&timer->cond);
    sync_mutex_destroy(&timer->lock);
    free(timer);
  }
}

static void posix_timer_callback_thread(void *arg) {
  posix_timer_task_t *task = (posix_timer_task_t *)arg;
  native_timer_t *timer;
  native_timer_cb callback;
  native_timer_t *prev_cb;

  if (task == NULL) {
    return;
  }

  timer = task->timer;
  callback = task->callback;
  free(task);

  if (callback != NULL) {
    prev_cb = g_current_timer_callback;
    g_current_timer_callback = timer;
    callback(timer);
    g_current_timer_callback = prev_cb;
  }
  posix_timer_finish_callback(timer);
}

static void posix_timer_dispatch(native_timer_t *timer, native_timer_cb callback) {
  posix_timer_task_t *task;
  sync_thread_t worker = NULL;

  if (timer == NULL || callback == NULL) {
    posix_timer_finish_callback(timer);
    return;
  }

  task = (posix_timer_task_t *)malloc(sizeof(*task));
  if (task == NULL) {
    posix_timer_finish_callback(timer);
    return;
  }

  task->timer = timer;
  task->callback = callback;
  if (sync_thread_create(&worker, posix_timer_callback_thread, task) != 0) {
    free(task);
    posix_timer_finish_callback(timer);
    return;
  }
  sync_thread_destroy(&worker);
}

static void posix_timer_manager_thread(void *arg) {
  (void)arg;

  for (;;) {
    native_timer_t *timer = NULL;
    native_timer_cb callback = NULL;
    uint64_t now_ms;

    sync_mutex_lock(&g_posix_timer_manager.lock);
    for (;;) {
      uint64_t wait_ms;

      timer = g_posix_timer_manager.head;
      if (timer == NULL) {
        sync_cond_wait(&g_posix_timer_manager.cond, &g_posix_timer_manager.lock);
        continue;
      }

      now_ms = monotonic_ms();
      if (timer->due_ms <= now_ms) {
        break;
      }

      wait_ms = timer->due_ms - now_ms;
      uint64_t wait_ns = wait_ms > (UINT64_MAX / 1000000ULL) ? UINT64_MAX : (wait_ms * 1000000ULL);
      if (sync_cond_timedwait(&g_posix_timer_manager.cond, &g_posix_timer_manager.lock,
                               wait_ns) != 0) {
        continue;
      }
    }

    timer = g_posix_timer_manager.head;
    g_posix_timer_manager.head = timer->next;
    timer->next = NULL;
    timer->queued = 0;

    sync_mutex_lock(&timer->lock);
    if (!timer->destroying && timer->active && timer->callback != NULL) {
      callback = timer->callback;
      timer->callbacks_inflight++;
      if (timer->repeat > 0U) {
        uint64_t next_due_ms = timer->due_ms + timer->repeat;

        if (next_due_ms <= now_ms) {
          uint64_t skipped = ((now_ms - timer->due_ms) / timer->repeat) + 1U;
          next_due_ms = timer->due_ms + skipped * timer->repeat;
        }
        timer->due_ms = next_due_ms;
        posix_timer_queue_insert_locked(timer);
        sync_cond_signal(&g_posix_timer_manager.cond);
      } else {
        timer->active = 0;
        timer->due_ms = 0U;
      }
    }
    sync_mutex_unlock(&timer->lock);
    sync_mutex_unlock(&g_posix_timer_manager.lock);

    if (callback != NULL) {
      posix_timer_dispatch(timer, callback);
    }
  }
}

static void posix_timer_manager_init_once(void) {
  sync_thread_t worker = NULL;

  memset(&g_posix_timer_manager, 0, sizeof(g_posix_timer_manager));
  sync_mutex_init(&g_posix_timer_manager.lock);
  sync_cond_init(&g_posix_timer_manager.cond);
  if (!g_posix_timer_manager.lock || !g_posix_timer_manager.cond) {
    g_posix_timer_manager.init_failed = 1;
    sync_cond_destroy(&g_posix_timer_manager.cond);
    sync_mutex_destroy(&g_posix_timer_manager.lock);
    return;
  }
  if (sync_thread_create(&worker, posix_timer_manager_thread, NULL) != 0) {
    g_posix_timer_manager.init_failed = 1;
    sync_cond_destroy(&g_posix_timer_manager.cond);
    sync_mutex_destroy(&g_posix_timer_manager.lock);
    return;
  }

  sync_thread_destroy(&worker);
  g_posix_timer_manager.initialized = 1;
}

static int posix_timer_manager_ensure_started(void) {
  sync_once(&g_posix_timer_manager_once, posix_timer_manager_init_once);
  return g_posix_timer_manager.initialized && !g_posix_timer_manager.init_failed ? 0
                                                                                             : -1;
}

native_timer_t *native_timer_create(void *loop) {
  (void)loop;
  if (posix_timer_manager_ensure_started() != 0) {
    return NULL;
  }

  native_timer_t *timer = (native_timer_t *)calloc(1, sizeof(native_timer_t));
  if (!timer) {
    return NULL;
  }

  sync_mutex_init(&timer->lock);
  sync_cond_init(&timer->cond);
  if (!timer->lock || !timer->cond) {
    sync_cond_destroy(&timer->cond);
    sync_mutex_destroy(&timer->lock);
    free(timer);
    return NULL;
  }
  return timer;
}

void native_timer_destroy(native_timer_t *timer) {
  if (!timer) {
    return;
  }

  sync_mutex_lock(&g_posix_timer_manager.lock);
  sync_mutex_lock(&timer->lock);
  timer->destroying = 1;
  timer->callback = NULL;
  timer->active = 0;
  timer->due_ms = 0U;
  posix_timer_queue_remove_locked(timer);
  sync_cond_signal(&g_posix_timer_manager.cond);
  sync_mutex_unlock(&g_posix_timer_manager.lock);
  if (g_current_timer_callback == timer) {
    timer->deferred_free = 1;
    sync_mutex_unlock(&timer->lock);
    return;
  }
  while (timer->callbacks_inflight > 0) {
    sync_cond_wait(&timer->cond, &timer->lock);
  }
  sync_mutex_unlock(&timer->lock);

  sync_cond_destroy(&timer->cond);
  sync_mutex_destroy(&timer->lock);
  free(timer);
}

int native_timer_start(native_timer_t *timer, native_timer_cb cb, uint64_t timeout, uint64_t repeat) {
  uint64_t due_ms;
  uint64_t now_ms;

  if (!timer || !cb || timeout > (uint64_t)UINT32_MAX || repeat > (uint64_t)UINT32_MAX) {
    return -1;
  }

  now_ms = monotonic_ms();
  if (timeout > UINT64_MAX - now_ms) {
    return -1;
  }
  due_ms = now_ms + timeout;
  sync_mutex_lock(&g_posix_timer_manager.lock);
  sync_mutex_lock(&timer->lock);
  if (timer->destroying) {
    sync_mutex_unlock(&timer->lock);
    sync_mutex_unlock(&g_posix_timer_manager.lock);
    return -1;
  }
  posix_timer_queue_remove_locked(timer);
  timer->callback = cb;
  timer->timeout = timeout;
  timer->repeat = repeat;
  timer->due_ms = due_ms;
  timer->active = 1;
  posix_timer_queue_insert_locked(timer);
  sync_mutex_unlock(&timer->lock);
  sync_cond_signal(&g_posix_timer_manager.cond);
  sync_mutex_unlock(&g_posix_timer_manager.lock);
  return 0;
}

int native_timer_stop(native_timer_t *timer) {
  if (!timer) {
    return 0;
  }

  sync_mutex_lock(&g_posix_timer_manager.lock);
  sync_mutex_lock(&timer->lock);
  posix_timer_queue_remove_locked(timer);
  timer->active = 0;
  timer->due_ms = 0U;
  sync_mutex_unlock(&timer->lock);
  sync_cond_signal(&g_posix_timer_manager.cond);
  sync_mutex_unlock(&g_posix_timer_manager.lock);
  return 0;
}

#endif

void native_timer_set_data(native_timer_t *timer, void *data) {
  if (timer) {
    timer->data = data;
  }
}

void *native_timer_get_data(native_timer_t *timer) { return timer ? timer->data : NULL; }

uint64_t native_timer_get_repeat(native_timer_t *timer) { return timer ? timer->repeat : 0; }
