#ifndef JSON_LEXER_WHITESPACE_H
#define JSON_LEXER_WHITESPACE_H

#include <core/scan.h>
#include <stdatomic.h>
#include <simde/x86/sse2.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

static inline unsigned int json_ctz_mask16(unsigned int mask) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_ctz(mask);
#elif defined(_MSC_VER)
  unsigned long index = 0;
  _BitScanForward(&index, mask);
  return (unsigned int)index;
#else
  unsigned int offset = 0;
  while ((mask & 1U) == 0U) {
    ++offset;
    mask >>= 1;
  }
  return offset;
#endif
}

static inline const char *json_skip_rfc_whitespace_scalar(const char *p, const char *end) {
  if (!p || !end || p > end) return end;
  while (p < end) {
    char c = *p;
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
      return p;
    ++p;
  }
  return p;
}

static inline const char *json_skip_rfc_whitespace_simde(const char *p, const char *end) {
  if (!p || !end || p > end) return end;
  if (p == end || (unsigned char)*p > 0x20U) return p;
  if (*p == ' ' && p + 1 < end && (unsigned char)p[1] > 0x20U) return p + 1;
  return scan_skip_sp_tab_cr_lf(p, end);
}

/* Advance across unescaped JSON string bytes (>= 0x20, excluding '"' and '\\'),
 * including raw UTF-8 multibyte sequences (0x80..0xFF). Returns the first
 * stopping byte ('"', '\\', or control byte 0x00..0x1F), or end if none. */
static inline const char *json_scan_unescaped_string_scalar(const char *p, const char *end) {
  if (!p || !end || p > end) return end;
  while (p < end) {
    unsigned char c = (unsigned char)*p;
    if (c < 0x20U || c == '"' || c == '\\')
      return p;
    ++p;
  }
  return end;
}

static inline const char *json_scan_unescaped_string_simde(const char *p, const char *end) {
  if (!p || !end || p > end) return end;
  if ((size_t)(end - p) < sizeof(simde__m128i))
    return json_scan_unescaped_string_scalar(p, end);

  const simde__m128i quote = simde_mm_set1_epi8('"');
  const simde__m128i escape = simde_mm_set1_epi8('\\');
  /* Exact unsigned < 0x20 check in SSE2: a byte is in 0x00..0x1F iff its top
   * three bits (0xE0) are all zero; 0x20..0xFF all have at least one bit set. */
  const simde__m128i high3_mask = simde_mm_set1_epi8((char)0xE0);
  const simde__m128i zero = simde_mm_setzero_si128();

  while ((size_t)(end - p) >= sizeof(simde__m128i)) {
    simde__m128i bytes = simde_mm_loadu_si128((const simde__m128i *)p);
    simde__m128i is_ctrl = simde_mm_cmpeq_epi8(simde_mm_and_si128(bytes, high3_mask), zero);
    simde__m128i special = simde_mm_or_si128(
        simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, quote),
                           simde_mm_cmpeq_epi8(bytes, escape)),
        is_ctrl);
    unsigned int special_mask = (unsigned int)simde_mm_movemask_epi8(special);

    if (special_mask == 0U) {
      p += sizeof(simde__m128i);
      continue;
    }
    return p + json_ctz_mask16(special_mask);
  }

  return json_scan_unescaped_string_scalar(p, end);
}

/* Returns the closing quote when the string contains no escapes or control bytes
 * (handles both plain ASCII and raw UTF-8 payloads). */
static inline const char *json_find_plain_ascii_string_end(const char *p, const char *end) {
  const char *stop = json_scan_unescaped_string_simde(p, end);
  return (stop < end && *stop == '"') ? stop : NULL;
}

static inline int json_parse_number_strtod_fallback(const char *start, size_t len, double *out) {
  char stack_buf[128];
  char *buf = stack_buf;
  char *endp = NULL;

  if (len >= sizeof(stack_buf)) {
    if (len == SIZE_MAX) return -1;
    buf = (char *)malloc(len + 1U);
    if (!buf) return -1;
  }
  memcpy(buf, start, len);
  buf[len] = '\0';
  *out = strtod(buf, &endp);
  if (endp != buf + len) {
    if (buf != stack_buf) free(buf);
    return -1;
  }
  if (buf != stack_buf) free(buf);
  return 0;
}

/* Exact IEEE-754 fast path (Clinger's theorem) for validated JSON number tokens:
 * - Up to 19-digit pure integers convert in a single hardware uint64->double round.
 * - Up to 53-bit mantissas with exact powers of ten 10^[-22..22] incur a single
 *   IEEE-754 rounding step (* or /), matching strtod bit-for-bit.
 * - All longer mantissas or larger exponents delegate to strtod(). */
static inline int json_parse_number_fast(const char *start, size_t len, double *out,
                                         int *out_is_int) {
  static const double k_pow10[23] = {
      1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
      1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
  const char *p = start;
  const char *end = start + len;
  bool neg = false;

  if (len == 0U) return -1;
  if (*p == '-') {
    neg = true;
    ++p;
  }

  uint64_t mant = 0U;
  const char *int_start = p;
  const char *int_limit = (size_t)(end - p) > 19U ? p + 19U : end;
  while (p < int_limit && (unsigned char)(*p - '0') <= 9U) {
    mant = mant * 10U + (uint64_t)(unsigned char)(*p - '0');
    ++p;
  }

  if (p == end) {
    if (out_is_int) *out_is_int = 1;
    double val = (double)mant;
    *out = neg ? -val : val;
    return 0;
  }

  if (*p != '.' && *p != 'e' && *p != 'E') {
    const char *q = p;
    while (q < end && (unsigned char)(*q - '0') <= 9U) ++q;
    if (out_is_int) *out_is_int = (q == end) ? 1 : 0;
    return json_parse_number_strtod_fallback(start, len, out);
  }

  if (out_is_int) *out_is_int = 0;
  size_t total_digits = (size_t)(p - int_start);
  int64_t exp10 = 0;
  bool exact_digits = true;

  if (*p == '.') {
    ++p;
    size_t max_frac = 19U - total_digits;
    const char *frac_start = p;
    const char *frac_limit = (size_t)(end - p) > max_frac ? p + max_frac : end;
    while (p < frac_limit && (unsigned char)(*p - '0') <= 9U) {
      mant = mant * 10U + (uint64_t)(unsigned char)(*p - '0');
      ++p;
    }
    exp10 -= (int64_t)(p - frac_start);
    if (p < end && (unsigned char)(*p - '0') <= 9U) {
      exact_digits = false;
    }
  }

  if (exact_digits && p < end && (*p == 'e' || *p == 'E')) {
    ++p;
    bool exp_neg = false;
    if (p < end && (*p == '+' || *p == '-')) {
      exp_neg = (*p == '-');
      ++p;
    }
    int64_t exp_part = 0;
    while (p < end && (unsigned char)(*p - '0') <= 9U) {
      if (exp_part < 100000) {
        exp_part = exp_part * 10 + (int64_t)(unsigned char)(*p - '0');
      }
      ++p;
    }
    exp10 += exp_neg ? -exp_part : exp_part;
  }

  if (exact_digits && p == end) {
    if (mant == 0U) {
      *out = neg ? -0.0 : 0.0;
      return 0;
    }
    if (mant <= UINT64_C(9007199254740991)) {
      if (exp10 >= 0 && exp10 <= 22) {
        double val = (double)mant * k_pow10[exp10];
        *out = neg ? -val : val;
        return 0;
      }
      if (exp10 < 0 && exp10 >= -22) {
        double val = (double)mant / k_pow10[-exp10];
        *out = neg ? -val : val;
        return 0;
      }
    }
  }

  return json_parse_number_strtod_fallback(start, len, out);
}

#endif
