#include <unicode.h>
#include <string.h>

typedef struct unicode_name_range {
  const char *prefix;
  uint32_t first;
  uint32_t last;
} unicode_name_range;

#include "unicode_names_data.h"

enum { NAME_HEX_RADIX = 16, NAME_MIN_HEX_DIGITS = 4, NAME_MAX_HEX_DIGITS = 6,
       CJK_MAX_HEX_DIGITS = 5, NAME_TRIE_LINEAR_CHILD_LIMIT = 8 };
static const char hangul_prefix[] = "HANGUL SYLLABLE ";
static const char cjk_prefix[] = "CJK UNIFIED IDEOGRAPH-";

static size_t unicode_name_trie_child(size_t node, unsigned char byte) {
  size_t first = unicode_name_child_offsets[node];
  const size_t end = unicode_name_child_offsets[node + 1u];
  if (end - first <= NAME_TRIE_LINEAR_CHILD_LIMIT) {
    while (first < end && (unicode_name_node_values[first] >> NAME_TRIE_HEAD_SHIFT) < byte)
      ++first;
  } else {
    size_t last = end;
    while (first < last) {
      const size_t middle = first + (last - first) / 2u;
      if ((unicode_name_node_values[middle] >> NAME_TRIE_HEAD_SHIFT) < byte)
        first = middle + 1u;
      else
        last = middle;
    }
  }
  return first < end && (unicode_name_node_values[first] >> NAME_TRIE_HEAD_SHIFT) == byte
             ? first : 0u;
}

static size_t unicode_name_trie_suffix_offset(size_t node) {
  return (size_t)unicode_name_suffix_bases[node / NAME_TRIE_OFFSET_BLOCK_SIZE] +
      unicode_name_suffix_deltas[node];
}

/* The caller supplies nonempty folded ASCII. Choosing a child matches the
 * first byte of its edge. The node packs that byte, a short suffix length,
 * and the terminal scalar. Long suffix lengths come from adjacent offsets. */
static int unicode_name_trie_find(const char *folded, size_t length, uint32_t *out_scalar) {
  size_t node = unicode_name_root_children[(unsigned char)folded[0]];
  size_t pos = 0u;
  while (node != 0u) {
    const uint32_t value = unicode_name_node_values[node];
    size_t suffix_length = (value >> NAME_TRIE_SUFFIX_SHIFT) & NAME_TRIE_LONG_SUFFIX;
    if (suffix_length != 0u) {
      const size_t offset = unicode_name_trie_suffix_offset(node);
      if (suffix_length == NAME_TRIE_LONG_SUFFIX)
        suffix_length = unicode_name_trie_suffix_offset(node + 1u) - offset;
      if (suffix_length >= length - pos ||
          memcmp(folded + pos + 1u, unicode_name_suffixes + offset, suffix_length) != 0)
        return 0;
    }
    pos += suffix_length + 1u;
    if (pos == length) {
      const uint32_t scalar = value & NAME_TRIE_SCALAR_MASK;
      if (scalar == NAME_TRIE_SCALAR_MASK) return 0;
      *out_scalar = scalar;
      return 1;
    }
    node = unicode_name_trie_child(node, (unsigned char)folded[pos]);
  }
  return 0;
}

static int unicode_derived_name(vstr original, const char *folded, uint32_t *scalar) {
  for (size_t i = 0u; i < sizeof(unicode_name_ranges) / sizeof(unicode_name_ranges[0]); ++i) {
    const unicode_name_range *range = &unicode_name_ranges[i];
    size_t prefix_length = strlen(range->prefix);
    uint32_t value = 0u;
    int cjk = strcmp(range->prefix, cjk_prefix) == 0;
    if (original.len < prefix_length + NAME_MIN_HEX_DIGITS ||
        original.len > prefix_length + NAME_MAX_HEX_DIGITS ||
        memcmp(folded, range->prefix, prefix_length) != 0) continue;
    if (cjk && (original.len > prefix_length + CJK_MAX_HEX_DIGITS ||
                memcmp(original.data, folded, original.len) != 0)) continue;
    for (size_t j = prefix_length; j < original.len; ++j) {
      unsigned char ch = (unsigned char)folded[j];
      if (ch >= '0' && ch <= '9') value = value * NAME_HEX_RADIX + (uint32_t)(ch - '0');
      else if (ch >= 'A' && ch <= 'F') value = value * NAME_HEX_RADIX + (uint32_t)(ch - 'A' + 10);
      else return 0;
    }
    if (value < range->first || value > range->last) continue;
    /* Only Python's algorithmic CJK names permit a leading zero. Other derived
     * families use the canonical UCD hexadecimal spelling. Six digits bound arithmetic. */
    if (!cjk && original.len > prefix_length + NAME_MIN_HEX_DIGITS && folded[prefix_length] == '0')
      return 0;
    *scalar = value;
    return 1;
  }
  return 0;
}

unicode_status unicode_name_lookup(vstr name, uint32_t *out_scalar) {
  char folded[SALTS_UNICODE_MAX_NAME_BYTES];
  if (out_scalar == NULL || (name.data == NULL && name.len != 0u))
    return SALTS_UNICODE_ERR_INVALID_ARGUMENT;
  if (name.len == 0u || name.len > SALTS_UNICODE_MAX_NAME_BYTES) return SALTS_UNICODE_NO_MATCH;
  for (size_t i = 0u; i < name.len; ++i) {
    unsigned char ch = (unsigned char)name.data[i];
    if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 'a' + 'A');
    if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-'))
      return SALTS_UNICODE_NO_MATCH;
    folded[i] = (char)ch;
  }
  if (name.len >= sizeof(hangul_prefix) - 1u &&
      memcmp(folded, hangul_prefix, sizeof(hangul_prefix) - 1u) == 0 &&
      memcmp(name.data, folded, name.len) != 0) return SALTS_UNICODE_NO_MATCH;
  if (unicode_name_trie_find(folded, name.len, out_scalar)) return SALTS_UNICODE_OK;
  return unicode_derived_name(name, folded, out_scalar) ? SALTS_UNICODE_OK : SALTS_UNICODE_NO_MATCH;
}
