#ifndef TLV_PARSER_ERROR_H
#define TLV_PARSER_ERROR_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TLV_OK = 0,
    TLV_ERR_NEED_MORE            = -1,
    TLV_ERR_INVALID_INPUT        = -2,
    TLV_ERR_INVALID_HEAD         = -3,
    TLV_ERR_INVALID_TAIL         = -4,
    TLV_ERR_INVALID_VERSION      = -5,
    TLV_ERR_INVALID_PAYLOAD_TYPE = -6,
    TLV_ERR_PAYLOAD_TOO_LARGE    = -7,
    TLV_ERR_CRC_MISMATCH         = -8,
    TLV_ERR_BUFFER_OVERFLOW      = -9,
    TLV_ERR_OUT_OF_MEMORY        = -10,
} TlvError;

typedef struct {
    TlvError code;
    size_t   offset;
    uint32_t msg_id;
    char     message[128];
} tlv_error_info_t;

const char *tlv_error_string(TlvError err);

void tlv_error_set(tlv_error_info_t *info, TlvError code, size_t offset,
                   uint32_t msg_id, const char *message);

#ifdef __cplusplus
}
#endif

#endif /* TLV_PARSER_ERROR_H */
