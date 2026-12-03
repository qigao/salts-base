#include <tinytest.h>
#include <tlv_parser/tlv_parser.h>
#include <memory/memory_pool.h>
#include <stdlib.h>
#include <string.h>

/* Helper: build arbitrary raw frame allowing custom head/version/tail for error tests */
static size_t build_raw_frame(uint8_t *buf, size_t buf_size, uint8_t head,
                              uint32_t msg_id, uint8_t version,
                              uint8_t payload_type, const char *payload,
                              uint8_t tail) {
    size_t payload_len = payload ? strlen(payload) : 0U;
    size_t total_len = TLV_FRAME_MIN_SIZE + payload_len;
    if (buf_size < total_len) {
        return 0U;
    }

    buf[0] = head;
    uint32_t msg_id_le = tlv_htole32(msg_id);
    memcpy(buf + 1, &msg_id_le, 4);
    buf[5] = version;
    buf[6] = payload_type;
    uint32_t size_le = tlv_htole32((uint32_t)payload_len);
    memcpy(buf + 7, &size_le, 4);

    if (payload_len > 0U) {
        memcpy(buf + 11, payload, payload_len);
    }

    uint32_t crc_le = tlv_htole32(tlv_crc32(buf, 11U + payload_len));
    memcpy(buf + 11U + payload_len, &crc_le, 4);
    buf[15U + payload_len] = tail;
    return total_len;
}

spec("frame_parser") {
    describe("peek_size") {
        it("should peek valid size") {
            uint8_t buf[256];
            size_t len = tlv_frame_build(1, TLV_PAYLOAD_TEXT, "Hello", 5,
                                         buf, sizeof(buf));
            check_equal(len, 21);

            uint32_t size = 0;
            check_equal(tlv_frame_peek_size(buf, len, &size), TLV_OK);
            check_equal(size, 5);
        }

        it("should return need more if header is partial") {
            uint8_t buf[8] = {TLV_FRAME_HEAD};
            uint32_t size = 0;
            check_equal(tlv_frame_peek_size(buf, sizeof(buf), &size),
                        TLV_ERR_NEED_MORE);
        }

        it("should return invalid head if first byte is wrong") {
            uint8_t buf[256];
            size_t len = build_raw_frame(buf, sizeof(buf), 0xBB, 1, 1, 1, "Hello", 0x55);
            uint32_t size = 0;
            check_equal(tlv_frame_peek_size(buf, len, &size), TLV_ERR_INVALID_HEAD);
        }
    }

    describe("tlv_frame_parse & composer") {
        it("should build and parse valid frame (zero-copy)") {
            uint8_t buf[256];
            const char *payload = "Hello";
            size_t frame_len = tlv_frame_build(42, TLV_PAYLOAD_TEXT,
                                               payload, 5, buf, sizeof(buf));
            check_equal(frame_len, 21);

            tlv_frame_t frame;
            TlvError err = tlv_frame_parse(buf, frame_len, &frame, TLV_PARSE_FLAG_NONE);

            check_equal(err, TLV_OK);
            check_equal(frame.head, TLV_FRAME_HEAD);
            check_equal(frame.msg_id, 42);
            check_equal(frame.version, TLV_FRAME_VERSION);
            check_equal(frame.payload_type, TLV_PAYLOAD_TEXT);
            check_equal(frame.payload_size, 5);
            check_not_null(frame.payload);
            check_equal(frame.payload, payload, 5);
            check_equal(frame.tail, TLV_FRAME_TAIL);
            check_null(frame.owned_buf);

            /* Round-trip serialize via tlv_frame_write */
            uint8_t out[256];
            size_t written = tlv_frame_write(&frame, out, sizeof(out));
            check_equal(written, frame_len);
            check_equal(out, buf, frame_len);
        }

        it("should parse frame with empty payload") {
            uint8_t buf[256];
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_BINARY,
                                               NULL, 0, buf, sizeof(buf));
            check_equal(frame_len, TLV_FRAME_MIN_SIZE);

            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, frame_len, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_OK);
            check_equal(frame.payload_size, 0);
            check_null(frame.payload);
            check_null(frame.owned_buf);
        }

        it("should return invalid tail if last byte is wrong") {
            uint8_t buf[256];
            size_t frame_len = build_raw_frame(buf, sizeof(buf),
                                               TLV_FRAME_HEAD, 1, 1, 1, "Hi", 0xBB);

            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, frame_len, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_INVALID_TAIL);
        }

        it("should return crc mismatch if crc is corrupted") {
            uint8_t buf[256];
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT,
                                               "Test", 4, buf, sizeof(buf));
            buf[frame_len - 5] ^= 0xFF;

            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, frame_len, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_CRC_MISMATCH);
        }

        it("should skip crc if flag is set") {
            uint8_t buf[256];
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT,
                                               "Test", 4, buf, sizeof(buf));
            buf[frame_len - 5] ^= 0xFF;

            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, frame_len, &frame, TLV_PARSE_FLAG_SKIP_CRC),
                        TLV_OK);
        }

        it("should return need more if data is partial") {
            uint8_t buf[256];
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT,
                                               "Hello", 5, buf, sizeof(buf));

            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, frame_len - 5, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_NEED_MORE);
        }
    }

    describe("tlv_frame_parse_copy") {
        it("should copy to heap if no pool provided") {
            uint8_t buf[256];
            const char *payload = "Copied";
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_TEXT, payload,
                                               strlen(payload), buf, sizeof(buf));

            tlv_frame_t frame;
            check_equal(tlv_frame_parse_copy(buf, frame_len, &frame, NULL), TLV_OK);
            check_not_null(frame.payload);
            check_not_null(frame.owned_buf);
            check_true(frame.payload != (buf + TLV_OFF_PAYLOAD));
            check_equal(frame.payload, payload, strlen(payload));

            tlv_frame_free(&frame);
            check_null(frame.payload);
            check_null(frame.owned_buf);
        }

        it("should copy to pool without corrupting other live pooled frames on free") {
            uint8_t buf1[256], buf2[256];
            size_t len1 = tlv_frame_build(1, TLV_PAYLOAD_TEXT, "AlphaFrame", 10,
                                          buf1, sizeof(buf1));
            size_t len2 = tlv_frame_build(2, TLV_PAYLOAD_TEXT, "BravoFrame", 10,
                                          buf2, sizeof(buf2));

            MemoryPool *pool = pool_create(1024);
            check_not_null(pool);

            tlv_frame_t f1, f2;
            check_equal(tlv_frame_parse_copy(buf1, len1, &f1, pool), TLV_OK);
            check_equal(tlv_frame_parse_copy(buf2, len2, &f2, pool), TLV_OK);
            check_null(f1.owned_buf);
            check_null(f2.owned_buf);

            /* Freeing f1 must NOT rewind the arena and clobber f2 on next alloc */
            tlv_frame_free(&f1);
            void *extra = pool_alloc(pool, 16);
            check_not_null(extra);
            memset(extra, 0xEE, 16);
            check_equal(f2.payload, "BravoFrame", 10);

            tlv_frame_free(&f2);
            pool_destroy(pool);
        }

        it("should fail fast with TLV_ERR_OUT_OF_MEMORY when pool is exhausted") {
            uint8_t buf[256];
            const char payload[64] = "0123456789abcdef0123456789abcdef";
            size_t frame_len = tlv_frame_build(1, TLV_PAYLOAD_BINARY, payload,
                                               sizeof(payload), buf, sizeof(buf));

            MemoryPool *tiny_pool = pool_create(16);
            check_not_null(tiny_pool);

            tlv_frame_t frame = {0};
            frame.payload = buf;
            frame.owned_buf = buf;
            check_equal(tlv_frame_parse_copy(buf, frame_len, &frame, tiny_pool),
                        TLV_ERR_OUT_OF_MEMORY);
            check_true(frame.payload == buf);
            check_true(frame.owned_buf == buf);

            pool_destroy(tiny_pool);
        }
    }

    describe("utilities & crc32") {
        it("should calculate wire size with overflow guard") {
            check_equal(tlv_frame_wire_size(0), 16);
            check_equal(tlv_frame_wire_size(5), 21);
            check_equal(tlv_frame_wire_size(100), 116);
            check_equal(tlv_frame_wire_size(TLV_MAX_PAYLOAD_SIZE + 1), 0);
        }

        it("should match IEEE 802.3 CRC32 reference vector and incremental updates") {
            const char *vec = "123456789";
            check_equal(tlv_crc32(vec, 9), 0xCBF43926U);
            check_equal(tlv_crc32(NULL, 0), 0U);

            const char *long_str = "The quick brown fox jumps over the lazy dog! 0123456789";
            size_t total = strlen(long_str);
            uint32_t one_shot = tlv_crc32(long_str, total);
            uint32_t inc = tlv_crc32_update(0U, long_str, 7);
            inc = tlv_crc32_update(inc, long_str + 7, 19);
            inc = tlv_crc32_update(inc, long_str + 26, total - 26);
            check_equal(inc, one_shot);
        }

        it("should match bitwise IEEE 802.3 across SIMD fold boundaries and alignments") {
            uint8_t raw[320];
            for (size_t i = 0; i < sizeof(raw); i++) {
                raw[i] = (uint8_t)((i * 131U + 17U) & 0xFFU);
            }

            for (size_t align = 0; align < 8; align += 3) {
                const uint8_t *p = raw + align;
                uint32_t ref_state = 0xFFFFFFFFU;
                for (size_t len = 0; len <= 280; len++) {
                    if (len > 0) {
                        uint32_t b = ref_state ^ p[len - 1];
                        for (int bit = 0; bit < 8; bit++) {
                            b = (b & 1U) ? ((b >> 1) ^ 0xEDB88320U) : (b >> 1);
                        }
                        ref_state = b;
                    }
                    uint32_t expected = ~ref_state;
                    check_equal(tlv_crc32(p, len), expected);
                }
            }

            /* Mixed short + SIMD-length incremental chunks */
            uint32_t full = tlv_crc32(raw + 1, 275);
            uint32_t c = tlv_crc32_update(0U, raw + 1, 13);
            c = tlv_crc32_update(c, raw + 1 + 13, 149);
            c = tlv_crc32_update(c, raw + 1 + 162, 113);
            check_equal(c, full);
        }
    }

    describe("validation") {
        it("should validate valid frame and reject invalid fields") {
            const uint8_t sample[4] = {1, 2, 3, 4};
            tlv_frame_t frame = {
                .head = TLV_FRAME_HEAD,
                .tail = TLV_FRAME_TAIL,
                .version = TLV_FRAME_VERSION,
                .payload_type = TLV_PAYLOAD_TEXT,
                .payload_size = sizeof(sample),
                .payload = sample,
            };

            check_equal(tlv_frame_validate(&frame), TLV_OK);

            frame.head = 0xBB;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_INVALID_HEAD);
            frame.head = TLV_FRAME_HEAD;

            frame.tail = 0xBB;
            check_equal(tlv_frame_validate(&frame), TLV_ERR_INVALID_TAIL);
        }
    }
}
