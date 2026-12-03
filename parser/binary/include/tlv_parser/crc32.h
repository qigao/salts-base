#ifndef TLV_PARSER_CRC32_H
#define TLV_PARSER_CRC32_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Compute IEEE 802.3 CRC-32 (polynomial 0xEDB88320) using Slicing-by-8.
 * @param buf Input byte buffer (NULL allowed only when len == 0).
 * @param len Byte length.
 * @return 32-bit CRC checksum (0 when len == 0 or buf == NULL with len > 0).
 */
uint32_t tlv_crc32(const void *buf, size_t len);

/**
 * @brief Incrementally update an in-progress CRC-32 checksum.
 * @param crc Previous finalized CRC-32 (pass 0 for the first chunk).
 */
uint32_t tlv_crc32_update(uint32_t crc, const void *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_CRC32_H */
