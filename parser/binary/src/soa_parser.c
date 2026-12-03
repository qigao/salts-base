#include <soa_parser.h>
#include <limits.h>
#include <string.h>

static inline uint32_t soa_valid_column_mask(uint8_t column_count) {
    return (UINT32_C(1) << column_count) - 1U;
}

uint8_t soa_type_width(SoaColumnType type) {
    static const uint8_t widths[] = {
        1, 1, /* I8, U8 */
        2, 2, /* I16, U16 */
        4, 4, /* I32, U32 */
        8, 8, /* I64, U64 */
        4, 8, /* F32, F64 */
    };
    unsigned int idx = (unsigned int)type;
    return idx <= (unsigned int)SOA_TYPE_F64 ? widths[idx] : 0;
}

bool soa_schema_is_valid(const soa_schema_t *schema) {
    if (!schema || schema->column_count == 0 || schema->column_count > SOA_MAX_COLUMNS)
        return false;

    for (uint8_t col = 0; col < schema->column_count; ++col) {
        if (soa_type_width(schema->columns[col].type) == 0)
            return false;
    }
    return true;
}

void soa_registry_init(soa_registry_t *registry) {
    if (!registry)
        return;
    memset(registry, 0, sizeof(*registry));
}

int soa_registry_register(soa_registry_t *registry, const soa_schema_t *schema) {
    if (!registry || !soa_schema_is_valid(schema) || registry->count >= SOA_MAX_SCHEMAS)
        return -1;

    for (size_t i = 0; i < registry->count; ++i) {
        if (registry->schemas[i]->schema_id == schema->schema_id)
            return -1;
    }

    registry->schemas[registry->count++] = schema;
    return 0;
}

const soa_schema_t *soa_registry_find(const soa_registry_t *registry, uint16_t schema_id) {
    if (!registry)
        return NULL;

    for (size_t i = 0; i < registry->count; ++i) {
        if (registry->schemas[i]->schema_id == schema_id)
            return registry->schemas[i];
    }
    return NULL;
}

/* ============================================================================
 * Parsing
 * ============================================================================ */

SoaParseResult soa_peek_header(const uint8_t *data, size_t len,
                               uint32_t *out_count, uint16_t *out_schema) {
    if (!data || !out_count || !out_schema)
        return SOA_PARSE_INVALID_INPUT;

    if (len < 6U)
        return SOA_PARSE_NEED_MORE;

    *out_count = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                 ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    *out_schema = (uint16_t)((uint16_t)data[4] | ((uint16_t)data[5] << 8));
    return SOA_PARSE_OK;
}

SoaParseResult soa_parse(const soa_registry_t *registry,
                         const uint8_t *data, size_t len,
                         soa_batch_t *out) {
    if (!registry || !data || !out)
        return SOA_PARSE_INVALID_INPUT;

    uint32_t count = 0;
    uint16_t schema_id = 0;
    SoaParseResult peek = soa_peek_header(data, len, &count, &schema_id);
    if (peek != SOA_PARSE_OK)
        return peek;

    if (count > SOA_MAX_ROW_COUNT)
        return SOA_PARSE_ROW_OVERFLOW;

    const soa_schema_t *schema = soa_registry_find(registry, schema_id);
    if (!schema)
        return SOA_PARSE_UNKNOWN_SCHEMA;

    size_t bitmap_bytes = ((size_t)schema->column_count + 7U) / 8U;
    size_t header = 6U + bitmap_bytes;
    if (len < header)
        return SOA_PARSE_NEED_MORE;

    uint32_t present_mask = 0;
    for (size_t i = 0; i < bitmap_bytes; ++i) {
        present_mask |= (uint32_t)data[6U + i] << (i * 8U);
    }

    uint32_t valid_mask = soa_valid_column_mask(schema->column_count);
    if ((present_mask & ~valid_mask) != 0U)
        return SOA_PARSE_COLUMN_MISMATCH;

    size_t offset = header;
    const uint8_t *cols[SOA_MAX_COLUMNS] = {0};

    for (uint8_t col = 0; col < schema->column_count; ++col) {
        if ((present_mask & (UINT32_C(1) << col)) == 0U)
            continue;

        uint8_t width = soa_type_width(schema->columns[col].type);
        size_t col_size = (size_t)count * (size_t)width;
        if (col_size > len - offset)
            return SOA_PARSE_NEED_MORE;

        cols[col] = count > 0 ? (data + offset) : NULL;
        offset += col_size;
    }

    out->count = count;
    out->schema_id = schema_id;
    out->schema = schema;
    out->present_mask = (uint16_t)present_mask;
    memcpy(out->columns, cols, sizeof(cols));
    out->consumed = offset;
    return SOA_PARSE_OK;
}

/* ============================================================================
 * Composing / Serialization
 * ============================================================================ */

size_t soa_wire_size(const soa_schema_t *schema, uint32_t count,
                     uint16_t present_mask) {
    if (!soa_schema_is_valid(schema) || count > SOA_MAX_ROW_COUNT)
        return 0;

    uint32_t valid_mask = soa_valid_column_mask(schema->column_count);
    if (((uint32_t)present_mask & ~valid_mask) != 0U)
        return 0;

    size_t size = soa_header_size(schema->column_count);
    for (uint8_t col = 0; col < schema->column_count; ++col) {
        if ((present_mask & (UINT32_C(1) << col)) != 0U) {
            size_t col_size = (size_t)count * (size_t)soa_type_width(schema->columns[col].type);
            if (col_size > SIZE_MAX - size)
                return 0;
            size += col_size;
        }
    }
    return size;
}

size_t soa_build_header(const soa_schema_t *schema, uint32_t count,
                        uint16_t present_mask, uint8_t *out, size_t out_len) {
    if (!soa_schema_is_valid(schema) || !out || count > SOA_MAX_ROW_COUNT)
        return 0;

    uint32_t valid_mask = soa_valid_column_mask(schema->column_count);
    if (((uint32_t)present_mask & ~valid_mask) != 0U)
        return 0;

    size_t bitmap_bytes = ((size_t)schema->column_count + 7U) / 8U;
    size_t header_size = 6U + bitmap_bytes;
    if (out_len < header_size)
        return 0;

    out[0] = (uint8_t)(count);
    out[1] = (uint8_t)(count >> 8);
    out[2] = (uint8_t)(count >> 16);
    out[3] = (uint8_t)(count >> 24);
    out[4] = (uint8_t)(schema->schema_id);
    out[5] = (uint8_t)(schema->schema_id >> 8);

    for (size_t i = 0; i < bitmap_bytes; ++i) {
        out[6U + i] = (uint8_t)(present_mask >> (i * 8U));
    }

    return header_size;
}

#if !SOA_HOST_IS_LE
static void soa_write_column_be_to_le(uint8_t *dst, const uint8_t *src,
                                      uint32_t count, uint8_t width) {
    if (width == 1U) {
        memcpy(dst, src, count);
        return;
    }
    for (uint32_t r = 0; r < count; ++r) {
        const uint8_t *sp = src + (size_t)r * width;
        uint8_t *dp = dst + (size_t)r * width;
        for (uint8_t b = 0; b < width; ++b) {
            dp[b] = sp[width - 1U - b];
        }
    }
}
#endif

size_t soa_build(const soa_schema_t *schema, uint32_t count,
                 uint16_t present_mask, const void *const *columns,
                 uint8_t *out, size_t out_len) {
    size_t total = soa_wire_size(schema, count, present_mask);
    if (total == 0 || !out || out_len < total)
        return 0;
    if (count > 0 && present_mask != 0 && !columns)
        return 0;

    for (uint8_t col = 0; col < schema->column_count; ++col) {
        if ((present_mask & (UINT32_C(1) << col)) != 0U && count > 0 && !columns[col])
            return 0;
    }

    size_t offset = soa_build_header(schema, count, present_mask, out, out_len);
    if (offset == 0)
        return 0;

    for (uint8_t col = 0; col < schema->column_count; ++col) {
        if ((present_mask & (UINT32_C(1) << col)) == 0U || count == 0)
            continue;
        uint8_t width = soa_type_width(schema->columns[col].type);
        size_t col_size = (size_t)count * (size_t)width;
#if SOA_HOST_IS_LE
        memcpy(out + offset, columns[col], col_size);
#else
        soa_write_column_be_to_le(out + offset, (const uint8_t *)columns[col], count, width);
#endif
        offset += col_size;
    }
    return offset;
}

size_t soa_write(const soa_batch_t *batch, uint8_t *out, size_t out_len) {
    if (!batch || !batch->schema)
        return 0;

    size_t total = soa_wire_size(batch->schema, batch->count, batch->present_mask);
    if (total == 0 || !out || out_len < total)
        return 0;

    for (uint8_t col = 0; col < batch->schema->column_count; ++col) {
        if ((batch->present_mask & (UINT32_C(1) << col)) != 0U &&
            batch->count > 0 && !batch->columns[col])
            return 0;
    }

    size_t offset = soa_build_header(batch->schema, batch->count,
                                     batch->present_mask, out, out_len);
    if (offset == 0)
        return 0;

    for (uint8_t col = 0; col < batch->schema->column_count; ++col) {
        if ((batch->present_mask & (UINT32_C(1) << col)) == 0U || batch->count == 0)
            continue;
        size_t col_size = (size_t)batch->count *
                          (size_t)soa_type_width(batch->schema->columns[col].type);
        memcpy(out + offset, batch->columns[col], col_size);
        offset += col_size;
    }
    return offset;
}

const char *soa_parse_result_string(SoaParseResult result) {
    switch (result) {
    case SOA_PARSE_OK:              return "OK";
    case SOA_PARSE_NEED_MORE:       return "Need more data";
    case SOA_PARSE_UNKNOWN_SCHEMA:  return "Unknown schema";
    case SOA_PARSE_COLUMN_MISMATCH: return "Column mismatch";
    case SOA_PARSE_ROW_OVERFLOW:    return "Row count overflow";
    case SOA_PARSE_INVALID_INPUT:   return "Invalid input";
    default:                        return "Unknown error";
    }
}
