#include <tlv_parser/error.h>
#include <string.h>

const char *tlv_error_string(TlvError err) {
    switch (err) {
    case TLV_OK:                       return "Success";
    case TLV_ERR_NEED_MORE:            return "Need more data";
    case TLV_ERR_INVALID_INPUT:        return "Invalid input";
    case TLV_ERR_INVALID_HEAD:         return "Invalid frame header";
    case TLV_ERR_INVALID_TAIL:         return "Invalid frame tail";
    case TLV_ERR_INVALID_VERSION:      return "Invalid version";
    case TLV_ERR_INVALID_PAYLOAD_TYPE: return "Invalid payload type";
    case TLV_ERR_PAYLOAD_TOO_LARGE:    return "Payload too large";
    case TLV_ERR_CRC_MISMATCH:         return "CRC mismatch";
    case TLV_ERR_BUFFER_OVERFLOW:      return "Buffer overflow";
    case TLV_ERR_OUT_OF_MEMORY:        return "Out of memory";
    default:                           return "Unknown error";
    }
}

void tlv_error_set(tlv_error_info_t *info, TlvError code, size_t offset,
                   uint32_t msg_id, const char *message) {
    if (!info)
        return;

    info->code = code;
    info->offset = offset;
    info->msg_id = msg_id;

    const char *src = message ? message : tlv_error_string(code);
    size_t len = strlen(src);
    if (len >= sizeof(info->message))
        len = sizeof(info->message) - 1U;
    memcpy(info->message, src, len);
    info->message[len] = '\0';
}
