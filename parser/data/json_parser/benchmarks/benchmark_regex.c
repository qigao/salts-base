/**
 * @file benchmark_regex.c
 * @brief Benchmarks for SIMDe byte scanning, bounded-regex prefix skipping,
 *        and JSONPath contains / regex filters.
 */

#include <json_parser.h>
#include "jsonpath_contains.h"
#include <salts_parser/regex.h>
#include "tinytest.h"
#include <core/scan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCAN_BYTES = 64 * 1024 };

static char *make_no_a_buffer(void) {
  char *buf = (char *)malloc(SCAN_BYTES + 1);
  size_t i;
  if (!buf) return NULL;
  for (i = 0; i < SCAN_BYTES; ++i) buf[i] = (char)('b' + (i % 23));
  buf[SCAN_BYTES] = '\0';
  return buf;
}

static char *make_regex_doc(size_t items, size_t name_len, size_t *out_len) {
  size_t cap = items * (name_len + 24) + 32;
  char *buf = (char *)malloc(cap);
  size_t pos = 0;
  size_t i;
  if (!buf) return NULL;
  pos += (size_t)snprintf(buf + pos, cap - pos, "{\"items\":[");
  for (i = 0; i < items; ++i) {
    size_t j;
    if (i > 0) pos += (size_t)snprintf(buf + pos, cap - pos, ",");
    pos += (size_t)snprintf(buf + pos, cap - pos, "{\"name\":\"");
    for (j = 0; j < name_len; ++j) buf[pos++] = (char)('b' + (j % 23));
    pos += (size_t)snprintf(buf + pos, cap - pos, "\"}");
  }
  pos += (size_t)snprintf(buf + pos, cap - pos, "]}");
  *out_len = pos;
  return buf;
}

suite("regex and contains benchmarks") {
  static char *buf;
  static char *doc;
  static size_t doc_len;
  static json_value_t *root;
  static json_path_program_t *regex_program;
  static json_path_program_t *contains_program;
  static re_t compiled_class;
  static re_t compiled_literal;
  static const char absent[] = "zzzz";

  before_all() {
    buf = make_no_a_buffer();
    check_not_null(buf);
    doc = make_regex_doc(2000, 64, &doc_len);
    check_not_null(doc);
    root = json_parse(doc, doc_len);
    check_not_null(root);
    regex_program = json_path_compile("$.items[@.name ~ 'alpha'].name");
    contains_program = json_path_compile("$.items[contains(@.name, 'alpha')].name");
    check_equal(re_compile_n("[a-z]lpha", sizeof("[a-z]lpha") - 1u,
                             NULL, &compiled_class), RE_STATUS_OK);
    check_equal(re_compile_n("alpha", sizeof("alpha") - 1u,
                             NULL, &compiled_literal), RE_STATUS_OK);
    check_not_null(regex_program);
    check_not_null(contains_program);
    check_not_null(compiled_class);
    check_not_null(compiled_literal);
  }

  after_all() {
    re_destroy(compiled_literal);
    re_destroy(compiled_class);
    json_path_program_free(contains_program);
    json_path_program_free(regex_program);
    json_free(root);
    free(doc);
    free(buf);
  }

  bench("first-byte scanning") {
    benchmark_bytes("libc 64KiB first-byte scan", 1000, SCAN_BYTES) {
      check_null(memchr(buf, 'z', SCAN_BYTES));
    }
    benchmark_bytes("Salts 64KiB first-byte scan", 1000, SCAN_BYTES) {
      check_null(scan_char(buf, buf + SCAN_BYTES, 'z'));
    }
  }

  bench("bounded regex no-match scan") {
    benchmark_bytes("PCRE2 JIT [a-z]lpha 64KiB", 200, SCAN_BYTES) {
      re_match_result_t match = {0};
      check_equal(re_matchn(compiled_class, buf, SCAN_BYTES, NULL, &match),
                   RE_STATUS_NO_MATCH);
    }
    benchmark_bytes("PCRE2 JIT alpha 64KiB", 200, SCAN_BYTES) {
      re_match_result_t match = {0};
      check_equal(re_matchn(compiled_literal, buf, SCAN_BYTES, NULL, &match),
                   RE_STATUS_NO_MATCH);
    }
  }

  bench("JSONPath contains") {
    benchmark_bytes("contains strstr 64KiB", 200, SCAN_BYTES) {
      check_null(strstr(buf, absent));
    }
    benchmark_bytes("contains SIMDe 64KiB", 200, SCAN_BYTES) {
      check_equal(jsonpath_contains_simde(buf, SCAN_BYTES, absent, sizeof(absent) - 1), 0);
    }
  }

  bench("JSONPath filter end-to-end") {
    benchmark_ops("items[~ 'alpha'] no-match", 200, 2000) {
      json_path_result_t *result = json_path_query_compiled(root, regex_program);
      check_not_null(result);
      check_equal(json_path_result_size(result), 0);
      json_path_result_free(result);
    }
    benchmark_ops("items[contains 'alpha'] no-match", 200, 2000) {
      json_path_result_t *result = json_path_query_compiled(root, contains_program);
      check_not_null(result);
      check_equal(json_path_result_size(result), 0);
      json_path_result_free(result);
    }
  }
}
