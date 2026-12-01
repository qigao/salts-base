#ifndef UNICODE_UTF8_INTERNAL_H
#define UNICODE_UTF8_INTERNAL_H

#include <unicode.h>

/* Validate the whole view before any unchecked traversal or output writes. */
unicode_status unicode_utf8_validate_cursor(vstr input, size_t cursor);

static inline int unicode_utf8_is_continuation(unsigned char byte) {
  return (byte & 0xc0u) == 0x80u;
}

static inline uint32_t unicode_decode_scalar(const unsigned char *bytes, size_t length) {
  if (length == 1u) return bytes[0];
  if (length == 2u)
    return ((uint32_t)(bytes[0] & 0x1fu) << 6u) | (uint32_t)(bytes[1] & 0x3fu);
  if (length == 3u)
    return ((uint32_t)(bytes[0] & 0x0fu) << 12u) | ((uint32_t)(bytes[1] & 0x3fu) << 6u) |
           (uint32_t)(bytes[2] & 0x3fu);
  return ((uint32_t)(bytes[0] & 0x07u) << 18u) | ((uint32_t)(bytes[1] & 0x3fu) << 12u) |
         ((uint32_t)(bytes[2] & 0x3fu) << 6u) | (uint32_t)(bytes[3] & 0x3fu);
}

/* These readers require a validated, immutable view and a scalar boundary
 * with a scalar available in the requested direction. */
static inline uint32_t unicode_utf8_read_next(vstr input, size_t *cursor) {
  const unsigned char *bytes = (const unsigned char *)input.data + *cursor;
  const unsigned char first = bytes[0];
  const size_t length = first < 0x80u ? 1u : first < 0xe0u ? 2u : first < 0xf0u ? 3u : 4u;
  *cursor += length;
  return unicode_decode_scalar(bytes, length);
}

static inline uint32_t unicode_utf8_read_prev(vstr input, size_t *cursor) {
  const size_t end = *cursor;
  size_t start = end - 1u;
  const unsigned char *bytes = (const unsigned char *)input.data;
  while (unicode_utf8_is_continuation(bytes[start])) --start;
  *cursor = start;
  return unicode_decode_scalar(bytes + start, end - start);
}

#endif
