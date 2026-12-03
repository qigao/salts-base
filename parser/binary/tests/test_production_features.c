#include <tinytest.h>
#include <tlv_parser/tlv_parser.h>
#include <memory/memory_pool.h>
#include <stdlib.h>
#include <string.h>

spec("tlv_parser_production") {
    describe("error_handling") {
        it("should set error info correctly") {
            tlv_error_info_t error;
            tlv_error_set(&error, TLV_ERR_CRC_MISMATCH, 10, 123, NULL);

            check_equal(error.code, TLV_ERR_CRC_MISMATCH);
            check_equal(error.offset, 10);
            check_equal(error.msg_id, 123);
            check(strlen(error.message) > 0);
            check_not_null(tlv_error_string(TLV_ERR_CRC_MISMATCH));
        }

        it("should validate frames correctly") {
            const uint8_t dummy[100] = {0};
            tlv_frame_t frame = {
                .head = TLV_FRAME_HEAD,
                .tail = TLV_FRAME_TAIL,
                .version = TLV_FRAME_VERSION,
                .payload_type = TLV_PAYLOAD_TEXT,
                .payload_size = sizeof(dummy),
                .payload = dummy,
            };

            check_equal(tlv_frame_validate(&frame), TLV_OK);

            frame.head = 0xFF;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_INVALID_HEAD);
            frame.head = TLV_FRAME_HEAD;

            frame.tail = 0xFF;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_INVALID_TAIL);
            frame.tail = TLV_FRAME_TAIL;

            frame.version = 0xFF;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_INVALID_VERSION);
            frame.version = TLV_FRAME_VERSION;

            frame.payload_size = TLV_MAX_PAYLOAD_SIZE + 1;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_PAYLOAD_TOO_LARGE);
        }
    }

    describe("memory_pool") {
        it("should allocate and reset pool") {
            const size_t first_allocation_size = 100;
            const size_t second_allocation_size = 200;
            const size_t alignment = MEMORY_POOL_DEFAULT_ALIGNMENT;
            MemoryPool *pool = pool_create(1024);
            check_not_null(pool);

            void *ptr1 = pool_alloc(pool, first_allocation_size);
            check_not_null(ptr1);
            check_equal(pool_get_used(pool), first_allocation_size);

            void *ptr2 = pool_alloc(pool, second_allocation_size);
            check_not_null(ptr2);
            const size_t second_allocation_offset =
                (first_allocation_size + alignment - 1) & ~(alignment - 1);
            check_equal(pool_get_used(pool),
                        second_allocation_offset + second_allocation_size);

            pool_reset(pool);
            check_equal(pool_get_used(pool), 0);

            void *ptr3 = pool_alloc(pool, 50);
            check_not_null(ptr3);
            check_true(ptr1 == ptr3);

            pool_destroy(pool);
        }

        it("should handle pool exhaustion") {
            MemoryPool *pool = pool_create(100);
            check_not_null(pool);

            void *ptr1 = pool_alloc(pool, 50);
            check_not_null(ptr1);

            void *ptr2 = pool_alloc(pool, 60);
            check_null(ptr2);

            pool_destroy(pool);
        }
    }

    describe("stream_parser") {
        it("should parse complete frame") {
            tlv_stream_t *sp = tlv_stream_create(1024);
            check_not_null(sp);

            uint8_t buffer[256];
            const char *payload = "Hello";
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT, payload,
                                               strlen(payload), buffer, sizeof(buffer));

            tlv_frame_t frame;
            TlvError state = tlv_stream_feed(sp, buffer, frame_len, &frame);

            check_equal(state, TLV_OK);
            check_equal(frame.head, TLV_FRAME_HEAD);
            check_equal(frame.msg_id, 1);
            check_equal(frame.version, TLV_FRAME_VERSION);
            check_equal(frame.payload_size, strlen(payload));
            check_equal(frame.payload, payload, strlen(payload));
            check_equal(frame.tail, TLV_FRAME_TAIL);

            tlv_frame_free(&frame);
            tlv_stream_destroy(sp);
        }

        it("should handle partial frames") {
            tlv_stream_t *sp = tlv_stream_create(1024);
            check_not_null(sp);

            uint8_t buffer[256];
            const char *payload = "Hello World";
            size_t frame_len = tlv_frame_build(2, TLV_PAYLOAD_TEXT, payload,
                                               strlen(payload), buffer, sizeof(buffer));

            tlv_frame_t frame;
            check_equal(tlv_stream_feed(sp, buffer, 10, &frame), TLV_ERR_NEED_MORE);
            check_equal(tlv_stream_feed(sp, buffer + 10, 10, &frame), TLV_ERR_NEED_MORE);
            check_equal(tlv_stream_feed(sp, buffer + 20, frame_len - 20, &frame), TLV_OK);
            check_equal(frame.msg_id, 2);
            check_equal(frame.payload, payload, strlen(payload));

            tlv_frame_free(&frame);
            tlv_stream_destroy(sp);
        }

        it("should handle sequential frames and reclaim buffer space") {
            tlv_stream_t *sp = tlv_stream_create(32);
            check_not_null(sp);

            uint8_t buffer1[64], buffer2[64];
            size_t len1 = tlv_frame_build(1, TLV_PAYLOAD_TEXT, "First", 5,
                                          buffer1, sizeof(buffer1));
            size_t len2 = tlv_frame_build(2, TLV_PAYLOAD_TEXT, "Second", 6,
                                          buffer2, sizeof(buffer2));

            tlv_frame_t frame;
            check_equal(tlv_stream_feed(sp, buffer1, len1, &frame), TLV_OK);
            check_equal(frame.msg_id, 1);
            check_equal(frame.payload, "First", 5);

            check_equal(tlv_stream_feed(sp, buffer2, len2, &frame), TLV_OK);
            check_equal(frame.msg_id, 2);
            check_equal(frame.payload, "Second", 6);

            tlv_stream_destroy(sp);
        }
    }

    describe("statistics") {
        it("should track stats including payload-too-large and buffer-overflow errors") {
            tlv_stats_t stats;
            tlv_stats_init(&stats);

            check_equal(stats.frames_parsed, 0);
            check_equal(stats.frames_failed, 0);

            tlv_stats_update(&stats, TLV_OK, 100, 1000);
            check_equal(stats.frames_parsed, 1);
            check_equal(stats.bytes_processed, 100);

            tlv_stats_update(&stats, TLV_ERR_CRC_MISMATCH, 0, 500);
            check_equal(stats.frames_failed, 1);
            check_equal(stats.crc_errors, 1);

            tlv_stats_update(&stats, TLV_ERR_PAYLOAD_TOO_LARGE, 0, 200);
            tlv_stats_update(&stats, TLV_ERR_BUFFER_OVERFLOW, 0, 200);
            check_equal(stats.frames_failed, 3);
            check_equal(stats.invalid_frames, 2);

            double error_rate = tlv_stats_error_rate(&stats);
            check_within(error_rate, 75.0, 0.001);
            check(tlv_stats_throughput(&stats) > 0.0);
            check(tlv_stats_avg_time(&stats) > 0);
        }
    }
}
