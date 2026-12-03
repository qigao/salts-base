#ifndef SALTS_ASN1_SIMD_SCAN_H
#define SALTS_ASN1_SIMD_SCAN_H

#include <asn1.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <simde/x86/sse2.h>

#if defined(_MSC_VER) && !defined(__clang__)
  #include <intrin.h>
static inline size_t asn1_ctz32(uint32_t mask) {
    unsigned long idx = 0ul;
    _BitScanForward(&idx, (unsigned long)mask);
    return (size_t)idx;
}
#else
static inline size_t asn1_ctz32(uint32_t mask) {
    return (size_t)__builtin_ctz(mask);
}
#endif

/* Vectorized base-128 OID / RELATIVE-OID validator.
 * Strictly bounded to [data, data + size); never reads past data + size.
 * Rejects empty input or any arc starting with 0x80 as MALFORMED, and
 * rejects an unterminated final arc as UNEXPECTED_END. */
static inline asn1_status asn1_simd_validate_oid(const uint8_t *data, size_t size) {
    size_t pos = 0u;
    uint32_t prev_term = 1u;
    if (size == 0u) return SALTS_ASN1_MALFORMED;

    if (size >= 16u) {
        const simde__m128i v80 = simde_mm_set1_epi8((char)(uint8_t)0x80u);

        while (size - pos >= 64u) {
            const simde__m128i v0 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos));
            const simde__m128i v1 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 16u));
            const simde__m128i v2 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 32u));
            const simde__m128i v3 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 48u));

            const simde__m128i e01 = simde_mm_or_si128(simde_mm_cmpeq_epi8(v0, v80),
                                                       simde_mm_cmpeq_epi8(v1, v80));
            const simde__m128i e23 = simde_mm_or_si128(simde_mm_cmpeq_epi8(v2, v80),
                                                       simde_mm_cmpeq_epi8(v3, v80));
            if (simde_mm_movemask_epi8(simde_mm_or_si128(e01, e23)) != 0) {
                break;
            }
            prev_term = (uint32_t)((data[pos + 63u] & 0x80u) == 0u);
            pos += 64u;
        }

        while (size - pos >= 16u) {
            const simde__m128i v = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos));
            const uint32_t eq80 = (uint32_t)simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(v, v80));
            if (eq80 != 0u) {
                const uint32_t cont = (uint32_t)simde_mm_movemask_epi8(v);
                const uint32_t term = (~cont) & 0xFFFFu;
                const uint32_t arc_start = ((term << 1) | prev_term) & 0xFFFFu;
                if ((eq80 & arc_start) != 0u) return SALTS_ASN1_MALFORMED;
                prev_term = (term >> 15) & 1u;
            } else {
                prev_term = (uint32_t)((data[pos + 15u] & 0x80u) == 0u);
            }
            pos += 16u;
        }
    }

    while (pos < size) {
        const uint8_t b = data[pos++];
        if (prev_term && b == 0x80u) return SALTS_ASN1_MALFORMED;
        prev_term = (uint32_t)((b & 0x80u) == 0u);
    }

    return prev_term ? SALTS_ASN1_OK : SALTS_ASN1_UNEXPECTED_END;
}

/* Count leading 0x00 bytes up to max_skip within [data, data + max_skip). */
static inline size_t asn1_simd_skip_zeros(const uint8_t *data, size_t max_skip) {
    size_t pos = 0u;
    if (max_skip == 0u || data[0] != 0u) return 0u;

    if (max_skip >= 16u) {
        const simde__m128i zero = simde_mm_setzero_si128();

        while (max_skip - pos >= 64u) {
            const simde__m128i v0 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos));
            const simde__m128i v1 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 16u));
            const simde__m128i v2 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 32u));
            const simde__m128i v3 = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos + 48u));
            const simde__m128i any_nz = simde_mm_or_si128(simde_mm_or_si128(v0, v1),
                                                          simde_mm_or_si128(v2, v3));
            if (simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(any_nz, zero)) != 0xFFFF) {
                break;
            }
            pos += 64u;
        }

        while (max_skip - pos >= 16u) {
            const simde__m128i v = simde_mm_loadu_si128((const simde__m128i *)(const void *)(data + pos));
            const uint32_t zmask = (uint32_t)simde_mm_movemask_epi8(simde_mm_cmpeq_epi8(v, zero));
            if (zmask != 0xFFFFu) {
                return pos + asn1_ctz32((~zmask) & 0xFFFFu);
            }
            pos += 16u;
        }
    }

    while (pos < max_skip && data[pos] == 0u) {
        ++pos;
    }
    return pos;
}

#endif /* SALTS_ASN1_SIMD_SCAN_H */
