#ifndef LTV_PARSER_H
#define LTV_PARSER_H

/**
 * @file ltv_parser.h
 * @brief Length-Type-Value parser and composer with canonical LEB128 varint length
 *
 * Wire format:
 *   +----------+------+----------+
 *   | Length   | Type | Value    |
 *   | (varint) | (1B) | (N bytes)|
 *   +----------+------+----------+
 *
 * Length field encodes (1 + value_size), so minimum valid length is 1.
 * Varint encoding: canonical unsigned LEB128, 7 bits per byte, MSB is the
 * continuation flag. Overlong or overflowing encodings are rejected.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LTV_MAX_VARINT_BYTES   5U
#define LTV_MAX_PAYLOAD_SIZE   (10U * 1024U * 1024U) /* 10 MiB */

typedef enum {
    LTV_PARSE_OK = 0,
    LTV_PARSE_NEED_MORE,        /* Incomplete frame or varint */
    LTV_PARSE_INVALID_INPUT,    /* NULL pointer or invalid argument */
    LTV_PARSE_INVALID_VARINT,   /* Malformed, zero, or overlong varint */
    LTV_PARSE_SIZE_OVERFLOW,    /* Payload exceeds LTV_MAX_PAYLOAD_SIZE */
    LTV_PARSE_BUFFER_OVERFLOW,  /* Stream quota exceeded */
} LtvParseResult;

/**
 * @brief Parsed or composable LTV message (borrowed zero-copy payload view)
 */
typedef struct {
    uint32_t       length;      /* Wire length field (1 + value_size) */
    uint8_t        type;        /* Message type */
    const uint8_t *value;       /* Borrowed pointer to value bytes (NULL if empty) */
    size_t         value_size;  /* Value byte length */
    size_t         consumed;    /* Total wire bytes consumed when parsed */
} ltv_message_t;

/* ============================================================================
 * Varint encoding / decoding
 * ============================================================================ */

/**
 * @brief Decode canonical unsigned 32-bit LEB128 varint from buffer.
 * @return Bytes consumed (1..5), 0 when more bytes are needed, or -1 on NULL
 *         input, overlong encoding, or uint32 overflow. *out is untouched unless
 *         decoding succeeds.
 */
int ltv_decode_varint(const uint8_t *data, size_t len, uint32_t *out);

/**
 * @brief Encode uint32 value as canonical LEB128 varint.
 * @param out Destination buffer with at least LTV_MAX_VARINT_BYTES bytes.
 * @return Bytes written (1..5), or 0 when out is NULL.
 */
int ltv_encode_varint(uint32_t value, uint8_t *out);

/**
 * @brief Encoded byte length (1..5) of a canonical uint32 varint.
 */
int ltv_varint_size(uint32_t value);

/* ============================================================================
 * Parsing
 * ============================================================================ */

LtvParseResult ltv_peek_size(const uint8_t *data, size_t len,
                             uint32_t *out_length, size_t *out_header);

static inline size_t ltv_total_size(uint32_t length, size_t header_size) {
    return header_size + (size_t)length;
}

/**
 * @brief Parse one LTV message in-place (zero-copy).
 * @note out->value borrows directly from data.
 */
LtvParseResult ltv_parse(const uint8_t *data, size_t len, ltv_message_t *out);

/* ============================================================================
 * Composing / Serialization
 * ============================================================================ */

/**
 * @brief Total wire byte length for a payload of value_size bytes, or 0 if
 *        value_size > LTV_MAX_PAYLOAD_SIZE.
 */
size_t ltv_wire_size(size_t value_size);

/**
 * @brief Build an LTV message into out[0..out_len).
 * @return Bytes written, or 0 on invalid arguments / insufficient capacity.
 */
size_t ltv_build(uint8_t type, const uint8_t *value, size_t value_size,
                 uint8_t *out, size_t out_len);

/**
 * @brief Serialize a structured ltv_message_t into out[0..out_len).
 */
size_t ltv_write(const ltv_message_t *msg, uint8_t *out, size_t out_len);

/* ============================================================================
 * Bounded Stream Parser (amortized O(N) deferred compaction)
 * ============================================================================ */

typedef struct ltv_stream_s ltv_stream_t;

ltv_stream_t  *ltv_stream_create(size_t max_buffer_size);
LtvParseResult ltv_stream_feed(ltv_stream_t *stream, const uint8_t *data,
                               size_t len, ltv_message_t *out);
size_t         ltv_stream_remaining(const ltv_stream_t *stream,
                                    const uint8_t **out_remaining);
void           ltv_stream_reset(ltv_stream_t *stream);
void           ltv_stream_destroy(ltv_stream_t *stream);

const char *ltv_parse_result_string(LtvParseResult result);

#ifdef __cplusplus
}
#endif

#endif /* LTV_PARSER_H */
