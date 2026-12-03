#ifndef SOA_PARSER_H
#define SOA_PARSER_H

/**
 * @file soa_parser.h
 * @brief Struct-of-Arrays columnar batch parser and composer
 *
 * Wire format:
 *   +--------+--------+--------+-------------+-------------+
 *   | Count  | Schema | Bitmap | Column 0    | Column 1... |
 *   | (4B LE)| (2B LE)| (N B)  | (count * W) |             |
 *   +--------+--------+--------+-------------+-------------+
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SOA_MAX_COLUMNS    16U
#define SOA_MAX_SCHEMAS    64U
#define SOA_MAX_ROW_COUNT  (1024U * 1024U) /* 1M rows max */

typedef enum {
    SOA_TYPE_I8  = 0,
    SOA_TYPE_U8  = 1,
    SOA_TYPE_I16 = 2,
    SOA_TYPE_U16 = 3,
    SOA_TYPE_I32 = 4,
    SOA_TYPE_U32 = 5,
    SOA_TYPE_I64 = 6,
    SOA_TYPE_U64 = 7,
    SOA_TYPE_F32 = 8,
    SOA_TYPE_F64 = 9,
} SoaColumnType;

typedef enum {
    SOA_PARSE_OK = 0,
    SOA_PARSE_NEED_MORE,        /* Incomplete header or column payload */
    SOA_PARSE_UNKNOWN_SCHEMA,   /* Schema ID not found in registry */
    SOA_PARSE_COLUMN_MISMATCH,  /* Presence bitmap sets bits outside schema */
    SOA_PARSE_ROW_OVERFLOW,     /* Row count exceeds SOA_MAX_ROW_COUNT */
    SOA_PARSE_INVALID_INPUT,    /* NULL pointer or invalid schema */
} SoaParseResult;

/* ============================================================================
 * Schema & Explicit Registry
 * ============================================================================ */

typedef struct {
    const char   *name;
    SoaColumnType type;
} soa_column_def_t;

typedef struct {
    uint16_t         schema_id;
    uint8_t          column_count;
    soa_column_def_t columns[SOA_MAX_COLUMNS];
} soa_schema_t;

typedef struct {
    const soa_schema_t *schemas[SOA_MAX_SCHEMAS];
    size_t              count;
} soa_registry_t;

void                soa_registry_init(soa_registry_t *registry);
bool                soa_schema_is_valid(const soa_schema_t *schema);
int                 soa_registry_register(soa_registry_t *registry,
                                          const soa_schema_t *schema);
const soa_schema_t *soa_registry_find(const soa_registry_t *registry,
                                      uint16_t schema_id);
uint8_t             soa_type_width(SoaColumnType type);

/* ============================================================================
 * Parsed Batch (zero-copy)
 * ============================================================================ */

typedef struct {
    uint32_t            count;
    uint16_t            schema_id;
    const soa_schema_t *schema;
    uint16_t            present_mask;
    const uint8_t      *columns[SOA_MAX_COLUMNS];
    size_t              consumed;
} soa_batch_t;

static inline size_t soa_header_size(uint8_t column_count) {
    return 6U + (((size_t)column_count + 7U) / 8U);
}

SoaParseResult soa_peek_header(const uint8_t *data, size_t len,
                               uint32_t *out_count, uint16_t *out_schema);

SoaParseResult soa_parse(const soa_registry_t *registry,
                         const uint8_t *data, size_t len,
                         soa_batch_t *out);

/* ============================================================================
 * Column Accessors (overflow-safe size_t addressing + single-load LE decode)
 * ============================================================================ */

#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
     (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)) || \
    defined(_WIN32) || defined(__LITTLE_ENDIAN__)
  #define SOA_HOST_IS_LE 1
#else
  #define SOA_HOST_IS_LE 0
#endif

static inline int8_t soa_get_i8(const soa_batch_t *b, size_t col, uint32_t row) {
    return (int8_t)b->columns[col][(size_t)row];
}

static inline uint8_t soa_get_u8(const soa_batch_t *b, size_t col, uint32_t row) {
    return b->columns[col][(size_t)row];
}

static inline uint16_t soa_get_u16(const soa_batch_t *b, size_t col, uint32_t row) {
    const uint8_t *p = b->columns[col] + (size_t)row * 2U;
#if SOA_HOST_IS_LE
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
#else
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
#endif
}

static inline int16_t soa_get_i16(const soa_batch_t *b, size_t col, uint32_t row) {
    return (int16_t)soa_get_u16(b, col, row);
}

static inline uint32_t soa_get_u32(const soa_batch_t *b, size_t col, uint32_t row) {
    const uint8_t *p = b->columns[col] + (size_t)row * 4U;
#if SOA_HOST_IS_LE
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
#else
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
#endif
}

static inline int32_t soa_get_i32(const soa_batch_t *b, size_t col, uint32_t row) {
    return (int32_t)soa_get_u32(b, col, row);
}

static inline uint64_t soa_get_u64(const soa_batch_t *b, size_t col, uint32_t row) {
    const uint8_t *p = b->columns[col] + (size_t)row * 8U;
#if SOA_HOST_IS_LE
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
#else
    return (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
#endif
}

static inline int64_t soa_get_i64(const soa_batch_t *b, size_t col, uint32_t row) {
    return (int64_t)soa_get_u64(b, col, row);
}

static inline float soa_get_f32(const soa_batch_t *b, size_t col, uint32_t row) {
    uint32_t u = soa_get_u32(b, col, row);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static inline double soa_get_f64(const soa_batch_t *b, size_t col, uint32_t row) {
    uint64_t u = soa_get_u64(b, col, row);
    double f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

/* ============================================================================
 * Composing / Serialization
 * ============================================================================ */

size_t soa_wire_size(const soa_schema_t *schema, uint32_t count,
                     uint16_t present_mask);

size_t soa_build_header(const soa_schema_t *schema, uint32_t count,
                        uint16_t present_mask, uint8_t *out, size_t out_len);

/**
 * @brief Build a complete SoA wire batch from host-endian column arrays.
 * @param columns Array of at least schema->column_count pointers; entries for
 *                absent columns (bit == 0 in present_mask) or when count == 0
 *                may be NULL.
 * @return Total bytes written, or 0 on validation failure / insufficient buffer.
 */
size_t soa_build(const soa_schema_t *schema, uint32_t count,
                 uint16_t present_mask, const void *const *columns,
                 uint8_t *out, size_t out_len);

/**
 * @brief Serialize a wire-encoded/parsed soa_batch_t back into out[0..out_len).
 */
size_t soa_write(const soa_batch_t *batch, uint8_t *out, size_t out_len);

const char *soa_parse_result_string(SoaParseResult result);

#ifdef __cplusplus
}
#endif

#endif /* SOA_PARSER_H */
