#ifndef TLV_PARSER_FRAME_PARSER_H
#define TLV_PARSER_FRAME_PARSER_H

#include <memory/memory_pool.h>
#include <tlv_parser/error.h>
#include <tlv_parser/frame.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TLV_PARSE_FLAG_NONE     0
#define TLV_PARSE_FLAG_SKIP_CRC (1 << 0)

/**
 * @brief Validate header fields and peek payload_size from data[0..len).
 */
TlvError tlv_frame_peek_size(const uint8_t *data, size_t len, uint32_t *out_size);

/**
 * @brief Parse one complete frame in-place (zero-copy).
 * @note out->payload borrows directly from data.
 */
TlvError tlv_frame_parse(const uint8_t *data, size_t len, tlv_frame_t *out, int flags);

/**
 * @brief Parse one complete frame and copy payload into pool (if non-NULL) or
 *        heap (if pool == NULL; release with tlv_frame_free).
 * @note Never silently falls back to malloc if pool is exhausted: returns
 *       TLV_ERR_OUT_OF_MEMORY immediately.
 */
TlvError tlv_frame_parse_copy(const uint8_t *data, size_t len,
                              tlv_frame_t *out, MemoryPool *pool);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_FRAME_PARSER_H */
