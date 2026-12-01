#include <unicode.h>
#include "unicode_utf8_internal.h"
#include "unicode_word_data.h"

#include <stddef.h>
#include <stdint.h>

static uint8_t unicode_word_lookup_range(
    const unicode_word_range *ranges, size_t count,
    uint32_t scalar, uint8_t default_value) {
  size_t lo = 0u;
  size_t hi = count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2u;
    const unicode_word_range *range = &ranges[mid];
    if (scalar < range->first) {
      hi = mid;
    } else if (scalar > range->last) {
      lo = mid + 1u;
    } else {
      return range->value;
    }
  }
  return default_value;
}

static unicode_word_break unicode_word_lookup_wb(uint32_t scalar) {
  return (unicode_word_break)unicode_word_lookup_range(
      unicode_word_break_ranges, SALTS_UNICODE_WORD_BREAK_RANGES_COUNT,
      scalar, SALTS_UNICODE_WORD_OTHER);
}

static uint8_t unicode_word_lookup_extended_pictographic(uint32_t scalar) {
  return unicode_word_lookup_range(
      unicode_word_extended_pictographic_ranges,
      SALTS_UNICODE_WORD_EXTENDED_PICTOGRAPHIC_RANGES_COUNT, scalar, 0u);
}

unicode_status unicode_word_break_class(
    uint32_t scalar, unicode_word_break *out_class) {
  if (out_class == NULL || scalar > 0x10ffffu ||
      (scalar >= 0xd800u && scalar <= 0xdfffu))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;
  *out_class = unicode_word_lookup_wb(scalar);
  return SALTS_UNICODE_OK;
}

static int unicode_word_is_ignore(unicode_word_break value) {
  return value == SALTS_UNICODE_WORD_EXTEND ||
         value == SALTS_UNICODE_WORD_FORMAT ||
         value == SALTS_UNICODE_WORD_ZWJ;
}

static int unicode_word_is_newline(unicode_word_break value) {
  return value == SALTS_UNICODE_WORD_CR ||
         value == SALTS_UNICODE_WORD_LF ||
         value == SALTS_UNICODE_WORD_NEWLINE;
}

static int unicode_word_is_ahletter(unicode_word_break value) {
  return value == SALTS_UNICODE_WORD_ALETTER ||
         value == SALTS_UNICODE_WORD_HEBREW_LETTER;
}

static int unicode_word_is_mid_letter(unicode_word_break value) {
  return value == SALTS_UNICODE_WORD_MID_LETTER ||
         value == SALTS_UNICODE_WORD_MID_NUM_LET ||
         value == SALTS_UNICODE_WORD_SINGLE_QUOTE;
}

static int unicode_word_is_mid_num(unicode_word_break value) {
  return value == SALTS_UNICODE_WORD_MID_NUM ||
         value == SALTS_UNICODE_WORD_MID_NUM_LET ||
         value == SALTS_UNICODE_WORD_SINGLE_QUOTE;
}

static int unicode_word_is_ah_numeric_katakana(
    unicode_word_break value) {
  return unicode_word_is_ahletter(value) ||
         value == SALTS_UNICODE_WORD_NUMERIC ||
         value == SALTS_UNICODE_WORD_KATAKANA;
}

static int unicode_word_is_extend_num_left(
    unicode_word_break value) {
  return unicode_word_is_ah_numeric_katakana(value) ||
         value == SALTS_UNICODE_WORD_EXTEND_NUM_LET;
}

static unicode_word_break unicode_word_prev_significant(vstr input, size_t *cursor) {
  while (*cursor > 0u) {
    const unicode_word_break value =
        unicode_word_lookup_wb(unicode_utf8_read_prev(input, cursor));
    if (!unicode_word_is_ignore(value)) return value;
  }
  return SALTS_UNICODE_WORD_OTHER;
}

static unicode_word_break unicode_word_next_significant(vstr input, size_t cursor) {
  while (cursor < input.len) {
    const unicode_word_break value =
        unicode_word_lookup_wb(unicode_utf8_read_next(input, &cursor));
    if (!unicode_word_is_ignore(value)) return value;
  }
  return SALTS_UNICODE_WORD_OTHER;
}

static int unicode_word_is_mid_or_quote(unicode_word_break value) {
  return unicode_word_is_mid_letter(value) || unicode_word_is_mid_num(value) ||
         value == SALTS_UNICODE_WORD_DOUBLE_QUOTE;
}

/* Both directions use the same UAX #29 boundary predicate on validated UTF-8. */
static int unicode_word_break_at(vstr input, size_t offset) {
  if (offset == 0u || offset == input.len) return 1;

  size_t left_start = offset;
  size_t right_end = offset;
  const uint32_t right_scalar = unicode_utf8_read_next(input, &right_end);
  const unicode_word_break right = unicode_word_lookup_wb(right_scalar);
  const unicode_word_break raw_left =
      unicode_word_lookup_wb(unicode_utf8_read_prev(input, &left_start));

  /* WB3, WB3a and WB3b. */
  if (raw_left == SALTS_UNICODE_WORD_CR && right == SALTS_UNICODE_WORD_LF)
    return 0;
  if (unicode_word_is_newline(raw_left) || unicode_word_is_newline(right))
    return 1;

  /* WB3c and WB3d use the immediate neighbors. */
  if (raw_left == SALTS_UNICODE_WORD_ZWJ &&
      unicode_word_lookup_extended_pictographic(right_scalar))
    return 0;
  if (raw_left == SALTS_UNICODE_WORD_WSEG_SPACE &&
      right == SALTS_UNICODE_WORD_WSEG_SPACE)
    return 0;

  /* WB4. Newline exceptions above take precedence. */
  if (unicode_word_is_ignore(right)) return 0;
  const unicode_word_break left = unicode_word_is_ignore(raw_left)
      ? unicode_word_prev_significant(input, &left_start)
      : raw_left;

  /* WB5. */
  if (unicode_word_is_ahletter(left) && unicode_word_is_ahletter(right))
    return 0;

  /* The rules for medial punctuation need at most one more significant
   * scalar on each side. OTHER also serves as the text edge. */
  size_t previous = left_start;
  const unicode_word_break before_left = unicode_word_is_mid_or_quote(left)
      ? unicode_word_prev_significant(input, &previous)
      : SALTS_UNICODE_WORD_OTHER;
  const unicode_word_break after_right = unicode_word_is_mid_or_quote(right)
      ? unicode_word_next_significant(input, right_end)
      : SALTS_UNICODE_WORD_OTHER;

  /* WB6 and WB7. */
  if (unicode_word_is_ahletter(left) && unicode_word_is_mid_letter(right) &&
      unicode_word_is_ahletter(after_right))
    return 0;
  if (unicode_word_is_ahletter(right) && unicode_word_is_mid_letter(left) &&
      unicode_word_is_ahletter(before_left))
    return 0;

  /* WB7a, WB7b and WB7c. */
  if (left == SALTS_UNICODE_WORD_HEBREW_LETTER &&
      right == SALTS_UNICODE_WORD_SINGLE_QUOTE)
    return 0;
  if (left == SALTS_UNICODE_WORD_HEBREW_LETTER &&
      right == SALTS_UNICODE_WORD_DOUBLE_QUOTE &&
      after_right == SALTS_UNICODE_WORD_HEBREW_LETTER)
    return 0;
  if (right == SALTS_UNICODE_WORD_HEBREW_LETTER &&
      left == SALTS_UNICODE_WORD_DOUBLE_QUOTE &&
      before_left == SALTS_UNICODE_WORD_HEBREW_LETTER)
    return 0;

  /* WB8, WB9 and WB10. */
  if (left == SALTS_UNICODE_WORD_NUMERIC && right == SALTS_UNICODE_WORD_NUMERIC)
    return 0;
  if (unicode_word_is_ahletter(left) && right == SALTS_UNICODE_WORD_NUMERIC)
    return 0;
  if (left == SALTS_UNICODE_WORD_NUMERIC && unicode_word_is_ahletter(right))
    return 0;

  /* WB11 and WB12. */
  if (right == SALTS_UNICODE_WORD_NUMERIC && unicode_word_is_mid_num(left) &&
      before_left == SALTS_UNICODE_WORD_NUMERIC)
    return 0;
  if (left == SALTS_UNICODE_WORD_NUMERIC && unicode_word_is_mid_num(right) &&
      after_right == SALTS_UNICODE_WORD_NUMERIC)
    return 0;

  /* WB13, WB13a and WB13b. */
  if (left == SALTS_UNICODE_WORD_KATAKANA && right == SALTS_UNICODE_WORD_KATAKANA)
    return 0;
  if (unicode_word_is_extend_num_left(left) && right == SALTS_UNICODE_WORD_EXTEND_NUM_LET)
    return 0;
  if (left == SALTS_UNICODE_WORD_EXTEND_NUM_LET && unicode_word_is_ah_numeric_katakana(right))
    return 0;

  /* WB15 and WB16. Walk only the adjacent RI run. A segment can span at
   * most two significant RIs, so a traversal checks parity only a few times. */
  if (left == SALTS_UNICODE_WORD_REGIONAL_INDICATOR &&
      right == SALTS_UNICODE_WORD_REGIONAL_INDICATOR) {
    int odd = 1;
    while (unicode_word_prev_significant(input, &left_start) ==
           SALTS_UNICODE_WORD_REGIONAL_INDICATOR)
      odd = !odd;
    return !odd;
  }

  return 1; /* WB999. */
}

unicode_status unicode_word_next(vstr input, size_t *cursor, vstr *segment) {
  if (cursor == NULL || segment == NULL)
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  const size_t start = *cursor;
  const unicode_status status = unicode_utf8_validate_cursor(input, start);
  if (status != SALTS_UNICODE_OK) return status;
  if (start == input.len) return SALTS_UNICODE_END;
  if (!unicode_word_break_at(input, start)) return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  size_t end = start;
  do {
    (void)unicode_utf8_read_next(input, &end);
  } while (!unicode_word_break_at(input, end));

  *segment = vstr_from_buf(input.data + start, end - start);
  *cursor = end;
  return SALTS_UNICODE_OK;
}

unicode_status unicode_word_prev(vstr input, size_t *cursor, vstr *segment) {
  if (cursor == NULL || segment == NULL)
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  const size_t end = *cursor;
  const unicode_status status = unicode_utf8_validate_cursor(input, end);
  if (status != SALTS_UNICODE_OK) return status;
  if (end == 0u) return SALTS_UNICODE_END;
  if (!unicode_word_break_at(input, end)) return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  size_t start = end;
  do {
    (void)unicode_utf8_read_prev(input, &start);
  } while (!unicode_word_break_at(input, start));

  *segment = vstr_from_buf(input.data + start, end - start);
  *cursor = start;
  return SALTS_UNICODE_OK;
}
