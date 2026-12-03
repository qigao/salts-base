#include "thread_backend.h"
#ifndef _WIN32
#include <pthread.h>
#include <stdlib.h>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define SALTS_ONCE_TSAN 1
#endif
#endif

#if defined(__linux__) && !defined(__ANDROID__) && !defined(SALTS_ONCE_TSAN) && !defined(__SANITIZE_THREAD__)
/* The libc once flag has the public four-byte ABI and resets on thread exit. */
_Static_assert(sizeof(pthread_once_t) == sizeof(platform_once), "pthread_once ABI");
_Static_assert(_Alignof(pthread_once_t) == _Alignof(platform_once), "pthread_once alignment");
int platform_call_once(platform_once *flag, platform_once_fn callback) {
    if (!flag || !callback) return SALTS_EINVAL;
    return pthread_once((pthread_once_t *)(void *)&flag->state.value, callback)
        ? SALTS_EINVAL : SALTS_OK;
}
#else
/* Darwin's once object is larger. Bionic and the compiler-rt TSan
 * interceptor publish completion only when the callback returns. A cleanup
 * handler also releases waiting callers when the initializer exits. */
static pthread_mutex_t guard = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
enum { UNSTARTED = 0U, RUNNING = 1U, COMPLETE = 2U };

static void unlock_guard(void *unused) {
    (void)unused;
    if (pthread_mutex_unlock(&guard)) abort();
}
static void publish(platform_once *flag, uint32_t state) {
    if (pthread_mutex_lock(&guard)) abort();
    if (atomic32_store(&flag->state, state, SALTS_MEMORY_RELEASE) != SALTS_OK) abort();
    if (pthread_cond_broadcast(&changed)) abort();
    unlock_guard(NULL);
}
static void abandoned(void *opaque) { publish(opaque, UNSTARTED); }

int platform_call_once(platform_once *flag, platform_once_fn callback) {
    uint32_t state = 0U;
    if (!flag || !callback) return SALTS_EINVAL;
    if (atomic32_load(&flag->state, SALTS_MEMORY_ACQUIRE, &state) != SALTS_OK)
        return SALTS_EINVAL;
    if (state == COMPLETE) return SALTS_OK;

    if (pthread_mutex_lock(&guard)) return SALTS_EINVAL;
    int run;
    pthread_cleanup_push(unlock_guard, NULL);
    for (;;) {
        if (atomic32_load(&flag->state, SALTS_MEMORY_ACQUIRE, &state) != SALTS_OK) abort();
        if (state != RUNNING) break;
        if (pthread_cond_wait(&changed, &guard)) abort();
    }
    run = (state == UNSTARTED);
    if (run) {
        if (atomic32_store(&flag->state, RUNNING, SALTS_MEMORY_RELAXED) != SALTS_OK) abort();
    }
    pthread_cleanup_pop(1);
    if (run) {
        pthread_cleanup_push(abandoned, flag);
        callback();
        pthread_cleanup_pop(0);
        publish(flag, COMPLETE);
    }
    return SALTS_OK;
}
#endif
#endif
