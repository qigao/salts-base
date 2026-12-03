/**
 * @file csv_parser.c
 * @brief CSV Parser Implementation (RFC 4180)
 */

#include <csv_parser.h>
#include "csv_types.h"
#include "csv_lexer.h"
#include "csv_lexer_simde.h"
#include "csv_grammar_gen.h"
#include <core/fmt.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
static __declspec(thread) char g_error_msg[256] = {0};
#else
static __thread char g_error_msg[256] = {0};
#endif

static const char CSV_EMPTY_STR[] = "";

/* ============================================================================
 * 16-KiB LFH Bump-Slab Arena Memory Management
 * ============================================================================ */

#define CSV_ARENA_MAX_SLAB_PAYLOAD (CSV_ARENA_MAX_SLAB_ALLOC - sizeof(csv_slab_t))

static csv_slab_t *csv_slab_alloc_new(size_t payload_bytes) {
    if (payload_bytes > SIZE_MAX - sizeof(csv_slab_t)) return NULL;
    csv_slab_t *slab = (csv_slab_t *)malloc(sizeof(csv_slab_t) + payload_bytes);
    if (!slab) return NULL;
    slab->next = NULL;
    slab->used = 0;
    slab->cap = payload_bytes;
    return slab;
}

csv_arena_t *csv_arena_create(void) {
    return csv_arena_create_sized(CSV_ARENA_MIN_SLAB);
}

csv_arena_t *csv_arena_create_sized(size_t hint_size) {
    const size_t max_first = CSV_ARENA_MAX_SLAB_ALLOC - sizeof(csv_arena_t);
    if (hint_size < CSV_ARENA_MIN_SLAB) hint_size = CSV_ARENA_MIN_SLAB;
    if (hint_size > max_first) hint_size = max_first;

    csv_arena_t *arena = (csv_arena_t *)malloc(sizeof(csv_arena_t) + hint_size);
    if (!arena) return NULL;

    arena->first_slab.next = NULL;
    arena->first_slab.used = 0;
    arena->first_slab.cap = hint_size;
    arena->current = &arena->first_slab;
    arena->slab_size = hint_size;
    return arena;
}

static inline void *csv_arena_alloc_raw(csv_arena_t *arena, size_t size, size_t align) {
    if (!arena || !arena->current) return NULL;
    if (size == 0) size = 1;

    csv_slab_t *cur = arena->current;
    size_t mask = align - 1U;
    size_t aligned_used = (cur->used + mask) & ~mask;
    if (aligned_used >= cur->used && size <= cur->cap - aligned_used) {
        void *ptr = (char *)cur->data + aligned_used;
        cur->used = aligned_used + size;
        return ptr;
    }

    size_t next_cap = arena->slab_size < CSV_ARENA_MAX_SLAB_PAYLOAD
                          ? (arena->slab_size * 2U <= CSV_ARENA_MAX_SLAB_PAYLOAD
                                 ? arena->slab_size * 2U
                                 : CSV_ARENA_MAX_SLAB_PAYLOAD)
                          : CSV_ARENA_MAX_SLAB_PAYLOAD;
    arena->slab_size = next_cap;

    if (size > next_cap) {
        /* Oversized single allocation gets a dedicated slab chained right after
         * first_slab so the active LFH slab retains its remaining space. */
        csv_slab_t *big = csv_slab_alloc_new(size);
        if (!big) return NULL;
        big->used = size;
        big->next = arena->first_slab.next;
        arena->first_slab.next = big;
        return (void *)big->data;
    }

    csv_slab_t *slab = csv_slab_alloc_new(next_cap);
    if (!slab) return NULL;
    slab->used = size;
    cur->next = slab;
    arena->current = slab;
    return (void *)slab->data;
}

void *csv_arena_alloc(csv_arena_t *arena, size_t size) {
    return csv_arena_alloc_raw(arena, size, sizeof(void *));
}

char *csv_arena_strdup(csv_arena_t *arena, const char *str, size_t len) {
    if (len == 0) return (char *)CSV_EMPTY_STR;
    if (len == SIZE_MAX) return NULL;
    char *dst = (char *)csv_arena_alloc_raw(arena, len + 1U, 1U);
    if (!dst) return NULL;
    memcpy(dst, str, len);
    dst[len] = '\0';
    return dst;
}

void csv_arena_free(csv_arena_t *arena) {
    if (!arena) return;
    csv_slab_t *slab = arena->first_slab.next;
    while (slab) {
        csv_slab_t *next = slab->next;
        free(slab);
        slab = next;
    }
    free(arena);
}

char *csv_unescape_arena(csv_arena_t *arena, const char *src, size_t len, size_t *out_len) {
    if (len == 0) {
        if (out_len) *out_len = 0;
        return (char *)CSV_EMPTY_STR;
    }
    if (len == SIZE_MAX) return NULL;

    csv_slab_t *before_slab = arena ? arena->current : NULL;
    char *dst = (char *)csv_arena_alloc_raw(arena, len + 1U, 1U);
    if (!dst) return NULL;

    size_t j = 0;
    const char *p = src;
    const char *end = src + len;
    while (p < end) {
        const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
        if (!q) {
            size_t rem = (size_t)(end - p);
            memcpy(dst + j, p, rem);
            j += rem;
            break;
        }
        size_t chunk = (size_t)(q - p) + 1U;
        memcpy(dst + j, p, chunk);
        j += chunk;
        p = q + 1;
        if (p < end && *p == '"') {
            ++p; /* skip second quote of "" escape */
        }
    }
    dst[j] = '\0';

    /* Reclaim slack bytes if dst came from the active bump slab. */
    if (before_slab && arena->current == before_slab &&
        (char *)before_slab->data + before_slab->used == dst + len + 1U) {
        before_slab->used -= (len - j);
    }

    if (out_len) *out_len = j;
    return dst;
}

/* ============================================================================
 * Internal Document & Row Builder Helpers
 * ============================================================================ */

static inline const csv_row_t *csv_doc_row_at(const csv_doc_t *doc, size_t row_idx) {
    return &doc->pages[row_idx >> CSV_ROW_PAGE_SHIFT][row_idx & CSV_ROW_PAGE_MASK];
}

csv_doc_t *csv_doc_new_arena(csv_arena_t *arena) {
    csv_doc_t *doc = (csv_doc_t *)csv_arena_alloc_raw(arena, sizeof(csv_doc_t), sizeof(void *));
    if (!doc) return NULL;
    memset(doc, 0, sizeof(csv_doc_t));
    doc->arena = arena;
    doc->pages = doc->inline_pages;
    doc->page_cap = sizeof(doc->inline_pages) / sizeof(doc->inline_pages[0]);
    return doc;
}

static inline int csv_doc_append_row_value(csv_doc_t *doc, csv_row_t row) {
    if (row.field_count > doc->column_count) {
        doc->column_count = row.field_count;
    }

    if (doc->want_header && !doc->has_header) {
        doc->header = row;
        doc->has_header = 1;
        return 0;
    }

    size_t idx = doc->row_count;
    if (idx == SIZE_MAX) return -1;

    if (idx < CSV_ROW_PAGE_SIZE) {
        if (idx >= doc->page0_cap) {
            size_t next_cap = doc->page0_cap == 0 ? 16U
                              : (doc->page0_cap * 4U <= CSV_ROW_PAGE_SIZE
                                     ? doc->page0_cap * 4U
                                     : CSV_ROW_PAGE_SIZE);
            csv_row_t *page0 = (csv_row_t *)csv_arena_alloc_raw(
                doc->arena, next_cap * sizeof(csv_row_t), sizeof(void *));
            if (!page0) return -1;
            if (idx > 0) memcpy(page0, doc->pages[0], idx * sizeof(csv_row_t));
            doc->pages[0] = page0;
            doc->page0_cap = next_cap;
        }
        doc->pages[0][idx] = row;
        doc->row_count = idx + 1U;
        return 0;
    }

    size_t page_idx = idx >> CSV_ROW_PAGE_SHIFT;
    size_t slot = idx & CSV_ROW_PAGE_MASK;
    if (slot == 0) {
        if (page_idx >= doc->page_cap) {
            if (doc->page_cap > SIZE_MAX / (2U * sizeof(csv_row_t *))) return -1;
            size_t new_cap = doc->page_cap * 2U;
            csv_row_t **new_pages;
            if (doc->pages == doc->inline_pages) {
                new_pages = (csv_row_t **)malloc(new_cap * sizeof(csv_row_t *));
                if (!new_pages) return -1;
                memcpy(new_pages, doc->inline_pages, doc->page_cap * sizeof(csv_row_t *));
            } else {
                new_pages = (csv_row_t **)realloc(doc->pages, new_cap * sizeof(csv_row_t *));
                if (!new_pages) return -1;
            }
            doc->pages = new_pages;
            doc->page_cap = new_cap;
        }
        csv_row_t *page = (csv_row_t *)csv_arena_alloc_raw(
            doc->arena, CSV_ROW_PAGE_SIZE * sizeof(csv_row_t), sizeof(void *));
        if (!page) return -1;
        doc->pages[page_idx] = page;
    }
    doc->pages[page_idx][slot] = row;
    doc->row_count = idx + 1U;
    return 0;
}

void csv_row_builder_init(csv_row_builder_t *rb) {
    rb->heap_fields = NULL;
    rb->field_count = 0;
    rb->field_cap = sizeof(rb->inline_fields) / sizeof(rb->inline_fields[0]);
}

void csv_row_builder_destroy(csv_row_builder_t *rb) {
    free(rb->heap_fields);
    rb->heap_fields = NULL;
    rb->field_count = 0;
    rb->field_cap = 0;
}

int csv_row_builder_push(csv_arena_t *arena, csv_row_builder_t *rb,
                         const char *value, size_t len, int needs_unescape) {
    vstr *target = rb->heap_fields ? rb->heap_fields : rb->inline_fields;
    if (rb->field_count == rb->field_cap) {
        if (rb->field_cap > SIZE_MAX / (2U * sizeof(vstr))) return -1;
        size_t new_cap = rb->field_cap * 2U;
        vstr *grown;
        if (rb->heap_fields) {
            grown = (vstr *)realloc(rb->heap_fields, new_cap * sizeof(vstr));
            if (!grown) return -1;
        } else {
            grown = (vstr *)malloc(new_cap * sizeof(vstr));
            if (!grown) return -1;
            memcpy(grown, rb->inline_fields, rb->field_count * sizeof(vstr));
        }
        rb->heap_fields = grown;
        rb->field_cap = new_cap;
        target = grown;
    }

    vstr cell;
    if (len == 0) {
        cell.data = CSV_EMPTY_STR;
        cell.len = 0;
    } else if (needs_unescape) {
        size_t unesc_len = 0;
        char *unesc = csv_unescape_arena(arena, value, len, &unesc_len);
        if (!unesc) return -1;
        cell.data = unesc;
        cell.len = unesc_len;
    } else {
        char *copy = csv_arena_strdup(arena, value, len);
        if (!copy) return -1;
        cell.data = copy;
        cell.len = len;
    }

    target[rb->field_count++] = cell;
    return 0;
}

int csv_doc_commit_row(csv_doc_t *doc, csv_row_builder_t *rb) {
    if (!doc || !rb) return -1;

    csv_row_t row;
    size_t n = rb->field_count;
    if (n == 0) {
        row.fields = NULL;
        row.field_count = 0;
    } else {
        if (n > SIZE_MAX / sizeof(vstr)) return -1;
        vstr *cells = (vstr *)csv_arena_alloc_raw(doc->arena, n * sizeof(vstr), sizeof(void *));
        if (!cells) return -1;
        const vstr *src = rb->heap_fields ? rb->heap_fields : rb->inline_fields;
        memcpy(cells, src, n * sizeof(vstr));
        row.fields = cells;
        row.field_count = n;
    }
    rb->field_count = 0;
    return csv_doc_append_row_value(doc, row);
}

/* ============================================================================
 * Cursor API - Zero-copy O(1) access over flat row cells
 * ============================================================================ */

struct csv_cursor_s {
    const csv_doc_t *doc;
    size_t           next_row;
    size_t           current_row;
    int              error;
};

csv_cursor_t *csv_cursor_new(const csv_doc_t *doc, size_t first_row) {
    if (!doc || first_row > doc->row_count) return NULL;
    csv_cursor_t *cursor = (csv_cursor_t *)malloc(sizeof(*cursor));
    if (!cursor) return NULL;
    cursor->doc = doc;
    cursor->next_row = first_row;
    cursor->current_row = (size_t)-1;
    cursor->error = 0;
    return cursor;
}

void csv_cursor_free(csv_cursor_t *cursor) {
    free(cursor);
}

int csv_cursor_rewind(csv_cursor_t *cursor, size_t first_row) {
    if (!cursor || !cursor->doc || first_row > cursor->doc->row_count) return -1;
    cursor->next_row = first_row;
    cursor->current_row = (size_t)-1;
    cursor->error = 0;
    return 0;
}

int csv_cursor_next(csv_cursor_t *cursor) {
    if (!cursor || cursor->error) return -1;
    if (cursor->next_row >= cursor->doc->row_count) {
        cursor->current_row = (size_t)-1;
        return 0;
    }
    cursor->current_row = cursor->next_row++;
    return 1;
}

int csv_cursor_error(const csv_cursor_t *cursor) {
    return cursor ? cursor->error : 1;
}

size_t csv_cursor_row_index(const csv_cursor_t *cursor) {
    return cursor ? cursor->current_row : (size_t)-1;
}

const vstr *csv_cursor_fields(const csv_cursor_t *cursor, size_t *field_count) {
    if (!cursor || cursor->error || cursor->current_row >= cursor->doc->row_count) {
        if (field_count) *field_count = 0;
        return NULL;
    }
    const csv_row_t *row = csv_doc_row_at(cursor->doc, cursor->current_row);
    if (field_count) *field_count = row->field_count;
    return row->fields;
}

vstr csv_cursor_field_v(const csv_cursor_t *cursor, size_t col) {
    if (!cursor || cursor->error || cursor->current_row >= cursor->doc->row_count) {
        return vstr_from_buf(NULL, 0);
    }
    const csv_row_t *row = csv_doc_row_at(cursor->doc, cursor->current_row);
    return col < row->field_count ? row->fields[col] : vstr_from_buf(NULL, 0);
}

/* ============================================================================
 * Parser Core
 * ============================================================================ */

static csv_options_t csv_normalize_opts(const csv_options_t *opts) {
    csv_options_t normalized = CSV_OPTIONS_DEFAULT;
    if (!opts) return normalized;
    normalized = *opts;
    if (normalized.delimiter == '\0') normalized.delimiter = ',';
    if (normalized.quote == '\0') normalized.quote = '"';
    return normalized;
}

static int csv_opts_use_fast_lexer(const csv_options_t *opts) {
    csv_options_t normalized = csv_normalize_opts(opts);
    return normalized.delimiter == ',' && normalized.quote == '"' && normalized.skip_empty_rows;
}

typedef int (*csv_scan_field_cb)(void *ctx, size_t row, size_t col, const char *value,
                                 size_t len);
typedef int (*csv_scan_row_end_cb)(void *ctx, size_t row, size_t field_count);

static int csv_buf_reserve_extra(char **buf, size_t len, size_t *cap, size_t extra) {
    if (extra > SIZE_MAX - len - 1U) return 0;
    size_t required = len + extra + 1U;
    if (required <= *cap) return 1;
    size_t new_cap = *cap ? (*cap <= SIZE_MAX / 2U ? *cap * 2U : SIZE_MAX) : 256U;
    if (new_cap < required) new_cap = required;
    char *new_buf = (char *)realloc(*buf, new_cap);
    if (!new_buf) return 0;
    *buf = new_buf;
    *cap = new_cap;
    return 1;
}

static inline int csv_buf_append(char **buf, size_t *len, size_t *cap, char ch) {
    if (*len + 1U >= *cap && !csv_buf_reserve_extra(buf, *len, cap, 1U)) return 0;
    (*buf)[(*len)++] = ch;
    return 1;
}

static inline int csv_buf_append_span(char **buf, size_t *len, size_t *cap,
                                      const char *src, size_t n) {
    if (n == 0) return 1;
    if (*len + n >= *cap && !csv_buf_reserve_extra(buf, *len, cap, n)) return 0;
    memcpy(*buf + *len, src, n);
    *len += n;
    return 1;
}

static int csv_scan_emit_field(csv_scan_field_cb field_cb, void *ctx, size_t row, size_t col,
                               char *buf, size_t len) {
    const char *value = len > 0 ? buf : CSV_EMPTY_STR;
    if (buf) buf[len] = '\0';
    return !field_cb || field_cb(ctx, row, col, value, len) == 0;
}

static int csv_scan_opts(const char *content, size_t len, const csv_options_t *opts,
                         csv_scan_field_cb field_cb, csv_scan_row_end_cb row_end_cb, void *ctx,
                         char *error, size_t error_cap) {
    csv_options_t o = csv_normalize_opts(opts);
    char *field = NULL;
    size_t field_len = 0;
    size_t field_cap = 0;
    size_t row = 0;
    size_t col = 0;
    size_t i = 0;
    int in_quote = 0;
    int field_started = 0;
    int row_started = 0;

    if (!content) return -1;
    while (i < len) {
        if (in_quote) {
            const char *q = (const char *)memchr(content + i, (unsigned char)o.quote, len - i);
            if (!q) {
                if (!csv_buf_append_span(&field, &field_len, &field_cap, content + i, len - i))
                    goto oom;
                i = len;
                field_started = 1;
                row_started = 1;
                break;
            }
            size_t span = (size_t)(q - (content + i));
            if (span > 0 && !csv_buf_append_span(&field, &field_len, &field_cap, content + i, span))
                goto oom;
            i += span + 1U;
            if (i < len && content[i] == o.quote) {
                if (!csv_buf_append(&field, &field_len, &field_cap, o.quote)) goto oom;
                i++;
            } else {
                in_quote = 0;
            }
            field_started = 1;
            row_started = 1;
            continue;
        }

        char ch = content[i++];
        if (!field_started && ch == o.quote) {
            in_quote = 1;
            field_started = 1;
            row_started = 1;
            continue;
        }

        if (ch == o.delimiter) {
            if (!csv_scan_emit_field(field_cb, ctx, row, col, field, field_len)) goto fail;
            col++;
            field_len = 0;
            field_started = 0;
            row_started = 1;
            continue;
        }

        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i < len && content[i] == '\n') i++;
            if (row_started || field_started || !o.skip_empty_rows) {
                if (row_started || field_started) {
                    if (!csv_scan_emit_field(field_cb, ctx, row, col, field, field_len)) goto fail;
                    col++;
                }
                if (row_end_cb && row_end_cb(ctx, row, col) != 0) goto fail;
                row++;
            }
            col = 0;
            field_len = 0;
            field_started = 0;
            row_started = 0;
            continue;
        }

        size_t span_start = i - 1U;
        while (i < len) {
            char c = content[i];
            if (c == o.delimiter || c == '\r' || c == '\n') break;
            ++i;
        }
        if (!csv_buf_append_span(&field, &field_len, &field_cap,
                                 content + span_start, i - span_start))
            goto oom;
        field_started = 1;
        row_started = 1;
    }

    if (in_quote) {
        if (error && error_cap > 0) {
            fmt_text(error, error_cap, "Unterminated quoted field");
        }
        free(field);
        return -1;
    }

    if (row_started || field_started) {
        if (!csv_scan_emit_field(field_cb, ctx, row, col, field, field_len)) goto fail;
        col++;
        if (row_end_cb && row_end_cb(ctx, row, col) != 0) goto fail;
    }

    free(field);
    return 0;

oom:
    if (error && error_cap > 0) fmt_text(error, error_cap, "Out of memory parsing CSV");
fail:
    free(field);
    return -1;
}

typedef struct {
    csv_doc_t         *doc;
    csv_arena_t       *arena;
    csv_row_builder_t *rb;
} csv_dom_scan_ctx_t;

static int csv_dom_scan_field(void *ctx, size_t row, size_t col, const char *value, size_t len) {
    csv_dom_scan_ctx_t *scan = (csv_dom_scan_ctx_t *)ctx;
    (void)row;
    (void)col;
    return csv_row_builder_push(scan->arena, scan->rb, value, len, 0);
}

static int csv_dom_scan_row_end(void *ctx, size_t row, size_t field_count) {
    csv_dom_scan_ctx_t *scan = (csv_dom_scan_ctx_t *)ctx;
    (void)row;
    (void)field_count;
    return csv_doc_commit_row(scan->doc, scan->rb);
}

csv_doc_t *csv_parse(const char *content, size_t len) {
    return csv_parse_opts(content, len, NULL);
}

/* Scan [cur, lim) for a clean unquoted row ending at LF, CRLF, or EOF.
 * Returns 1 when no '"', '\0', or bare '\r' appeared in the line. */
static inline int csv_try_find_unquoted_line_simde(const char *cur, const char *lim,
                                                   const char **out_line_end,
                                                   const char **out_next_cur,
                                                   int *io_line, int *io_col) {
    const char *p = cur;
    const simde__m128i nul = simde_mm_setzero_si128();
    const simde__m128i quote = simde_mm_set1_epi8('"');
    const simde__m128i cr = simde_mm_set1_epi8('\r');
    const simde__m128i nl = simde_mm_set1_epi8('\n');

    while ((size_t)(lim - p) >= sizeof(simde__m128i)) {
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
        goto check_term;
    }

    while (p < lim) {
        char c = *p;
        if (c == '\n' || c == '\r' || c == '"' || c == '\0') goto check_term;
        ++p;
    }

    *out_line_end = lim;
    *out_next_cur = lim;
    *io_col += (int)(lim - cur);
    return 1;

check_term:
    if (*p == '\n') {
        *out_line_end = p;
        *out_next_cur = p + 1;
        *io_line += 1;
        *io_col = 1;
        return 1;
    }
    if (*p == '\r' && p + 1 < lim && p[1] == '\n') {
        *out_line_end = p;
        *out_next_cur = p + 2;
        *io_line += 1;
        *io_col = 1;
        return 1;
    }
    return 0;
}

static inline int csv_commit_unquoted_line(csv_doc_t *doc, csv_row_builder_t *rb,
                                           const char *line_start, size_t line_len) {
    csv_arena_t *arena = doc->arena;
    char *row_str = (char *)csv_arena_alloc_raw(arena, line_len + 1U, 1U);
    if (!row_str) return -1;
    memcpy(row_str, line_start, line_len);
    row_str[line_len] = '\0';

    /* Fast rectangular path: once column_count is known (<= 64), write cells
     * directly into a pre-allocated arena array without intermediate staging. */
    size_t expected = doc->column_count;
    if (expected > 0 && expected <= 64U) {
        vstr *cells = (vstr *)csv_arena_alloc_raw(arena, expected * sizeof(vstr), sizeof(void *));
        if (!cells) return -1;
        size_t count = 0;
        char *p = row_str;
        char *end = row_str + line_len;
        for (;;) {
            char *f_start = p;
            while (p < end && *p != ',') ++p;
            size_t f_len = (size_t)(p - f_start);
            vstr cell = { f_len ? f_start : CSV_EMPTY_STR, f_len };
            if (count < expected) {
                cells[count] = cell;
            } else {
                if (count == expected) {
                    memcpy(rb->inline_fields, cells, expected * sizeof(vstr));
                    rb->field_count = expected;
                }
                if (rb->field_count == rb->field_cap) {
                    size_t new_cap = rb->field_cap * 2U;
                    vstr *grown = rb->heap_fields
                                      ? (vstr *)realloc(rb->heap_fields, new_cap * sizeof(vstr))
                                      : (vstr *)malloc(new_cap * sizeof(vstr));
                    if (!grown) return -1;
                    if (!rb->heap_fields)
                        memcpy(grown, rb->inline_fields, rb->field_count * sizeof(vstr));
                    rb->heap_fields = grown;
                    rb->field_cap = new_cap;
                }
                (rb->heap_fields ? rb->heap_fields : rb->inline_fields)[rb->field_count++] = cell;
            }
            ++count;
            if (p == end) break;
            *p++ = '\0';
        }
        if (count <= expected) {
            csv_row_t row = { cells, count };
            return csv_doc_append_row_value(doc, row);
        }
        return csv_doc_commit_row(doc, rb);
    }

    char *p = row_str;
    char *end = row_str + line_len;
    for (;;) {
        char *f_start = p;
        while (p < end && *p != ',') ++p;
        size_t f_len = (size_t)(p - f_start);
        if (rb->field_count == rb->field_cap) {
            size_t new_cap = rb->field_cap * 2U;
            vstr *grown = rb->heap_fields
                              ? (vstr *)realloc(rb->heap_fields, new_cap * sizeof(vstr))
                              : (vstr *)malloc(new_cap * sizeof(vstr));
            if (!grown) return -1;
            if (!rb->heap_fields)
                memcpy(grown, rb->inline_fields, rb->field_count * sizeof(vstr));
            rb->heap_fields = grown;
            rb->field_cap = new_cap;
        }
        vstr *dst = rb->heap_fields ? rb->heap_fields : rb->inline_fields;
        dst[rb->field_count].data = f_len ? f_start : CSV_EMPTY_STR;
        dst[rb->field_count].len = f_len;
        rb->field_count++;
        if (p == end) break;
        *p++ = '\0';
    }
    return csv_doc_commit_row(doc, rb);
}

csv_doc_t *csv_parse_opts(const char *content, size_t len, const csv_options_t *opts) {
    csv_options_t normalized = csv_normalize_opts(opts);
    if (!content || len == 0) {
        fmt_text(g_error_msg, sizeof(g_error_msg), "Empty input");
        return NULL;
    }

    size_t slab_hint = len + 384U;
    csv_arena_t *arena = csv_arena_create_sized(slab_hint);
    if (!arena) {
        fmt_text(g_error_msg, sizeof(g_error_msg), "Failed to allocate arena");
        return NULL;
    }

    csv_doc_t *doc = csv_doc_new_arena(arena);
    if (!doc) {
        csv_arena_free(arena);
        fmt_text(g_error_msg, sizeof(g_error_msg), "Failed to allocate document");
        return NULL;
    }
    doc->want_header = normalized.has_header ? 1 : 0;

    csv_row_builder_t rb;
    csv_row_builder_init(&rb);

    if (csv_opts_use_fast_lexer(&normalized)) {
        csv_lexer_t lexer;
        csv_token_t token;
        csv_lexer_init(&lexer, content, len);

        const char *cur = content;
        const char *lim = content + len;

        while (cur < lim) {
            /* Skip empty lines (skip_empty_rows is true on fast path). */
            if (*cur == '\n') {
                lexer.line++;
                lexer.column = 1;
                cur++;
                continue;
            }
            if (*cur == '\r' && cur + 1 < lim && cur[1] == '\n') {
                lexer.line++;
                lexer.column = 1;
                cur += 2;
                continue;
            }

            const char *line_end = NULL;
            const char *next_cur = NULL;
            if (csv_try_find_unquoted_line_simde(cur, lim, &line_end, &next_cur,
                                                 &lexer.line, &lexer.column)) {
                if (csv_commit_unquoted_line(doc, &rb, cur, (size_t)(line_end - cur)) != 0) {
                    fmt_text(g_error_msg, sizeof(g_error_msg), "Out of memory parsing CSV row");
                    goto fail;
                }
                cur = next_cur;
                continue;
            }

            /* Quoted or malformed row: delegate this single logical record to lexer. */
            lexer.cursor = cur;
            lexer.state = CSV_LEXER_STATE_ROW_START;
            int ret;
            while ((ret = csv_lexer_next(&lexer, &token)) > 0) {
                if (token.type == CSV_TOKEN_FIELD) {
                    if (csv_row_builder_push(arena, &rb, token.value, token.length,
                                             token.needs_unescape) != 0) {
                        fmt_text(g_error_msg, sizeof(g_error_msg), "Out of memory parsing CSV field");
                        goto fail;
                    }
                } else if (token.type == CSV_TOKEN_NEWLINE) {
                    if (rb.field_count > 0 && csv_doc_commit_row(doc, &rb) != 0) {
                        fmt_text(g_error_msg, sizeof(g_error_msg), "Out of memory indexing CSV rows");
                        goto fail;
                    }
                    break;
                }
            }
            if (ret < 0) {
                fmt(g_error_msg, sizeof(g_error_msg), "{}", lexer.error);
                goto fail;
            }
            if (ret == 0 && rb.field_count > 0) {
                if (csv_doc_commit_row(doc, &rb) != 0) {
                    fmt_text(g_error_msg, sizeof(g_error_msg), "Out of memory indexing CSV rows");
                    goto fail;
                }
            }
            cur = lexer.cursor;
        }
    } else {
        csv_dom_scan_ctx_t scan = { doc, arena, &rb };
        if (csv_scan_opts(content, len, &normalized, csv_dom_scan_field, csv_dom_scan_row_end,
                          &scan, g_error_msg, sizeof(g_error_msg)) != 0) {
            goto fail;
        }
    }

    csv_row_builder_destroy(&rb);
    return doc;

fail:
    csv_row_builder_destroy(&rb);
    if (doc->pages != doc->inline_pages) free(doc->pages);
    csv_arena_free(arena);
    return NULL;
}

csv_doc_t *csv_parse_file(const char *filename) {
    return csv_parse_file_opts(filename, NULL);
}

csv_doc_t *csv_parse_file_opts(const char *filename, const csv_options_t *opts) {
    FILE *fp = fopen(filename, "rb");
    if (!fp) {
        fmt(g_error_msg, sizeof(g_error_msg), "Cannot open file: {}", strerror(errno));
        return NULL;
    }

    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);

    if (size <= 0) {
        fclose(fp);
        fmt_text(g_error_msg, sizeof(g_error_msg), "Empty file");
        return NULL;
    }

    char *content = (char *)malloc((size_t)size + 1U);
    if (!content) {
        fclose(fp);
        fmt_text(g_error_msg, sizeof(g_error_msg), "Out of memory");
        return NULL;
    }

    size_t read = fread(content, 1, (size_t)size, fp);
    fclose(fp);
    content[read] = '\0';

    csv_doc_t *doc = csv_parse_opts(content, read, opts);
    free(content);
    return doc;
}

void csv_free(csv_doc_t *doc) {
    if (!doc) return;
    if (doc->pages != doc->inline_pages) free(doc->pages);
    csv_arena_free(doc->arena);
}

/* ============================================================================
 * DOM API Accessors - O(1) Paged Cell Indexing
 * ============================================================================ */

size_t csv_row_count(const csv_doc_t *doc) {
    return doc ? doc->row_count : 0;
}

size_t csv_column_count(const csv_doc_t *doc) {
    return doc ? doc->column_count : 0;
}

bool csv_has_header(const csv_doc_t *doc) {
    return doc && doc->has_header != 0;
}

const char *csv_get(const csv_doc_t *doc, size_t row, size_t col) {
    if (!doc || row >= doc->row_count) return NULL;
    const csv_row_t *r = csv_doc_row_at(doc, row);
    return col < r->field_count ? r->fields[col].data : NULL;
}

size_t csv_get_len(const csv_doc_t *doc, size_t row, size_t col) {
    if (!doc || row >= doc->row_count) return 0;
    const csv_row_t *r = csv_doc_row_at(doc, row);
    return col < r->field_count ? r->fields[col].len : 0;
}

vstr csv_get_v(const csv_doc_t *doc, size_t row, size_t col) {
    if (!doc || row >= doc->row_count) return vstr_from_buf(NULL, 0);
    const csv_row_t *r = csv_doc_row_at(doc, row);
    return col < r->field_count ? r->fields[col] : vstr_from_buf(NULL, 0);
}

const char *csv_header_get(const csv_doc_t *doc, size_t col) {
    if (!doc || !doc->has_header || col >= doc->header.field_count) return NULL;
    return doc->header.fields[col].data;
}

size_t csv_header_get_len(const csv_doc_t *doc, size_t col) {
    if (!doc || !doc->has_header || col >= doc->header.field_count) return 0;
    return doc->header.fields[col].len;
}

vstr csv_header_get_v(const csv_doc_t *doc, size_t col) {
    if (!doc || !doc->has_header || col >= doc->header.field_count)
        return vstr_from_buf(NULL, 0);
    return doc->header.fields[col];
}

int csv_get_int(const csv_doc_t *doc, size_t row, size_t col, int def) {
    vstr v = csv_get_v(doc, row, col);
    if (!v.data || v.len == 0) return def;

    /* Fast path for standard 1..9 digit integers without overflow risk. */
    const char *p = v.data;
    size_t i = 0;
    int neg = 0;
    if (p[0] == '-' || p[0] == '+') {
        neg = (p[0] == '-');
        i = 1;
    }
    size_t n_digits = v.len - i;
    if (n_digits >= 1U && n_digits <= 9U) {
        int acc = 0;
        for (; i < v.len; ++i) {
            unsigned char c = (unsigned char)p[i];
            if (c < '0' || c > '9') goto slow_int;
            acc = acc * 10 + (int)(c - '0');
        }
        return neg ? -acc : acc;
    }
slow_int:
    return (int)strtol(v.data, NULL, 10);
}

double csv_get_double(const csv_doc_t *doc, size_t row, size_t col, double def) {
    static const double pow10_exact[] = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7,
        1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
    };
    vstr v = csv_get_v(doc, row, col);
    if (!v.data || v.len == 0) return def;

    /* Exact IEEE-754 Clinger fast path for <=15 significant decimal digits. */
    const char *p = v.data;
    const char *end = p + v.len;
    int neg = 0;
    if (*p == '-' || *p == '+') {
        neg = (*p == '-');
        ++p;
    }
    uint64_t mantissa = 0;
    int digits = 0;
    int frac = 0;
    while (p < end && (unsigned char)(*p - '0') <= 9U) {
        mantissa = mantissa * 10U + (uint64_t)(*p - '0');
        ++digits;
        ++p;
        if (digits > 15) goto slow_double;
    }
    if (p < end && *p == '.') {
        ++p;
        while (p < end && (unsigned char)(*p - '0') <= 9U) {
            mantissa = mantissa * 10U + (uint64_t)(*p - '0');
            ++digits;
            ++frac;
            ++p;
            if (digits > 15) goto slow_double;
        }
    }
    if (digits > 0 && p == end) {
        double res = (double)mantissa;
        if (frac > 0) res /= pow10_exact[frac];
        return neg ? -res : res;
    }
slow_double:
    return strtod(v.data, NULL);
}

bool csv_get_bool(const csv_doc_t *doc, size_t row, size_t col, bool def) {
    vstr v = csv_get_v(doc, row, col);
    if (!v.data || v.len == 0) return def;
    char c = v.data[0];
    if (c == '1' || c == 't' || c == 'T' || c == 'y' || c == 'Y') return true;
    if (c == '0' || c == 'f' || c == 'F' || c == 'n' || c == 'N') return false;
    return def;
}

size_t csv_find_column(const csv_doc_t *doc, const char *header_name) {
    if (!doc || !doc->has_header || !header_name) return (size_t)-1;
    return csv_find_column_v(doc, vstr_from_cstr(header_name));
}

size_t csv_find_column_v(const csv_doc_t *doc, vstr header_name) {
    if (!doc || !doc->has_header || !header_name.data) return (size_t)-1;
    const vstr *fields = doc->header.fields;
    const size_t n = doc->header.field_count;
    for (size_t col = 0; col < n; ++col) {
        if (fields[col].len == header_name.len &&
            (header_name.len == 0 ||
             memcmp(fields[col].data, header_name.data, header_name.len) == 0)) {
            return col;
        }
    }
    return (size_t)-1;
}

const char *csv_get_by_name(const csv_doc_t *doc, size_t row, const char *col_name) {
    size_t col = csv_find_column(doc, col_name);
    if (col == (size_t)-1) return NULL;
    return csv_get(doc, row, col);
}

vstr csv_get_by_name_v(const csv_doc_t *doc, size_t row, vstr col_name) {
    size_t col = csv_find_column_v(doc, col_name);
    if (col == (size_t)-1) return vstr_from_buf(NULL, 0);
    return csv_get_v(doc, row, col);
}

const char *csv_get_error(void) {
    return g_error_msg;
}

/* ============================================================================
 * Serialization — csv_to_string / csv_write_file (RFC 4180)
 * ============================================================================ */

static inline bool csv_size_add(size_t *total, size_t amount) {
    if (amount > SIZE_MAX - *total) return false;
    *total += amount;
    return true;
}

static bool csv_row_serialized_len_ex(const csv_row_t *row, size_t *out_len, bool *io_any_quoted) {
    size_t total = 0;
    const size_t n = row->field_count;
    const vstr *fields = row->fields;

    if (n > 1U && !csv_size_add(&total, n - 1U)) return false;
    for (size_t col = 0; col < n; ++col) {
        const char *s = fields[col].data ? fields[col].data : CSV_EMPTY_STR;
        size_t len = fields[col].data ? fields[col].len : 0;
        size_t quotes = 0;
        if (csv_field_measure_simde(s, len, &quotes)) {
            if (io_any_quoted) *io_any_quoted = true;
            if (!csv_size_add(&total, 2U) || !csv_size_add(&total, len) ||
                !csv_size_add(&total, quotes))
                return false;
        } else {
            if (!csv_size_add(&total, len)) return false;
        }
    }
    if (!csv_size_add(&total, 1U)) return false; /* newline */
    *out_len = total;
    return true;
}

static size_t csv_write_quoted_field(char *buf, const char *s, size_t len) {
    size_t pos = 0;
    buf[pos++] = '"';
    const char *p = s;
    const char *end = s + len;
    while (p < end) {
        const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
        if (!q) {
            size_t rem = (size_t)(end - p);
            memcpy(buf + pos, p, rem);
            pos += rem;
            break;
        }
        size_t span = (size_t)(q - p) + 1U;
        memcpy(buf + pos, p, span);
        pos += span;
        buf[pos++] = '"';
        p = q + 1;
    }
    buf[pos++] = '"';
    return pos;
}

static size_t csv_row_write_fast(char *buf, const csv_row_t *row, bool check_quotes) {
    size_t pos = 0;
    const size_t n = row->field_count;
    const vstr *fields = row->fields;

    if (!check_quotes) {
        for (size_t col = 0; col < n; ++col) {
            if (col > 0) buf[pos++] = ',';
            size_t len = fields[col].len;
            if (len > 0) {
                memcpy(buf + pos, fields[col].data, len);
                pos += len;
            }
        }
        buf[pos++] = '\n';
        return pos;
    }

    for (size_t col = 0; col < n; ++col) {
        if (col > 0) buf[pos++] = ',';
        const char *s = fields[col].data ? fields[col].data : CSV_EMPTY_STR;
        size_t len = fields[col].data ? fields[col].len : 0;
        size_t quotes = 0;
        if (csv_field_measure_simde(s, len, &quotes)) {
            if (quotes == 0) {
                buf[pos++] = '"';
                memcpy(buf + pos, s, len);
                pos += len;
                buf[pos++] = '"';
            } else {
                pos += csv_write_quoted_field(buf + pos, s, len);
            }
        } else if (len > 0) {
            memcpy(buf + pos, s, len);
            pos += len;
        }
    }
    buf[pos++] = '\n';
    return pos;
}

char *csv_to_string_n(const csv_doc_t *doc, size_t *out_len) {
    size_t row_len;
    size_t total = 0;
    size_t pos = 0;
    bool hdr_quoted = false;
    bool overflow_quoted = false;
    uint64_t row_quoted_bits[128] = {0}; /* Exact per-row quote bitset for up to 8,192 rows */
    char *buf;

    if (out_len) *out_len = 0;
    if (!doc) return NULL;

    if (doc->has_header &&
        (!csv_row_serialized_len_ex(&doc->header, &row_len, &hdr_quoted) ||
         !csv_size_add(&total, row_len)))
        return NULL;
    for (size_t r = 0; r < doc->row_count; ++r) {
        bool rq = false;
        if (!csv_row_serialized_len_ex(csv_doc_row_at(doc, r), &row_len, &rq) ||
            !csv_size_add(&total, row_len))
            return NULL;
        if (rq) {
            if (r < 8192U) row_quoted_bits[r >> 6U] |= (UINT64_C(1) << (r & 63U));
            else overflow_quoted = true;
        }
    }
    if (total == SIZE_MAX) return NULL;

    buf = (char *)malloc(total + 1U);
    if (!buf) return NULL;

    if (doc->has_header) pos += csv_row_write_fast(buf + pos, &doc->header, hdr_quoted);
    for (size_t r = 0; r < doc->row_count; ++r) {
        bool rq = r < 8192U
                      ? ((row_quoted_bits[r >> 6U] & (UINT64_C(1) << (r & 63U))) != 0)
                      : overflow_quoted;
        pos += csv_row_write_fast(buf + pos, csv_doc_row_at(doc, r), rq);
    }

    buf[pos] = '\0';
    if (out_len) *out_len = pos;
    return buf;
}

char *csv_to_string(const csv_doc_t *doc) {
    return csv_to_string_n(doc, NULL);
}

int csv_write_records(const csv_doc_t *doc, csv_write_fn write, void *user) {
    size_t max_len = 0;
    size_t len;
    bool hdr_quoted = false;
    bool overflow_quoted = false;
    uint64_t row_quoted_bits[128] = {0};
    char *buf;

    if (!doc || !write) return -1;
    if (doc->has_header && !csv_row_serialized_len_ex(&doc->header, &max_len, &hdr_quoted))
        return -1;
    for (size_t r = 0; r < doc->row_count; ++r) {
        bool rq = false;
        if (!csv_row_serialized_len_ex(csv_doc_row_at(doc, r), &len, &rq)) return -1;
        if (len > max_len) max_len = len;
        if (rq) {
            if (r < 8192U) row_quoted_bits[r >> 6U] |= (UINT64_C(1) << (r & 63U));
            else overflow_quoted = true;
        }
    }
    if (max_len == 0) return 0;

    buf = (char *)malloc(max_len);
    if (!buf) return -1;
    if (doc->has_header) {
        len = csv_row_write_fast(buf, &doc->header, hdr_quoted);
        if (write(buf, len, user) != 0) {
            free(buf);
            return -1;
        }
    }
    for (size_t r = 0; r < doc->row_count; ++r) {
        bool rq = r < 8192U
                      ? ((row_quoted_bits[r >> 6U] & (UINT64_C(1) << (r & 63U))) != 0)
                      : overflow_quoted;
        len = csv_row_write_fast(buf, csv_doc_row_at(doc, r), rq);
        if (write(buf, len, user) != 0) {
            free(buf);
            return -1;
        }
    }
    free(buf);
    return 0;
}

int csv_write(const csv_doc_t *doc, csv_write_fn write, void *user) {
    size_t len = 0;
    char *text;
    int rc;
    if (!doc || !write) return -1;
    text = csv_to_string_n(doc, &len);
    if (!text) return -1;
    if (len == 0) {
        free(text);
        return 0;
    }
    rc = write(text, len, user);
    free(text);
    return rc == 0 ? 0 : -1;
}

int csv_write_file(const csv_doc_t *doc, const char *filename) {
    if (!doc || !filename) return -1;

    size_t len = 0;
    char *str = csv_to_string_n(doc, &len);
    if (!str) return -1;

    FILE *fp = fopen(filename, "wb");
    if (!fp) { free(str); return -1; }

    size_t written = fwrite(str, 1, len, fp);
    fclose(fp);
    free(str);

    return (written == len) ? 0 : -1;
}

/* ============================================================================
 * Streaming/SAX API
 * ============================================================================ */

struct csv_sax_parser_s {
    csv_stream_handler_t handler;
    void *ctx;
    csv_options_t opts;
    char *field;
    size_t field_len;
    size_t field_cap;
    size_t row;
    size_t col;
    bool in_quote;
    bool quote_pending;
    bool field_started;
    bool row_started;
    bool row_open;
    bool skip_lf;
    bool finished;
    bool failed;
    char error[128];
};

static int csv_sax_fail(csv_sax_parser_t *parser, const char *message) {
    parser->failed = true;
    fmt(parser->error, sizeof(parser->error), "{}", message);
    return -1;
}

static int csv_sax_start_row(csv_sax_parser_t *parser) {
    if (parser->row_open) return 0;
    parser->row_open = true;
    if (parser->handler.on_row_start &&
        parser->handler.on_row_start(parser->ctx, parser->row) != 0)
        return csv_sax_fail(parser, "CSV row callback failed");
    return 0;
}

static int csv_sax_emit_field(csv_sax_parser_t *parser) {
    const char *value = parser->field_len > 0 ? parser->field : CSV_EMPTY_STR;
    if (csv_sax_start_row(parser) != 0) return -1;
    if (parser->field) parser->field[parser->field_len] = '\0';
    if (parser->handler.on_field &&
        parser->handler.on_field(parser->ctx, parser->row, parser->col, value,
                                 parser->field_len) != 0)
        return csv_sax_fail(parser, "CSV field callback failed");
    parser->col++;
    parser->field_len = 0;
    parser->field_started = false;
    return 0;
}

static int csv_sax_end_row(csv_sax_parser_t *parser, bool has_field) {
    if (has_field && csv_sax_emit_field(parser) != 0) return -1;
    if (!parser->row_open && csv_sax_start_row(parser) != 0) return -1;
    if (parser->handler.on_row_end &&
        parser->handler.on_row_end(parser->ctx, parser->row, parser->col) != 0)
        return csv_sax_fail(parser, "CSV row callback failed");
    parser->row++;
    parser->col = 0;
    parser->row_started = false;
    parser->row_open = false;
    return 0;
}

csv_sax_parser_t *csv_sax_parser_create(const csv_stream_handler_t *handler, void *ctx,
                                        const csv_options_t *opts) {
    csv_sax_parser_t *parser;
    if (!handler) return NULL;
    parser = (csv_sax_parser_t *)calloc(1, sizeof(*parser));
    if (!parser) return NULL;
    parser->handler = *handler;
    parser->ctx = ctx;
    parser->opts = csv_normalize_opts(opts);
    return parser;
}

int csv_sax_parser_feed(csv_sax_parser_t *parser, const char *data, size_t len) {
    size_t i = 0;
    if (!parser || (!data && len != 0)) return -1;
    if (parser->failed || parser->finished) return -1;

    const char delim = parser->opts.delimiter;
    const char quote = parser->opts.quote;

    while (i < len) {
        if (parser->skip_lf) {
            parser->skip_lf = false;
            if (data[i] == '\n') {
                ++i;
                continue;
            }
        }

        if (parser->in_quote) {
            if (parser->quote_pending) {
                char ch = data[i];
                if (ch == quote) {
                    ++i;
                    if (!csv_buf_append(&parser->field, &parser->field_len, &parser->field_cap, quote))
                        return csv_sax_fail(parser, "Out of memory parsing CSV");
                    parser->quote_pending = false;
                    parser->field_started = true;
                    parser->row_started = true;
                    continue;
                }
                parser->quote_pending = false;
                parser->in_quote = false;
                /* Fall through to process ch outside quote without advancing i yet. */
            } else {
                const char *q = (const char *)memchr(data + i, (unsigned char)quote, len - i);
                if (!q) {
                    if (!csv_buf_append_span(&parser->field, &parser->field_len, &parser->field_cap,
                                             data + i, len - i))
                        return csv_sax_fail(parser, "Out of memory parsing CSV");
                    parser->field_started = true;
                    parser->row_started = true;
                    break;
                }
                size_t span = (size_t)(q - (data + i));
                if (span > 0 &&
                    !csv_buf_append_span(&parser->field, &parser->field_len, &parser->field_cap,
                                         data + i, span))
                    return csv_sax_fail(parser, "Out of memory parsing CSV");
                i += span + 1U;
                if (i < len) {
                    if (data[i] == quote) {
                        ++i;
                        if (!csv_buf_append(&parser->field, &parser->field_len, &parser->field_cap, quote))
                            return csv_sax_fail(parser, "Out of memory parsing CSV");
                    } else {
                        parser->in_quote = false;
                    }
                } else {
                    parser->quote_pending = true;
                }
                parser->field_started = true;
                parser->row_started = true;
                continue;
            }
        }

        char ch = data[i++];
        if (!parser->field_started && ch == quote) {
            parser->in_quote = true;
            parser->field_started = true;
            parser->row_started = true;
        } else if (ch == delim) {
            if (csv_sax_emit_field(parser) != 0) return -1;
            parser->row_started = true;
        } else if (ch == '\r' || ch == '\n') {
            bool has_field = parser->row_started || parser->field_started;
            if (has_field || !parser->opts.skip_empty_rows) {
                if (csv_sax_end_row(parser, has_field) != 0) return -1;
            }
            if (ch == '\r') {
                if (i < len) {
                    if (data[i] == '\n') ++i;
                } else {
                    parser->skip_lf = true;
                }
            }
        } else {
            size_t span_start = i - 1U;
            while (i < len) {
                char c = data[i];
                if (c == delim || c == '\r' || c == '\n') break;
                ++i;
            }
            if (!csv_buf_append_span(&parser->field, &parser->field_len, &parser->field_cap,
                                     data + span_start, i - span_start))
                return csv_sax_fail(parser, "Out of memory parsing CSV");
            parser->field_started = true;
            parser->row_started = true;
        }
    }
    return 0;
}

int csv_sax_parser_finish(csv_sax_parser_t *parser) {
    if (!parser || parser->failed || parser->finished) return -1;
    parser->finished = true;
    if (parser->quote_pending) {
        parser->quote_pending = false;
        parser->in_quote = false;
    }
    if (parser->in_quote) return csv_sax_fail(parser, "Unterminated quoted field");
    if (parser->row_started || parser->field_started)
        return csv_sax_end_row(parser, true);
    return 0;
}

const char *csv_sax_parser_error(const csv_sax_parser_t *parser) {
    return parser && parser->error[0] ? parser->error : NULL;
}

void csv_sax_parser_destroy(csv_sax_parser_t *parser) {
    if (!parser) return;
    free(parser->field);
    free(parser);
}

int csv_parse_stream(const char *content, size_t len,
                     const csv_stream_handler_t *handler, void *ctx) {
    return csv_parse_stream_opts(content, len, handler, ctx, NULL);
}

int csv_parse_stream_opts(const char *content, size_t len,
                          const csv_stream_handler_t *handler, void *ctx,
                          const csv_options_t *opts) {
    csv_sax_parser_t *parser;
    int rc;
    if (!content || !handler) return -1;
    parser = csv_sax_parser_create(handler, ctx, opts);
    if (!parser) return -1;
    rc = csv_sax_parser_feed(parser, content, len);
    if (rc == 0) rc = csv_sax_parser_finish(parser);
    if (rc != 0 && csv_sax_parser_error(parser))
        fmt(g_error_msg, sizeof(g_error_msg), "{}", csv_sax_parser_error(parser));
    csv_sax_parser_destroy(parser);
    return rc;
}

/* ============================================================================
 * Direct scan API — Predicate Pushdown + SIMD Row-Tail Skipping
 * ============================================================================ */

typedef struct {
    vstr value;
    int  needs_unescape;
} csv_scan_field_t;

typedef struct {
    char  *data;
    size_t capacity;
} csv_scan_decode_buffer_t;

static int csv_scan_fail(const char *message) {
    fmt(g_error_msg, sizeof(g_error_msg), "csv scan: {}", message);
    return -1;
}

static int csv_scan_parse_int64(vstr text, int64_t *value) {
    uint64_t magnitude = 0;
    uint64_t limit = (uint64_t)INT64_MAX;
    size_t index = 0;
    int negative = 0;

    if (!value || !text.data || text.len == 0) return -1;
    if (text.data[index] == '-' || text.data[index] == '+') {
        negative = text.data[index] == '-';
        ++index;
    }
    if (index == text.len) return -1;
    if (negative) ++limit;

    /* Overflow-free fast loop for <=18 digits (10^18 - 1 < INT64_MAX). */
    size_t n_digits = text.len - index;
    if (n_digits <= 18U) {
        for (; index < text.len; ++index) {
            unsigned char ch = (unsigned char)text.data[index];
            if ((unsigned char)(ch - '0') > 9U) return -1;
            magnitude = magnitude * 10U + (uint64_t)(ch - '0');
        }
    } else {
        for (; index < text.len; ++index) {
            unsigned int digit;
            unsigned char ch = (unsigned char)text.data[index];
            if ((unsigned char)(ch - '0') > 9U) return -1;
            digit = (unsigned int)(ch - '0');
            if (magnitude > (limit - digit) / 10U) return -1;
            magnitude = magnitude * 10U + digit;
        }
    }

    if (negative) {
        *value = magnitude == (uint64_t)INT64_MAX + 1U ? INT64_MIN : -(int64_t)magnitude;
    } else {
        *value = (int64_t)magnitude;
    }
    return 0;
}

static int csv_scan_parse_double(vstr text, double *value) {
    const char *cursor;
    const char *end;
    uint64_t mantissa = 0;
    int fraction_digits = 0;
    int negative = 0;
    int digits = 0;
    double result;
    static const double powers_of_ten[] = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9,
        1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18,
    };

    if (!value || !text.data || text.len == 0) return -1;
    cursor = text.data;
    end = text.data + text.len;
    if (*cursor == '-' || *cursor == '+') {
        negative = *cursor == '-';
        ++cursor;
    }
    while (cursor < end && (unsigned char)(*cursor - '0') <= 9U) {
        if (digits >= 19 && mantissa > (UINT64_MAX - (uint64_t)(*cursor - '0')) / 10U) return -1;
        mantissa = mantissa * 10U + (uint64_t)(*cursor++ - '0');
        ++digits;
    }
    if (cursor < end && *cursor == '.') {
        ++cursor;
        while (cursor < end && (unsigned char)(*cursor - '0') <= 9U) {
            if (digits >= 19 && mantissa > (UINT64_MAX - (uint64_t)(*cursor - '0')) / 10U) return -1;
            mantissa = mantissa * 10U + (uint64_t)(*cursor++ - '0');
            ++fraction_digits;
            ++digits;
        }
    }
    if (digits == 0 || cursor != end) return -1;
    result = (double)mantissa;
    if (fraction_digits > 0) {
        if (fraction_digits < (int)(sizeof(powers_of_ten) / sizeof(powers_of_ten[0]))) {
            result /= powers_of_ten[fraction_digits];
        } else {
            while (fraction_digits-- > 0) result /= 10.0;
        }
    }
    *value = negative ? -result : result;
    return 0;
}

static int csv_scan_text_compare(csv_scan_field_t field, vstr rhs) {
    size_t source_index = 0;
    size_t rhs_index = 0;

    if (!field.value.data || !rhs.data) {
        if (!field.value.data && !rhs.data) return 0;
        return field.value.data ? 1 : -1;
    }
    if (!field.needs_unescape) {
        size_t shared = field.value.len < rhs.len ? field.value.len : rhs.len;
        int result = shared > 0 ? memcmp(field.value.data, rhs.data, shared) : 0;
        if (result != 0) return result;
        return field.value.len == rhs.len ? 0 : (field.value.len < rhs.len ? -1 : 1);
    }

    while (source_index < field.value.len && rhs_index < rhs.len) {
        char source = field.value.data[source_index++];
        if (source == '"' && source_index < field.value.len &&
            field.value.data[source_index] == '"') {
            ++source_index;
        }
        if (source != rhs.data[rhs_index])
            return (unsigned char)source < (unsigned char)rhs.data[rhs_index] ? -1 : 1;
        ++rhs_index;
    }
    if (source_index == field.value.len && rhs_index == rhs.len) return 0;
    return source_index == field.value.len ? -1 : 1;
}

static inline int csv_scan_compare_result(csv_scan_op_t op, int comparison) {
    switch (op) {
        case CSV_SCAN_OP_EQ: return comparison == 0;
        case CSV_SCAN_OP_NE: return comparison != 0;
        case CSV_SCAN_OP_GT: return comparison > 0;
        case CSV_SCAN_OP_GE: return comparison >= 0;
        case CSV_SCAN_OP_LT: return comparison < 0;
        case CSV_SCAN_OP_LE: return comparison <= 0;
        default: return 0;
    }
}

static inline int csv_scan_predicate_matches(const csv_scan_predicate_t *predicate,
                                             csv_scan_field_t field, int *matches) {
    int comparison;

    if (predicate->type == CSV_SCAN_VALUE_TEXT) {
        if (!field.needs_unescape &&
            (predicate->op == CSV_SCAN_OP_EQ || predicate->op == CSV_SCAN_OP_NE)) {
            int eq = (field.value.len == predicate->text.len) &&
                     (predicate->text.len == 0 ||
                      memcmp(field.value.data, predicate->text.data, predicate->text.len) == 0);
            *matches = (predicate->op == CSV_SCAN_OP_EQ) ? eq : !eq;
            return 0;
        }
        comparison = csv_scan_text_compare(field, predicate->text);
    } else if (predicate->type == CSV_SCAN_VALUE_INT64) {
        int64_t integer;
        if (field.needs_unescape || csv_scan_parse_int64(field.value, &integer) != 0)
            return -1;
        comparison = integer == predicate->integer ? 0 :
                     (integer < predicate->integer ? -1 : 1);
    } else if (predicate->type == CSV_SCAN_VALUE_DOUBLE) {
        double number;
        if (field.needs_unescape || csv_scan_parse_double(field.value, &number) != 0)
            return -1;
        comparison = number == predicate->number ? 0 :
                     (number < predicate->number ? -1 : 1);
    } else {
        return -1;
    }
    *matches = csv_scan_compare_result(predicate->op, comparison);
    return 0;
}

static int csv_scan_decode(csv_scan_decode_buffer_t *buffer, csv_scan_field_t field,
                           vstr *value) {
    if (!buffer || !value) return -1;
    if (!field.needs_unescape) {
        *value = field.value;
        return 0;
    }
    if (field.value.len == SIZE_MAX) return -1;
    if (buffer->capacity < field.value.len + 1U) {
        char *data = (char *)realloc(buffer->data, field.value.len + 1U);
        if (!data) return -1;
        buffer->data = data;
        buffer->capacity = field.value.len + 1U;
    }
    size_t output_index = 0;
    const char *p = field.value.data;
    const char *end = p + field.value.len;
    while (p < end) {
        const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
        if (!q) {
            size_t rem = (size_t)(end - p);
            memcpy(buffer->data + output_index, p, rem);
            output_index += rem;
            break;
        }
        size_t chunk = (size_t)(q - p) + 1U;
        memcpy(buffer->data + output_index, p, chunk);
        output_index += chunk;
        p = q + 1;
        if (p < end && *p == '"') ++p;
    }
    *value = vstr_from_buf(buffer->data, output_index);
    return 0;
}

static int csv_scan_finalize_row(const csv_scan_plan_t *plan, size_t row_index,
                                 size_t row_columns,
                                 const csv_scan_field_t *predicates,
                                 const csv_scan_field_t *projections,
                                 csv_scan_decode_buffer_t *decode_buffers,
                                 csv_scan_value_t *values, size_t *match_count) {
    const csv_scan_field_t empty_field = { .value = { CSV_EMPTY_STR, 0 }, .needs_unescape = 0 };

    for (size_t index = 0; index < plan->predicate_count; ++index) {
        int predicate_matches;
        csv_scan_field_t field = plan->predicates[index].column < row_columns
                                     ? predicates[index]
                                     : empty_field;
        if (csv_scan_predicate_matches(&plan->predicates[index], field, &predicate_matches) != 0)
            return csv_scan_fail("invalid integer predicate field");
        if (!predicate_matches) return 0;
    }

    for (size_t index = 0; index < plan->projection_count; ++index) {
        csv_scan_field_t field = plan->projections[index].column < row_columns
                                     ? projections[index]
                                     : empty_field;
        values[index].type = plan->projections[index].type;
        if (values[index].type == CSV_SCAN_VALUE_INT64) {
            if (field.needs_unescape ||
                csv_scan_parse_int64(field.value, &values[index].value.integer) != 0)
                return csv_scan_fail("invalid integer projection field");
        } else if (values[index].type == CSV_SCAN_VALUE_DOUBLE) {
            if (field.needs_unescape ||
                csv_scan_parse_double(field.value, &values[index].value.number) != 0)
                return csv_scan_fail("invalid numeric projection field");
        } else if (values[index].type == CSV_SCAN_VALUE_TEXT) {
            if (csv_scan_decode(&decode_buffers[index], field, &values[index].value.text) != 0)
                return csv_scan_fail("out of memory decoding projection field");
        } else {
            return csv_scan_fail("invalid projection type");
        }
    }

    if (plan->on_match &&
        plan->on_match(plan->ctx, row_index, values, plan->projection_count) != 0)
        return csv_scan_fail("match callback failed");
    ++*match_count;
    return 0;
}

int csv_filter_scan_opts(const char *content, size_t len, const csv_options_t *opts,
                         const csv_scan_plan_t *plan, size_t *matched_count) {
    int predicate_columns[CSV_SCAN_MAX_COLUMNS];
    int predicate_next[CSV_SCAN_MAX_PREDICATES];
    int projection_column[CSV_SCAN_MAX_COLUMNS];
    csv_scan_field_t predicate_fields[CSV_SCAN_MAX_PREDICATES];
    csv_scan_field_t projection_fields[CSV_SCAN_MAX_COLUMNS];
    csv_scan_decode_buffer_t decode_buffers[CSV_SCAN_MAX_COLUMNS] = {{0}};
    csv_scan_value_t values[CSV_SCAN_MAX_COLUMNS];
    csv_lexer_t lexer;
    csv_token_t token;
    size_t column = 0;
    size_t row_index = 0;
    size_t matches = 0;
    size_t max_selected_column = 0;
    size_t index;
    int has_field = 0;
    int has_selected_columns;
    int lexer_rc = 0;
    int skip_header = opts && opts->has_header;

    if (matched_count) *matched_count = 0;
    if (!content || !plan || (plan->predicate_count && !plan->predicates) ||
        (plan->projection_count && !plan->projections) ||
        plan->predicate_count > CSV_SCAN_MAX_PREDICATES ||
        plan->projection_count > CSV_SCAN_MAX_COLUMNS ||
        (opts && ((opts->delimiter && opts->delimiter != ',') ||
                  (opts->quote && opts->quote != '"')))) {
        return csv_scan_fail("invalid plan or unsupported parser options");
    }

    for (index = 0; index < CSV_SCAN_MAX_COLUMNS; ++index) {
        predicate_columns[index] = -1;
        projection_column[index] = -1;
    }
    for (index = 0; index < plan->predicate_count; ++index) {
        const csv_scan_predicate_t *predicate = &plan->predicates[index];
        if (predicate->column >= CSV_SCAN_MAX_COLUMNS ||
            (predicate->type == CSV_SCAN_VALUE_TEXT && !predicate->text.data) ||
            (predicate->type != CSV_SCAN_VALUE_TEXT &&
             predicate->type != CSV_SCAN_VALUE_INT64 &&
             predicate->type != CSV_SCAN_VALUE_DOUBLE) ||
            predicate->op < CSV_SCAN_OP_EQ || predicate->op > CSV_SCAN_OP_LE) {
            return csv_scan_fail("invalid predicate");
        }
        predicate_next[index] = predicate_columns[predicate->column];
        predicate_columns[predicate->column] = (int)index;
        if (predicate->column > max_selected_column) max_selected_column = predicate->column;
    }
    for (index = 0; index < plan->projection_count; ++index) {
        const csv_scan_projection_t *projection = &plan->projections[index];
        if (projection->column >= CSV_SCAN_MAX_COLUMNS ||
            projection_column[projection->column] != -1 ||
            (projection->type != CSV_SCAN_VALUE_TEXT &&
             projection->type != CSV_SCAN_VALUE_INT64 &&
             projection->type != CSV_SCAN_VALUE_DOUBLE)) {
            return csv_scan_fail("invalid projection");
        }
        projection_column[projection->column] = (int)index;
        if (projection->column > max_selected_column) max_selected_column = projection->column;
    }
    has_selected_columns = plan->predicate_count != 0 || plan->projection_count != 0;

    csv_lexer_init(&lexer, content, len);

    while ((lexer_rc = csv_lexer_next(&lexer, &token)) > 0) {
        if (token.type == CSV_TOKEN_FIELD) {
            has_field = 1;
            if (skip_header) {
                ++column;
                if (csv_skip_row_tail_simde(&lexer)) {
                    skip_header = 0;
                    column = 0;
                    has_field = 0;
                }
                continue;
            }

            if (has_selected_columns && column <= max_selected_column) {
                int predicate_index = predicate_columns[column];
                int projection_index = projection_column[column];
                if (predicate_index >= 0 || projection_index >= 0) {
                    csv_scan_field_t field = {
                        .value = vstr_from_buf(token.value, token.length),
                        .needs_unescape = token.needs_unescape,
                    };
                    while (predicate_index >= 0) {
                        predicate_fields[predicate_index] = field;
                        predicate_index = predicate_next[predicate_index];
                    }
                    if (projection_index >= 0) projection_fields[projection_index] = field;
                }
            }
            ++column;

            /* Once all predicated and projected columns for this row have been
             * captured, SIMD-skip the remaining unquoted tail directly to EOL. */
            if ((!has_selected_columns || column > max_selected_column) &&
                csv_skip_row_tail_simde(&lexer)) {
                if (csv_scan_finalize_row(plan, row_index, column, predicate_fields,
                                          projection_fields, decode_buffers, values,
                                          &matches) != 0)
                    goto cleanup;
                ++row_index;
                column = 0;
                has_field = 0;
            }
        } else if (token.type == CSV_TOKEN_NEWLINE && has_field) {
            if (!skip_header) {
                if (csv_scan_finalize_row(plan, row_index, column, predicate_fields,
                                          projection_fields, decode_buffers, values,
                                          &matches) != 0)
                    goto cleanup;
                ++row_index;
            } else {
                skip_header = 0;
            }
            column = 0;
            has_field = 0;
        }
    }

    if (lexer_rc < 0) {
        csv_scan_fail(lexer.error);
        goto cleanup;
    }
    if (has_field) {
        if (!skip_header) {
            if (csv_scan_finalize_row(plan, row_index, column, predicate_fields,
                                      projection_fields, decode_buffers, values,
                                      &matches) != 0)
                goto cleanup;
        }
    }

    for (index = 0; index < plan->projection_count; ++index) free(decode_buffers[index].data);
    if (matched_count) *matched_count = matches;
    g_error_msg[0] = '\0';
    return 0;

cleanup:
    for (index = 0; index < plan->projection_count; ++index) free(decode_buffers[index].data);
    return -1;
}

/* ============================================================================
 * Iterator API — Safe Offset-Indexed Buffer + Zero-Copy Generic Doc Mode
 * ============================================================================ */

typedef struct {
    size_t offset;
    size_t len;
} csv_iter_span_t;

struct csv_iter_s {
    csv_lexer_t      lexer;
    csv_doc_t       *generic_doc;
    size_t           generic_next_row;
    int              use_generic_doc;
    csv_iter_span_t *spans;
    size_t           field_count;
    size_t           field_capacity;
    size_t           row_index;
    char            *field_buffer;
    size_t           buffer_size;
    size_t           buffer_used;
};

csv_iter_t *csv_iter_new(const char *content, size_t len) {
    return csv_iter_new_opts(content, len, NULL);
}

csv_iter_t *csv_iter_new_opts(const char *content, size_t len, const csv_options_t *opts) {
    csv_iter_t *iter = (csv_iter_t *)calloc(1, sizeof(csv_iter_t));
    if (!iter) return NULL;

    iter->row_index = (size_t)-1;

    if (!csv_opts_use_fast_lexer(opts)) {
        iter->generic_doc = csv_parse_opts(content, len, opts);
        if (!iter->generic_doc) {
            csv_iter_free(iter);
            return NULL;
        }
        iter->use_generic_doc = 1;
        return iter;
    }

    iter->field_capacity = 16;
    iter->spans = (csv_iter_span_t *)malloc(iter->field_capacity * sizeof(csv_iter_span_t));
    iter->buffer_size = 4096;
    iter->field_buffer = (char *)malloc(iter->buffer_size);
    if (!iter->spans || !iter->field_buffer) {
        csv_iter_free(iter);
        return NULL;
    }

    csv_lexer_init(&iter->lexer, content, len);
    return iter;
}

void csv_iter_free(csv_iter_t *iter) {
    if (!iter) return;
    free(iter->spans);
    free(iter->field_buffer);
    csv_free(iter->generic_doc);
    free(iter);
}

static int iter_add_field(csv_iter_t *iter, const char *value, size_t len, int needs_unescape) {
    if (iter->field_count >= iter->field_capacity) {
        if (iter->field_capacity > SIZE_MAX / (2U * sizeof(csv_iter_span_t))) return -1;
        size_t new_cap = iter->field_capacity * 2U;
        csv_iter_span_t *new_spans =
            (csv_iter_span_t *)realloc(iter->spans, new_cap * sizeof(csv_iter_span_t));
        if (!new_spans) return -1;
        iter->spans = new_spans;
        iter->field_capacity = new_cap;
    }

    if (len > SIZE_MAX - iter->buffer_used - 1U) return -1;
    size_t needed = iter->buffer_used + len + 1U;
    if (needed > iter->buffer_size) {
        size_t new_size = iter->buffer_size <= SIZE_MAX / 2U ? iter->buffer_size * 2U : needed;
        if (new_size < needed) new_size = needed;
        char *new_buf = (char *)realloc(iter->field_buffer, new_size);
        if (!new_buf) return -1;
        iter->field_buffer = new_buf;
        iter->buffer_size = new_size;
    }

    size_t start_offset = iter->buffer_used;
    char *dst = iter->field_buffer + start_offset;
    size_t final_len = len;

    if (needs_unescape) {
        size_t j = 0;
        const char *p = value;
        const char *end = value + len;
        while (p < end) {
            const char *q = (const char *)memchr(p, '"', (size_t)(end - p));
            if (!q) {
                size_t rem = (size_t)(end - p);
                memcpy(dst + j, p, rem);
                j += rem;
                break;
            }
            size_t chunk = (size_t)(q - p) + 1U;
            memcpy(dst + j, p, chunk);
            j += chunk;
            p = q + 1;
            if (p < end && *p == '"') ++p;
        }
        dst[j] = '\0';
        final_len = j;
    } else {
        if (len > 0) memcpy(dst, value, len);
        dst[len] = '\0';
    }

    iter->spans[iter->field_count].offset = start_offset;
    iter->spans[iter->field_count].len = final_len;
    iter->field_count++;
    iter->buffer_used += final_len + 1U;
    return 0;
}

bool csv_iter_next(csv_iter_t *iter) {
    if (!iter) return false;

    iter->field_count = 0;
    iter->buffer_used = 0;

    if (iter->use_generic_doc) {
        if (iter->generic_next_row >= iter->generic_doc->row_count) return false;
        iter->row_index = iter->generic_next_row++;
        iter->field_count = csv_doc_row_at(iter->generic_doc, iter->row_index)->field_count;
        return true;
    }

    csv_token_t token;
    int ret;
    bool has_content = false;

    while ((ret = csv_lexer_next(&iter->lexer, &token)) > 0) {
        switch (token.type) {
            case CSV_TOKEN_FIELD:
                if (iter_add_field(iter, token.value, token.length, token.needs_unescape) != 0)
                    return false;
                has_content = true;
                break;

            case CSV_TOKEN_COMMA:
                if (!has_content) {
                    if (iter_add_field(iter, CSV_EMPTY_STR, 0, 0) != 0) return false;
                    has_content = true;
                }
                break;

            case CSV_TOKEN_NEWLINE:
                if (has_content) {
                    iter->row_index++;
                    return true;
                }
                break;
        }
    }

    if (ret < 0) return false;

    if (has_content) {
        iter->row_index++;
        return true;
    }

    return false;
}

size_t csv_iter_field_count(const csv_iter_t *iter) {
    return iter ? iter->field_count : 0;
}

const char *csv_iter_field(const csv_iter_t *iter, size_t col) {
    if (!iter || col >= iter->field_count) return NULL;
    if (iter->use_generic_doc) {
        return csv_doc_row_at(iter->generic_doc, iter->row_index)->fields[col].data;
    }
    return iter->field_buffer + iter->spans[col].offset;
}

size_t csv_iter_field_len(const csv_iter_t *iter, size_t col) {
    if (!iter || col >= iter->field_count) return 0;
    if (iter->use_generic_doc) {
        return csv_doc_row_at(iter->generic_doc, iter->row_index)->fields[col].len;
    }
    return iter->spans[col].len;
}

vstr csv_iter_field_v(const csv_iter_t *iter, size_t col) {
    if (!iter || col >= iter->field_count) return vstr_from_buf(NULL, 0);
    if (iter->use_generic_doc) {
        return csv_doc_row_at(iter->generic_doc, iter->row_index)->fields[col];
    }
    return vstr_from_buf(iter->field_buffer + iter->spans[col].offset, iter->spans[col].len);
}

size_t csv_iter_row_index(const csv_iter_t *iter) {
    return iter ? iter->row_index : 0;
}
