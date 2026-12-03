#ifndef CSV_LEXER_SIMDE_H
#define CSV_LEXER_SIMDE_H

#include "csv_lexer.h"
#include <stdatomic.h>
#include <simde/x86/sse2.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

static inline unsigned int csv_ctz32(unsigned int mask) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_ctz(mask);
#elif defined(_MSC_VER)
  unsigned long idx = 0;
  _BitScanForward(&idx, mask);
  return (unsigned int)idx;
#else
  unsigned int n = 0U;
  while ((mask & 1U) == 0U) {
    ++n;
    mask >>= 1;
  }
  return n;
#endif
}

static inline unsigned int csv_popcnt32(unsigned int mask) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned int)__builtin_popcount(mask);
#elif defined(_MSC_VER)
  return (unsigned int)__popcnt(mask);
#else
  unsigned int n = 0U;
  while (mask) {
    mask &= mask - 1U;
    ++n;
  }
  return n;
#endif
}

static inline const char *csv_find_unquoted_field_end_scalar(const char *p, const char *end) {
  while (p < end) {
    char c = *p;
    if (c == '\0' || c == ',' || c == '"' || c == '\r' || c == '\n')
      return p;
    ++p;
  }
  return p;
}

/* Finds the first byte that terminates an unquoted field or requires error diagnosis. */
static inline const char *csv_find_unquoted_field_end_simde(const char *p, const char *end) {
  const simde__m128i nul = simde_mm_setzero_si128();
  const simde__m128i comma = simde_mm_set1_epi8(',');
  const simde__m128i quote = simde_mm_set1_epi8('"');
  const simde__m128i carriage_return = simde_mm_set1_epi8('\r');
  const simde__m128i newline = simde_mm_set1_epi8('\n');

  while ((size_t)(end - p) >= sizeof(simde__m128i)) {
    simde__m128i bytes = simde_mm_loadu_si128((const simde__m128i *)p);
    simde__m128i special = simde_mm_or_si128(
        simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, nul),
                           simde_mm_cmpeq_epi8(bytes, comma)),
        simde_mm_or_si128(
            simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, quote),
                               simde_mm_cmpeq_epi8(bytes, carriage_return)),
            simde_mm_cmpeq_epi8(bytes, newline)));
    unsigned int special_mask = (unsigned int)simde_mm_movemask_epi8(special);

    if (special_mask == 0U) {
      p += sizeof(simde__m128i);
      continue;
    }
    return p + csv_ctz32(special_mask);
  }

  return csv_find_unquoted_field_end_scalar(p, end);
}

/* Single-pass SIMD scanner for RFC 4180 double-quoted fields.
 * Tracks exact line/column positions, detects "" escapes, and rejects NUL or
 * unterminated quotes without mutating *io_line / *io_col on failure. */
static inline const char *csv_scan_quoted_field_simde(const char *token_start,
                                                      const char *limit,
                                                      int *io_line,
                                                      int *io_col,
                                                      int *out_needs_unescape) {
  const simde__m128i nul = simde_mm_setzero_si128();
  const simde__m128i quote = simde_mm_set1_epi8('"');
  const simde__m128i newline = simde_mm_set1_epi8('\n');
  const char *p = token_start + 1;
  int line = *io_line;
  int col = *io_col + 1;
  int needs_unescape = 0;

  while ((size_t)(limit - p) >= sizeof(simde__m128i)) {
    simde__m128i bytes = simde_mm_loadu_si128((const simde__m128i *)p);
    simde__m128i special = simde_mm_or_si128(
        simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, quote),
                           simde_mm_cmpeq_epi8(bytes, newline)),
        simde_mm_cmpeq_epi8(bytes, nul));
    unsigned int mask = (unsigned int)simde_mm_movemask_epi8(special);

    if (mask == 0U) {
      col += (int)sizeof(simde__m128i);
      p += sizeof(simde__m128i);
      continue;
    }

    unsigned int step = csv_ctz32(mask);
    col += (int)step;
    p += step;

    unsigned char c = (unsigned char)*p;
    if (c == '"') {
      if (p + 1 < limit && p[1] == '"') {
        needs_unescape = 1;
        col += 2;
        p += 2;
        continue;
      }
      col += 1;
      *io_line = line;
      *io_col = col;
      *out_needs_unescape = needs_unescape;
      return p + 1;
    }
    if (c == '\n') {
      line += 1;
      col = 1;
      p += 1;
      continue;
    }
    return NULL; /* embedded NUL */
  }

  while (p < limit) {
    unsigned char c = (unsigned char)*p;
    if (c == '"') {
      if (p + 1 < limit && p[1] == '"') {
        needs_unescape = 1;
        col += 2;
        p += 2;
        continue;
      }
      col += 1;
      *io_line = line;
      *io_col = col;
      *out_needs_unescape = needs_unescape;
      return p + 1;
    }
    if (c == '\n') {
      line += 1;
      col = 1;
      p += 1;
      continue;
    }
    if (c == '\0') {
      return NULL;
    }
    col += 1;
    p += 1;
  }

  return NULL;
}

/* Fast SIMD tail-skipper for unselected trailing columns of an already started row.
 * Returns 1 when the row ended cleanly at LF, CRLF, or EOF (with lexer positioned
 * at the start of the next row or at limit). Returns 0 if a quote, NUL, or bare CR
 * was encountered, leaving lexer accurately positioned so csv_lexer_next handles
 * quoted multiline fields or reports exact line/column syntax errors. */
static inline int csv_skip_row_tail_simde(csv_lexer_t *lexer) {
  const char *start = lexer->cursor;
  const char *p = start;
  const char *limit = lexer->limit;
  const simde__m128i nul = simde_mm_setzero_si128();
  const simde__m128i quote = simde_mm_set1_epi8('"');
  const simde__m128i cr = simde_mm_set1_epi8('\r');
  const simde__m128i nl = simde_mm_set1_epi8('\n');

  while ((size_t)(limit - p) >= sizeof(simde__m128i)) {
    simde__m128i bytes = simde_mm_loadu_si128((const simde__m128i *)p);
    simde__m128i special = simde_mm_or_si128(
        simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, nl),
                           simde_mm_cmpeq_epi8(bytes, cr)),
        simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, quote),
                           simde_mm_cmpeq_epi8(bytes, nul)));
    unsigned int mask = (unsigned int)simde_mm_movemask_epi8(special);
    if (mask == 0U) {
      p += sizeof(simde__m128i);
      continue;
    }
    p += csv_ctz32(mask);
    goto inspect;
  }

  while (p < limit) {
    char c = *p;
    if (c == '\n' || c == '\r' || c == '"' || c == '\0')
      goto inspect;
    ++p;
  }

  /* Reached EOF cleanly with only unquoted characters and commas. */
  lexer->column += (int)(limit - start);
  lexer->cursor = limit;
  lexer->state = CSV_LEXER_STATE_ROW_START;
  return 1;

inspect:
  if (*p == '\n') {
    lexer->cursor = p + 1;
    lexer->line += 1;
    lexer->column = 1;
    lexer->state = CSV_LEXER_STATE_ROW_START;
    return 1;
  }
  if (*p == '\r' && p + 1 < limit && p[1] == '\n') {
    lexer->cursor = p + 2;
    lexer->line += 1;
    lexer->column = 1;
    lexer->state = CSV_LEXER_STATE_ROW_START;
    return 1;
  }
  lexer->column += (int)(p - start);
  lexer->cursor = p;
  if (p > start) {
    lexer->state = (p[-1] == ',') ? CSV_LEXER_STATE_AFTER_COMMA
                                  : CSV_LEXER_STATE_AFTER_FIELD;
  }
  return 0;
}

/* Single-pass SIMD measurement for RFC 4180 serialization: returns true if the
 * field requires quoting (contains ',', '"', '\r', or '\n') and sets *out_quotes
 * to the exact number of '"' bytes in [s, s + len). */
static inline bool csv_field_measure_simde(const char *s, size_t len, size_t *out_quotes) {
  size_t i = 0;
  size_t quotes = 0;
  bool needs_quote = false;

  if (len >= sizeof(simde__m128i)) {
    const simde__m128i comma = simde_mm_set1_epi8(',');
    const simde__m128i quote = simde_mm_set1_epi8('"');
    const simde__m128i cr = simde_mm_set1_epi8('\r');
    const simde__m128i nl = simde_mm_set1_epi8('\n');

    for (; i + sizeof(simde__m128i) <= len; i += sizeof(simde__m128i)) {
      simde__m128i bytes = simde_mm_loadu_si128((const simde__m128i *)(s + i));
      simde__m128i qm = simde_mm_cmpeq_epi8(bytes, quote);
      simde__m128i sm = simde_mm_or_si128(
          simde_mm_or_si128(qm, simde_mm_cmpeq_epi8(bytes, comma)),
          simde_mm_or_si128(simde_mm_cmpeq_epi8(bytes, cr),
                             simde_mm_cmpeq_epi8(bytes, nl)));
      unsigned int special_mask = (unsigned int)simde_mm_movemask_epi8(sm);
      if (special_mask != 0U) {
        needs_quote = true;
        unsigned int qmask = (unsigned int)simde_mm_movemask_epi8(qm);
        if (qmask != 0U) quotes += csv_popcnt32(qmask);
      }
    }
  }

  /* Branchless lookup for short cells (< 16 bytes): bit 0 = needs_quote, bit 1 = is_quote. */
  static const uint8_t special_lut[256] = {
      ['\n'] = 1U, ['\r'] = 1U, [','] = 1U, ['"'] = 3U,
  };
  unsigned int flags = 0U;
  for (; i < len; ++i) {
    uint8_t f = special_lut[(unsigned char)s[i]];
    flags |= f;
    quotes += (size_t)(f >> 1U);
  }
  if (flags != 0U) needs_quote = true;

  *out_quotes = quotes;
  return needs_quote;
}

#endif
