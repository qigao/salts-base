#include <tlv_parser/crc32.h>
#include <tlv_parser/endian.h>
#include <tlv_parser/frame_parser.h>
#include <stdlib.h>
#include <string.h>

TlvError tlv_frame_peek_size(const uint8_t *data, size_t len, uint32_t *out_size) {
    if (!data || !out_size)
        return TLV_ERR_INVALID_INPUT;

    if (len < TLV_FRAME_HEADER_SIZE)
        return TLV_ERR_NEED_MORE;

    TlvError hdr = tlv_frame_validate_header(
        data[TLV_OFF_HEAD], data[TLV_OFF_VERSION], data[TLV_OFF_PAYLOAD_TYPE]);
    if (hdr != TLV_OK)
        return hdr;

    uint32_t payload_size;
    memcpy(&payload_size, data + TLV_OFF_PAYLOAD_SIZE, 4);
    payload_size = tlv_le32toh(payload_size);

    if (payload_size > TLV_MAX_PAYLOAD_SIZE)
        return TLV_ERR_PAYLOAD_TOO_LARGE;

    *out_size = payload_size;
    return TLV_OK;
}

TlvError tlv_frame_parse(const uint8_t *data, size_t len, tlv_frame_t *out, int flags) {
    if (!data || !out)
        return TLV_ERR_INVALID_INPUT;

    uint32_t payload_size = 0;
    TlvError peek = tlv_frame_peek_size(data, len, &payload_size);
    if (peek != TLV_OK)
        return peek;

    size_t total = TLV_FRAME_MIN_SIZE + (size_t)payload_size;
    if (len < total)
        return TLV_ERR_NEED_MORE;

    if (data[total - 1U] != TLV_FRAME_TAIL)
        return TLV_ERR_INVALID_TAIL;

    uint32_t msg_id, wire_crc;
    memcpy(&msg_id, data + TLV_OFF_MSG_ID, 4);
    memcpy(&wire_crc, data + TLV_OFF_PAYLOAD + payload_size, 4);
    wire_crc = tlv_le32toh(wire_crc);

    if (!(flags & TLV_PARSE_FLAG_SKIP_CRC)) {
        uint32_t computed = tlv_crc32(data, TLV_FRAME_HEADER_SIZE + (size_t)payload_size);
        if (computed != wire_crc)
            return TLV_ERR_CRC_MISMATCH;
    }

    out->head = data[TLV_OFF_HEAD];
    out->msg_id = tlv_le32toh(msg_id);
    out->version = data[TLV_OFF_VERSION];
    out->payload_type = data[TLV_OFF_PAYLOAD_TYPE];
    out->payload_size = payload_size;
    out->payload = payload_size > 0 ? (data + TLV_OFF_PAYLOAD) : NULL;
    out->owned_buf = NULL;
    out->crc32 = wire_crc;
    out->tail = data[total - 1U];
    return TLV_OK;
}

TlvError tlv_frame_parse_copy(const uint8_t *data, size_t len,
                              tlv_frame_t *out, MemoryPool *pool) {
    tlv_frame_t parsed;
    TlvError rc = tlv_frame_parse(data, len, &parsed, TLV_PARSE_FLAG_NONE);
    if (rc != TLV_OK)
        return rc;

    if (parsed.payload_size > 0) {
        uint8_t *copy = NULL;
        if (pool) {
            copy = (uint8_t *)pool_alloc(pool, parsed.payload_size);
            if (!copy)
                return TLV_ERR_OUT_OF_MEMORY;
            parsed.owned_buf = NULL;
        } else {
            copy = (uint8_t *)malloc(parsed.payload_size);
            if (!copy)
                return TLV_ERR_OUT_OF_MEMORY;
            parsed.owned_buf = copy;
        }
        memcpy(copy, parsed.payload, parsed.payload_size);
        parsed.payload = copy;
    }

    *out = parsed;
    return TLV_OK;
}
