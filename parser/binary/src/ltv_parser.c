#include <ltv_parser.h>
#include <core/bytes.h>
#include <stdlib.h>
#include <string.h>

enum { LTV_STREAM_DEFAULT_MAX_BYTES = 65536U };

/* ============================================================================
 * Varint encoding / decoding
 * ============================================================================ */

int ltv_varint_size(uint32_t value) {
    if (value < (1U << 7))  return 1;
    if (value < (1U << 14)) return 2;
    if (value < (1U << 21)) return 3;
    if (value < (1U << 28)) return 4;
    return 5;
}

int ltv_decode_varint(const uint8_t *data, size_t len, uint32_t *out) {
    if (!data || !out)
        return -1;
    if (len == 0)
        return 0;

    /* Fast path for 1-byte varints (payloads < 127 bytes). */
    uint8_t first = data[0];
    if ((first & 0x80U) == 0U) {
        *out = first;
        return 1;
    }

    uint32_t result = (uint32_t)(first & 0x7FU);
    int shift = 7;

    for (size_t i = 1; i < len && i < LTV_MAX_VARINT_BYTES; i++) {
        uint8_t byte = data[i];

        if (i == LTV_MAX_VARINT_BYTES - 1U && (byte & 0xF0U) != 0U)
            return -1;

        result |= (uint32_t)(byte & 0x7FU) << shift;

        if ((byte & 0x80U) == 0U) {
            if (ltv_varint_size(result) != (int)(i + 1U))
                return -1;
            *out = result;
            return (int)(i + 1U);
        }

        shift += 7;
    }

    return len >= LTV_MAX_VARINT_BYTES ? -1 : 0;
}

int ltv_encode_varint(uint32_t value, uint8_t *out) {
    if (!out)
        return 0;

    int i = 0;
    while (value >= 0x80U) {
        out[i++] = (uint8_t)(value | 0x80U);
        value >>= 7;
    }
    out[i++] = (uint8_t)value;
    return i;
}

/* ============================================================================
 * Parsing
 * ============================================================================ */

LtvParseResult ltv_peek_size(const uint8_t *data, size_t len,
                             uint32_t *out_length, size_t *out_header) {
    if (!data || !out_length || !out_header)
        return LTV_PARSE_INVALID_INPUT;
    if (len == 0)
        return LTV_PARSE_NEED_MORE;

    uint32_t length;
    int header_size = ltv_decode_varint(data, len, &length);
    if (header_size == 0)
        return LTV_PARSE_NEED_MORE;
    if (header_size < 0 || length == 0)
        return LTV_PARSE_INVALID_VARINT;
    if (length > LTV_MAX_PAYLOAD_SIZE + 1U)
        return LTV_PARSE_SIZE_OVERFLOW;

    *out_length = length;
    *out_header = (size_t)header_size;
    return LTV_PARSE_OK;
}

LtvParseResult ltv_parse(const uint8_t *data, size_t len, ltv_message_t *out) {
    if (!data || !out)
        return LTV_PARSE_INVALID_INPUT;

    uint32_t length;
    size_t header_size;
    LtvParseResult peek = ltv_peek_size(data, len, &length, &header_size);
    if (peek != LTV_PARSE_OK)
        return peek;

    size_t total = ltv_total_size(length, header_size);
    if (len < total)
        return LTV_PARSE_NEED_MORE;

    out->length = length;
    out->type = data[header_size];
    out->value_size = (size_t)length - 1U;
    out->value = out->value_size > 0 ? (data + header_size + 1U) : NULL;
    out->consumed = total;
    return LTV_PARSE_OK;
}

/* ============================================================================
 * Composing / Serialization
 * ============================================================================ */

size_t ltv_wire_size(size_t value_size) {
    if (value_size > LTV_MAX_PAYLOAD_SIZE)
        return 0;

    uint32_t length = (uint32_t)value_size + 1U;
    return (size_t)ltv_varint_size(length) + (size_t)length;
}

size_t ltv_build(uint8_t type, const uint8_t *value, size_t value_size,
                 uint8_t *out, size_t out_len) {
    size_t wire_size = ltv_wire_size(value_size);
    if (wire_size == 0 || !out || (value_size > 0 && !value) || out_len < wire_size)
        return 0;

    uint32_t length = (uint32_t)value_size + 1U;
    int header_size = ltv_encode_varint(length, out);
    out[header_size] = type;
    if (value_size > 0)
        memcpy(out + header_size + 1, value, value_size);
    return wire_size;
}

size_t ltv_write(const ltv_message_t *msg, uint8_t *out, size_t out_len) {
    if (!msg)
        return 0;
    return ltv_build(msg->type, msg->value, msg->value_size, out, out_len);
}

/* ============================================================================
 * Bounded Stream Parser
 * ============================================================================ */

struct ltv_stream_s {
    bytes_t buf;
    size_t  expected;
    size_t  pending_consume;
};

static void ltv_stream_retire_previous(ltv_stream_t *s) {
    if (s->pending_consume > 0) {
        (void)bytes_consume(&s->buf, s->pending_consume);
        s->pending_consume = 0;
    }
}

ltv_stream_t *ltv_stream_create(size_t max_buffer_size) {
    if (max_buffer_size == 0)
        max_buffer_size = LTV_STREAM_DEFAULT_MAX_BYTES;

    ltv_stream_t *s = (ltv_stream_t *)calloc(1, sizeof(*s));
    if (!s)
        return NULL;

    if (bytes_init(&s->buf, max_buffer_size) != SALTS_OK) {
        free(s);
        return NULL;
    }
    return s;
}

LtvParseResult ltv_stream_feed(ltv_stream_t *s, const uint8_t *data,
                               size_t len, ltv_message_t *out) {
    if (!s || !out || (!data && len > 0))
        return LTV_PARSE_INVALID_INPUT;

    /* Retire the previously returned message view in O(1) without memmove. */
    ltv_stream_retire_previous(s);

    if (len > 0) {
        int rc = bytes_append(&s->buf, data, len);
        if (rc != SALTS_OK)
            return LTV_PARSE_BUFFER_OVERFLOW;
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&s->buf, &view);
    if (view.size == 0)
        return LTV_PARSE_NEED_MORE;

    if (s->expected == 0) {
        uint32_t length = 0;
        size_t header_size = 0;
        LtvParseResult peek = ltv_peek_size(view.data, view.size, &length, &header_size);
        if (peek != LTV_PARSE_OK)
            return peek;

        size_t total = ltv_total_size(length, header_size);
        if (total > s->buf.max_bytes)
            return LTV_PARSE_BUFFER_OVERFLOW;
        s->expected = total;
    }

    if (view.size < s->expected)
        return LTV_PARSE_NEED_MORE;

    LtvParseResult result = ltv_parse(view.data, s->expected, out);
    if (result != LTV_PARSE_OK)
        return result;

    s->pending_consume = s->expected;
    s->expected = 0;
    return LTV_PARSE_OK;
}

size_t ltv_stream_remaining(const ltv_stream_t *s, const uint8_t **out_remaining) {
    if (!s) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&s->buf, &view);
    if (view.size <= s->pending_consume) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    if (out_remaining)
        *out_remaining = view.data + s->pending_consume;
    return view.size - s->pending_consume;
}

void ltv_stream_reset(ltv_stream_t *s) {
    if (!s)
        return;
    bytes_reset(&s->buf);
    s->expected = 0;
    s->pending_consume = 0;
}

void ltv_stream_destroy(ltv_stream_t *s) {
    if (!s)
        return;
    bytes_destroy(&s->buf);
    free(s);
}

const char *ltv_parse_result_string(LtvParseResult result) {
    switch (result) {
    case LTV_PARSE_OK:              return "OK";
    case LTV_PARSE_NEED_MORE:       return "Need more data";
    case LTV_PARSE_INVALID_INPUT:   return "Invalid input";
    case LTV_PARSE_INVALID_VARINT:  return "Invalid varint";
    case LTV_PARSE_SIZE_OVERFLOW:   return "Size overflow";
    case LTV_PARSE_BUFFER_OVERFLOW: return "Buffer overflow";
    default:                        return "Unknown error";
    }
}
