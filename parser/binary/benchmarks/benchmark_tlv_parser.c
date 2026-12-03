/**
 * @file benchmark_tlv_parser.c
 * @brief Performance benchmark for TLV Parser (frame parser & composer)
 */

#include <tlv_parser/tlv_parser.h>
#include "tinytest.h"
#include <stdlib.h>
#include <string.h>

suite("benchmark") {
  static uint8_t frame_buf[256];
  static size_t frame_len;
  static const char *payload = "AAPL";
  static size_t payload_len = 4;

  before_each() {
    frame_len = tlv_frame_build(12345, TLV_PAYLOAD_TEXT, payload, payload_len,
                                frame_buf, sizeof(frame_buf));
  }

  after_each() {}

  bench("TLV Parser Performance") {
    benchmark_titles("benchmark", "input", "iters", "avg(us)", NULL, "min(us)", "max(us)", "ops/s", NULL, NULL)

    benchmark("TLV Parser: parse frame (4 bytes payload)", 100000, 1) {
      tlv_frame_t frame;
      TlvError result = tlv_frame_parse(frame_buf, frame_len, &frame, TLV_PARSE_FLAG_NONE);
      check(result == TLV_OK);
    }

    benchmark("TLV Parser: build frame (4 bytes payload)", 100000, 1) {
      uint8_t buf[256];
      size_t len = tlv_frame_build(12345, TLV_PAYLOAD_TEXT, payload, payload_len,
                                   buf, sizeof(buf));
      check_greater(len, 0);
    }

    benchmark("TLV Parser: round-trip frame", 50000, 1) {
      uint8_t buf[256];
      size_t len = tlv_frame_build(12345, TLV_PAYLOAD_TEXT, payload, payload_len,
                                   buf, sizeof(buf));

      tlv_frame_t frame;
      TlvError result = tlv_frame_parse(buf, len, &frame, TLV_PARSE_FLAG_NONE);
      check(result == TLV_OK);
    }

    benchmark("TLV Parser: stream parser (chunked)", 50000, 1) {
      tlv_stream_t *sp = tlv_stream_create(1024);

      size_t chunk1 = frame_len / 2;
      size_t chunk2 = frame_len - chunk1;

      tlv_frame_t frame;
      TlvError state = tlv_stream_feed(sp, frame_buf, chunk1, &frame);
      check(state == TLV_ERR_NEED_MORE);

      state = tlv_stream_feed(sp, frame_buf + chunk1, chunk2, &frame);
      check(state == TLV_OK);

      tlv_stream_destroy(sp);
    }

    benchmark("TLV Parser: parse with CRC skip", 100000, 1) {
      tlv_frame_t frame;
      TlvError result =
          tlv_frame_parse(frame_buf, frame_len, &frame, TLV_PARSE_FLAG_SKIP_CRC);
      check(result == TLV_OK);
    }

    benchmark("TLV Parser: parse large payload (1KB)", 10000, 1) {
      uint8_t large_buf[2048];
      char large_payload[1024];
      memset(large_payload, 'A', sizeof(large_payload));
      size_t large_len = tlv_frame_build(99999, TLV_PAYLOAD_TEXT, large_payload,
                                         sizeof(large_payload), large_buf,
                                         sizeof(large_buf));

      tlv_frame_t frame;
      TlvError result = tlv_frame_parse(large_buf, large_len, &frame, TLV_PARSE_FLAG_NONE);
      check(result == TLV_OK);
    }
  }
}
