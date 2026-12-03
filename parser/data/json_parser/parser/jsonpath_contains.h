#ifndef JSONPATH_CONTAINS_H
#define JSONPATH_CONTAINS_H

#include <core/scan.h>

#include <stddef.h>
#include <string.h>

/* Byte-exact substring search with explicit lengths. */
static inline int jsonpath_contains_scalar(const char *haystack, size_t haystack_len,
                                           const char *needle, size_t needle_len) {
  size_t i;
  if (needle_len == 0) return 1;
  if (!haystack || !needle || needle_len > haystack_len) return 0;
  for (i = 0; i + needle_len <= haystack_len; ++i) {
    if (memcmp(haystack + i, needle, needle_len) == 0) return 1;
  }
  return 0;
}

static inline int jsonpath_contains_simde(const char *haystack, size_t haystack_len,
                                          const char *needle, size_t needle_len) {
  if (needle_len == 0) return 1;
  if (!haystack || !needle || needle_len > haystack_len) return 0;
  return scan_mem(haystack, haystack_len, needle, needle_len) != NULL;
}

static inline unsigned char jsonpath_ascii_lower(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + 32U) : c;
}

static inline unsigned char jsonpath_ascii_upper(unsigned char c) {
  return (c >= 'a' && c <= 'z') ? (unsigned char)(c - 32U) : c;
}

static inline int jsonpath_ascii_memeq_ci(const char *a, const char *b, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    if (jsonpath_ascii_lower((unsigned char)a[i]) !=
        jsonpath_ascii_lower((unsigned char)b[i]))
      return 0;
  }
  return 1;
}

static inline int jsonpath_contains_ci_scalar(const char *haystack, size_t haystack_len,
                                              const char *needle, size_t needle_len) {
  if (needle_len == 0) return 1;
  if (!haystack || !needle || needle_len > haystack_len) return 0;
  for (size_t i = 0; i + needle_len <= haystack_len; ++i) {
    if (jsonpath_ascii_memeq_ci(haystack + i, needle, needle_len)) return 1;
  }
  return 0;
}

/* SIMDe-accelerated ASCII case-insensitive substring search via core/scan.h:
 * vectorizes first-byte candidate search across both ASCII cases. */
static inline int jsonpath_contains_ci_simde(const char *haystack, size_t haystack_len,
                                             const char *needle, size_t needle_len) {
  if (needle_len == 0) return 1;
  if (!haystack || !needle || needle_len > haystack_len) return 0;

  const char *limit = haystack + (haystack_len - needle_len) + 1U;
  const char lo = (char)jsonpath_ascii_lower((unsigned char)needle[0]);
  const char hi = (char)jsonpath_ascii_upper((unsigned char)needle[0]);
  const char *p = haystack;

  if (lo == hi) {
    while (p < limit) {
      p = scan_char(p, limit, lo);
      if (!p) return 0;
      if (needle_len == 1U || jsonpath_ascii_memeq_ci(p + 1U, needle + 1U, needle_len - 1U))
        return 1;
      ++p;
    }
    return 0;
  }

  while (p < limit) {
    p = scan_to_any2(p, limit, lo, hi);
    if (p >= limit) return 0;
    if (needle_len == 1U || jsonpath_ascii_memeq_ci(p + 1U, needle + 1U, needle_len - 1U))
      return 1;
    ++p;
  }
  return 0;
}

#endif
