#include <unicode.h>
#include "unicode_grapheme_data.h"
#include "unicode_utf8_internal.h"

#include <stddef.h>
#include <stdint.h>

static uint8_t unicode_lookup_range(
    const unicode_grapheme_range *ranges, size_t count,
    uint32_t scalar, uint8_t default_value) {
  size_t lo = 0u;
  size_t hi = count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2u;
    const unicode_grapheme_range *range = &ranges[mid];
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

static unicode_grapheme_break
unicode_lookup_gcb(uint32_t scalar) {
  return (unicode_grapheme_break)unicode_lookup_range(
      unicode_gcb_ranges, SALTS_UNICODE_GCB_RANGES_COUNT, scalar,
      SALTS_UNICODE_GRAPHEME_OTHER);
}

static uint8_t unicode_lookup_incb(uint32_t scalar) {
  return unicode_lookup_range(
      unicode_incb_ranges, SALTS_UNICODE_INCB_RANGES_COUNT, scalar,
      SALTS_UNICODE_INCB_NONE);
}

static uint8_t unicode_lookup_extended_pictographic(uint32_t scalar) {
  return unicode_lookup_range(
      unicode_extended_pictographic_ranges,
      SALTS_UNICODE_EXTENDED_PICTOGRAPHIC_RANGES_COUNT, scalar, 0u);
}

unicode_status unicode_grapheme_break_class(
    uint32_t scalar, unicode_grapheme_break *out_class) {
  if (out_class == NULL || scalar > 0x10ffffu ||
      (scalar >= 0xd800u && scalar <= 0xdfffu))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;
  *out_class = unicode_lookup_gcb(scalar);
  return SALTS_UNICODE_OK;
}


unicode_status unicode_is_extended_pictographic(
    uint32_t scalar, int *result) {
  if (result == NULL || scalar > 0x10ffffu ||
      (scalar >= 0xd800u && scalar <= 0xdfffu))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;
  *result = unicode_lookup_extended_pictographic(scalar) != 0u;
  return SALTS_UNICODE_OK;
}

static int unicode_is_control(unicode_grapheme_break value) {
  return value == SALTS_UNICODE_GRAPHEME_CONTROL ||
         value == SALTS_UNICODE_GRAPHEME_CR ||
         value == SALTS_UNICODE_GRAPHEME_LF;
}

static int unicode_grapheme_has_indic_prefix(vstr input, size_t cursor) {
  int have_linker = 0;
  while (cursor > 0u) {
    const uint32_t scalar = unicode_utf8_read_prev(input, &cursor);
    const uint8_t prop = unicode_lookup_incb(scalar);
    if (prop == SALTS_UNICODE_INCB_CONSONANT) return have_linker;
    if (prop == SALTS_UNICODE_INCB_LINKER) {
      have_linker = 1;
    } else if (prop != SALTS_UNICODE_INCB_EXTEND) {
      return 0;
    }
  }
  return 0;
}

static int unicode_grapheme_has_emoji_prefix(vstr input, size_t cursor) {
  while (cursor > 0u) {
    const uint32_t scalar = unicode_utf8_read_prev(input, &cursor);
    if (unicode_lookup_extended_pictographic(scalar)) return 1;
    if (unicode_lookup_gcb(scalar) != SALTS_UNICODE_GRAPHEME_EXTEND) return 0;
  }
  return 0;
}

/* Evaluate the boundary in the whole view, including any left context
 * needed by GB9c, GB11 or the parity rules. */
static int unicode_grapheme_break_at(vstr input, size_t offset) {
  if (offset == 0u || offset == input.len) return 1;

  size_t left_start = offset;
  size_t right_end = offset;
  const uint32_t left = unicode_utf8_read_prev(input, &left_start);
  const uint32_t right = unicode_utf8_read_next(input, &right_end);

  /* GB3 is the only rule that joins two ASCII scalars. */
  if (left < 0x80u && right < 0x80u)
    return left != '\r' || right != '\n';

  const unicode_grapheme_break previous = unicode_lookup_gcb(left);
  const unicode_grapheme_break next = unicode_lookup_gcb(right);
  /* GB4 / GB5 */
  if (unicode_is_control(previous) || unicode_is_control(next))
    return 1;

  /* GB6 */
  if (previous == SALTS_UNICODE_GRAPHEME_L &&
      (next == SALTS_UNICODE_GRAPHEME_L ||
       next == SALTS_UNICODE_GRAPHEME_V ||
       next == SALTS_UNICODE_GRAPHEME_LV ||
       next == SALTS_UNICODE_GRAPHEME_LVT))
    return 0;

  /* GB7 */
  if ((previous == SALTS_UNICODE_GRAPHEME_LV ||
       previous == SALTS_UNICODE_GRAPHEME_V) &&
      (next == SALTS_UNICODE_GRAPHEME_V ||
       next == SALTS_UNICODE_GRAPHEME_T))
    return 0;

  /* GB8 */
  if ((previous == SALTS_UNICODE_GRAPHEME_LVT ||
       previous == SALTS_UNICODE_GRAPHEME_T) &&
      next == SALTS_UNICODE_GRAPHEME_T)
    return 0;

  /* GB9 */
  if (next == SALTS_UNICODE_GRAPHEME_EXTEND ||
      next == SALTS_UNICODE_GRAPHEME_ZWJ)
    return 0;

  /* GB9a */
  if (next == SALTS_UNICODE_GRAPHEME_SPACING_MARK)
    return 0;

  /* GB9b */
  if (previous == SALTS_UNICODE_GRAPHEME_PREPEND)
    return 0;


  /* GB9c. */
  if (unicode_lookup_incb(right) == SALTS_UNICODE_INCB_CONSONANT &&
      unicode_grapheme_has_indic_prefix(input, offset))
    return 0;

  /* GB11. The scan starts before the adjacent ZWJ. */
  if (previous == SALTS_UNICODE_GRAPHEME_ZWJ &&
      unicode_lookup_extended_pictographic(right) &&
      unicode_grapheme_has_emoji_prefix(input, left_start))
    return 0;

  /* GB12 / GB13. */
  if (previous == SALTS_UNICODE_GRAPHEME_REGIONAL_INDICATOR &&
      next == SALTS_UNICODE_GRAPHEME_REGIONAL_INDICATOR) {
    int odd = 1;
    while (left_start > 0u &&
           unicode_lookup_gcb(unicode_utf8_read_prev(input, &left_start)) ==
               SALTS_UNICODE_GRAPHEME_REGIONAL_INDICATOR)
      odd = !odd;
    return !odd;
  }

  return 1; /* GB999. */
}

unicode_status unicode_grapheme_next(vstr input, size_t *cursor, vstr *cluster) {
  if (cursor == NULL || cluster == NULL)
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  const size_t start = *cursor;
  const unicode_status status = unicode_utf8_validate_cursor(input, start);
  if (status != SALTS_UNICODE_OK) return status;
  if (start == input.len) return SALTS_UNICODE_END;
  if (!unicode_grapheme_break_at(input, start))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  size_t end = start;
  do {
    (void)unicode_utf8_read_next(input, &end);
  } while (!unicode_grapheme_break_at(input, end));

  *cluster = vstr_from_buf(input.data + start, end - start);
  *cursor = end;
  return SALTS_UNICODE_OK;
}

unicode_status unicode_grapheme_prev(vstr input, size_t *cursor, vstr *cluster) {
  if (cursor == NULL || cluster == NULL)
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  const size_t end = *cursor;
  const unicode_status status = unicode_utf8_validate_cursor(input, end);
  if (status != SALTS_UNICODE_OK) return status;
  if (end == 0u) return SALTS_UNICODE_END;
  if (!unicode_grapheme_break_at(input, end))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;

  size_t start = end;
  do {
    (void)unicode_utf8_read_prev(input, &start);
  } while (!unicode_grapheme_break_at(input, start));

  *cluster = vstr_from_buf(input.data + start, end - start);
  *cursor = start;
  return SALTS_UNICODE_OK;
}
