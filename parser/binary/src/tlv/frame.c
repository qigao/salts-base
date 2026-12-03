#include <tlv_parser/crc32.h>
#include <tlv_parser/endian.h>
#include <tlv_parser/frame.h>
#include <stdlib.h>
#include <string.h>

void tlv_frame_free(tlv_frame_t *frame) {
    if (!frame)
        return;

    free(frame->owned_buf);
    frame->owned_buf = NULL;
    frame->payload = NULL;
    frame->payload_size = 0;
}

TlvError tlv_frame_validate_header(uint8_t head, uint8_t version, uint8_t payload_type) {
    if (head != TLV_FRAME_HEAD)
        return TLV_ERR_INVALID_HEAD;
    if (version != TLV_FRAME_VERSION)
        return TLV_ERR_INVALID_VERSION;
    if (payload_type > 0x7FU)
        return TLV_ERR_INVALID_PAYLOAD_TYPE;
    return TLV_OK;
}

TlvError tlv_frame_validate_payload_size(size_t size) {
    return size <= TLV_MAX_PAYLOAD_SIZE ? TLV_OK : TLV_ERR_PAYLOAD_TOO_LARGE;
}

TlvError tlv_frame_validate(const tlv_frame_t *frame) {
    if (!frame)
        return TLV_ERR_INVALID_INPUT;

    TlvError hdr = tlv_frame_validate_header(frame->head, frame->version, frame->payload_type);
    if (hdr != TLV_OK)
        return hdr;

    if (frame->tail != TLV_FRAME_TAIL)
        return TLV_ERR_INVALID_TAIL;

    if (frame->payload_size > TLV_MAX_PAYLOAD_SIZE)
        return TLV_ERR_PAYLOAD_TOO_LARGE;

    if (frame->payload_size > 0 && !frame->payload)
        return TLV_ERR_INVALID_INPUT;

    return TLV_OK;
}

size_t tlv_frame_pack_header(const tlv_frame_t *frame, uint8_t *buf, size_t buf_len) {
    if (!frame || !buf || buf_len < TLV_FRAME_HEADER_SIZE)
        return 0;
    if (tlv_frame_validate_header(frame->head, frame->version, frame->payload_type) != TLV_OK)
        return 0;
    if (frame->payload_size > TLV_MAX_PAYLOAD_SIZE)
        return 0;

    buf[TLV_OFF_HEAD] = frame->head;
    uint32_t msg_id_le = tlv_htole32(frame->msg_id);
    memcpy(buf + TLV_OFF_MSG_ID, &msg_id_le, 4);
    buf[TLV_OFF_VERSION] = frame->version;
    buf[TLV_OFF_PAYLOAD_TYPE] = frame->payload_type;
    uint32_t size_le = tlv_htole32((uint32_t)frame->payload_size);
    memcpy(buf + TLV_OFF_PAYLOAD_SIZE, &size_le, 4);
    return TLV_FRAME_HEADER_SIZE;
}

size_t tlv_frame_build(uint32_t msg_id, uint8_t payload_type,
                       const void *payload, size_t payload_size,
                       uint8_t *out, size_t out_len) {
    if (payload_type > 0x7FU || !out)
        return 0;
    if (payload_size > 0 && !payload)
        return 0;

    size_t total = tlv_frame_wire_size(payload_size);
    if (total == 0 || out_len < total)
        return 0;

    out[TLV_OFF_HEAD] = TLV_FRAME_HEAD;
    uint32_t msg_id_le = tlv_htole32(msg_id);
    memcpy(out + TLV_OFF_MSG_ID, &msg_id_le, 4);
    out[TLV_OFF_VERSION] = TLV_FRAME_VERSION;
    out[TLV_OFF_PAYLOAD_TYPE] = payload_type;
    uint32_t size_le = tlv_htole32((uint32_t)payload_size);
    memcpy(out + TLV_OFF_PAYLOAD_SIZE, &size_le, 4);

    if (payload_size > 0)
        memmove(out + TLV_OFF_PAYLOAD, payload, payload_size);

    uint32_t crc = tlv_crc32(out, TLV_FRAME_HEADER_SIZE + payload_size);
    uint32_t crc_le = tlv_htole32(crc);
    memcpy(out + TLV_OFF_PAYLOAD + payload_size, &crc_le, 4);
    out[total - 1U] = TLV_FRAME_TAIL;
    return total;
}

size_t tlv_frame_write(const tlv_frame_t *frame, uint8_t *out, size_t out_len) {
    if (tlv_frame_validate(frame) != TLV_OK)
        return 0;
    return tlv_frame_build(frame->msg_id, frame->payload_type,
                           frame->payload, frame->payload_size, out, out_len);
}
