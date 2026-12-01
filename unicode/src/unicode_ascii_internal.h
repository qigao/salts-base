#ifndef UNICODE_ASCII_INTERNAL_H
#define UNICODE_ASCII_INTERNAL_H

#include <simde/wasm/simd128.h>
#include <stddef.h>

/* Read only complete vectors from the caller's counted, borrowed input.
 * A high bit hands the remaining bytes back to the strict UTF-8 decoder. */
static inline size_t unicode_ascii_prefix(const char *data, size_t length) {
  size_t offset = 0u;
  while (length - offset >= sizeof(simde_v128_t)) {
    const simde_v128_t bytes = simde_wasm_v128_load(data + offset);
    if (simde_wasm_i8x16_bitmask(bytes) != 0u) break;
    offset += sizeof(bytes);
  }
  while (offset < length && (unsigned char)data[offset] < 0x80u) ++offset;
  return offset;
}

static inline int unicode_ascii_whitespace(unsigned char byte) {
  /* Unicode White_Space includes VT and FF, unlike JSON/XML whitespace. */
  return byte == 0x20u || (byte >= 0x09u && byte <= 0x0du);
}

static inline int unicode_ascii_xid_start(unsigned char byte) {
  return (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z');
}

static inline int unicode_ascii_xid_continue(unsigned char byte) {
  return unicode_ascii_xid_start(byte) || byte == '_' ||
         (byte >= '0' && byte <= '9');
}

#endif
