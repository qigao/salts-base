#include <tinytest.h>
#include <tlv_parser/tlv_parser.h>
#include <string.h>

spec("tlv_parser_edge_cases") {
    describe("null_and_invalid_inputs") {
        it("should reject NULL arguments cleanly across parser and composer APIs") {
            uint8_t buf[64] = {0};
            tlv_frame_t frame;
            uint32_t size = 0;

            check_equal(tlv_frame_peek_size(NULL, 16, &size), TLV_ERR_INVALID_INPUT);
            check_equal(tlv_frame_peek_size(buf, 16, NULL), TLV_ERR_INVALID_INPUT);
            check_equal(tlv_frame_parse(NULL, 16, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_INVALID_INPUT);
            check_equal(tlv_frame_parse(buf, 16, NULL, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_INVALID_INPUT);
            check_equal(tlv_frame_parse_copy(NULL, 16, &frame, NULL),
                        TLV_ERR_INVALID_INPUT);
            check_equal(tlv_frame_validate(NULL), TLV_ERR_INVALID_INPUT);

            /* Non-zero payload_size with NULL payload is rejected */
            check_equal(tlv_frame_build(1, TLV_PAYLOAD_BINARY, NULL, 4, buf, sizeof(buf)), 0);
            check_equal(tlv_frame_build(1, TLV_PAYLOAD_BINARY, "abcd", 4, NULL, sizeof(buf)), 0);
            check_equal(tlv_frame_build(1, TLV_PAYLOAD_BINARY, "abcd", 4, buf, 20 - 1), 0);
        }
    }

    describe("header_and_size_boundaries") {
        it("should reject unsupported version and out-of-range payload_type") {
            uint8_t buf[32];
            size_t len = tlv_frame_build(7, TLV_PAYLOAD_BINARY, "xy", 2, buf, sizeof(buf));
            check_equal(len, 18);

            /* Corrupt version */
            buf[TLV_OFF_VERSION] = 0x02;
            tlv_frame_t frame;
            check_equal(tlv_frame_parse(buf, len, &frame, TLV_PARSE_FLAG_SKIP_CRC),
                        TLV_ERR_INVALID_VERSION);
            buf[TLV_OFF_VERSION] = TLV_FRAME_VERSION;

            /* Corrupt payload_type (> 0x7F) */
            buf[TLV_OFF_PAYLOAD_TYPE] = 0x80;
            check_equal(tlv_frame_parse(buf, len, &frame, TLV_PARSE_FLAG_SKIP_CRC),
                        TLV_ERR_INVALID_PAYLOAD_TYPE);

            /* Composer also rejects payload_type > 0x7F */
            check_equal(tlv_frame_build(7, 0x80, "xy", 2, buf, sizeof(buf)), 0);
        }

        it("should reject oversized payload_size before waiting for payload bytes") {
            uint8_t header[TLV_FRAME_HEADER_SIZE];
            header[TLV_OFF_HEAD] = TLV_FRAME_HEAD;
            uint32_t msg_id = tlv_htole32(99);
            memcpy(header + TLV_OFF_MSG_ID, &msg_id, 4);
            header[TLV_OFF_VERSION] = TLV_FRAME_VERSION;
            header[TLV_OFF_PAYLOAD_TYPE] = TLV_PAYLOAD_BINARY;
            uint32_t bad_size = tlv_htole32(TLV_MAX_PAYLOAD_SIZE + 1U);
            memcpy(header + TLV_OFF_PAYLOAD_SIZE, &bad_size, 4);

            uint32_t out_size = 0;
            tlv_frame_t frame;
            check_equal(tlv_frame_peek_size(header, sizeof(header), &out_size),
                        TLV_ERR_PAYLOAD_TOO_LARGE);
            check_equal(tlv_frame_parse(header, sizeof(header), &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_PAYLOAD_TOO_LARGE);
        }

        it("should detect single-bit corruption in header and payload") {
            uint8_t buf[64];
            const char *msg = "IntegrityCheckPayload";
            size_t len = tlv_frame_build(500, TLV_PAYLOAD_TEXT, msg, strlen(msg),
                                         buf, sizeof(buf));
            tlv_frame_t frame;

            /* Flip bit in msg_id */
            buf[TLV_OFF_MSG_ID] ^= 0x01;
            check_equal(tlv_frame_parse(buf, len, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_CRC_MISMATCH);
            buf[TLV_OFF_MSG_ID] ^= 0x01;

            /* Flip bit in payload */
            buf[TLV_OFF_PAYLOAD + 3] ^= 0x80;
            check_equal(tlv_frame_parse(buf, len, &frame, TLV_PARSE_FLAG_NONE),
                        TLV_ERR_CRC_MISMATCH);
        }
    }

    describe("stream_quota_and_pipelining") {
        it("should enforce max_buffer_size quota and record error info") {
            tlv_stream_t *sp = tlv_stream_create(24);
            check_not_null(sp);

            uint8_t frame_buf[64];
            size_t len = tlv_frame_build(1, TLV_PAYLOAD_TEXT, "0123456789ABCDEF", 16,
                                         frame_buf, sizeof(frame_buf));
            check_equal(len, 32);

            tlv_frame_t out;
            check_equal(tlv_stream_feed(sp, frame_buf, len, &out),
                        TLV_ERR_BUFFER_OVERFLOW);

            const tlv_error_info_t *info = tlv_stream_get_error(sp);
            check_not_null(info);
            check_equal(info->code, TLV_ERR_BUFFER_OVERFLOW);

            tlv_stream_destroy(sp);
        }

        it("should drain coalesced frames in one buffer without corrupting zero-copy views") {
            uint8_t combined[128];
            size_t len1 = tlv_frame_build(10, TLV_PAYLOAD_TEXT, "First!", 6,
                                          combined, sizeof(combined));
            size_t len2 = tlv_frame_build(20, TLV_PAYLOAD_JSON, "{\"ok\":1}", 8,
                                          combined + len1, sizeof(combined) - len1);

            tlv_stream_t *sp = tlv_stream_create(256);
            check_not_null(sp);

            tlv_frame_t frame;
            check_equal(tlv_stream_feed(sp, combined, len1 + len2, &frame), TLV_OK);
            check_equal(frame.msg_id, 10);
            check_equal(frame.payload_size, 6);
            check_equal(frame.payload, "First!", 6);

            const uint8_t *rem = NULL;
            check_equal(tlv_stream_remaining(sp, &rem), len2);
            /* Zero-copy view of frame 1 remains valid until next stream call */
            check_equal(frame.payload, "First!", 6);

            check_equal(tlv_stream_feed(sp, NULL, 0, &frame), TLV_OK);
            check_equal(frame.msg_id, 20);
            check_equal(frame.payload_type, TLV_PAYLOAD_JSON);
            check_equal(frame.payload_size, 8);
            check_equal(frame.payload, "{\"ok\":1}", 8);

            check_equal(tlv_stream_feed(sp, NULL, 0, &frame), TLV_ERR_NEED_MORE);
            check_equal(tlv_stream_remaining(sp, NULL), 0);

            tlv_stream_destroy(sp);
        }
    }
}
