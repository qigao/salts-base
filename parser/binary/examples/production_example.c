/**
 * Production-Ready TLV Frame Parser & Composer Example
 */

#include <memory/memory_pool.h>
#include <tlv_parser/tlv_parser.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
  #include <windows.h>
#else
  #include <time.h>
#endif

static uint64_t get_time_ns(void) {
#ifdef _WIN32
  LARGE_INTEGER frequency, counter;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&counter);
  return (uint64_t)((counter.QuadPart * 1000000000ULL) / frequency.QuadPart);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)(ts.tv_sec * 1000000000ULL + ts.tv_nsec);
#endif
}

static void example_error_handling(void) {
  printf("\n=== Example 1: Error Handling ===\n");

  const uint8_t payload[16] = {0};
  tlv_frame_t frame = {
      .head = 0xFF,
      .tail = TLV_FRAME_TAIL,
      .version = TLV_FRAME_VERSION,
      .payload_type = TLV_PAYLOAD_TEXT,
      .payload_size = sizeof(payload),
      .payload = payload,
  };

  TlvError err = tlv_frame_validate(&frame);
  if (err != TLV_OK) {
    printf("Validation failed: %s\n", tlv_error_string(err));
  }

  frame.head = TLV_FRAME_HEAD;
  err = tlv_frame_validate(&frame);
  printf("After fix: %s\n", tlv_error_string(err));
}

static void example_memory_pool(void) {
  printf("\n=== Example 2: Memory Pool Copy Parsing ===\n");

  MemoryPool *pool = pool_create(1024 * 1024);
  uint8_t wire[128];
  size_t wire_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT, "PooledPayload", 13,
                                    wire, sizeof(wire));

  for (int i = 0; i < 1000; i++) {
    tlv_frame_t frame;
    if (tlv_frame_parse_copy(wire, wire_len, &frame, pool) != TLV_OK) {
      printf("Pool exhausted at frame %d\n", i);
      break;
    }
  }

  printf("Pool used: %zu bytes\n", pool_get_used(pool));
  printf("Pool peak: %zu bytes\n", pool_get_peak(pool));

  pool_reset(pool);
  pool_destroy(pool);
}

static void example_stream_parser(void) {
  printf("\n=== Example 3: Zero-Copy Stream Parser ===\n");

  tlv_stream_t *sp = tlv_stream_create(65536);
  uint8_t buffer[256];
  const char *messages[] = {"Hello", "World", "From", "Network"};

  for (uint32_t i = 0; i < 4; i++) {
    size_t frame_len = tlv_frame_build(i + 1, TLV_PAYLOAD_TEXT, messages[i],
                                       strlen(messages[i]), buffer, sizeof(buffer));

    size_t chunk1 = frame_len / 2;
    size_t chunk2 = frame_len - chunk1;

    tlv_frame_t frame;
    TlvError state = tlv_stream_feed(sp, buffer, chunk1, &frame);
    printf("Chunk 1: %s\n", tlv_error_string(state));

    state = tlv_stream_feed(sp, buffer + chunk1, chunk2, &frame);
    if (state == TLV_OK) {
      printf("Frame %u complete: payload=%.*s\n",
             frame.msg_id, (int)frame.payload_size, (const char *)frame.payload);
    } else {
      const tlv_error_info_t *err = tlv_stream_get_error(sp);
      printf("Error: %s\n", err->message);
    }
  }

  tlv_stream_destroy(sp);
}

static void example_statistics(void) {
  printf("\n=== Example 4: Performance Statistics ===\n");

  tlv_stats_t stats;
  tlv_stats_init(&stats);

  uint8_t buffer[256];
  for (uint32_t i = 0; i < 1000; i++) {
    char payload[64];
    int plen = snprintf(payload, sizeof(payload), "Message %u", i);
    size_t frame_len = tlv_frame_build(i, TLV_PAYLOAD_TEXT, payload,
                                       (size_t)plen, buffer, sizeof(buffer));

    uint64_t parse_start = get_time_ns();
    tlv_frame_t frame;
    TlvError result = tlv_frame_parse(buffer, frame_len, &frame, TLV_PARSE_FLAG_NONE);
    uint64_t elapsed = get_time_ns() - parse_start;

    tlv_stats_update(&stats, result, frame_len, elapsed);
  }

  tlv_stats_report(&stats, stdout);
}

int main(void) {
  printf("Production-Ready TLV Frame Parser Examples\n");
  printf("==========================================\n");

  example_error_handling();
  example_memory_pool();
  example_stream_parser();
  example_statistics();

  printf("\nAll examples completed successfully\n");
  return 0;
}
