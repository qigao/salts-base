#include <csv_parser.h>
#include <csv_stream_processor.h>
#include <cyaml.h>
#include <dsv_filter.h>
#include <core/tstr.h>
#include <tinytest.h>
#include <toml.h>
#include <xml_parser/xml_parser.h>
#include <xml_parser/xml_sax.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Every workload owns its input until all parser instances have been freed.
 * Fixture construction, validation and assertions are outside timed batches. */
static tstr scan_fixture(const char *prefix, const char *fill, size_t bytes,
                         const char *suffix) {
  tstr payload = tstr_repeat(fill, bytes);
  if (!payload) return NULL;
  tstr source = tstr_dup(prefix);
  if (!source || !tstr_append(&source, tstr_to_v(payload)) ||
      !tstr_append(&source, vstr_from_cstr(suffix))) {
    tstr_free(source);
    source = NULL;
  }
  tstr_free(payload);
  return source;
}

#define XML_SCAN_BENCH(title_, prefix_, fill_, bytes_, suffix_) \
  bench(title_) { \
    tstr source = scan_fixture(prefix_, fill_, bytes_, suffix_); \
    check_not_null(source); \
    const xml_sax_handler_t handler = {0}; \
    const size_t length = tstr_len(source); \
    size_t failures = 0u; \
    benchmark_ops("parse XML SAX document", 32, 8) { \
      for (size_t operation = 0u; operation < 8u; ++operation) { \
        xml_sax_parser_t *parser = xml_sax_parser_create(&handler, NULL, length); \
        if (!parser) { ++failures; continue; } \
        if (xml_sax_parser_feed(parser, source, length) != 0 || \
            xml_sax_parser_finish(parser) != 0) ++failures; \
        xml_sax_parser_destroy(parser); \
      } \
    } \
    check_equal(failures, 0u); \
    tstr_free(source); \
  }

suite("XML bounded searches") {
  XML_SCAN_BENCH("16-byte XML comment", "<r><!--", "x", 16u, "--></r>")
  XML_SCAN_BENCH("64-KiB XML comment", "<r><!--", "x", 65536u, "--></r>")
  XML_SCAN_BENCH("64-KiB XML CDATA", "<r><![CDATA[", "x", 65536u, "]]></r>")
  XML_SCAN_BENCH("64-KiB XML attribute", "<r a='", "x", 65536u, "'/>")
  XML_SCAN_BENCH("64-KiB XML whitespace", "<r ", " ", 65536u, "a='v'/>")
  XML_SCAN_BENCH("64-KiB quoted XML DOCTYPE", "<!DOCTYPE r [<!ENTITY v '\x22", "x", 65536u, "\x22'>]><r/>")
}

static volatile size_t xml_bench_sink;

static tstr xml_catalog_fixture(size_t item_count, bool namespaced) {
  tstr doc = tstr_dup(namespaced
                          ? "<?xml version='1.0' encoding='UTF-8'?>\n"
                            "<ns:catalog xmlns:ns='urn:salts:catalog' ns:version='2.1'>\n"
                          : "<?xml version='1.0' encoding='UTF-8'?>\n"
                            "<catalog version='2.1'>\n");
  if (!doc) return NULL;
  for (size_t i = 0u; i < item_count; ++i) {
    char row[256];
    int n = namespaced
                ? snprintf(row, sizeof(row),
                           "  <ns:item ns:id='item-%zu' ns:sku='SKU-%04zu' ns:active='true'>\n"
                           "    <ns:name>Product Widget %zu</ns:name>\n"
                           "    <ns:price>%zu.95</ns:price>\n"
                           "    <ns:meta ns:k1='v1' ns:k2='v2'/>\n"
                           "  </ns:item>\n",
                           i, i, i, (i % 99u) + 1u)
                : snprintf(row, sizeof(row),
                           "  <item id='item-%zu' sku='SKU-%04zu' active='true'>\n"
                           "    <name>Product Widget %zu</name>\n"
                           "    <price>%zu.95</price>\n"
                           "    <meta k1='v1' k2='v2'/>\n"
                           "  </item>\n",
                           i, i, i, (i % 99u) + 1u);
    if (n <= 0 || (size_t)n >= sizeof(row) || !tstr_append(&doc, vstr_from_cstr(row))) {
      tstr_free(doc);
      return NULL;
    }
  }
  if (!tstr_append(&doc, vstr_from_cstr(namespaced ? "</ns:catalog>\n" : "</catalog>\n"))) {
    tstr_free(doc);
    return NULL;
  }
  return doc;
}

static int xml_sax_bench_start(void *ctx, const char *name, size_t name_len) {
  (void)name;
  size_t *acc = (size_t *)ctx;
  *acc += name_len;
  return 0;
}

static int xml_sax_bench_attr(void *ctx, const char *name, size_t name_len,
                              const char *value, size_t value_len) {
  (void)name;
  (void)value;
  size_t *acc = (size_t *)ctx;
  *acc += name_len + value_len;
  return 0;
}

static int xml_sax_bench_text(void *ctx, const char *text, size_t text_len) {
  (void)text;
  size_t *acc = (size_t *)ctx;
  *acc += text_len;
  return 0;
}

suite("XML structured workloads") {
  bench("256-item XML SAX catalog") {
    tstr source = xml_catalog_fixture(256u, false);
    check_not_null(source);
    const size_t length = tstr_len(source);
    xml_sax_handler_t handler = {0};
    handler.on_element_start = xml_sax_bench_start;
    handler.on_attribute = xml_sax_bench_attr;
    handler.on_text = xml_sax_bench_text;
    size_t failures = 0u;
    size_t acc = 0u;
    benchmark_ops("parse XML SAX catalog", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        xml_sax_parser_t *parser = xml_sax_parser_create(&handler, &acc, length);
        if (!parser) { ++failures; continue; }
        if (xml_sax_parser_feed(parser, source, length) != 0 ||
            xml_sax_parser_finish(parser) != 0) ++failures;
        xml_sax_parser_destroy(parser);
      }
    }
    xml_bench_sink = acc;
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("256-item XML DOM catalog") {
    tstr source = xml_catalog_fixture(256u, false);
    check_not_null(source);
    const size_t length = tstr_len(source);
    size_t failures = 0u;
    benchmark_ops("parse XML DOM catalog", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        xml_document doc = {0};
        if (xml_parse(&doc, source, length, NULL, NULL) != SALTS_XML_OK) ++failures;
        xml_document_destroy(&doc);
      }
    }
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("256-item namespaced XML DOM catalog") {
    tstr source = xml_catalog_fixture(256u, true);
    check_not_null(source);
    const size_t length = tstr_len(source);
    size_t failures = 0u;
    benchmark_ops("parse namespaced XML DOM catalog", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        xml_document doc = {0};
        if (xml_parse(&doc, source, length, NULL, NULL) != SALTS_XML_OK) ++failures;
        xml_document_destroy(&doc);
      }
    }
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("64-KiB XML DOM text and attribute") {
    tstr attr_part = scan_fixture("<r a='", "x", 32768u, "'>");
    tstr text_part = scan_fixture("", "y", 32768u, "</r>");
    check_not_null(attr_part);
    check_not_null(text_part);
    check_true(tstr_append(&attr_part, tstr_to_v(text_part)));
    tstr_free(text_part);
    const size_t length = tstr_len(attr_part);
    size_t failures = 0u;
    benchmark_ops("parse 64-KiB XML DOM", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        xml_document doc = {0};
        if (xml_parse(&doc, attr_part, length, NULL, NULL) != SALTS_XML_OK) ++failures;
        xml_document_destroy(&doc);
      }
    }
    check_equal(failures, 0u);
    tstr_free(attr_part);
  }

  bench("256-item XML DOM traversal and serialization") {
    tstr source = xml_catalog_fixture(256u, true);
    check_not_null(source);
    xml_document doc = {0};
    check_equal(xml_parse(&doc, source, tstr_len(source), NULL, NULL), SALTS_XML_OK);
    xml_node root = xml_document_root(&doc);
    size_t acc = 0u;
    benchmark_ops("traverse and serialize XML DOM", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        const size_t n_items = xml_node_child_count(root);
        for (size_t i = 0u; i < n_items; ++i) {
          xml_node item = xml_node_child_at(root, i);
          const size_t n_attrs = xml_node_attribute_count(item);
          for (size_t a = 0u; a < n_attrs; ++a) {
            acc += xml_attribute_value(xml_node_attribute_at(item, a)).size;
          }
          const size_t n_ch = xml_node_child_count(item);
          for (size_t c = 0u; c < n_ch; ++c) {
            acc += xml_node_text_view(xml_node_child_at(item, c)).size;
          }
        }
        size_t out_len = 0u;
        char *xml_out = xml_document_serialize(&doc, &out_len);
        if (xml_out) {
          acc += out_len;
          xml_owned_string_free(xml_out);
        }
      }
    }
    xml_bench_sink = acc;
    xml_document_destroy(&doc);
    tstr_free(source);
  }
}

suite("YAML bounded searches") {
  bench("64-KiB YAML comment") {
    tstr source = scan_fixture("#", "x", 65536u, "\r\nkey: value\n");
    check_not_null(source);
    size_t failures = 0u;
    benchmark_ops("parse YAML document", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        cyaml_doc_t *document = cyaml_parse(source, tstr_len(source), NULL, NULL);
        if (!document || !cyaml_is_map(cyaml_root(document))) ++failures;
        cyaml_free(document);
      }
    }
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("64-KiB multiline YAML scalar events") {
    tstr source = scan_fixture("key: '", "x", 32768u, "\n  ");
    tstr payload = scan_fixture("", "x", 32768u, "'\n");
    check_not_null(source);
    check_not_null(payload);
    check_true(tstr_append(&source, tstr_to_v(payload)));
    tstr_free(payload);
    cyaml_doc_t *document = cyaml_parse(source, tstr_len(source), NULL, NULL);
    check_not_null(document);
    size_t failures = 0u;
    benchmark_ops("resolve YAML scalar events", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        size_t length = 0u;
        char *events = cyaml_events(document, false, &length);
        if (!events || length < 65536u) ++failures;
        free(events);
      }
    }
    check_equal(failures, 0u);
    cyaml_free(document);
    tstr_free(source);
  }
}

suite("TOML bounded searches") {
  bench("64-KiB TOML literal string") {
    tstr source = scan_fixture("key = '", "x", 65536u, "'\n");
    check_not_null(source);
    size_t failures = 0u;
    benchmark_ops("parse TOML document", 32, 8) {
      for (size_t operation = 0u; operation < 8u; ++operation) {
        char error[256];
        toml_table_t *table = toml_parse(source, error, sizeof(error));
        if (!table) ++failures;
        toml_free(table);
      }
    }
    check_equal(failures, 0u);
    tstr_free(source);
  }
}

#define CSV_SCAN_BENCH(title_, bytes_) \
  bench(title_) { \
    tstr source = scan_fixture("\x22", "x", bytes_, "\x22,end\r\n"); \
    check_not_null(source); \
    size_t failures = 0u; \
    benchmark_ops("parse quoted CSV record", 32, 8) { \
      for (size_t operation = 0u; operation < 8u; ++operation) { \
        csv_doc_t *document = csv_parse(source, tstr_len(source)); \
        if (!document || csv_row_count(document) != 1u) ++failures; \
        csv_free(document); \
      } \
    } \
    check_equal(failures, 0u); \
    tstr_free(source); \
  }

suite("CSV bounded searches") {
  CSV_SCAN_BENCH("16-byte CSV quoted field", 16u)
  CSV_SCAN_BENCH("64-KiB CSV quoted field", 65536u)
}

static volatile int64_t csv_bench_sink;

static tstr csv_dom_fixture(size_t rows) {
  tstr csv = tstr_dup("id_n,symbol_s,country_s,price_n,volume_n,active_s,note_s,score_n\n");
  if (!csv) return NULL;
  for (size_t i = 0u; i < rows; ++i) {
    char line[256];
    const char *country = (i & 3u) == 0u ? "CN" : ((i & 3u) == 1u ? "US" : "DE");
    const char *note = (i & 7u) == 0u ? "\"hello, \"\"world\"\"\"" : "plain_note_text";
    int n = snprintf(line, sizeof(line),
                     "%zu,SYM%04zu,%s,%zu.%02zu,%zu,%s,%s,%zu\n",
                     i, i % 1024u, country, 100u + (i % 90u), i % 100u,
                     1000u + (i % 6000u), (i & 1u) ? "true" : "false",
                     note, 60u + (i % 40u));
    if (n <= 0 || (size_t)n >= sizeof(line) ||
        !tstr_append(&csv, vstr_from_buf(line, (size_t)n))) {
      tstr_free(csv);
      return NULL;
    }
  }
  return csv;
}

static tstr csv_wide_scan_fixture(size_t rows) {
  tstr csv = tstr_dup("id,age,country,score");
  if (!csv) return NULL;
  for (size_t c = 4u; c < 32u; ++c) {
    char hdr[16];
    int n = snprintf(hdr, sizeof(hdr), ",c%zu", c);
    if (n <= 0 || !tstr_append(&csv, vstr_from_buf(hdr, (size_t)n))) {
      tstr_free(csv);
      return NULL;
    }
  }
  if (!tstr_append(&csv, vstr_from_cstr("\n"))) {
    tstr_free(csv);
    return NULL;
  }
  for (size_t i = 0u; i < rows; ++i) {
    char prefix[64];
    const char *country = (i & 3u) == 0u ? "CN" : "US";
    int n = snprintf(prefix, sizeof(prefix), "%zu,%zu,%s,%zu",
                     i, 20u + (i % 50u), country, 70u + (i % 30u));
    if (n <= 0 || !tstr_append(&csv, vstr_from_buf(prefix, (size_t)n)) ||
        !tstr_append(&csv, vstr_from_cstr(",x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x,x\n"))) {
      tstr_free(csv);
      return NULL;
    }
  }
  return csv;
}

static int csv_bench_on_scan_match(void *ctx, size_t row_index,
                                   const csv_scan_value_t *values, size_t value_count) {
  (void)row_index;
  if (value_count >= 2u) {
    int64_t *acc = (int64_t *)ctx;
    *acc += values[0].value.integer + values[1].value.integer;
  }
  return 0;
}

static void csv_bench_on_dsv_match(void *ctx, size_t row_index, const char *rendered_line) {
  (void)row_index;
  int64_t *acc = (int64_t *)ctx;
  *acc += rendered_line ? (int64_t)(unsigned char)rendered_line[0] : 0;
}

suite("CSV structured workloads") {
  bench("4096-row CSV DOM parse and destroy") {
    tstr source = csv_dom_fixture(4096u);
    check_not_null(source);
    const size_t length = tstr_len(source);
    csv_options_t opts = CSV_OPTIONS_DEFAULT;
    opts.has_header = true;
    size_t failures = 0u;
    benchmark_ops("parse CSV DOM", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        csv_doc_t *doc = csv_parse_opts(source, length, &opts);
        if (!doc || csv_row_count(doc) != 4096u) ++failures;
        csv_free(doc);
      }
    }
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("4096-row CSV DOM lookup, cursor and serialize") {
    tstr source = csv_dom_fixture(4096u);
    check_not_null(source);
    csv_options_t opts = CSV_OPTIONS_DEFAULT;
    opts.has_header = true;
    csv_doc_t *doc = csv_parse_opts(source, tstr_len(source), &opts);
    check_not_null(doc);
    int64_t acc = 0;
    size_t failures = 0u;
    benchmark_ops("lookup and serialize CSV DOM", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        const size_t rows = csv_row_count(doc);
        for (size_t r = 0u; r < rows; ++r) {
          acc += csv_get_int(doc, r, 7u, 0);
          acc += (int64_t)csv_get_double(doc, r, 3u, 0.0);
          vstr s = csv_get_v(doc, r, 6u);
          acc += (int64_t)s.len;
        }
        csv_cursor_t *cur = csv_cursor_new(doc, 0u);
        if (!cur) { ++failures; continue; }
        while (csv_cursor_next(cur) > 0) {
          size_t fc = 0u;
          const vstr *fields = csv_cursor_fields(cur, &fc);
          if (fields && fc == 8u) acc += (int64_t)fields[4].len;
        }
        csv_cursor_free(cur);
        size_t out_len = 0u;
        char *serialized = csv_to_string_n(doc, &out_len);
        if (!serialized || out_len == 0u) ++failures;
        acc += (int64_t)out_len;
        free(serialized);
      }
    }
    csv_bench_sink = acc;
    check_equal(failures, 0u);
    csv_free(doc);
    tstr_free(source);
  }

  bench("8192-row CSV wide direct filter scan") {
    tstr source = csv_wide_scan_fixture(8192u);
    check_not_null(source);
    const size_t length = tstr_len(source);
    const csv_scan_predicate_t predicates[] = {
        {.column = 2u, .type = CSV_SCAN_VALUE_TEXT, .op = CSV_SCAN_OP_EQ,
         .text = {.data = "CN", .len = 2u}},
        {.column = 3u, .type = CSV_SCAN_VALUE_INT64, .op = CSV_SCAN_OP_GT,
         .integer = 90},
    };
    const csv_scan_projection_t projections[] = {
        {.column = 1u, .type = CSV_SCAN_VALUE_INT64},
        {.column = 3u, .type = CSV_SCAN_VALUE_INT64},
    };
    int64_t acc = 0;
    csv_scan_plan_t plan = {
        .predicates = predicates,
        .predicate_count = 2u,
        .projections = projections,
        .projection_count = 2u,
        .on_match = csv_bench_on_scan_match,
        .ctx = &acc,
    };
    csv_options_t opts = CSV_OPTIONS_DEFAULT;
    opts.has_header = true;
    size_t failures = 0u;
    benchmark_ops("direct filter scan 32-col CSV", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        size_t matches = 0u;
        if (csv_filter_scan_opts(source, length, &opts, &plan, &matches) != 0 ||
            matches == 0u)
          ++failures;
      }
    }
    csv_bench_sink = acc;
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("4096-row CSV stream processor chunked") {
    tstr source = csv_dom_fixture(4096u);
    check_not_null(source);
    const size_t length = tstr_len(source);
    size_t failures = 0u;
    int64_t acc = 0;
    benchmark_ops("stream filter 4096-row CSV", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        csv_stream_processor_t *proc = csv_stream_processor_create(NULL);
        if (!proc ||
            !csv_stream_processor_set_filter(proc, "volume > 5000 and country == \"CN\"")) {
          ++failures;
          csv_stream_processor_destroy(proc);
          continue;
        }
        csv_stream_processor_set_columns(proc, "price,volume,symbol");
        /* Feed in 64-KiB chunks (realistic HTTP/file chunk size) */
        for (size_t off = 0u; off < length; off += 65536u) {
          size_t chunk = length - off > 65536u ? 65536u : (length - off);
          csv_stream_processor_feed(source + off, chunk, proc);
        }
        csv_stream_processor_finish(proc);
        size_t matched = csv_stream_processor_row_count(proc);
        if (matched == 0u) ++failures;
        acc += (int64_t)matched;
        csv_stream_processor_destroy(proc);
      }
    }
    csv_bench_sink = acc;
    check_equal(failures, 0u);
    tstr_free(source);
  }

  bench("4096-row DSV filter evaluation") {
    tstr source = csv_dom_fixture(4096u);
    check_not_null(source);
    csv_doc_t *doc = csv_parse(source, tstr_len(source));
    check_not_null(doc);
    dsv_filter_t *filter = dsv_filter_create(doc, 0u);
    check_not_null(filter);
    check_true(dsv_filter_compile(filter, "volume > 5000 and country == \"CN\" and price + 5 > 120"));
    int64_t acc = 0;
    size_t failures = 0u;
    benchmark_ops("run DSV filter on DOM", 32, 4) {
      for (size_t operation = 0u; operation < 4u; ++operation) {
        int64_t before = acc;
        dsv_filter_run(filter, csv_bench_on_dsv_match, &acc);
        if (acc == before) ++failures;
      }
    }
    csv_bench_sink = acc;
    check_equal(failures, 0u);
    dsv_filter_destroy(filter);
    csv_free(doc);
    tstr_free(source);
  }
}
