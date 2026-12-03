/*
 * Copyright © 2021 Jeremiah Ikosin
 * Distributed under the terms of the MIT license.
 */

#include "core/cxmem.h"

#include <stdint.h>
#include <string.h>

#define _CXML_FATAL_ERROR "CXMLFatalError... Not enough memory.\n"
#define CXML_FAILURE_MESSAGE_CAPACITY 256u
#define CXML_ARENA_MIN_SLAB_CAP 4064u
#define CXML_ARENA_MAX_SLAB_CAP 16352u

#if defined(_MSC_VER)
#define CXML_THREAD_LOCAL __declspec(thread)
#elif defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
#define CXML_THREAD_LOCAL _Thread_local
#elif defined(__GNUC__)
#define CXML_THREAD_LOCAL __thread
#else
#error "cxml failure handling requires thread-local storage"
#endif

static CXML_THREAD_LOCAL cxml_failure_handler cxml_current_failure_handler;
static CXML_THREAD_LOCAL void *cxml_current_failure_user;
static CXML_THREAD_LOCAL size_t cxml_allocations_before_failure = SIZE_MAX;
static CXML_THREAD_LOCAL size_t cxml_outstanding_allocations;
static CXML_THREAD_LOCAL cxml_arena *cxml_active_arena;
static CXML_THREAD_LOCAL cxml_arena *cxml_free_only_arena;

void cxml_set_failure_handler(cxml_failure_handler handler, void *user) {
    cxml_current_failure_handler = handler;
    cxml_current_failure_user = user;
}

void cxml_test_fail_allocation_after(size_t successful_allocations) {
    cxml_allocations_before_failure = successful_allocations;
}

void cxml_test_clear_allocation_failure(void) {
    cxml_allocations_before_failure = SIZE_MAX;
}

size_t cxml_test_outstanding_allocations(void) {
    return cxml_outstanding_allocations;
}

void cxml_arena_init(cxml_arena *arena, size_t size_hint) {
    (void)size_hint;
    if (!arena) return;
    memset(arena, 0, sizeof(*arena));
    arena->default_slab_cap = CXML_ARENA_MIN_SLAB_CAP;
}

void cxml_arena_destroy(cxml_arena *arena) {
    if (!arena) return;
    cxml_arena_slab *slab = arena->head;
    while (slab != NULL) {
        cxml_arena_slab *next = slab->next;
        free(slab);
        slab = next;
    }
    memset(arena, 0, sizeof(*arena));
}

void cxml_arena_release_all(cxml_arena *arena) {
    if (!arena) return;
    if (cxml_outstanding_allocations >= arena->live_allocations) {
        cxml_outstanding_allocations -= arena->live_allocations;
    } else {
        cxml_outstanding_allocations = 0u;
    }
    cxml_arena_destroy(arena);
}

void cxml_set_active_arena(cxml_arena *arena) {
    cxml_active_arena = arena;
}

void cxml_set_free_arena(cxml_arena *arena) {
    cxml_free_only_arena = arena;
}

static bool cxml_arena_contains(const cxml_arena *arena, const void *ptr) {
    uintptr_t addr = (uintptr_t)ptr;
    for (const cxml_arena_slab *slab = arena->head; slab != NULL; slab = slab->next) {
        uintptr_t start = (uintptr_t)(slab + 1);
        uintptr_t end = start + slab->used;
        if (addr >= start && addr < end) return true;
    }
    return false;
}

static void *cxml_arena_alloc_raw(cxml_arena *arena, size_t len) {
    if (len == 0u) len = 1u;
    if (len > SIZE_MAX - 64u) return NULL;

    /* Dedicated exact-fit slab for large payloads (> 8 KiB) so the active LFH slab is kept. */
    if (len > (CXML_ARENA_MAX_SLAB_CAP / 2u)) {
        size_t big_cap = len + 16u;
        if (big_cap > SIZE_MAX - sizeof(cxml_arena_slab)) return NULL;
        cxml_arena_slab *big_slab =
            (cxml_arena_slab *)malloc(sizeof(cxml_arena_slab) + big_cap);
        if (big_slab == NULL) return NULL;
        big_slab->cap = big_cap;
        big_slab->_pad = 0u;
        uintptr_t base = (uintptr_t)(big_slab + 1);
        uintptr_t user_addr = (base + sizeof(size_t) + 15u) & ~(uintptr_t)15u;
        big_slab->used = (size_t)(user_addr - base) + len;
        ((size_t *)user_addr)[-1] = len;
        if (arena->head != NULL) {
            big_slab->next = arena->head->next;
            arena->head->next = big_slab;
        } else {
            big_slab->next = NULL;
            arena->head = big_slab;
        }
        return (void *)user_addr;
    }

    cxml_arena_slab *slab = arena->head;
    if (slab != NULL) {
        uintptr_t base = (uintptr_t)(slab + 1);
        uintptr_t user_addr = (base + slab->used + sizeof(size_t) + 15u) & ~(uintptr_t)15u;
        size_t next_used = (size_t)(user_addr - base) + len;
        if (next_used <= slab->cap) {
            arena->last_used_before = slab->used;
            slab->used = next_used;
            ((size_t *)user_addr)[-1] = len;
            void *ptr = (void *)user_addr;
            arena->last_ptr = ptr;
            return ptr;
        }
    }

    size_t slab_cap = arena->default_slab_cap;
    size_t min_needed = len + 32u;
    if (slab_cap < min_needed) slab_cap = min_needed;
    if (slab_cap > SIZE_MAX - sizeof(cxml_arena_slab)) return NULL;

    cxml_arena_slab *new_slab =
        (cxml_arena_slab *)malloc(sizeof(cxml_arena_slab) + slab_cap);
    if (new_slab == NULL) return NULL;
    new_slab->next = arena->head;
    new_slab->cap = slab_cap;
    new_slab->used = 0u;
    new_slab->_pad = 0u;
    arena->head = new_slab;
    if (arena->default_slab_cap < CXML_ARENA_MAX_SLAB_CAP) {
        size_t grown = arena->default_slab_cap * 2u;
        arena->default_slab_cap =
            grown > CXML_ARENA_MAX_SLAB_CAP ? CXML_ARENA_MAX_SLAB_CAP : grown;
    }

    uintptr_t base = (uintptr_t)(new_slab + 1);
    uintptr_t user_addr = (base + sizeof(size_t) + 15u) & ~(uintptr_t)15u;
    arena->last_used_before = 0u;
    new_slab->used = (size_t)(user_addr - base) + len;
    ((size_t *)user_addr)[-1] = len;
    void *ptr = (void *)user_addr;
    arena->last_ptr = ptr;
    return ptr;
}

static void *cxml_arena_realloc_raw(cxml_arena *arena, void *ptr, size_t len) {
    if (ptr == NULL) return cxml_arena_alloc_raw(arena, len);
    if (len == 0u) len = 1u;
    size_t old_len = ((size_t *)ptr)[-1];
    if (len <= old_len) return ptr;

    cxml_arena_slab *slab = arena->head;
    if (ptr == arena->last_ptr && slab != NULL) {
        uintptr_t base = (uintptr_t)(slab + 1);
        size_t next_used = (size_t)((uintptr_t)ptr - base) + len;
        if (next_used >= len && next_used <= slab->cap) {
            slab->used = next_used;
            ((size_t *)ptr)[-1] = len;
            return ptr;
        }
    }

    void *next = cxml_arena_alloc_raw(arena, len);
    if (next == NULL) return NULL;
    memcpy(next, ptr, old_len);
    return next;
}

static bool cxml_should_fail_allocation(void) {
    if (cxml_allocations_before_failure == SIZE_MAX) return false;
    if (cxml_allocations_before_failure == 0u) return true;
    --cxml_allocations_before_failure;
    return false;
}

_CX_ATR_NORETURN static void cxml_raise_failure_v(
    cxml_failure_kind kind, const char *fmt, va_list args) {
    char message[CXML_FAILURE_MESSAGE_CAPACITY];
    (void)vsnprintf(message, sizeof(message), fmt, args);
    if (cxml_current_failure_handler != NULL) {
        cxml_current_failure_handler(kind, message, cxml_current_failure_user);
    }
    fputs(message, stderr);
    exit(EXIT_FAILURE);
}

_CX_ATR_NORETURN void cxml_error(char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    cxml_raise_failure_v(CXML_FAILURE_FATAL, fmt, args);
}

void *_cxml_allocate_r(size_t len, char *fmt, ...) {
    void *ptr = NULL;
    if (!cxml_should_fail_allocation()) {
        ptr = cxml_active_arena != NULL
                  ? cxml_arena_alloc_raw(cxml_active_arena, len)
                  : malloc(len);
    }
    if (ptr == NULL) {
        va_list args;
        va_start(args, fmt);
        cxml_raise_failure_v(CXML_FAILURE_ALLOCATION, fmt, args);
    }
    ++cxml_outstanding_allocations;
    if (cxml_active_arena != NULL) ++cxml_active_arena->live_allocations;
    return ptr;
}

void *_cxml_callocate_r(size_t nitems, size_t size, char *fmt, ...) {
    void *ptr = NULL;
    if (!cxml_should_fail_allocation() &&
        (size == 0u || nitems <= SIZE_MAX / size)) {
        if (cxml_active_arena != NULL) {
            size_t total = nitems * size;
            ptr = cxml_arena_alloc_raw(cxml_active_arena, total);
            if (ptr != NULL && total > 0u) memset(ptr, 0, total);
        } else {
            ptr = calloc(nitems, size);
        }
    }
    if (ptr == NULL) {
        va_list args;
        va_start(args, fmt);
        cxml_raise_failure_v(CXML_FAILURE_ALLOCATION, fmt, args);
    }
    ++cxml_outstanding_allocations;
    if (cxml_active_arena != NULL) ++cxml_active_arena->live_allocations;
    return ptr;
}

void *_cxml_rallocate_r(void *ptr, size_t len, char *fmt, ...) {
    void *new_ptr = NULL;
    if (!cxml_should_fail_allocation()) {
        new_ptr = cxml_active_arena != NULL
                      ? cxml_arena_realloc_raw(cxml_active_arena, ptr, len)
                      : realloc(ptr, len);
    }
    if (new_ptr == NULL) {
        va_list args;
        va_start(args, fmt);
        cxml_raise_failure_v(CXML_FAILURE_ALLOCATION, fmt, args);
    }
    if (ptr == NULL) {
        ++cxml_outstanding_allocations;
        if (cxml_active_arena != NULL) ++cxml_active_arena->live_allocations;
    }
    return new_ptr;
}

void _cxml_free(void *ptr) {
    if (ptr == NULL) return;
    if (cxml_outstanding_allocations != 0u) --cxml_outstanding_allocations;
    if (cxml_active_arena != NULL) {
        if (cxml_active_arena->live_allocations != 0u)
            --cxml_active_arena->live_allocations;
        if (ptr == cxml_active_arena->last_ptr && cxml_active_arena->head != NULL) {
            cxml_active_arena->head->used = cxml_active_arena->last_used_before;
            cxml_active_arena->last_ptr = NULL;
        }
        return;
    }
    if (cxml_free_only_arena != NULL &&
        cxml_arena_contains(cxml_free_only_arena, ptr)) {
        if (cxml_free_only_arena->live_allocations != 0u)
            --cxml_free_only_arena->live_allocations;
        return;
    }
    free(ptr);
}

void *_cxml_allocate(size_t len) {
    return _cxml_allocate_r(len, _CXML_FATAL_ERROR);
}

void *_cxml_callocate(size_t nitems, size_t size) {
    return _cxml_callocate_r(nitems, size, _CXML_FATAL_ERROR);
}

void *_cxml_rallocate(void *ptr, size_t len) {
    return _cxml_rallocate_r(ptr, len, _CXML_FATAL_ERROR);
}
