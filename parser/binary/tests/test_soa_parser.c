/**
 * SoA Parser Tests
 * Tests for Struct-of-Arrays columnar data parser and composer
 */

#include <soa_parser.h>
#include "tinytest.h"
#include <stdlib.h>
#include <string.h>

/* Test schema: sensor data */
static const soa_schema_t sensor_schema = {
    .schema_id = 0x0001,
    .column_count = 3,
    .columns = {
        {"timestamp", SOA_TYPE_I64},
        {"sensor_id", SOA_TYPE_U16},
        {"value",     SOA_TYPE_F32},
    }
};

/* Test schema: game state */
static const soa_schema_t game_schema = {
    .schema_id = 0x0002,
    .column_count = 4,
    .columns = {
        {"entity_id", SOA_TYPE_U32},
        {"x",         SOA_TYPE_F32},
        {"y",         SOA_TYPE_F32},
        {"z",         SOA_TYPE_F32},
    }
};

static soa_registry_t reg;

/* Helper: write little-endian values */
static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void write_le64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (i * 8));
    }
}

static void write_f32(uint8_t *p, float v) {
    union { float f; uint32_t u; } conv = { .f = v };
    write_le32(p, conv.u);
}

spec("soa_parser") {
  before_each() {
    soa_registry_init(&reg);
    check_equal(soa_registry_register(&reg, &sensor_schema), 0);
    check_equal(soa_registry_register(&reg, &game_schema), 0);
  }

  describe("Schema Management") {
    it("should successfully find a registered schema by its ID") {
        const soa_schema_t *found = soa_registry_find(&reg, 0x0001);
        check_not_null(found);
        check_equal(found->schema_id, 0x0001);
        check_equal(found->column_count, 3);
    }

    it("should return NULL when searching for a non-existent schema ID") {
        const soa_schema_t *found = soa_registry_find(&reg, 0xFFFF);
        check_null(found);
    }

    it("should reject invalid schemas and out-of-range column types") {
        soa_schema_t zero_cols = { .schema_id = 0x0090, .column_count = 0 };
        soa_schema_t too_many = { .schema_id = 0x0091, .column_count = 17 };
        soa_schema_t bad_type = {
            .schema_id = 0x0092,
            .column_count = 1,
            .columns = { {"bad", (SoaColumnType)99} }
        };

        check_false(soa_schema_is_valid(NULL));
        check_false(soa_schema_is_valid(&zero_cols));
        check_false(soa_schema_is_valid(&too_many));
        check_false(soa_schema_is_valid(&bad_type));
        check_equal(soa_registry_register(&reg, &zero_cols), -1);
        check_equal(soa_registry_register(&reg, &too_many), -1);
        check_equal(soa_registry_register(&reg, &bad_type), -1);

        check_equal(soa_type_width((SoaColumnType)-1), 0);
        check_equal(soa_type_width((SoaColumnType)99), 0);
    }

    it("should return correct byte width for all SOA types") {
        check_equal(soa_type_width(SOA_TYPE_I8), 1);
        check_equal(soa_type_width(SOA_TYPE_U8), 1);
        check_equal(soa_type_width(SOA_TYPE_I16), 2);
        check_equal(soa_type_width(SOA_TYPE_U16), 2);
        check_equal(soa_type_width(SOA_TYPE_I32), 4);
        check_equal(soa_type_width(SOA_TYPE_U32), 4);
        check_equal(soa_type_width(SOA_TYPE_I64), 8);
        check_equal(soa_type_width(SOA_TYPE_U64), 8);
        check_equal(soa_type_width(SOA_TYPE_F32), 4);
        check_equal(soa_type_width(SOA_TYPE_F64), 8);
    }
  }

  describe("Binary Parsing") {
    it("should successfully parse a complete batch of sensor data") {
        uint8_t buf[64];
        uint8_t *p = buf;

        write_le32(p, 2);  p += 4;
        write_le16(p, 0x0001);  p += 2;
        *p++ = 0x07;

        write_le64(p, 1000); p += 8;
        write_le64(p, 2000); p += 8;

        write_le16(p, 42); p += 2;
        write_le16(p, 43); p += 2;

        write_f32(p, 3.14f); p += 4;
        write_f32(p, 2.71f); p += 4;

        size_t total = (size_t)(p - buf);

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, total, &batch);

        check_equal(result, SOA_PARSE_OK);
        check_equal(batch.count, 2);
        check_equal(batch.schema_id, 0x0001);
        check_not_null(batch.schema);
        check_equal(batch.present_mask, 0x07);
        check_equal(batch.consumed, total);

        check_not_null(batch.columns[0]);
        check_not_null(batch.columns[1]);
        check_not_null(batch.columns[2]);

        check_equal((int)soa_get_i64(&batch, 0, 0), 1000);
        check_equal((int)soa_get_i64(&batch, 0, 1), 2000);
        check_equal(soa_get_u16(&batch, 1, 0), 42);
        check_equal(soa_get_u16(&batch, 1, 1), 43);
        check_within(soa_get_f32(&batch, 2, 0), 3.14f, 1e-6f);
        check_within(soa_get_f32(&batch, 2, 1), 2.71f, 1e-6f);
    }

    it("should correctly handle batches with partial columns present") {
        uint8_t buf[64];
        uint8_t *p = buf;

        write_le32(p, 2);  p += 4;
        write_le16(p, 0x0001);  p += 2;
        *p++ = 0x05;

        write_le64(p, 1000); p += 8;
        write_le64(p, 2000); p += 8;

        write_f32(p, 3.14f); p += 4;
        write_f32(p, 2.71f); p += 4;

        size_t total = (size_t)(p - buf);

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, total, &batch);

        check_equal(result, SOA_PARSE_OK);
        check_equal(batch.present_mask, 0x05);

        check_not_null(batch.columns[0]);
        check_null(batch.columns[1]);
        check_not_null(batch.columns[2]);
    }

    it("should reject extraneous bitmap bits beyond schema column_count") {
        uint8_t buf[64];
        uint8_t *p = buf;

        write_le32(p, 0);  p += 4;
        write_le16(p, 0x0001);  p += 2;
        *p++ = 0x08; /* Bit 3 set for a 3-column schema */

        soa_batch_t batch;
        check_equal(soa_parse(&reg, buf, (size_t)(p - buf), &batch),
                    SOA_PARSE_COLUMN_MISMATCH);
    }

    it("should successfully parse an empty batch (0 rows) with NULL column pointers") {
        uint8_t buf[16];
        uint8_t *p = buf;

        write_le32(p, 0);  p += 4;
        write_le16(p, 0x0001);  p += 2;
        *p++ = 0x07;

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, (size_t)(p - buf), &batch);

        check_equal(result, SOA_PARSE_OK);
        check_equal(batch.count, 0);
        check_null(batch.columns[0]);
        check_null(batch.columns[1]);
        check_null(batch.columns[2]);
    }

    it("should return SOA_PARSE_NEED_MORE when header is incomplete") {
        uint8_t buf[4] = {0x01, 0x00, 0x00, 0x00};

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, sizeof(buf), &batch);

        check_equal(result, SOA_PARSE_NEED_MORE);
    }

    it("should return SOA_PARSE_NEED_MORE when column data is missing") {
        uint8_t buf[16];
        uint8_t *p = buf;

        write_le32(p, 10);  p += 4;
        write_le16(p, 0x0001);  p += 2;
        *p++ = 0x07;

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, (size_t)(p - buf), &batch);

        check_equal(result, SOA_PARSE_NEED_MORE);
    }

    it("should return SOA_PARSE_UNKNOWN_SCHEMA for unregistered schema IDs") {
        uint8_t buf[16];
        uint8_t *p = buf;

        write_le32(p, 1);  p += 4;
        write_le16(p, 0xFFFF);  p += 2;
        *p++ = 0x01;

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, (size_t)(p - buf), &batch);

        check_equal(result, SOA_PARSE_UNKNOWN_SCHEMA);
    }
  }

  describe("Header Peeking") {
    it("should correctly peek at batch header without consuming data") {
        uint8_t buf[16];
        write_le32(buf, 100);
        write_le16(buf + 4, 0x0042);

        uint32_t count = 0;
        uint16_t schema = 0;
        SoaParseResult result = soa_peek_header(buf, sizeof(buf), &count, &schema);

        check_equal(result, SOA_PARSE_OK);
        check_equal(count, 100);
        check_equal(schema, 0x0042);
    }
  }

  describe("Serialization (Building & Writing)") {
    it("should calculate correct wire size for various batch configurations") {
        size_t size = soa_wire_size(&sensor_schema, 10, 0x07);
        check_equal(size, 147);

        size = soa_wire_size(&sensor_schema, 10, 0x01);
        check_equal(size, 87);

        size = soa_wire_size(&sensor_schema, 10, 0x00);
        check_equal(size, 7);

        /* Extraneous mask bit or row overflow returns 0 */
        check_equal(soa_wire_size(&sensor_schema, 10, 0x08), 0);
        check_equal(soa_wire_size(&sensor_schema, SOA_MAX_ROW_COUNT + 1, 0x01), 0);
    }

    it("should build a valid batch header correctly") {
        uint8_t buf[16];

        size_t written = soa_build_header(&sensor_schema, 42, 0x05, buf, sizeof(buf));

        check_equal(written, 7);

        uint32_t count = buf[0] | ((uint32_t)buf[1] << 8) |
                         ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
        check_equal(count, 42);

        uint16_t schema = buf[4] | ((uint16_t)buf[5] << 8);
        check_equal(schema, 0x0001);

        check_equal(buf[6], 0x05);
    }

    it("should return 0 when destination buffer is too small for header") {
        uint8_t buf[4];
        size_t written = soa_build_header(&sensor_schema, 42, 0x07, buf, sizeof(buf));
        check_equal(written, 0);
    }

    it("should compose full and partial SoA batches via soa_build and roundtrip via soa_write") {
        const int64_t ts[3]  = {10000LL, -20000LL, 30000LL};
        const uint16_t ids[3] = {101U, 102U, 103U};
        const float vals[3]   = {1.25f, -2.5f, 8.75f};
        const void *cols[3]   = {ts, ids, vals};

        uint8_t wire[128];
        size_t written = soa_build(&sensor_schema, 3, 0x07, cols, wire, sizeof(wire));
        check_equal(written, soa_wire_size(&sensor_schema, 3, 0x07));

        soa_batch_t parsed;
        check_equal(soa_parse(&reg, wire, written, &parsed), SOA_PARSE_OK);
        check_equal(parsed.count, 3);
        check_equal((int)soa_get_i64(&parsed, 0, 1), -20000);
        check_equal(soa_get_u16(&parsed, 1, 2), 103U);
        check_within(soa_get_f32(&parsed, 2, 0), 1.25f, 1e-6f);

        /* Re-serialize parsed batch via soa_write */
        uint8_t copy[128];
        size_t copy_len = soa_write(&parsed, copy, sizeof(copy));
        check_equal(copy_len, written);
        check_equal(copy, wire, written);

        /* Partial batch (skip column 1 with NULL pointer) */
        const void *partial_cols[3] = {ts, NULL, vals};
        size_t partial_len = soa_build(&sensor_schema, 3, 0x05, partial_cols, wire, sizeof(wire));
        check_equal(partial_len, soa_wire_size(&sensor_schema, 3, 0x05));
        check_equal(soa_parse(&reg, wire, partial_len, &parsed), SOA_PARSE_OK);
        check_null(parsed.columns[1]);
        check_within(soa_get_f32(&parsed, 2, 2), 8.75f, 1e-6f);
    }
  }

  describe("Data Accessors") {
    it("should correctly access I8 and U8 column data") {
        static const soa_schema_t byte_schema = {
            .schema_id = 0x0010,
            .column_count = 2,
            .columns = {
                {"signed", SOA_TYPE_I8},
                {"unsigned", SOA_TYPE_U8},
            }
        };
        check_equal(soa_registry_register(&reg, &byte_schema), 0);

        uint8_t buf[16];
        uint8_t *p = buf;
        write_le32(p, 2); p += 4;
        write_le16(p, 0x0010); p += 2;
        *p++ = 0x03;

        *p++ = (uint8_t)-10;
        *p++ = (uint8_t)127;

        *p++ = 200;
        *p++ = 255;

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, (size_t)(p - buf), &batch);
        check_equal(result, SOA_PARSE_OK);

        check_equal(soa_get_i8(&batch, 0, 0), -10);
        check_equal(soa_get_i8(&batch, 0, 1), 127);
        check_equal(soa_get_u8(&batch, 1, 0), 200);
        check_equal(soa_get_u8(&batch, 1, 1), 255);
    }

    it("should correctly access I32 and U32 column data") {
        static const soa_schema_t int_schema = {
            .schema_id = 0x0011,
            .column_count = 2,
            .columns = {
                {"signed", SOA_TYPE_I32},
                {"unsigned", SOA_TYPE_U32},
            }
        };
        check_equal(soa_registry_register(&reg, &int_schema), 0);

        uint8_t buf[32];
        uint8_t *p = buf;
        write_le32(p, 2); p += 4;
        write_le16(p, 0x0011); p += 2;
        *p++ = 0x03;

        write_le32(p, (uint32_t)-12345); p += 4;
        write_le32(p, (uint32_t)67890); p += 4;

        write_le32(p, 0xDEADBEEF); p += 4;
        write_le32(p, 0xCAFEBABE); p += 4;

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, (size_t)(p - buf), &batch);
        check_equal(result, SOA_PARSE_OK);

        check_equal(soa_get_i32(&batch, 0, 0), -12345);
        check_equal(soa_get_i32(&batch, 0, 1), 67890);
        check_equal(soa_get_u32(&batch, 1, 0), 0xDEADBEEF);
        check_equal(soa_get_u32(&batch, 1, 1), 0xCAFEBABE);
    }

    it("should correctly access F64 column data with appropriate precision") {
        static const soa_schema_t double_schema = {
            .schema_id = 0x0012,
            .column_count = 1,
            .columns = {
                {"value", SOA_TYPE_F64},
            }
        };
        check_equal(soa_registry_register(&reg, &double_schema), 0);

        const double vals[2] = {3.14159265358979, 2.71828182845904};
        const void *cols[1] = {vals};
        uint8_t buf[32];
        size_t written = soa_build(&double_schema, 2, 0x01, cols, buf, sizeof(buf));
        check_equal(written, 23);

        soa_batch_t batch;
        SoaParseResult result = soa_parse(&reg, buf, written, &batch);
        check_equal(result, SOA_PARSE_OK);

        check_within(soa_get_f64(&batch, 0, 0), 3.14159265358979, 1e-12);
        check_within(soa_get_f64(&batch, 0, 1), 2.71828182845904, 1e-12);
    }
  }

  describe("Utility Helpers") {
    it("should return human-readable strings for all parse results") {
        check_not_null(soa_parse_result_string(SOA_PARSE_OK));
        check_not_null(soa_parse_result_string(SOA_PARSE_NEED_MORE));
        check_not_null(soa_parse_result_string(SOA_PARSE_UNKNOWN_SCHEMA));
        check_not_null(soa_parse_result_string(SOA_PARSE_COLUMN_MISMATCH));
        check_not_null(soa_parse_result_string(SOA_PARSE_ROW_OVERFLOW));
        check_not_null(soa_parse_result_string(SOA_PARSE_INVALID_INPUT));
    }

    it("should calculate correct header byte size based on column count") {
        check_equal(soa_header_size(1), 7);
        check_equal(soa_header_size(8), 7);
        check_equal(soa_header_size(9), 8);
        check_equal(soa_header_size(16), 8);
    }
  }
}
