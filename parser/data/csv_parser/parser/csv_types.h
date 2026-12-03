/**
 * @file csv_types.h
 * @brief CSV Parser Internal Types with 16-KiB LFH Bump-Slab Arena & Paged Row Index
 */

#ifndef CSV_TYPES_H
#define CSV_TYPES_H

#include <csv_parser.h>
#include <memory/memory_pool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Keep standard slabs <= 16 KiB total malloc size so allocations hit the
 * lock-free Windows LFH / thread-cache instead of OS page commit/decommit. */
#define CSV_ARENA_MIN_SLAB        512U
#define CSV_ARENA_MAX_SLAB_ALLOC  16384U

#define CSV_ROW_PAGE_SHIFT        8U
#define CSV_ROW_PAGE_SIZE         (1U << CSV_ROW_PAGE_SHIFT) /* 256 rows = 4 KiB */
#define CSV_ROW_PAGE_MASK         (CSV_ROW_PAGE_SIZE - 1U)

typedef struct csv_slab_s {
    struct csv_slab_s           *next;
    size_t                       used;
    size_t                       cap;
    salts_memory_pool_max_align_t data[];
} csv_slab_t;

typedef struct csv_arena_s {
    csv_slab_t *current;
    size_t      slab_size;
    csv_slab_t  first_slab;
} csv_arena_t;

typedef struct csv_row_s {
    vstr  *fields;
    size_t field_count;
} csv_row_t;

typedef struct csv_row_builder_s {
    vstr   inline_fields[64];
    vstr  *heap_fields;
    size_t field_count;
    size_t field_cap;
} csv_row_builder_t;

struct csv_doc_s {
    csv_arena_t *arena;
    csv_row_t    header;
    int          has_header;
    int          want_header;
    csv_row_t  **pages;
    csv_row_t   *inline_pages[16]; /* Up to 4,096 rows without page-table realloc */
    size_t       page_cap;
    size_t       page0_cap;
    size_t       row_count;
    size_t       column_count;
};

typedef struct {
    csv_doc_t         *doc;
    csv_arena_t       *arena;
    csv_row_builder_t  row;
    int                error;
    char               error_msg[256];
} csv_parse_ctx_t;

csv_arena_t *csv_arena_create(void);
csv_arena_t *csv_arena_create_sized(size_t hint_size);
void        *csv_arena_alloc(csv_arena_t *arena, size_t size);
char        *csv_arena_strdup(csv_arena_t *arena, const char *str, size_t len);
void         csv_arena_free(csv_arena_t *arena);

csv_doc_t *csv_doc_new_arena(csv_arena_t *arena);
void       csv_row_builder_init(csv_row_builder_t *rb);
void       csv_row_builder_destroy(csv_row_builder_t *rb);
int        csv_row_builder_push(csv_arena_t *arena, csv_row_builder_t *rb,
                                const char *value, size_t len, int needs_unescape);
int        csv_doc_commit_row(csv_doc_t *doc, csv_row_builder_t *rb);
char      *csv_unescape_arena(csv_arena_t *arena, const char *src, size_t len, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* CSV_TYPES_H */
