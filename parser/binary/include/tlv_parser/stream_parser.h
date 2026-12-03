#ifndef TLV_PARSER_STREAM_PARSER_H
#define TLV_PARSER_STREAM_PARSER_H

#include <tlv_parser/error.h>
#include <tlv_parser/frame.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tlv_stream_s tlv_stream_t;

/**
 * @brief Create a bounded stream parser (0 => default 64 KiB max buffer).
 */
tlv_stream_t *tlv_stream_create(size_t max_buffer_size);

/**
 * @brief Feed bytes into the stream and parse at most one complete frame.
 *
 * Pass (data == NULL, len == 0) to drain subsequent coalesced frames already
 * buffered from an earlier feed. When TLV_OK is returned, out->payload borrows
 * from the stream buffer and remains valid until the next tlv_stream_feed,
 * tlv_stream_reset, or tlv_stream_destroy call on this stream.
 */
TlvError tlv_stream_feed(tlv_stream_t *sp, const uint8_t *data, size_t len,
                         tlv_frame_t *out);

size_t tlv_stream_remaining(const tlv_stream_t *sp, const uint8_t **out_remaining);
const tlv_error_info_t *tlv_stream_get_error(const tlv_stream_t *sp);
void tlv_stream_reset(tlv_stream_t *sp);
void tlv_stream_destroy(tlv_stream_t *sp);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_STREAM_PARSER_H */
