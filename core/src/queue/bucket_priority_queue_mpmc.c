#include <queue/bucket_priority_queue_mpmc.h>
#include <atomic/atomic.h>
#include <core/clock.h>

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define BUCKET_ENTRY_SIZE sizeof(bucket_priority_mpmc_value_t)

typedef struct {
  disruptor_t *disruptor;
  disruptor_consumer_t shared_consumer;
  uint64_t next_read_sequence;
  size_t capacity;
  atomic_size_t in_use;
} bucket_priority_bucket_mpmc_t;

struct bucket_priority_queue_mpmc_impl_s {
  bucket_priority_bucket_mpmc_t buckets[BUCKET_PRIORITY_MPMC_COUNT];
  uint32_t max_consumers;
  sync_mutex_t notify_mutex;
  sync_cond_t notify_cond;
};

static bool bucket_priority_mpmc_valid(bucket_priority_mpmc_t priority) {
  return priority >= BUCKET_PRIORITY_MPMC_LOW && priority < BUCKET_PRIORITY_MPMC_COUNT;
}

static bool bucket_try_reserve_slot(bucket_priority_bucket_mpmc_t *bucket) {
  size_t current = atomic_load_explicit(&bucket->in_use, memory_order_acquire);
  while (current < bucket->capacity) {
    if (atomic_compare_exchange_weak_explicit(&bucket->in_use, &current, current + 1U,
                                              memory_order_acq_rel, memory_order_acquire)) {
      return true;
    }
  }
  return false;
}

static bool bucket_priority_queue_mpmc_pop_locked(bucket_priority_queue_mpmc_impl_t *impl,
                                                  bucket_priority_mpmc_value_t *out_value) {
  for (int i = BUCKET_PRIORITY_MPMC_CRITICAL; i >= BUCKET_PRIORITY_MPMC_LOW; --i) {
    bucket_priority_bucket_mpmc_t *bucket = &impl->buckets[i];
    disruptor_t *disruptor = bucket->disruptor;
    uint64_t seq = bucket->next_read_sequence;
    disruptor_cursor_t cursor = {.sequence = seq};

    if (disruptor == NULL) {
      continue;
    }

    if (disruptor_consumer_wait_for_nonblocking(disruptor, &cursor) != 1) {
      continue;
    }

    {
      disruptor_cursor_t read_cursor = {.sequence = seq};
      const bucket_priority_mpmc_value_t *entry =
          (const bucket_priority_mpmc_value_t *)disruptor_show_entry(disruptor, &read_cursor);

      if (entry == NULL) {
        continue;
      }

      *out_value = *entry;
      bucket->next_read_sequence = seq + 1;
      disruptor_consumer_release_entry(disruptor, &bucket->shared_consumer, &read_cursor);
      atomic_fetch_sub_explicit(&bucket->in_use, 1U, memory_order_release);
      return true;
    }
  }

  return false;
}

bool bucket_priority_queue_mpmc_init(bucket_priority_queue_mpmc_t *queue,
                                     size_t capacity_per_bucket,
                                     uint32_t max_consumers) {
  bucket_priority_queue_mpmc_impl_t *impl;

  if (queue == NULL || capacity_per_bucket == 0) {
    return false;
  }

  memset(queue, 0, sizeof(*queue));
  impl = (bucket_priority_queue_mpmc_impl_t *)calloc(1, sizeof(*impl));
  if (impl == NULL) {
    return false;
  }

  impl->max_consumers = max_consumers;
  queue->impl = impl;

  disruptor_config_t config = {
    .entry_size = BUCKET_ENTRY_SIZE,
    .capacity = capacity_per_bucket,
    .consumer_capacity = 1 /* WE ONLY NEED 1 LOGICAL CONSUMER! */
  };

  for (size_t i = 0; i < BUCKET_PRIORITY_MPMC_COUNT; ++i) {
    impl->buckets[i].disruptor = disruptor_create(&config);
    if (impl->buckets[i].disruptor == NULL) {
      // Cleanup on failure
      for (size_t j = 0; j < i; ++j) {
        disruptor_destroy(impl->buckets[j].disruptor);
      }
      free(impl);
      queue->impl = NULL;
      return false;
    }

    // Register the shared logical consumer
    uint64_t initial_seq =
        disruptor_consumer_register(impl->buckets[i].disruptor, &impl->buckets[i].shared_consumer);
    impl->buckets[i].next_read_sequence = initial_seq;
    impl->buckets[i].capacity = (size_t)disruptor_capacity(impl->buckets[i].disruptor);
    atomic_init(&impl->buckets[i].in_use, 0U);
  }

  sync_mutex_init(&impl->notify_mutex);
  sync_cond_init(&impl->notify_cond);
  if (impl->notify_mutex == NULL || impl->notify_cond == NULL) {
    sync_cond_destroy(&impl->notify_cond);
    sync_mutex_destroy(&impl->notify_mutex);
    for (size_t i = 0; i < BUCKET_PRIORITY_MPMC_COUNT; ++i) {
      disruptor_destroy(impl->buckets[i].disruptor);
    }
    free(impl);
    queue->impl = NULL;
    return false;
  }

  return true;
}

void bucket_priority_queue_mpmc_destroy(bucket_priority_queue_mpmc_t *queue) {
  bucket_priority_queue_mpmc_impl_t *impl;

  if (queue == NULL) {
    return;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return;
  }

  for (size_t i = 0; i < BUCKET_PRIORITY_MPMC_COUNT; ++i) {
    if (impl->buckets[i].disruptor != NULL) {
      disruptor_destroy(impl->buckets[i].disruptor);
      impl->buckets[i].disruptor = NULL;
    }
  }
  sync_cond_destroy(&impl->notify_cond);
  sync_mutex_destroy(&impl->notify_mutex);
  free(impl);
  queue->impl = NULL;
}

bool bucket_priority_queue_mpmc_try_push(bucket_priority_queue_mpmc_t *queue,
                                         bucket_priority_mpmc_t priority,
                                         bucket_priority_mpmc_value_t value) {
  bucket_priority_queue_mpmc_impl_t *impl;
  if (queue == NULL || !bucket_priority_mpmc_valid(priority)) {
    return false;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return false;
  }

  bucket_priority_bucket_mpmc_t *bucket = &impl->buckets[(size_t)priority];
  disruptor_t *disruptor = bucket->disruptor;
  disruptor_cursor_t cursor = {0};

  if (!bucket_try_reserve_slot(bucket)) {
    return false;  // Bucket genuinely full
  }

  while (disruptor_publisher_try_claim(disruptor, &cursor) != 1) {
    sync_thread_yield();
  }

  bucket_priority_mpmc_value_t *entry =
      (bucket_priority_mpmc_value_t *)disruptor_acquire_entry(disruptor, &cursor);
  *entry = value;

  int published = disruptor_publisher_publish(disruptor, &cursor);

  /* Wake waiting poppers once the contiguous read cursor actually advances;
   * broadcast because closing an out-of-order publication gap can unveil
   * multiple entries simultaneously. */
  if (published) {
    sync_mutex_lock(&impl->notify_mutex);
    sync_cond_broadcast(&impl->notify_cond);
    sync_mutex_unlock(&impl->notify_mutex);
  }
  return true;
}

void bucket_priority_queue_mpmc_push_blocking(bucket_priority_queue_mpmc_t *queue,
                                              bucket_priority_mpmc_t priority,
                                              bucket_priority_mpmc_value_t value) {
  bucket_priority_queue_mpmc_impl_t *impl;
  if (queue == NULL || !bucket_priority_mpmc_valid(priority)) {
    return;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return;
  }

  bucket_priority_bucket_mpmc_t *bucket = &impl->buckets[(size_t)priority];
  disruptor_t *disruptor = bucket->disruptor;
  disruptor_cursor_t cursor = {0};

  while (!bucket_try_reserve_slot(bucket)) {
    sync_thread_yield();
  }

  while (disruptor_publisher_try_claim(disruptor, &cursor) != 1) {
    sync_thread_yield();
  }

  bucket_priority_mpmc_value_t *entry =
      (bucket_priority_mpmc_value_t *)disruptor_acquire_entry(disruptor, &cursor);
  *entry = value;

  disruptor_publisher_commit_entry_blocking(disruptor, &cursor);

  /* Broadcast in case earlier non-blocking publications became visible together. */
  sync_mutex_lock(&impl->notify_mutex);
  sync_cond_broadcast(&impl->notify_cond);
  sync_mutex_unlock(&impl->notify_mutex);
}

bool bucket_priority_queue_mpmc_try_pop(
    bucket_priority_queue_mpmc_t *queue,
    bucket_priority_mpmc_value_t *out_value) {
  bucket_priority_queue_mpmc_impl_t *impl;
  if (queue == NULL || out_value == NULL) {
    return false;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return false;
  }

  sync_mutex_lock(&impl->notify_mutex);
  {
    bool popped = bucket_priority_queue_mpmc_pop_locked(impl, out_value);
    sync_mutex_unlock(&impl->notify_mutex);
    return popped;
  }
}

bool bucket_priority_queue_mpmc_pop_blocking(
    bucket_priority_queue_mpmc_t *queue,
    bucket_priority_mpmc_value_t *out_value,
    uint32_t timeout_ms) {
  bucket_priority_queue_mpmc_impl_t *impl;
  if (queue == NULL || out_value == NULL) {
    return false;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return false;
  }

  const uint64_t timeout_ns = (uint64_t)timeout_ms * 1000000ULL;
  const uint64_t start_ns = hrtime();
  const uint64_t deadline_ns =
      (timeout_ns > UINT64_MAX - start_ns) ? UINT64_MAX : (start_ns + timeout_ns);

  sync_mutex_lock(&impl->notify_mutex);
  while (!bucket_priority_queue_mpmc_pop_locked(impl, out_value)) {
    const uint64_t now_ns = hrtime();
    if (now_ns >= deadline_ns) {
      bool popped = bucket_priority_queue_mpmc_pop_locked(impl, out_value);
      sync_mutex_unlock(&impl->notify_mutex);
      return popped;
    }
    int rc = sync_cond_timedwait(&impl->notify_cond, &impl->notify_mutex,
                                 deadline_ns - now_ns);
    if (rc != 0) {
      bool popped = bucket_priority_queue_mpmc_pop_locked(impl, out_value);
      sync_mutex_unlock(&impl->notify_mutex);
      return popped;
    }
  }
  sync_mutex_unlock(&impl->notify_mutex);
  return true;
}

bool bucket_priority_queue_mpmc_empty(const bucket_priority_queue_mpmc_t *queue) {
  bucket_priority_queue_mpmc_impl_t *impl;
  if (queue == NULL) {
    return true;
  }

  impl = queue->impl;
  if (impl == NULL) {
    return true;
  }

  /* The query is approximate with respect to concurrent publication, but
     next_read_sequence is shared with pop_locked and must use its mutex. */
  sync_mutex_lock(&impl->notify_mutex);
  // Check all buckets from highest to lowest priority
  for (int i = BUCKET_PRIORITY_MPMC_CRITICAL; i >= BUCKET_PRIORITY_MPMC_LOW; --i) {
    const bucket_priority_bucket_mpmc_t *bucket = &impl->buckets[i];
    disruptor_t *disruptor = bucket->disruptor;

    if (disruptor == NULL) {
      continue;
    }

    // Check if there are unconsumed entries
    // Compare next_read_sequence with the published cursor
    uint64_t next_seq = bucket->next_read_sequence;
    disruptor_cursor_t cursor = {.sequence = next_seq};

    if (disruptor_consumer_wait_for_nonblocking(disruptor, &cursor) == 1) {
      sync_mutex_unlock(&impl->notify_mutex);
      return false;  // Found data in this bucket
    }
  }

  sync_mutex_unlock(&impl->notify_mutex);
  return true;  // All buckets are empty
}
