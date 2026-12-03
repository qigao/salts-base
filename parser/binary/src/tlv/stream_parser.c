#include <tlv_parser/frame_parser.h>
#include <tlv_parser/stream_parser.h>
#include <core/bytes.h>
#include <stdlib.h>
#include <string.h>

enum { TLV_STREAM_DEFAULT_MAX_BYTES = 65536U };

struct tlv_stream_s {
    bytes_t          buf;
    size_t           expected;
    size_t           pending_consume;
    tlv_error_info_t last_error;
};

static void tlv_stream_retire_previous(tlv_stream_t *sp) {
    if (sp->pending_consume > 0) {
        (void)bytes_consume(&sp->buf, sp->pending_consume);
        sp->pending_consume = 0;
    }
}

tlv_stream_t *tlv_stream_create(size_t max_buffer_size) {
    if (max_buffer_size == 0)
        max_buffer_size = TLV_STREAM_DEFAULT_MAX_BYTES;
    if (max_buffer_size < TLV_FRAME_MIN_SIZE)
        return NULL;

    tlv_stream_t *sp = (tlv_stream_t *)calloc(1, sizeof(*sp));
    if (!sp)
        return NULL;

    if (bytes_init(&sp->buf, max_buffer_size) != SALTS_OK) {
        free(sp);
        return NULL;
    }
    return sp;
}

TlvError tlv_stream_feed(tlv_stream_t *sp, const uint8_t *data, size_t len,
                         tlv_frame_t *out) {
    if (!sp || !out)
        return TLV_ERR_INVALID_INPUT;
    if (!data && len > 0) {
        tlv_error_set(&sp->last_error, TLV_ERR_INVALID_INPUT, 0, 0,
                      "Non-zero feed length with NULL data");
        return TLV_ERR_INVALID_INPUT;
    }

    tlv_stream_retire_previous(sp);

    if (len > 0) {
        int rc = bytes_append(&sp->buf, data, len);
        if (rc != SALTS_OK) {
            tlv_error_set(&sp->last_error, TLV_ERR_BUFFER_OVERFLOW,
                          bytes_size(&sp->buf), 0, "Stream buffer overflow");
            return TLV_ERR_BUFFER_OVERFLOW;
        }
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&sp->buf, &view);
    if (view.size == 0)
        return TLV_ERR_NEED_MORE;

    if (sp->expected == 0) {
        uint32_t payload_size = 0;
        TlvError peek = tlv_frame_peek_size(view.data, view.size, &payload_size);
        if (peek == TLV_ERR_NEED_MORE)
            return TLV_ERR_NEED_MORE;
        if (peek != TLV_OK) {
            tlv_error_set(&sp->last_error, peek, 0, 0, NULL);
            return peek;
        }

        size_t total = TLV_FRAME_MIN_SIZE + (size_t)payload_size;
        if (total > sp->buf.max_bytes) {
            tlv_error_set(&sp->last_error, TLV_ERR_BUFFER_OVERFLOW, 0, 0,
                          "Frame exceeds stream buffer quota");
            return TLV_ERR_BUFFER_OVERFLOW;
        }
        sp->expected = total;
    }

    if (view.size < sp->expected)
        return TLV_ERR_NEED_MORE;

    TlvError rc = tlv_frame_parse(view.data, sp->expected, out, TLV_PARSE_FLAG_NONE);
    if (rc != TLV_OK) {
        uint32_t msg_id = 0;
        memcpy(&msg_id, view.data + TLV_OFF_MSG_ID, 4);
        tlv_error_set(&sp->last_error, rc, 0, msg_id, NULL);
        return rc;
    }

    sp->pending_consume = sp->expected;
    sp->expected = 0;
    return TLV_OK;
}

size_t tlv_stream_remaining(const tlv_stream_t *sp, const uint8_t **out_remaining) {
    if (!sp) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    bytes_view_t view = {NULL, 0};
    (void)bytes_view(&sp->buf, &view);
    if (view.size <= sp->pending_consume) {
        if (out_remaining) *out_remaining = NULL;
        return 0;
    }

    if (out_remaining)
        *out_remaining = view.data + sp->pending_consume;
    return view.size - sp->pending_consume;
}

const tlv_error_info_t *tlv_stream_get_error(const tlv_stream_t *sp) {
    return sp ? &sp->last_error : NULL;
}

void tlv_stream_reset(tlv_stream_t *sp) {
    if (!sp)
        return;
    bytes_reset(&sp->buf);
    sp->expected = 0;
    sp->pending_consume = 0;
    memset(&sp->last_error, 0, sizeof(sp->last_error));
}

void tlv_stream_destroy(tlv_stream_t *sp) {
    if (!sp)
        return;
    bytes_destroy(&sp->buf);
    free(sp);
}
