#include <modbus_parser.h>
#include <core/bytes.h>
#include <stdlib.h>
#include <string.h>

struct modbus_stream_s {
    ModbusTransport transport;
    bytes_t         buf;
    size_t          expected;
    size_t          pending_consume;
};

/* Reflected CRC-16/MODBUS lookup table (polynomial 0xA001, init 0xFFFF). */
static const uint16_t MODBUS_CRC16_TABLE[256] = {
    0x0000U, 0xC0C1U, 0xC181U, 0x0140U, 0xC301U, 0x03C0U, 0x0280U, 0xC241U,
    0xC601U, 0x06C0U, 0x0780U, 0xC741U, 0x0500U, 0xC5C1U, 0xC481U, 0x0440U,
    0xCC01U, 0x0CC0U, 0x0D80U, 0xCD41U, 0x0F00U, 0xCFC1U, 0xCE81U, 0x0E40U,
    0x0A00U, 0xCAC1U, 0xCB81U, 0x0B40U, 0xC901U, 0x09C0U, 0x0880U, 0xC841U,
    0xD801U, 0x18C0U, 0x1980U, 0xD941U, 0x1B00U, 0xDBC1U, 0xDA81U, 0x1A40U,
    0x1E00U, 0xDEC1U, 0xDF81U, 0x1F40U, 0xDD01U, 0x1DC0U, 0x1C80U, 0xDC41U,
    0x1400U, 0xD4C1U, 0xD581U, 0x1540U, 0xD701U, 0x17C0U, 0x1680U, 0xD641U,
    0xD201U, 0x12C0U, 0x1380U, 0xD341U, 0x1100U, 0xD1C1U, 0xD081U, 0x1040U,
    0xF001U, 0x30C0U, 0x3180U, 0xF141U, 0x3300U, 0xF3C1U, 0xF281U, 0x3240U,
    0x3600U, 0xF6C1U, 0xF781U, 0x3740U, 0xF501U, 0x35C0U, 0x3480U, 0xF441U,
    0x3C00U, 0xFCC1U, 0xFD81U, 0x3D40U, 0xFF01U, 0x3FC0U, 0x3E80U, 0xFE41U,
    0xFA01U, 0x3AC0U, 0x3B80U, 0xFB41U, 0x3900U, 0xF9C1U, 0xF881U, 0x3840U,
    0x2800U, 0xE8C1U, 0xE981U, 0x2940U, 0xEB01U, 0x2BC0U, 0x2A80U, 0xEA41U,
    0xEE01U, 0x2EC0U, 0x2F80U, 0xEF41U, 0x2D00U, 0xEDC1U, 0xEC81U, 0x2C40U,
    0xE401U, 0x24C0U, 0x2580U, 0xE541U, 0x2700U, 0xE7C1U, 0xE681U, 0x2640U,
    0x2200U, 0xE2C1U, 0xE381U, 0x2340U, 0xE101U, 0x21C0U, 0x2080U, 0xE041U,
    0xA001U, 0x60C0U, 0x6180U, 0xA141U, 0x6300U, 0xA3C1U, 0xA281U, 0x6240U,
    0x6600U, 0xA6C1U, 0xA781U, 0x6740U, 0xA501U, 0x65C0U, 0x6480U, 0xA441U,
    0x6C00U, 0xACC1U, 0xAD81U, 0x6D40U, 0xAF01U, 0x6FC0U, 0x6E80U, 0xAE41U,
    0xAA01U, 0x6AC0U, 0x6B80U, 0xAB41U, 0x6900U, 0xA9C1U, 0xA881U, 0x6840U,
    0x7800U, 0xB8C1U, 0xB981U, 0x7940U, 0xBB01U, 0x7BC0U, 0x7A80U, 0xBA41U,
    0xBE01U, 0x7EC0U, 0x7F80U, 0xBF41U, 0x7D00U, 0xBDC1U, 0xBC81U, 0x7C40U,
    0xB401U, 0x74C0U, 0x7580U, 0xB541U, 0x7700U, 0xB7C1U, 0xB681U, 0x7640U,
    0x7200U, 0xB2C1U, 0xB381U, 0x7340U, 0xB101U, 0x71C0U, 0x7080U, 0xB041U,
    0x5000U, 0x90C1U, 0x9181U, 0x5140U, 0x9301U, 0x53C0U, 0x5280U, 0x9241U,
    0x9601U, 0x56C0U, 0x5780U, 0x9741U, 0x5500U, 0x95C1U, 0x9481U, 0x5440U,
    0x9C01U, 0x5CC0U, 0x5D80U, 0x9D41U, 0x5F00U, 0x9FC1U, 0x9E81U, 0x5E40U,
    0x5A00U, 0x9AC1U, 0x9B81U, 0x5B40U, 0x9901U, 0x59C0U, 0x5880U, 0x9841U,
    0x8801U, 0x48C0U, 0x4980U, 0x8941U, 0x4B00U, 0x8BC1U, 0x8A81U, 0x4A40U,
    0x4E00U, 0x8EC1U, 0x8F81U, 0x4F40U, 0x8D01U, 0x4DC0U, 0x4C80U, 0x8C41U,
    0x4400U, 0x84C1U, 0x8581U, 0x4540U, 0x8701U, 0x47C0U, 0x4680U, 0x8641U,
    0x8201U, 0x42C0U, 0x4380U, 0x8341U, 0x4100U, 0x81C1U, 0x8081U, 0x4040U,
};

static inline uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static inline void write_be16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static inline int modbus_pdu_size_valid(size_t data_size) {
    return data_size <= (MODBUS_MAX_PDU_SIZE - 1U);
}

static inline int modbus_transport_valid(ModbusTransport transport) {
    return transport == MODBUS_TRANSPORT_TCP || transport == MODBUS_TRANSPORT_RTU;
}

ModbusParseResult modbus_tcp_peek_size(const uint8_t *data, size_t len,
                                       size_t *out_size) {
    if (!data || !out_size)
        return MODBUS_PARSE_INVALID_INPUT;

    if (len < MODBUS_TCP_MBAP_SIZE)
        return MODBUS_PARSE_NEED_MORE;

    uint16_t protocol_id = read_be16(data + 2);
    if (protocol_id != 0)
        return MODBUS_PARSE_INVALID_PROTOCOL;

    uint16_t length = read_be16(data + 4);
    if (length < 2U || length > (MODBUS_MAX_PDU_SIZE + 1U))
        return MODBUS_PARSE_INVALID_LENGTH;

    *out_size = 6U + (size_t)length;
    return MODBUS_PARSE_OK;
}

ModbusParseResult modbus_tcp_parse(const uint8_t *data, size_t len,
                                   modbus_tcp_adu_t *out) {
    if (!data || !out)
        return MODBUS_PARSE_INVALID_INPUT;

    size_t total = 0;
    ModbusParseResult peek = modbus_tcp_peek_size(data, len, &total);
    if (peek != MODBUS_PARSE_OK)
        return peek;

    if (len < total)
        return MODBUS_PARSE_NEED_MORE;

    uint16_t length = read_be16(data + 4);
    size_t pdu_size = (size_t)length - 1U;

    out->transaction_id = read_be16(data);
    out->protocol_id = read_be16(data + 2);
    out->length = length;
    out->unit_id = data[6];
    out->pdu.function_code = data[7];
    out->pdu.data_size = pdu_size - 1U;
    out->pdu.data = out->pdu.data_size > 0 ? (data + 8) : NULL;
    out->consumed = total;
    return MODBUS_PARSE_OK;
}

size_t modbus_tcp_wire_size(size_t pdu_data_size) {
    return modbus_pdu_size_valid(pdu_data_size)
               ? (MODBUS_TCP_MIN_ADU_SIZE + pdu_data_size)
               : 0;
}

size_t modbus_tcp_build(uint16_t transaction_id, uint8_t unit_id,
                        uint8_t function_code, const uint8_t *pdu_data,
                        size_t pdu_data_size, uint8_t *out, size_t out_len) {
    size_t total = modbus_tcp_wire_size(pdu_data_size);
    if (total == 0 || !out || (pdu_data_size > 0 && !pdu_data) || out_len < total)
        return 0;

    write_be16(out, transaction_id);
    write_be16(out + 2, 0);
    write_be16(out + 4, (uint16_t)(2U + pdu_data_size));
    out[6] = unit_id;
    out[7] = function_code;
    if (pdu_data_size > 0)
        memcpy(out + 8, pdu_data, pdu_data_size);
    return total;
}

size_t modbus_tcp_write(const modbus_tcp_adu_t *adu, uint8_t *out,
                        size_t out_len) {
    if (!adu || adu->protocol_id != 0)
        return 0;
    return modbus_tcp_build(adu->transaction_id, adu->unit_id,
                            adu->pdu.function_code, adu->pdu.data,
                            adu->pdu.data_size, out, out_len);
}

uint16_t modbus_rtu_crc16(const uint8_t *data, size_t len) {
    if (!data && len > 0)
        return 0;

    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc = (uint16_t)((crc >> 8) ^ MODBUS_CRC16_TABLE[(crc ^ data[i]) & 0xFFU]);
    }
    return crc;
}

ModbusParseResult modbus_rtu_parse(const uint8_t *data, size_t len,
                                   modbus_rtu_adu_t *out) {
    if (!data || !out)
        return MODBUS_PARSE_INVALID_INPUT;

    if (len < MODBUS_RTU_MIN_ADU_SIZE)
        return MODBUS_PARSE_NEED_MORE;

    if (len > MODBUS_RTU_MAX_ADU_SIZE)
        return MODBUS_PARSE_INVALID_LENGTH;

    uint16_t expected = modbus_rtu_crc16(data, len - 2U);
    uint16_t wire_crc = (uint16_t)(data[len - 2U] | ((uint16_t)data[len - 1U] << 8));
    if (expected != wire_crc)
        return MODBUS_PARSE_CRC_MISMATCH;

    out->address = data[0];
    out->pdu.function_code = data[1];
    out->pdu.data_size = len - 4U;
    out->pdu.data = out->pdu.data_size > 0 ? (data + 2) : NULL;
    out->crc = wire_crc;
    out->consumed = len;
    return MODBUS_PARSE_OK;
}

size_t modbus_rtu_wire_size(size_t pdu_data_size) {
    return modbus_pdu_size_valid(pdu_data_size)
               ? (MODBUS_RTU_MIN_ADU_SIZE + pdu_data_size)
               : 0;
}

size_t modbus_rtu_build(uint8_t address, uint8_t function_code,
                        const uint8_t *pdu_data, size_t pdu_data_size,
                        uint8_t *out, size_t out_len) {
    size_t total = modbus_rtu_wire_size(pdu_data_size);
    if (total == 0 || !out || (pdu_data_size > 0 && !pdu_data) || out_len < total)
        return 0;

    out[0] = address;
    out[1] = function_code;
    if (pdu_data_size > 0)
        memcpy(out + 2, pdu_data, pdu_data_size);

    uint16_t crc = modbus_rtu_crc16(out, total - 2U);
    out[total - 2U] = (uint8_t)crc;
    out[total - 1U] = (uint8_t)(crc >> 8);
    return total;
}

size_t modbus_rtu_write(const modbus_rtu_adu_t *adu, uint8_t *out,
                        size_t out_len) {
    if (!adu)
        return 0;
    return modbus_rtu_build(adu->address, adu->pdu.function_code,
                            adu->pdu.data, adu->pdu.data_size, out, out_len);
}

ModbusParseResult modbus_parse(ModbusTransport transport, const uint8_t *data,
                               size_t len, modbus_adu_t *out) {
    if (!out)
        return MODBUS_PARSE_INVALID_INPUT;

    if (transport == MODBUS_TRANSPORT_TCP) {
        ModbusParseResult result = modbus_tcp_parse(data, len, &out->frame.tcp);
        if (result == MODBUS_PARSE_OK)
            out->transport = MODBUS_TRANSPORT_TCP;
        return result;
    }

    if (transport == MODBUS_TRANSPORT_RTU) {
        ModbusParseResult result = modbus_rtu_parse(data, len, &out->frame.rtu);
        if (result == MODBUS_PARSE_OK)
            out->transport = MODBUS_TRANSPORT_RTU;
        return result;
    }

    return MODBUS_PARSE_INVALID_INPUT;
}

size_t modbus_write(const modbus_adu_t *adu, uint8_t *out, size_t out_len) {
    if (!adu)
        return 0;

    if (adu->transport == MODBUS_TRANSPORT_TCP)
        return modbus_tcp_write(&adu->frame.tcp, out, out_len);

    if (adu->transport == MODBUS_TRANSPORT_RTU)
        return modbus_rtu_write(&adu->frame.rtu, out, out_len);

    return 0;
}

static void modbus_stream_retire_previous(modbus_stream_t *stream) {
    if (stream->pending_consume > 0) {
        (void)bytes_consume(&stream->buf, stream->pending_consume);
        stream->pending_consume = 0;
    }
}

modbus_stream_t *modbus_stream_create(ModbusTransport transport,
                                      size_t max_buffer_size) {
    if (!modbus_transport_valid(transport))
        return NULL;

    if (max_buffer_size == 0) {
        max_buffer_size = (transport == MODBUS_TRANSPORT_TCP)
                              ? MODBUS_TCP_MAX_ADU_SIZE
                              : MODBUS_RTU_MAX_ADU_SIZE;
    }

    modbus_stream_t *stream = (modbus_stream_t *)calloc(1, sizeof(*stream));
    if (!stream)
        return NULL;

    if (bytes_init(&stream->buf, max_buffer_size) != SALTS_OK) {
        free(stream);
        return NULL;
    }

    stream->transport = transport;
    return stream;
}

ModbusParseResult modbus_stream_feed(modbus_stream_t *stream,
                                     const uint8_t *data, size_t len,
                                     modbus_adu_t *out) {
    if (!stream || !out || (!data && len > 0))
        return MODBUS_PARSE_INVALID_INPUT;

    /* Retire the previous ADU only now so its zero-copy pdu.data view stayed
     * intact across the entire interval between feed calls. */
    modbus_stream_retire_previous(stream);

    if (len > 0) {
        int rc = bytes_append(&stream->buf, data, len);
        if (rc != SALTS_OK)
            return MODBUS_PARSE_BUFFER_OVERFLOW;
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&stream->buf, &view);

    if (stream->transport == MODBUS_TRANSPORT_RTU) {
        if (len > 0 || view.size == 0)
            return MODBUS_PARSE_NEED_MORE;

        ModbusParseResult result = modbus_rtu_parse(view.data, view.size,
                                                    &out->frame.rtu);
        if (result != MODBUS_PARSE_OK)
            return result;
        out->transport = MODBUS_TRANSPORT_RTU;
        stream->pending_consume = view.size;
        stream->expected = 0;
        return MODBUS_PARSE_OK;
    }

    if (view.size == 0)
        return MODBUS_PARSE_NEED_MORE;

    if (stream->expected == 0) {
        size_t expected = 0;
        ModbusParseResult peek = modbus_tcp_peek_size(view.data, view.size, &expected);
        if (peek != MODBUS_PARSE_OK)
            return peek;
        if (expected > stream->buf.max_bytes)
            return MODBUS_PARSE_BUFFER_OVERFLOW;
        stream->expected = expected;
    }

    if (view.size < stream->expected)
        return MODBUS_PARSE_NEED_MORE;

    ModbusParseResult result = modbus_tcp_parse(view.data, stream->expected,
                                                &out->frame.tcp);
    if (result != MODBUS_PARSE_OK)
        return result;

    out->transport = MODBUS_TRANSPORT_TCP;
    stream->pending_consume = stream->expected;
    stream->expected = 0;
    return MODBUS_PARSE_OK;
}

size_t modbus_stream_remaining(const modbus_stream_t *stream,
                               const uint8_t **out_remaining) {
    if (!stream) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&stream->buf, &view);
    if (view.size <= stream->pending_consume) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    if (out_remaining)
        *out_remaining = view.data + stream->pending_consume;
    return view.size - stream->pending_consume;
}

void modbus_stream_reset(modbus_stream_t *stream) {
    if (!stream)
        return;
    bytes_reset(&stream->buf);
    stream->expected = 0;
    stream->pending_consume = 0;
}

void modbus_stream_destroy(modbus_stream_t *stream) {
    if (!stream)
        return;
    bytes_destroy(&stream->buf);
    free(stream);
}

const char *modbus_parse_result_string(ModbusParseResult result) {
    switch (result) {
    case MODBUS_PARSE_OK:               return "OK";
    case MODBUS_PARSE_NEED_MORE:        return "Need more data";
    case MODBUS_PARSE_INVALID_INPUT:    return "Invalid input";
    case MODBUS_PARSE_INVALID_PROTOCOL: return "Invalid protocol";
    case MODBUS_PARSE_INVALID_LENGTH:   return "Invalid length";
    case MODBUS_PARSE_CRC_MISMATCH:     return "CRC mismatch";
    case MODBUS_PARSE_BUFFER_OVERFLOW:  return "Buffer overflow";
    default:                            return "Unknown error";
    }
}
