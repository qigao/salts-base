#ifndef TLV_PARSER_FRAME_H
#define TLV_PARSER_FRAME_H

/**
 * @file frame.h
 * @brief Fixed-envelope binary frame definition, validator, and composer
 *
 * Wire format (16 + N bytes):
 *   Offset 0:      HEAD         (1 byte,  0xAA)
 *   Offset 1:      MSG_ID       (4 bytes, LE)
 *   Offset 5:      VERSION      (1 byte,  0x01)
 *   Offset 6:      PAYLOAD_TYPE (1 byte,  0x00..0x7F)
 *   Offset 7:      PAYLOAD_SIZE (4 bytes, LE)
 *   Offset 11:     PAYLOAD      (N bytes)
 *   Offset 11 + N: CRC32        (4 bytes, LE over bytes 0..10+N)
 *   Offset 15 + N: TAIL         (1 byte,  0x55)
 */

#include <tlv_parser/error.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TLV_FRAME_HEAD          0xAAU
#define TLV_FRAME_TAIL          0x55U
#define TLV_FRAME_VERSION       0x01U

#define TLV_FRAME_HEADER_SIZE   11U
#define TLV_FRAME_TRAILER_SIZE   5U
#define TLV_FRAME_MIN_SIZE      16U
#define TLV_MAX_PAYLOAD_SIZE    (10U * 1024U * 1024U) /* 10 MiB */

#define TLV_OFF_HEAD             0U
#define TLV_OFF_MSG_ID           1U
#define TLV_OFF_VERSION          5U
#define TLV_OFF_PAYLOAD_TYPE     6U
#define TLV_OFF_PAYLOAD_SIZE     7U
#define TLV_OFF_PAYLOAD         11U

typedef enum {
    TLV_PAYLOAD_BINARY  = 0,
    TLV_PAYLOAD_TEXT    = 1,
    TLV_PAYLOAD_JSON    = 2,
    TLV_PAYLOAD_CONTROL = 3,
} TlvPayloadType;

typedef struct tlv_frame_s {
    uint8_t        head;
    uint32_t       msg_id;
    uint8_t        version;
    uint8_t        payload_type;
    size_t         payload_size;
    const uint8_t *payload;      /* Borrowed or owned/pooled payload view */
    uint8_t       *owned_buf;    /* Non-NULL only when heap-owned by this frame */
    uint32_t       crc32;
    uint8_t        tail;
} tlv_frame_t;

void     tlv_frame_free(tlv_frame_t *frame);
TlvError tlv_frame_validate(const tlv_frame_t *frame);
TlvError tlv_frame_validate_header(uint8_t head, uint8_t version, uint8_t payload_type);
TlvError tlv_frame_validate_payload_size(size_t size);

/**
 * @brief Total wire byte length for a payload of payload_size bytes, or 0 if
 *        payload_size > TLV_MAX_PAYLOAD_SIZE.
 */
static inline size_t tlv_frame_wire_size(size_t payload_size) {
    return payload_size <= TLV_MAX_PAYLOAD_SIZE
               ? (TLV_FRAME_MIN_SIZE + payload_size)
               : 0U;
}

size_t tlv_frame_pack_header(const tlv_frame_t *frame, uint8_t *buf, size_t buf_len);

/**
 * @brief Compose a complete wire frame (header + payload + CRC32 + tail).
 * @return Total wire bytes written, or 0 on invalid arguments / insufficient buffer.
 */
size_t tlv_frame_build(uint32_t msg_id, uint8_t payload_type,
                       const void *payload, size_t payload_size,
                       uint8_t *out, size_t out_len);

/**
 * @brief Serialize a validated tlv_frame_t into out[0..out_len).
 */
size_t tlv_frame_write(const tlv_frame_t *frame, uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_FRAME_H */
