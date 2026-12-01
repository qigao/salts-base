#ifndef SALTS_SPSC_RING_H
#define SALTS_SPSC_RING_H

#include <core/api.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef SALTS_CORE_BUILD
  #include <atomic/atomic.h>
  #define SALTS_SPSC_ATOMIC_SIZE_T _Atomic size_t
#else
  #define SALTS_SPSC_ATOMIC_SIZE_T size_t
#endif

#if defined(__cplusplus)
  #define SALTS_SPSC_ALIGN64 alignas(64)
#elif defined(_MSC_VER)
  #define SALTS_SPSC_ALIGN64 __declspec(align(64))
#elif defined(__GNUC__) || defined(__clang__) || defined(__TINYC__)
  #define SALTS_SPSC_ALIGN64 __attribute__((aligned(64)))
#else
  #include <stdalign.h>
  #define SALTS_SPSC_ALIGN64 alignas(64)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A borrowed-storage byte ring for exactly one producer and one consumer.
 * The producer owns write acquire/release; the consumer owns read
 * acquire/release. Control-plane reset or storage replacement requires both
 * roles to be quiescent.
 */
typedef struct spsc_ring {
  size_t size;
  size_t mask;
  uint8_t *data;
  SALTS_SPSC_ALIGN64 SALTS_SPSC_ATOMIC_SIZE_T write_pos;
  SALTS_SPSC_ALIGN64 SALTS_SPSC_ATOMIC_SIZE_T read_pos;
  SALTS_SPSC_ALIGN64 SALTS_SPSC_ATOMIC_SIZE_T wrap_pos;
  SALTS_SPSC_ATOMIC_SIZE_T wrap_len;
  size_t pending_wrap_len;
} spsc_ring;

SALTS_API bool spsc_ring_init(spsc_ring *ring, uint8_t *storage, size_t size);
SALTS_API uint8_t *spsc_ring_write_acquire(spsc_ring *ring, size_t required);
SALTS_API void spsc_ring_write_release(spsc_ring *ring, size_t written);
SALTS_API uint8_t *spsc_ring_read_acquire(spsc_ring *ring, size_t *available);
SALTS_API const uint8_t *spsc_ring_peek(const spsc_ring *ring, size_t *available);
SALTS_API void spsc_ring_read_release(spsc_ring *ring, size_t read);
SALTS_API size_t spsc_ring_write_available(const spsc_ring *ring);
SALTS_API size_t spsc_ring_read_available(const spsc_ring *ring);

#ifdef __cplusplus
}
#endif

#undef SALTS_SPSC_ALIGN64
#undef SALTS_SPSC_ATOMIC_SIZE_T

#endif /* SALTS_SPSC_RING_H */
