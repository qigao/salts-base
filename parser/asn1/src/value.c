#include <asn1_value.h>
#include "asn1_internal.h"
#include "asn1_simd_scan.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct asn1_value {
    uint8_t tag_class;
    uint8_t constructed;
    uint8_t subtree_height;
    uint32_t tag_number;
    uint8_t *content;
    size_t content_size;
    struct asn1_value **children;
    size_t child_count;
    size_t child_capacity;
    struct asn1_value *parent;
};

static size_t tag_octet_count(uint32_t tag_number) {
    size_t count = 1u;
    while (tag_number >= 128u) {
        tag_number >>= 7;
        ++count;
    }
    return count;
}

static size_t encoded_tag_size(uint32_t tag_number) {
    return tag_number < 31u ? 1u : 1u + tag_octet_count(tag_number);
}

static size_t encoded_length_size(size_t length, uint8_t indefinite) {
    size_t count = 0u;
    if (indefinite || length < 128u) return 1u;
    while (length != 0u) {
        length >>= 8;
        ++count;
    }
    return 1u + count;
}

static void write_tag(uint8_t *out, uint8_t tag_class, uint8_t constructed,
                      uint32_t tag_number) {
    size_t count, i;
    uint32_t value;
    if (tag_number < 31u) {
        out[0] = (uint8_t)((tag_class << 6) | (constructed << 5) |
                           (uint8_t)tag_number);
        return;
    }
    out[0] = (uint8_t)((tag_class << 6) | (constructed << 5) | 0x1fu);
    count = 0u;
    value = tag_number;
    do {
        out[1u + count] = (uint8_t)(value & 0x7fu);
        value >>= 7;
        ++count;
    } while (value != 0u);
    for (i = 0u; i < count / 2u; ++i) {
        uint8_t tmp = out[1u + i];
        out[1u + i] = out[count - i];
        out[count - i] = tmp;
    }
    for (i = 1u; i < count; ++i) out[i] |= 0x80u;
}

static size_t write_length(uint8_t *out, size_t length, uint8_t indefinite) {
    uint8_t reversed[sizeof(size_t)];
    size_t count = 0u, i;
    if (indefinite) {
        out[0] = 0x80u;
        return 1u;
    }
    if (length < 128u) {
        out[0] = (uint8_t)length;
        return 1u;
    }
    while (length != 0u) {
        reversed[count++] = (uint8_t)(length & 0xffu);
        length >>= 8;
    }
    out[0] = (uint8_t)(0x80u | (uint8_t)count);
    for (i = 0u; i < count; ++i) out[1u + i] = reversed[count - 1u - i];
    return 1u + count;
}

static int bytes_compare(const uint8_t *a, size_t an,
                         const uint8_t *b, size_t bn) {
    size_t n = an < bn ? an : bn;
    int cmp = n ? memcmp(a, b, n) : 0;
    if (cmp) return cmp;
    return an < bn ? -1 : an > bn ? 1 : 0;
}

static bool universal_tag_is_constructible_string(uint32_t tag) {
    switch (tag) {
    case 3u: case 4u: case 12u: case 18u: case 19u: case 20u:
    case 21u: case 22u: case 25u: case 26u: case 27u: case 28u:
    case 30u:
        return true;
    default:
        return false;
    }
}

static asn1_value *alloc_primitive_value(
    uint8_t tag_class, uint32_t tag_number, size_t content_size) {
    asn1_value *value = (asn1_value *)calloc(1u, sizeof(*value));
    if (!value) return NULL;
    if (content_size != 0u) {
        value->content = (uint8_t *)malloc(content_size);
        if (!value->content) {
            free(value);
            return NULL;
        }
    }
    value->tag_class = tag_class;
    value->constructed = 0u;
    value->tag_number = tag_number;
    value->content_size = content_size;
    return value;
}

asn1_status asn1_value_create(
    uint8_t tag_class, uint8_t constructed, uint32_t tag_number,
    const void *content, size_t content_size, asn1_value **out) {
    asn1_value *value;
    if (!out || tag_class > 3u || constructed > 1u ||
        (!content && content_size != 0u) ||
        (constructed && content_size != 0u) ||
        (tag_class == 0u && tag_number == 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    *out = NULL;
    value = (asn1_value *)calloc(1u, sizeof(*value));
    if (!value) return SALTS_ASN1_OUT_OF_MEMORY;
    if (!constructed && content_size != 0u) {
        value->content = (uint8_t *)malloc(content_size);
        if (!value->content) {
            free(value);
            return SALTS_ASN1_OUT_OF_MEMORY;
        }
        memcpy(value->content, content, content_size);
    }
    value->tag_class = tag_class;
    value->constructed = constructed;
    value->tag_number = tag_number;
    value->content_size = content_size;
    *out = value;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_create_sequence(asn1_value **out) {
    return asn1_value_create(0u, 1u, 16u, NULL, 0u, out);
}

asn1_status asn1_value_create_set(asn1_value **out) {
    return asn1_value_create(0u, 1u, 17u, NULL, 0u, out);
}

asn1_status asn1_value_create_boolean(int value, asn1_value **out) {
    uint8_t content = value ? 0xffu : 0u;
    return asn1_value_create(0u, 0u, 1u, &content, 1u, out);
}

asn1_status asn1_value_create_integer(int64_t value, asn1_value **out) {
    uint8_t encoded[sizeof(value)];
    uint64_t bits = (uint64_t)value;
    size_t i, start = 0u;
    for (i = 0u; i < sizeof(encoded); ++i)
        encoded[sizeof(encoded) - 1u - i] = (uint8_t)(bits >> (i * 8u));
    while (start + 1u < sizeof(encoded)) {
        if (encoded[start] == 0u && (encoded[start + 1u] & 0x80u) == 0u)
            ++start;
        else if (encoded[start] == 0xffu &&
                 (encoded[start + 1u] & 0x80u) != 0u)
            ++start;
        else
            break;
    }
    return asn1_value_create(0u, 0u, 2u, encoded + start,
                             sizeof(encoded) - start, out);
}

asn1_status asn1_value_create_unsigned_integer(
    const void *magnitude, size_t magnitude_size, asn1_value **out) {
    const uint8_t *bytes = (const uint8_t *)magnitude;
    size_t skip, prefix, encoded_size;
    asn1_value *value;
    if (!out || (!magnitude && magnitude_size != 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    *out = NULL;

    skip = asn1_simd_skip_zeros(bytes, magnitude_size);
    bytes += skip;
    magnitude_size -= skip;

    prefix = magnitude_size == 0u || (bytes[0] & 0x80u) != 0u ? 1u : 0u;
    if (magnitude_size > SIZE_MAX - prefix)
        return SALTS_ASN1_LIMIT_EXCEEDED;
    encoded_size = magnitude_size + prefix;

    value = alloc_primitive_value(0u, 2u, encoded_size);
    if (!value) return SALTS_ASN1_OUT_OF_MEMORY;
    if (prefix != 0u) value->content[0] = 0u;
    if (magnitude_size != 0u)
        memcpy(value->content + prefix, bytes, magnitude_size);
    *out = value;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_create_bit_string(
    const void *data, size_t size, uint8_t unused_bits,
    asn1_value **out) {
    const uint8_t *bytes = (const uint8_t *)data;
    asn1_value *value;
    if (!out || unused_bits > 7u || (!data && size != 0u) ||
        (size == 0u && unused_bits != 0u) ||
        (size != 0u && unused_bits != 0u &&
         (bytes[size - 1u] & (uint8_t)((1u << unused_bits) - 1u)) != 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    *out = NULL;
    if (size == SIZE_MAX) return SALTS_ASN1_LIMIT_EXCEEDED;

    value = alloc_primitive_value(0u, 3u, size + 1u);
    if (!value) return SALTS_ASN1_OUT_OF_MEMORY;
    value->content[0] = unused_bits;
    if (size != 0u) memcpy(value->content + 1u, data, size);
    *out = value;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_create_octet_string(
    const void *data, size_t size, asn1_value **out) {
    return asn1_value_create(0u, 0u, 4u, data, size, out);
}

asn1_status asn1_value_create_null(asn1_value **out) {
    return asn1_value_create(0u, 0u, 5u, NULL, 0u, out);
}

static size_t encode_subidentifier(uint64_t value, uint8_t *out) {
    uint8_t reversed[10];
    size_t count = 0u, i;
    do {
        reversed[count++] = (uint8_t)(value & 0x7fu);
        value >>= 7;
    } while (value != 0u);
    for (i = 0u; i < count; ++i) {
        uint8_t octet = reversed[count - 1u - i];
        if (i + 1u < count) octet |= 0x80u;
        out[i] = octet;
    }
    return count;
}

asn1_status asn1_value_create_oid(
    const uint32_t *components, size_t count, asn1_value **out) {
    uint8_t stack_buf[128];
    size_t capacity, used = 0u, i;
    uint64_t first;
    if (!out || !components || count < 2u || components[0] > 2u ||
        (components[0] < 2u && components[1] > 39u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    *out = NULL;
    if (count > SIZE_MAX / 5u) return SALTS_ASN1_LIMIT_EXCEEDED;
    capacity = count * 5u;

    first = (uint64_t)components[0] * 40u + components[1];
    if (capacity <= sizeof(stack_buf)) {
        used += encode_subidentifier(first, stack_buf + used);
        for (i = 2u; i < count; ++i)
            used += encode_subidentifier((uint64_t)components[i], stack_buf + used);
        return asn1_value_create(0u, 0u, 6u, stack_buf, used, out);
    }

    {
        asn1_value *value = alloc_primitive_value(0u, 6u, capacity);
        if (!value) return SALTS_ASN1_OUT_OF_MEMORY;
        used += encode_subidentifier(first, value->content + used);
        for (i = 2u; i < count; ++i)
            used += encode_subidentifier((uint64_t)components[i], value->content + used);
        value->content_size = used;
        *out = value;
        return SALTS_ASN1_OK;
    }
}

asn1_status asn1_value_add_child(asn1_value *parent, asn1_value *child) {
    size_t parent_depth = 0u, next_capacity;
    const asn1_value *cursor;
    asn1_value **children;
    if (!parent || !child || !parent->constructed || parent == child ||
        child->parent)
        return SALTS_ASN1_INVALID_ARGUMENT;

    /* Walk parent chain (at most SALTS_ASN1_MAX_DEPTH hops): detects both
     * ancestor cycles (child is root of parent's tree) and root depth in O(D). */
    for (cursor = parent; cursor->parent != NULL; cursor = cursor->parent) {
        if (cursor->parent == child) return SALTS_ASN1_INVALID_ARGUMENT;
        if (++parent_depth >= SALTS_ASN1_MAX_DEPTH)
            return SALTS_ASN1_LIMIT_EXCEEDED;
    }
    if (parent_depth + 1u + (size_t)child->subtree_height >= SALTS_ASN1_MAX_DEPTH)
        return SALTS_ASN1_LIMIT_EXCEEDED;

    if (parent->child_count == parent->child_capacity) {
        next_capacity = parent->child_capacity ? parent->child_capacity * 2u : 4u;
        if (next_capacity < parent->child_capacity ||
            next_capacity > SIZE_MAX / sizeof(*children))
            return SALTS_ASN1_LIMIT_EXCEEDED;
        children = (asn1_value **)realloc(
            parent->children, next_capacity * sizeof(*children));
        if (!children) return SALTS_ASN1_OUT_OF_MEMORY;
        parent->children = children;
        parent->child_capacity = next_capacity;
    }
    parent->children[parent->child_count++] = child;
    child->parent = parent;

    /* Propagate subtree height increase up to root (<= SALTS_ASN1_MAX_DEPTH hops). */
    {
        uint8_t cand = (uint8_t)(child->subtree_height + 1u);
        asn1_value *anc = parent;
        while (anc && anc->subtree_height < cand) {
            anc->subtree_height = cand;
            cand = (uint8_t)(anc->subtree_height + 1u);
            anc = anc->parent;
        }
    }
    return SALTS_ASN1_OK;
}

void asn1_value_free(asn1_value *value) {
    size_t i;
    if (!value) return;
    for (i = 0u; i < value->child_count; ++i)
        asn1_value_free(value->children[i]);
    free(value->children);
    free(value->content);
    free(value);
}

size_t asn1_value_child_count(const asn1_value *value) {
    return value ? value->child_count : 0u;
}

const asn1_value *asn1_value_child_at(
    const asn1_value *value, size_t index) {
    if (!value || index >= value->child_count) return NULL;
    return value->children[index];
}

asn1_status asn1_value_get_tag(
    const asn1_value *value, uint8_t *tag_class,
    uint8_t *constructed, uint32_t *tag_number) {
    if (!value) return SALTS_ASN1_INVALID_ARGUMENT;
    if (tag_class) *tag_class = value->tag_class;
    if (constructed) *constructed = value->constructed;
    if (tag_number) *tag_number = value->tag_number;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_content(
    const asn1_value *value, const uint8_t **data, size_t *size) {
    if (!value || !data || !size) return SALTS_ASN1_INVALID_ARGUMENT;
    if (value->constructed) return SALTS_ASN1_INVALID_ARGUMENT;
    *data = value->content;
    *size = value->content_size;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_integer_i64(
    const asn1_value *value, int64_t *out) {
    size_t start = 0u, size, i;
    uint64_t magnitude = 0u;
    const uint8_t *data;
    int negative;
    if (!value || !out || value->tag_class != 0u ||
        value->tag_number != 2u || value->constructed)
        return SALTS_ASN1_INVALID_ARGUMENT;
    data = value->content;
    size = value->content_size;
    if (size == 0u) return SALTS_ASN1_MALFORMED;
    negative = (data[0] & 0x80u) != 0u;
    while (start + 1u < size) {
        if (data[start] == 0u && (data[start + 1u] & 0x80u) == 0u)
            ++start;
        else if (data[start] == 0xffu &&
                 (data[start + 1u] & 0x80u) != 0u)
            ++start;
        else
            break;
    }
    data += start;
    size -= start;
    if (size > sizeof(uint64_t)) return SALTS_ASN1_LIMIT_EXCEEDED;
    if (!negative) {
        for (i = 0u; i < size; ++i)
            magnitude = (magnitude << 8) | (uint64_t)data[i];
        if (magnitude > (uint64_t)INT64_MAX)
            return SALTS_ASN1_LIMIT_EXCEEDED;
        *out = (int64_t)magnitude;
        return SALTS_ASN1_OK;
    }
    for (i = 0u; i < size; ++i)
        magnitude = (magnitude << 8) | (uint64_t)(uint8_t)~data[i];
    ++magnitude;
    if (magnitude > (uint64_t)INT64_MAX + 1u)
        return SALTS_ASN1_LIMIT_EXCEEDED;
    if (magnitude == (uint64_t)INT64_MAX + 1u)
        *out = INT64_MIN;
    else
        *out = -(int64_t)magnitude;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_unsigned_integer(
    const asn1_value *value, const uint8_t **magnitude,
    size_t *magnitude_size) {
    const uint8_t *data;
    size_t size, skip;
    if (!value || !magnitude || !magnitude_size || value->tag_class != 0u ||
        value->tag_number != 2u || value->constructed)
        return SALTS_ASN1_INVALID_ARGUMENT;
    data = value->content;
    size = value->content_size;
    if (size == 0u || (data[0] & 0x80u) != 0u)
        return SALTS_ASN1_MALFORMED;

    skip = asn1_simd_skip_zeros(data, size - 1u);
    *magnitude = data + skip;
    *magnitude_size = size - skip;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_bit_string(
    const asn1_value *value, const uint8_t **data, size_t *size,
    uint8_t *unused_bits) {
    uint8_t unused;
    if (!value || !data || !size || !unused_bits || value->tag_class != 0u ||
        value->tag_number != 3u || value->constructed)
        return SALTS_ASN1_INVALID_ARGUMENT;
    if (value->content_size == 0u) return SALTS_ASN1_MALFORMED;
    unused = value->content[0];
    if (unused > 7u || (value->content_size == 1u && unused != 0u) ||
        (value->content_size > 1u && unused != 0u &&
         (value->content[value->content_size - 1u] &
          (uint8_t)((1u << unused) - 1u)) != 0u))
        return SALTS_ASN1_MALFORMED;
    *data = value->content + 1u;
    *size = value->content_size - 1u;
    *unused_bits = unused;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_boolean(
    const asn1_value *value, int *out) {
    if (!value || !out || value->tag_class != 0u ||
        value->tag_number != 1u || value->constructed)
        return SALTS_ASN1_INVALID_ARGUMENT;
    if (value->content_size != 1u) return SALTS_ASN1_MALFORMED;
    *out = value->content[0] != 0u;
    return SALTS_ASN1_OK;
}

asn1_status asn1_decode_oid_bytes(
    const uint8_t *data, size_t size, uint32_t *components,
    size_t capacity, size_t *required_count) {
    size_t pos = 0u, count = 0u;
    int first_subidentifier = 1;
    if ((!data && size != 0u) || !required_count ||
        (!components && capacity != 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    if (size == 0u) return SALTS_ASN1_MALFORMED;

    /* Fast single-pass path when capacity is guaranteed sufficient (<= size + 1 arcs)
     * or via a 64-arc stack scratch buffer so components is untouched on error. */
    if (components && size < 64u && capacity < size + 1u) {
        uint32_t stack_arcs[64];
        asn1_status st = asn1_decode_oid_bytes(data, size, stack_arcs, 64u, &count);
        if (st != SALTS_ASN1_OK) return st;
        *required_count = count;
        if (capacity < count) return SALTS_ASN1_BUFFER_TOO_SMALL;
        memcpy(components, stack_arcs, count * sizeof(uint32_t));
        return SALTS_ASN1_OK;
    }
    if (components && size < SIZE_MAX && capacity < size + 1u) {
        asn1_status st = asn1_decode_oid_bytes(data, size, NULL, 0u, &count);
        if (st != SALTS_ASN1_OK) return st;
        *required_count = count;
        if (capacity < count) return SALTS_ASN1_BUFFER_TOO_SMALL;
    }

    while (pos < size) {
        uint64_t subidentifier = 0u;
        uint8_t octet = data[pos++];
        if ((octet & 0x80u) == 0u) {
            subidentifier = octet;
        } else {
            if (octet == 0x80u) return SALTS_ASN1_MALFORMED;
            subidentifier = (uint64_t)(octet & 0x7fu);
            for (;;) {
                if (pos >= size) return SALTS_ASN1_UNEXPECTED_END;
                octet = data[pos++];
                if (subidentifier > (UINT64_MAX >> 7))
                    return SALTS_ASN1_LIMIT_EXCEEDED;
                subidentifier = (subidentifier << 7) | (uint64_t)(octet & 0x7fu);
                if ((octet & 0x80u) == 0u) break;
            }
        }
        if (first_subidentifier) {
            uint32_t first_arc;
            uint64_t second_arc;
            if (subidentifier < 40u) first_arc = 0u;
            else if (subidentifier < 80u) first_arc = 1u;
            else first_arc = 2u;
            second_arc = subidentifier - (uint64_t)first_arc * 40u;
            if (second_arc > UINT32_MAX)
                return SALTS_ASN1_LIMIT_EXCEEDED;
            if (components) {
                components[count] = first_arc;
                components[count + 1u] = (uint32_t)second_arc;
            }
            count += 2u;
            first_subidentifier = 0;
        } else {
            if (subidentifier > UINT32_MAX)
                return SALTS_ASN1_LIMIT_EXCEEDED;
            if (components) {
                components[count] = (uint32_t)subidentifier;
            }
            ++count;
        }
    }
    *required_count = count;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_get_oid(
    const asn1_value *value, uint32_t *components, size_t capacity,
    size_t *required_count) {
    if (!value || !required_count || value->tag_class != 0u ||
        value->tag_number != 6u || value->constructed ||
        (!components && capacity != 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    return asn1_decode_oid_bytes(value->content, value->content_size,
                                 components, capacity, required_count);
}

static asn1_status measure_value(
    const asn1_value *value, asn1_mode mode,
    uint8_t use_indefinite, size_t depth,
    size_t *encoded_size, bool *has_der_multi_set) {
    size_t content = 0u, total, i, tag_size, length_size, eoc_size;
    uint8_t indefinite;
    asn1_status status;
    if (!value || !encoded_size || !has_der_multi_set ||
        value->tag_class > 3u || value->constructed > 1u ||
        (value->tag_class == 0u && value->tag_number == 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;
    if (depth >= SALTS_ASN1_MAX_DEPTH)
        return SALTS_ASN1_LIMIT_EXCEEDED;
    if (mode != SALTS_ASN1_BER && mode != SALTS_ASN1_DER)
        return SALTS_ASN1_INVALID_ARGUMENT;
    if (use_indefinite && mode == SALTS_ASN1_DER)
        return SALTS_ASN1_INVALID_LENGTH;

    status = asn1_validate_primitive_tag_and_content(
        value->tag_class, value->constructed, value->tag_number,
        value->content, value->content_size, mode);
    if (status != SALTS_ASN1_OK) return status;

    if (!value->constructed) {
        tag_size = encoded_tag_size(value->tag_number);
        length_size = encoded_length_size(value->content_size, 0u);
        if (tag_size > SIZE_MAX - length_size ||
            value->content_size > SIZE_MAX - tag_size - length_size)
            return SALTS_ASN1_LIMIT_EXCEEDED;
        *encoded_size = tag_size + length_size + value->content_size;
        return SALTS_ASN1_OK;
    }
    if (value->content_size != 0u || value->content != NULL)
        return SALTS_ASN1_MALFORMED;

    if (mode == SALTS_ASN1_DER && value->tag_class == 0u &&
        value->tag_number == 17u && value->child_count > 1u) {
        *has_der_multi_set = true;
    }

    for (i = 0u; i < value->child_count; ++i) {
        const asn1_value *child = value->children[i];
        size_t child_encoded = 0u;
        if (!child) return SALTS_ASN1_INVALID_ARGUMENT;
        if (mode == SALTS_ASN1_BER && value->tag_class == 0u &&
            universal_tag_is_constructible_string(value->tag_number) &&
            (child->tag_class != 0u || child->tag_number != value->tag_number))
            return SALTS_ASN1_MALFORMED;
        status = measure_value(child, mode, use_indefinite,
                               depth + 1u, &child_encoded, has_der_multi_set);
        if (status != SALTS_ASN1_OK) return status;
        if (child_encoded > SIZE_MAX - content)
            return SALTS_ASN1_LIMIT_EXCEEDED;
        content += child_encoded;
    }

    indefinite = use_indefinite ? 1u : 0u;
    tag_size = encoded_tag_size(value->tag_number);
    length_size = encoded_length_size(content, indefinite);
    eoc_size = indefinite ? 2u : 0u;
    if (tag_size > SIZE_MAX - length_size ||
        content > SIZE_MAX - tag_size - length_size ||
        eoc_size > SIZE_MAX - tag_size - length_size - content)
        return SALTS_ASN1_LIMIT_EXCEEDED;
    total = tag_size + length_size + content + eoc_size;
    *encoded_size = total;
    return SALTS_ASN1_OK;
}

/* Single-pass O(N) backwards encoder (writes from buf + *cursor down to 0,
 * eliminating per-level re-measurement while checking DER SET order in-place). */
static asn1_status encode_value_backwards(
    const asn1_value *value, asn1_mode mode,
    uint8_t use_indefinite, uint8_t *buf, size_t *cursor) {
    size_t tag_size, length_size;
    if (!value->constructed) {
        *cursor -= value->content_size;
        if (value->content_size != 0u)
            memcpy(buf + *cursor, value->content, value->content_size);
        length_size = encoded_length_size(value->content_size, 0u);
        *cursor -= length_size;
        write_length(buf + *cursor, value->content_size, 0u);
        tag_size = encoded_tag_size(value->tag_number);
        *cursor -= tag_size;
        write_tag(buf + *cursor, value->tag_class, 0u, value->tag_number);
        return SALTS_ASN1_OK;
    }

    {
        const uint8_t indef = use_indefinite ? 1u : 0u;
        size_t content_end, content_size, i;
        const uint8_t *next_ptr = NULL;
        size_t next_len = 0u;

        if (indef) {
            *cursor -= 2u;
            buf[*cursor] = 0u;
            buf[*cursor + 1u] = 0u;
        }
        content_end = *cursor;

        for (i = value->child_count; i-- > 0u; ) {
            const size_t child_end = *cursor;
            const uint8_t *child_ptr;
            size_t child_len;
            asn1_status st = encode_value_backwards(
                value->children[i], mode, use_indefinite, buf, cursor);
            if (st != SALTS_ASN1_OK) return st;
            child_ptr = buf + *cursor;
            child_len = child_end - *cursor;
            if (mode == SALTS_ASN1_DER && value->tag_class == 0u &&
                value->tag_number == 17u && next_ptr != NULL &&
                bytes_compare(child_ptr, child_len, next_ptr, next_len) > 0) {
                return SALTS_ASN1_MALFORMED;
            }
            next_ptr = child_ptr;
            next_len = child_len;
        }

        content_size = content_end - *cursor;
        length_size = encoded_length_size(content_size, indef);
        *cursor -= length_size;
        write_length(buf + *cursor, content_size, indef);
        tag_size = encoded_tag_size(value->tag_number);
        *cursor -= tag_size;
        write_tag(buf + *cursor, value->tag_class, 1u, value->tag_number);
    }
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_encode(
    const asn1_value *value, asn1_mode mode,
    uint8_t use_indefinite, void *output, size_t output_capacity,
    size_t *written) {
    size_t required = 0u, cursor;
    bool has_der_multi_set = false;
    asn1_status status;
    if (!value || !written || use_indefinite > 1u ||
        (!output && output_capacity != 0u))
        return SALTS_ASN1_INVALID_ARGUMENT;

    status = measure_value(value, mode, use_indefinite, 0u,
                           &required, &has_der_multi_set);
    if (status != SALTS_ASN1_OK) return status;

    /* Fast zero-allocation path when no multi-element DER SET ordering check is needed. */
    if (!has_der_multi_set) {
        *written = required;
        if (!output) return SALTS_ASN1_OK;
        if (output_capacity < required) return SALTS_ASN1_BUFFER_TOO_SMALL;
        cursor = required;
        status = encode_value_backwards(value, mode, use_indefinite,
                                        (uint8_t *)output, &cursor);
        return (status == SALTS_ASN1_OK && cursor == 0u)
                   ? SALTS_ASN1_OK
                   : SALTS_ASN1_MALFORMED;
    }

    {
        uint8_t *temporary = (uint8_t *)malloc(required);
        if (!temporary) return SALTS_ASN1_OUT_OF_MEMORY;
        cursor = required;
        status = encode_value_backwards(value, mode, use_indefinite,
                                        temporary, &cursor);
        if (status == SALTS_ASN1_OK && cursor != 0u)
            status = SALTS_ASN1_MALFORMED;
        if (status != SALTS_ASN1_OK) {
            free(temporary);
            return status;
        }
        *written = required;
        if (!output) {
            free(temporary);
            return SALTS_ASN1_OK;
        }
        if (output_capacity < required) {
            free(temporary);
            return SALTS_ASN1_BUFFER_TOO_SMALL;
        }
        memcpy(output, temporary, required);
        free(temporary);
        return SALTS_ASN1_OK;
    }
}

/* Single-pass O(N) tree builder over an already-validated BER/DER slice. */
static asn1_status decode_validated_tlv(
    const asn1_raw_tlv *raw, asn1_mode mode, asn1_value **out) {
    asn1_value *value;
    if (!raw->constructed) {
        return asn1_value_create(raw->tag_class, 0u, raw->tag_number,
                                 raw->content, raw->content_size, out);
    }

    value = (asn1_value *)calloc(1u, sizeof(*value));
    if (!value) return SALTS_ASN1_OUT_OF_MEMORY;
    value->tag_class = raw->tag_class;
    value->constructed = 1u;
    value->tag_number = raw->tag_number;

    if (raw->content_size != 0u) {
        size_t pos = 0u, count = 0u, idx = 0u;
        uint8_t max_h = 0u;

        /* Count direct children in O(child_count) header jumps for exact allocation. */
        while (pos < raw->content_size) {
            asn1_raw_tlv child_raw;
            asn1_status st = asn1_next_validated_tlv(
                raw->content + pos, raw->content_size - pos, mode, &child_raw);
            if (st != SALTS_ASN1_OK) {
                asn1_value_free(value);
                return st;
            }
            pos += child_raw.encoded_size;
            ++count;
        }

        if (count != 0u) {
            value->children = (asn1_value **)calloc(count, sizeof(*value->children));
            if (!value->children) {
                asn1_value_free(value);
                return SALTS_ASN1_OUT_OF_MEMORY;
            }
            value->child_capacity = count;

            pos = 0u;
            while (pos < raw->content_size) {
                asn1_raw_tlv child_raw;
                asn1_value *child = NULL;
                asn1_status st = asn1_next_validated_tlv(
                    raw->content + pos, raw->content_size - pos, mode, &child_raw);
                if (st == SALTS_ASN1_OK)
                    st = decode_validated_tlv(&child_raw, mode, &child);
                if (st != SALTS_ASN1_OK) {
                    value->child_count = idx;
                    asn1_value_free(value);
                    return st;
                }
                child->parent = value;
                value->children[idx++] = child;
                if ((uint8_t)(child->subtree_height + 1u) > max_h)
                    max_h = (uint8_t)(child->subtree_height + 1u);
                pos += child_raw.encoded_size;
            }
            value->child_count = idx;
            value->subtree_height = max_h;
        }
    }

    *out = value;
    return SALTS_ASN1_OK;
}

asn1_status asn1_value_decode(
    const void *data, size_t size, asn1_mode mode,
    asn1_value **out) {
    asn1_raw_tlv root_raw;
    asn1_status status;
    if (!out) return SALTS_ASN1_INVALID_ARGUMENT;
    *out = NULL;
    status = asn1_validate(data, size, mode);
    if (status != SALTS_ASN1_OK) return status;
    status = asn1_next_validated_tlv((const uint8_t *)data, size, mode, &root_raw);
    if (status != SALTS_ASN1_OK) return status;
    return decode_validated_tlv(&root_raw, mode, out);
}
