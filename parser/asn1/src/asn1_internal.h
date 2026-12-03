#ifndef SALTS_ASN1_INTERNAL_H
#define SALTS_ASN1_INTERNAL_H

#include <asn1.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct asn1_raw_tlv {
    uint8_t tag_class;
    uint8_t constructed;
    uint8_t indefinite_length;
    uint8_t is_eoc;
    uint32_t tag_number;
    const uint8_t *content;
    size_t header_size;
    size_t content_size;
    size_t encoded_size;
} asn1_raw_tlv;

/* Validate a single primitive payload and its universal tag rules without
 * allocating or encoding into a scratch buffer. */
asn1_status asn1_validate_primitive_tag_and_content(
    uint8_t tag_class, uint8_t constructed, uint32_t tag_number,
    const uint8_t *content, size_t content_size, asn1_mode mode);

/* Step one TLV within an ALREADY-VALIDATED BER/DER buffer in O(1) for
 * definite-length elements (and single-pass EOC scan only for BER indefinite). */
asn1_status asn1_next_validated_tlv(
    const uint8_t *data, size_t size, asn1_mode mode, asn1_raw_tlv *out);

/* Decode base-128 OID payload directly from raw DER/BER bytes. */
asn1_status asn1_decode_oid_bytes(
    const uint8_t *data, size_t size, uint32_t *components,
    size_t capacity, size_t *required_count);

#endif /* SALTS_ASN1_INTERNAL_H */
