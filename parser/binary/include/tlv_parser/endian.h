#ifndef TLV_PARSER_ENDIAN_H
#define TLV_PARSER_ENDIAN_H

#include <stdint.h>

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
  #define TLV_IS_LITTLE_ENDIAN (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
#elif defined(_WIN32) || defined(_MSC_VER) || defined(__LITTLE_ENDIAN__)
  #define TLV_IS_LITTLE_ENDIAN 1
#elif defined(__BIG_ENDIAN__)
  #define TLV_IS_LITTLE_ENDIAN 0
#else
  #define TLV_IS_LITTLE_ENDIAN 1
#endif

#if defined(_MSC_VER) && !defined(__clang__)
  #include <intrin.h>
  #define TLV_BSWAP16(x) _byteswap_ushort((uint16_t)(x))
  #define TLV_BSWAP32(x) _byteswap_ulong((uint32_t)(x))
  #define TLV_BSWAP64(x) _byteswap_uint64((uint64_t)(x))
#else
  #define TLV_BSWAP16(x) __builtin_bswap16((uint16_t)(x))
  #define TLV_BSWAP32(x) __builtin_bswap32((uint32_t)(x))
  #define TLV_BSWAP64(x) __builtin_bswap64((uint64_t)(x))
#endif

#if TLV_IS_LITTLE_ENDIAN
  #define tlv_le16toh(x) ((uint16_t)(x))
  #define tlv_le32toh(x) ((uint32_t)(x))
  #define tlv_le64toh(x) ((uint64_t)(x))
  #define tlv_htole16(x) ((uint16_t)(x))
  #define tlv_htole32(x) ((uint32_t)(x))
  #define tlv_htole64(x) ((uint64_t)(x))
  #define tlv_be16toh(x) TLV_BSWAP16(x)
  #define tlv_be32toh(x) TLV_BSWAP32(x)
  #define tlv_be64toh(x) TLV_BSWAP64(x)
  #define tlv_htobe16(x) TLV_BSWAP16(x)
  #define tlv_htobe32(x) TLV_BSWAP32(x)
  #define tlv_htobe64(x) TLV_BSWAP64(x)
#else
  #define tlv_le16toh(x) TLV_BSWAP16(x)
  #define tlv_le32toh(x) TLV_BSWAP32(x)
  #define tlv_le64toh(x) TLV_BSWAP64(x)
  #define tlv_htole16(x) TLV_BSWAP16(x)
  #define tlv_htole32(x) TLV_BSWAP32(x)
  #define tlv_htole64(x) TLV_BSWAP64(x)
  #define tlv_be16toh(x) ((uint16_t)(x))
  #define tlv_be32toh(x) ((uint32_t)(x))
  #define tlv_be64toh(x) ((uint64_t)(x))
  #define tlv_htobe16(x) ((uint16_t)(x))
  #define tlv_htobe32(x) ((uint32_t)(x))
  #define tlv_htobe64(x) ((uint64_t)(x))
#endif

#endif /* TLV_PARSER_ENDIAN_H */
