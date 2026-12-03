/* Incremental lexical parsing relocated from salts-utils into its parser owner. */
#include <xml_parser/xml_sax.h>
#include <core/tstr.h>
#include <core/scan.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SALTS_XML_SAX_MAX_DEPTH 256
#define SALTS_XML_SAX_ERROR_CAP 256
#define SALTS_XML_SAX_INLINE_STACK_BYTES 512
#define SALTS_XML_SAX_INLINE_ATTRS 32

enum {
  XML_SAX_NAME_START = 1u,
  XML_SAX_NAME_CHAR = 2u
};

/* ASCII XML NameStartChar (bit 0) and NameChar (bit 1) lookup table. */
static const uint8_t k_xml_name_flags[256] = {
    ['-'] = XML_SAX_NAME_CHAR,
    ['.'] = XML_SAX_NAME_CHAR,
    ['0'] = XML_SAX_NAME_CHAR, ['1'] = XML_SAX_NAME_CHAR, ['2'] = XML_SAX_NAME_CHAR,
    ['3'] = XML_SAX_NAME_CHAR, ['4'] = XML_SAX_NAME_CHAR, ['5'] = XML_SAX_NAME_CHAR,
    ['6'] = XML_SAX_NAME_CHAR, ['7'] = XML_SAX_NAME_CHAR, ['8'] = XML_SAX_NAME_CHAR,
    ['9'] = XML_SAX_NAME_CHAR,
    [':'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['A'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['B'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['C'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['D'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['E'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['F'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['G'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['H'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['I'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['J'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['K'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['L'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['M'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['N'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['O'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['P'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['Q'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['R'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['S'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['T'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['U'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['V'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['W'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['X'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['Y'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['Z'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['_'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['a'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['b'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['c'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['d'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['e'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['f'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['g'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['h'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['i'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['j'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['k'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['l'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['m'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['n'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['o'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['p'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['q'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['r'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['s'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['t'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['u'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['v'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['w'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['x'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
    ['y'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR, ['z'] = XML_SAX_NAME_START | XML_SAX_NAME_CHAR,
};

typedef struct xml_sax_attr_span_s {
  size_t name_start;
  size_t name_len;
  size_t value_start;
  size_t value_len;
} xml_sax_attr_span_t;

struct xml_sax_parser_s {
  xml_sax_handler_t handler;
  void *ctx;
  tstr buffer;
  size_t max_buffer_bytes;
  char *stack_data;
  size_t stack_cap;
  size_t stack_offsets[SALTS_XML_SAX_MAX_DEPTH + 1];
  size_t depth;
  bool started;
  bool finished;
  bool failed;
  bool root_seen;
  bool root_closed;
  char stack_inline[SALTS_XML_SAX_INLINE_STACK_BYTES];
  char error[SALTS_XML_SAX_ERROR_CAP];
};

/* Diagnostics belong to the parser instance, never process-global state. */
static void xml_sax_set_error(xml_sax_parser_t *parser, const char *format, ...) {
  va_list ap;
  if (!parser || parser->failed) return;
  va_start(ap, format);
  vsnprintf(parser->error, sizeof(parser->error), format, ap);
  va_end(ap);
  parser->failed = true;
}

static inline void xml_sax_skip_ws(const char *data, size_t len, size_t *pos) {
  size_t p = *pos;
  if (p >= len) return;
  unsigned char c0 = (unsigned char)data[p];
  if (c0 > 0x20U) return;
  if (c0 == ' ' && p + 1u < len && (unsigned char)data[p + 1u] > 0x20U) {
    *pos = p + 1u;
    return;
  }
  *pos = (size_t)(scan_skip_sp_tab_cr_lf(data + p, data + len) - data);
}

static inline bool xml_sax_is_name_start(char c) {
  return (k_xml_name_flags[(unsigned char)c] & XML_SAX_NAME_START) != 0u;
}

static inline bool xml_sax_is_name_char(char c) {
  return (k_xml_name_flags[(unsigned char)c] & XML_SAX_NAME_CHAR) != 0u;
}

static int xml_sax_call_failed(xml_sax_parser_t *parser) {
  xml_sax_set_error(parser, "SAX callback failed");
  return -1;
}

static int xml_sax_start_document(xml_sax_parser_t *parser) {
  if (parser->started) return 0;
  parser->started = true;
  if (parser->handler.on_start_document && parser->handler.on_start_document(parser->ctx) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_emit_text(xml_sax_parser_t *parser, const char *text, size_t len) {
  if (len == 0) return 0;
  if (parser->depth == 0) {
    const char *end = text + len;
    if (scan_skip_sp_tab_cr_lf(text, end) != end) {
      xml_sax_set_error(parser, "Text outside root element");
      return -1;
    }
    return 0;
  }
  if (parser->handler.on_text && parser->handler.on_text(parser->ctx, text, len) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_emit_comment(xml_sax_parser_t *parser, const char *text, size_t len) {
  if (parser->handler.on_comment && parser->handler.on_comment(parser->ctx, text, len) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_emit_cdata(xml_sax_parser_t *parser, const char *text, size_t len) {
  if (parser->handler.on_cdata && parser->handler.on_cdata(parser->ctx, text, len) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_emit_doctype(xml_sax_parser_t *parser, const char *text, size_t len) {
  if (parser->root_seen) {
    xml_sax_set_error(parser, "DOCTYPE after root element");
    return -1;
  }
  if (parser->handler.on_doctype && parser->handler.on_doctype(parser->ctx, text, len) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_emit_pi(xml_sax_parser_t *parser, const char *target, size_t target_len,
                           const char *data, size_t data_len) {
  if (parser->handler.on_processing_instruction &&
      parser->handler.on_processing_instruction(parser->ctx, target, target_len, data, data_len) !=
          0)
    return xml_sax_call_failed(parser);
  return 0;
}

static int xml_sax_push(xml_sax_parser_t *parser, const char *name, size_t name_len) {
  if (parser->depth >= SALTS_XML_SAX_MAX_DEPTH) {
    xml_sax_set_error(parser, "Max XML depth exceeded");
    return -1;
  }
  size_t used = parser->stack_offsets[parser->depth];
  if (name_len > SIZE_MAX - used) {
    xml_sax_set_error(parser, "Out of memory");
    return -1;
  }
  size_t needed = used + name_len;
  if (needed > parser->stack_cap) {
    size_t new_cap = parser->stack_cap * 2u;
    if (new_cap < needed) new_cap = needed;
    char *next;
    if (parser->stack_data == parser->stack_inline) {
      next = (char *)malloc(new_cap);
      if (!next) {
        xml_sax_set_error(parser, "Out of memory");
        return -1;
      }
      if (used > 0u) memcpy(next, parser->stack_inline, used);
    } else {
      next = (char *)realloc(parser->stack_data, new_cap);
      if (!next) {
        xml_sax_set_error(parser, "Out of memory");
        return -1;
      }
    }
    parser->stack_data = next;
    parser->stack_cap = new_cap;
  }
  memcpy(parser->stack_data + used, name, name_len);
  parser->stack_offsets[++parser->depth] = needed;
  return 0;
}

static int xml_sax_pop(xml_sax_parser_t *parser, const char *name, size_t name_len) {
  if (parser->depth == 0) {
    xml_sax_set_error(parser, "Unexpected closing element");
    return -1;
  }

  size_t start_off = parser->stack_offsets[parser->depth - 1];
  size_t top_len = parser->stack_offsets[parser->depth] - start_off;
  if (top_len != name_len || memcmp(parser->stack_data + start_off, name, name_len) != 0) {
    xml_sax_set_error(parser, "Mismatched closing element");
    return -1;
  }

  --parser->depth;
  if (parser->depth == 0) parser->root_closed = true;
  return 0;
}

static inline int xml_sax_parse_name(xml_sax_parser_t *parser, const char *data, size_t len,
                                     size_t *pos, size_t *name_start, size_t *name_len,
                                     bool final) {
  size_t p = *pos;
  if (p >= len) return final ? (xml_sax_set_error(parser, "Expected XML name"), -1) : 0;
  if (!xml_sax_is_name_start(data[p])) {
    xml_sax_set_error(parser, "Expected XML name");
    return -1;
  }

  *name_start = p;
  ++p;
  while (p < len && xml_sax_is_name_char(data[p]))
    ++p;
  *pos = p;
  *name_len = p - *name_start;
  return 1;
}

static int xml_sax_find_until(xml_sax_parser_t *parser, const char *data, size_t len, size_t start,
                              const char *needle, size_t needle_len, size_t *end, bool final,
                              const char *err) {
  if (start <= len) {
    const char *hit = scan_mem(data + start, len - start, needle, needle_len);
    if (hit) {
      *end = (size_t)(hit - data);
      return 1;
    }
  }
  if (final) {
    xml_sax_set_error(parser, "%s", err);
    return -1;
  }
  return 0;
}

static int xml_sax_scan_markup_end(xml_sax_parser_t *parser, const char *data, size_t len,
                                   size_t start, size_t *end, bool final, const char *err) {
  size_t bracket_depth = 0;
  for (size_t i = start; i < len;) {
    const char *special = scan_to_any5(data + i, data + len, '"', '\'', '[', ']', '>');
    if (special == data + len) break;
    i = (size_t)(special - data);
    char c = data[i];
    if (c == '"' || c == '\'') {
      const char *close = scan_char(special + 1, data + len, c);
      if (!close) break;
      i = (size_t)(close - data) + 1u;
      continue;
    } else if (c == '[') {
      ++bracket_depth;
    } else if (c == ']' && bracket_depth > 0) {
      --bracket_depth;
    } else if (c == '>' && bracket_depth == 0) {
      *end = i;
      return 1;
    }
    ++i;
  }
  if (final) {
    xml_sax_set_error(parser, "%s", err);
    return -1;
  }
  return 0;
}

static int xml_sax_parse_pi(xml_sax_parser_t *parser, const char *data, size_t len, size_t *io_pos,
                            bool final) {
  size_t end = 0;
  int found = xml_sax_find_until(parser, data, len, *io_pos + 2, "?>", 2, &end, final,
                                 "Unterminated processing instruction");
  if (found <= 0) return found;

  size_t target_start = *io_pos + 2;
  size_t target_pos = target_start;
  size_t target_len = 0;
  int name_rc =
      xml_sax_parse_name(parser, data, end, &target_pos, &target_start, &target_len, true);
  if (name_rc <= 0) return -1;

  size_t body_start = target_pos;
  xml_sax_skip_ws(data, end, &body_start);
  if (xml_sax_emit_pi(parser, data + target_start, target_len, data + body_start,
                      end - body_start) != 0)
    return -1;
  *io_pos = end + 2;
  return 1;
}

static int xml_sax_parse_comment(xml_sax_parser_t *parser, const char *data, size_t len,
                                 size_t *io_pos, bool final) {
  size_t end = 0;
  int found = xml_sax_find_until(parser, data, len, *io_pos + 4, "-->", 3, &end, final,
                                 "Unterminated comment");
  if (found <= 0) return found;
  if (xml_sax_emit_comment(parser, data + *io_pos + 4, end - *io_pos - 4) != 0) return -1;
  *io_pos = end + 3;
  return 1;
}

static int xml_sax_parse_cdata(xml_sax_parser_t *parser, const char *data, size_t len,
                               size_t *io_pos, bool final) {
  size_t end = 0;
  int found = xml_sax_find_until(parser, data, len, *io_pos + 9, "]]>", 3, &end, final,
                                 "Unterminated CDATA");
  if (found <= 0) return found;
  if (xml_sax_emit_cdata(parser, data + *io_pos + 9, end - *io_pos - 9) != 0) return -1;
  *io_pos = end + 3;
  return 1;
}

static int xml_sax_parse_doctype(xml_sax_parser_t *parser, const char *data, size_t len,
                                 size_t *io_pos, bool final) {
  size_t end = 0;
  int found = xml_sax_scan_markup_end(parser, data, len, *io_pos + 2, &end, final,
                                      "Unterminated DOCTYPE");
  if (found <= 0) return found;
  if (xml_sax_emit_doctype(parser, data + *io_pos + 2, end - *io_pos - 2) != 0) return -1;
  *io_pos = end + 1;
  return 1;
}

static int xml_sax_emit_overflow_attrs(xml_sax_parser_t *parser, const char *data,
                                       size_t attr_pos, size_t tag_end) {
  while (attr_pos < tag_end) {
    xml_sax_skip_ws(data, tag_end, &attr_pos);
    if (attr_pos >= tag_end) break;

    size_t attr_name_start = 0;
    size_t attr_name_len = 0;
    int name_rc = xml_sax_parse_name(parser, data, tag_end, &attr_pos, &attr_name_start,
                                     &attr_name_len, true);
    if (name_rc <= 0) return -1;
    xml_sax_skip_ws(data, tag_end, &attr_pos);
    ++attr_pos; /* '=' already validated during start-tag scan */
    xml_sax_skip_ws(data, tag_end, &attr_pos);
    char quote = data[attr_pos++];
    size_t value_start = attr_pos;
    const char *close = scan_char(data + attr_pos, data + tag_end, quote);
    attr_pos = (size_t)(close - data);
    if (parser->handler.on_attribute(parser->ctx, data + attr_name_start, attr_name_len,
                                     data + value_start, attr_pos - value_start) != 0)
      return xml_sax_call_failed(parser);
    ++attr_pos;
  }
  return 0;
}

static int xml_sax_emit_start_tag(xml_sax_parser_t *parser, const char *data, size_t tag_end,
                                  size_t name_start, size_t name_len,
                                  const xml_sax_attr_span_t *attrs, size_t inline_count,
                                  bool has_overflow, size_t overflow_pos, bool self_closing) {
  if (parser->root_closed) {
    xml_sax_set_error(parser, "Multiple root elements");
    return -1;
  }
  if (parser->depth == 0) parser->root_seen = true;

  if (parser->handler.on_element_start &&
      parser->handler.on_element_start(parser->ctx, data + name_start, name_len) != 0)
    return xml_sax_call_failed(parser);

  if (parser->handler.on_attribute) {
    for (size_t i = 0; i < inline_count; ++i) {
      if (parser->handler.on_attribute(parser->ctx, data + attrs[i].name_start, attrs[i].name_len,
                                       data + attrs[i].value_start, attrs[i].value_len) != 0)
        return xml_sax_call_failed(parser);
    }
    if (has_overflow) {
      if (xml_sax_emit_overflow_attrs(parser, data, overflow_pos, tag_end) != 0) return -1;
    }
  }

  if (!self_closing) {
    return xml_sax_push(parser, data + name_start, name_len);
  }

  if (parser->handler.on_element_end &&
      parser->handler.on_element_end(parser->ctx, data + name_start, name_len) != 0)
    return xml_sax_call_failed(parser);
  if (parser->depth == 0) parser->root_closed = true;
  return 0;
}

static int xml_sax_parse_start_tag(xml_sax_parser_t *parser, const char *data, size_t len,
                                   size_t *io_pos, bool final) {
  size_t pos = *io_pos + 1;
  size_t name_start = 0;
  size_t name_len = 0;
  int name_rc = xml_sax_parse_name(parser, data, len, &pos, &name_start, &name_len, final);
  if (name_rc <= 0) return name_rc;

  xml_sax_attr_span_t attrs[SALTS_XML_SAX_INLINE_ATTRS];
  size_t inline_count = 0;
  bool has_overflow = false;
  size_t overflow_pos = 0;
  const bool record_attrs = parser->handler.on_attribute != NULL;

  while (true) {
    xml_sax_skip_ws(data, len, &pos);
    if (pos >= len)
      return final ? (xml_sax_set_error(parser, "Unterminated start tag"), -1) : 0;
    char ch = data[pos];
    if (ch == '>') {
      if (xml_sax_emit_start_tag(parser, data, pos, name_start, name_len, attrs, inline_count,
                                 has_overflow, overflow_pos, false) != 0)
        return -1;
      *io_pos = pos + 1;
      return 1;
    }
    if (ch == '/') {
      if (pos + 1 >= len)
        return final ? (xml_sax_set_error(parser, "Unterminated start tag"), -1) : 0;
      if (data[pos + 1] == '>') {
        if (xml_sax_emit_start_tag(parser, data, pos, name_start, name_len, attrs, inline_count,
                                   has_overflow, overflow_pos, true) != 0)
          return -1;
        *io_pos = pos + 2;
        return 1;
      }
    }

    size_t attr_entry_pos = pos;
    size_t attr_name_start = 0;
    size_t attr_name_len = 0;
    name_rc = xml_sax_parse_name(parser, data, len, &pos, &attr_name_start, &attr_name_len, final);
    if (name_rc <= 0) return name_rc;
    xml_sax_skip_ws(data, len, &pos);
    if (pos >= len)
      return final ? (xml_sax_set_error(parser, "Expected = after XML attribute"), -1) : 0;
    if (data[pos++] != '=') {
      xml_sax_set_error(parser, "Expected = after XML attribute");
      return -1;
    }
    xml_sax_skip_ws(data, len, &pos);
    if (pos >= len)
      return final ? (xml_sax_set_error(parser, "Expected quoted XML attribute value"), -1) : 0;
    char quote = data[pos];
    if (quote != '"' && quote != '\'') {
      xml_sax_set_error(parser, "Expected quoted XML attribute value");
      return -1;
    }
    ++pos;
    size_t value_start = pos;
    pos = (size_t)(scan_to_any2(data + pos, data + len, quote, '<') - data);
    if (pos < len && data[pos] == '<') {
      xml_sax_set_error(parser, "Invalid < in XML attribute value");
      return -1;
    }
    if (pos >= len)
      return final ? (xml_sax_set_error(parser, "Unterminated XML attribute value"), -1) : 0;

    if (record_attrs) {
      if (inline_count < SALTS_XML_SAX_INLINE_ATTRS) {
        attrs[inline_count].name_start = attr_name_start;
        attrs[inline_count].name_len = attr_name_len;
        attrs[inline_count].value_start = value_start;
        attrs[inline_count].value_len = pos - value_start;
        ++inline_count;
      } else if (!has_overflow) {
        has_overflow = true;
        overflow_pos = attr_entry_pos;
      }
    }
    ++pos;
  }
}

static int xml_sax_parse_end_tag(xml_sax_parser_t *parser, const char *data, size_t len,
                                 size_t *io_pos, bool final) {
  size_t pos = *io_pos + 2;
  size_t name_start = 0;
  size_t name_len = 0;
  int name_rc = xml_sax_parse_name(parser, data, len, &pos, &name_start, &name_len, final);
  if (name_rc <= 0) return name_rc;
  xml_sax_skip_ws(data, len, &pos);
  if (pos >= len)
    return final ? (xml_sax_set_error(parser, "Unterminated closing tag"), -1) : 0;
  if (data[pos] != '>') {
    xml_sax_set_error(parser, "Expected > after closing element");
    return -1;
  }
  if (xml_sax_pop(parser, data + name_start, name_len) != 0) return -1;
  if (parser->handler.on_element_end &&
      parser->handler.on_element_end(parser->ctx, data + name_start, name_len) != 0)
    return xml_sax_call_failed(parser);
  *io_pos = pos + 1;
  return 1;
}

static int xml_sax_parse_markup(xml_sax_parser_t *parser, const char *data, size_t len,
                                size_t *io_pos, bool final) {
  size_t pos = *io_pos;
  if (pos + 1 >= len)
    return final ? (xml_sax_set_error(parser, "Unterminated markup"), -1) : 0;

  char c1 = data[pos + 1];
  if (xml_sax_is_name_start(c1))
    return xml_sax_parse_start_tag(parser, data, len, io_pos, final);
  if (c1 == '/')
    return xml_sax_parse_end_tag(parser, data, len, io_pos, final);
  if (c1 == '!') {
    size_t rem = len - pos;
    if (memcmp(data + pos, "<!--", rem >= 4 ? 4 : rem) == 0) {
      if (rem < 4)
        return final ? (xml_sax_set_error(parser, "Unterminated comment"), -1) : 0;
      return xml_sax_parse_comment(parser, data, len, io_pos, final);
    }
    if (rem >= 9 && memcmp(data + pos, "<![CDATA[", 9) == 0)
      return xml_sax_parse_cdata(parser, data, len, io_pos, final);
    if (rem < 9 && memcmp(data + pos, "<![CDATA[", rem) == 0)
      return final ? (xml_sax_set_error(parser, "Unterminated CDATA"), -1) : 0;
    return xml_sax_parse_doctype(parser, data, len, io_pos, final);
  }
  if (c1 == '?')
    return xml_sax_parse_pi(parser, data, len, io_pos, final);
  return xml_sax_parse_start_tag(parser, data, len, io_pos, final);
}

static int xml_sax_run_slice(xml_sax_parser_t *parser, const char *data, size_t len, bool final,
                             size_t *out_consumed) {
  if (xml_sax_start_document(parser) != 0) return -1;

  size_t pos = 0;
  while (pos < len) {
    const char *lt = (const char *)memchr(data + pos, '<', len - pos);
    if (!lt) {
      if (parser->depth == 0) {
        size_t ws_end = (size_t)(scan_skip_sp_tab_cr_lf(data + pos, data + len) - data);
        if (ws_end < len) {
          xml_sax_set_error(parser, "Text outside root element");
          return -1;
        }
        pos = len;
        break;
      }
      if (xml_sax_emit_text(parser, data + pos, len - pos) != 0) return -1;
      pos = len;
      break;
    }

    size_t lt_pos = (size_t)(lt - data);
    if (lt_pos > pos) {
      if (xml_sax_emit_text(parser, data + pos, lt_pos - pos) != 0) return -1;
      pos = lt_pos;
    }

    int rc = xml_sax_parse_markup(parser, data, len, &pos, final);
    if (rc <= 0) {
      if (rc < 0) return -1;
      break;
    }
  }

  *out_consumed = pos;
  return 0;
}

xml_sax_parser_t *xml_sax_parser_create(
    const xml_sax_handler_t *handler, void *ctx, size_t max_buffer_bytes) {
  xml_sax_parser_t *parser;
  if (!handler || max_buffer_bytes == 0 || max_buffer_bytes == SIZE_MAX) return NULL;
  parser = (xml_sax_parser_t *)calloc(1, sizeof(*parser));
  if (!parser) return NULL;
  parser->handler = *handler;
  parser->ctx = ctx;
  parser->max_buffer_bytes = max_buffer_bytes;
  parser->stack_data = parser->stack_inline;
  parser->stack_cap = sizeof(parser->stack_inline);
  return parser;
}

int xml_sax_parser_set_buffer_limit(xml_sax_parser_t *parser, size_t limit) {
  if (!parser || parser->started || parser->finished || parser->failed ||
      limit == 0 || limit == SIZE_MAX) return -1;
  parser->max_buffer_bytes = limit;
  return 0;
}

int xml_sax_parser_feed(xml_sax_parser_t *parser, const char *data, size_t len) {
  if (!parser || (!data && len > 0)) {
    return -1;
  }
  if (parser->failed) return -1;
  if (parser->finished) {
    xml_sax_set_error(parser, "Parser already finished");
    return -1;
  }
  if (len == 0) return 0;
  if (memchr(data, '\0', len) != NULL) {
    xml_sax_set_error(parser, "Embedded NUL in XML input");
    return -1;
  }

  size_t pending_len = parser->buffer ? tstr_len(parser->buffer) : 0u;
  if (len > parser->max_buffer_bytes - pending_len) {
    xml_sax_set_error(parser, "XML SAX pending buffer limit exceeded");
    return -1;
  }

  /* Zero-copy fast path when no incomplete token is pending from an earlier chunk. */
  if (pending_len == 0u) {
    size_t consumed = 0u;
    if (xml_sax_run_slice(parser, data, len, false, &consumed) != 0) return -1;
    if (consumed < len) {
      size_t rem = len - consumed;
      tstr next = parser->buffer ? tstr_cat_len(parser->buffer, data + consumed, rem)
                                 : tstr_dup_len(data + consumed, rem);
      if (!next) {
        xml_sax_set_error(parser, "Out of memory");
        return -1;
      }
      parser->buffer = next;
    }
    return 0;
  }

  tstr next = tstr_cat_len(parser->buffer, data, len);
  if (!next) {
    xml_sax_set_error(parser, "Out of memory");
    return -1;
  }
  parser->buffer = next;

  size_t buf_len = tstr_len(parser->buffer);
  size_t consumed = 0u;
  if (xml_sax_run_slice(parser, parser->buffer, buf_len, false, &consumed) != 0) return -1;
  if (consumed > 0u) {
    if (consumed >= buf_len) {
      tstr_clear(parser->buffer);
    } else {
      size_t remaining = buf_len - consumed;
      memmove(parser->buffer, parser->buffer + consumed, remaining);
      (void)tstr_set_len_checked(parser->buffer, remaining);
    }
  }
  return 0;
}

int xml_sax_parser_finish(xml_sax_parser_t *parser) {
  if (!parser) {
    return -1;
  }
  if (parser->failed) return -1;
  if (parser->finished) {
    xml_sax_set_error(parser, "Parser already finished");
    return -1;
  }

  parser->finished = true;
  const char *buf_data = parser->buffer ? parser->buffer : "";
  size_t buf_len = parser->buffer ? tstr_len(parser->buffer) : 0u;
  size_t consumed = 0u;
  if (xml_sax_run_slice(parser, buf_data, buf_len, true, &consumed) != 0) return -1;
  if (parser->buffer && consumed > 0u) tstr_clear(parser->buffer);

  if (parser->depth != 0) {
    xml_sax_set_error(parser, "Unclosed XML element");
    return -1;
  }
  if (!parser->root_seen) {
    xml_sax_set_error(parser, "Expected XML root element");
    return -1;
  }
  if (parser->handler.on_end_document && parser->handler.on_end_document(parser->ctx) != 0)
    return xml_sax_call_failed(parser);
  return 0;
}

const char *xml_sax_parser_error(const xml_sax_parser_t *parser) {
  if (!parser) return "Invalid XML SAX parser";
  return parser->error[0] ? parser->error : NULL;
}

void xml_sax_parser_destroy(xml_sax_parser_t *parser) {
  if (!parser) return;
  if (parser->stack_data != parser->stack_inline) free(parser->stack_data);
  tstr_free(parser->buffer);
  free(parser);
}
