/**
 * @file json_types.h
 * @brief JSON Parser Internal Types with monotonic bump-slab arenas and contiguous containers
 */

#ifndef JSON_TYPES_H
#define JSON_TYPES_H

#include <json_parser.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JSON_BUILDER_ARENA_MIN_SIZE 256U
#define JSON_POOL_MIN_SIZE (4U * 1024U)
#define JSON_POOL_MAX_SIZE (16U * 1024U * 1024U)
#define JSON_MAX_TRAVERSAL_DEPTH 1024U

#define JSON_PARSE_INLINE_ELEMS 128U
#define JSON_PARSE_INLINE_MEMBERS 64U

#define JSON_VALUE_FLAG_INT_LEXEME 0x01U
#define JSON_VALUE_FLAG_FLOAT_LEXEME 0x02U

typedef struct json_slab_s {
  struct json_slab_s *next;
  size_t capacity;
  size_t used;
#if INTPTR_MAX == INT32_MAX
  uint32_t align_pad;
#endif
  unsigned char data[];
} json_slab_t;

typedef struct json_arena_s {
  json_slab_t *head;
  json_slab_t *current;
  size_t next_slab_size;
  size_t used;
  struct json_arena_s *adopted_head;
  struct json_arena_s *adopted_next;
  struct json_arena_s *parent;
#if INTPTR_MAX == INT32_MAX
  uint32_t align_pad;
#endif
} json_arena_t;

typedef struct json_member_s {
  const char *key;
  size_t key_len;
  struct json_value_s *value;
} json_member_t;

typedef struct json_object_index_slot_s {
  const char *key;
  struct json_value_s *value;
  uint32_t key_len;
  uint32_t member_idx;
} json_object_index_slot_t;

typedef struct json_object_index_s {
  json_object_index_slot_t *lookup;
  size_t lookup_capacity;
  size_t lookup_count;
} json_object_index_t;

struct json_value_s {
  json_type_t type;
  bool has_parent;
  uint8_t flags;
  json_arena_t *arena;
  union {
    bool bool_val;
    struct {
      double value;
      const char *lexeme;
      size_t lexeme_len;
    } number_val;
    struct {
      const char *str;
      size_t len;
    } string_val;
    struct {
      json_member_t *members;
      json_object_index_t *index;
      uint32_t count;
      uint32_t capacity;
    } object_val;
    struct {
      struct json_value_s **items;
      uint32_t count;
      uint32_t capacity;
    } array_val;
  } data;
};

typedef struct json_value_s json_value_t;

typedef struct {
  json_value_t *root;
  json_arena_t *arena;
  json_value_t **elem_stack;
  size_t elem_top;
  size_t elem_cap;
  json_member_t *member_stack;
  size_t member_top;
  size_t member_cap;
  int error;
  char error_msg[256];
  json_value_t *elem_inline[JSON_PARSE_INLINE_ELEMS];
  json_member_t member_inline[JSON_PARSE_INLINE_MEMBERS];
} json_parse_ctx_t;

json_arena_t *json_arena_create(void);
json_arena_t *json_arena_create_sized(size_t hint_size);
json_arena_t *json_arena_create_for_input(size_t input_len);
void *json_arena_alloc_slow(json_arena_t *arena, size_t aligned_size);
void *json_arena_alloc(json_arena_t *arena, size_t size);
char *json_arena_strdup(json_arena_t *arena, const char *str, size_t len);
void json_arena_free(json_arena_t *arena);
size_t json_arena_used(json_arena_t *arena);
size_t json_arena_peak(json_arena_t *arena);

extern const char json_small_uint_lexemes[100][4];

static inline void *json_arena_alloc_fast(json_arena_t *arena, size_t size) {
  if (!arena || size == 0U || size > SIZE_MAX - 7U) return NULL;
  size_t aligned = (size + 7U) & ~((size_t)7U);
  json_slab_t *slab = arena->current;
  if (slab && aligned <= slab->capacity - slab->used) {
    void *ptr = slab->data + slab->used;
    slab->used += aligned;
    arena->used += aligned;
    return ptr;
  }
  return json_arena_alloc_slow(arena, aligned);
}

static inline char *json_arena_strdup_fast(json_arena_t *arena, const char *str, size_t len) {
  if (!arena || !str || len == SIZE_MAX) return NULL;
  char *dst = (char *)json_arena_alloc_fast(arena, len + 1U);
  if (!dst) return NULL;
  if (len > 0U) memcpy(dst, str, len);
  dst[len] = '\0';
  return dst;
}

static inline json_value_t *json_value_null_fast(json_arena_t *arena) {
  json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
  if (!v) return NULL;
  v->type = JSON_NULL;
  v->has_parent = false;
  v->flags = 0U;
  v->arena = arena;
  return v;
}

static inline json_value_t *json_value_bool_fast(json_arena_t *arena, bool val) {
  json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
  if (!v) return NULL;
  v->type = JSON_BOOL;
  v->has_parent = false;
  v->flags = 0U;
  v->arena = arena;
  v->data.bool_val = val;
  return v;
}

static inline json_value_t *json_value_string_copy_fast(json_arena_t *arena, const char *str,
                                                        size_t len) {
  if (!arena || !str || len > SIZE_MAX - sizeof(json_value_t) - 8U) return NULL;
  json_value_t *v =
      (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t) + len + 1U);
  if (!v) return NULL;
  char *dst = (char *)(v + 1);
  if (len > 0U) memcpy(dst, str, len);
  dst[len] = '\0';
  v->type = JSON_STRING;
  v->has_parent = false;
  v->flags = 0U;
  v->arena = arena;
  v->data.string_val.str = dst;
  v->data.string_val.len = len;
  return v;
}

static inline json_value_t *json_value_number_token_fast(json_arena_t *arena, double num,
                                                         const char *lex, size_t len,
                                                         uint8_t flags) {
  if (!arena || !lex || len > SIZE_MAX - sizeof(json_value_t) - 8U) return NULL;
  if (len == 1U && (unsigned char)(lex[0] - '0') <= 9U) {
    json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
    if (!v) return NULL;
    v->type = JSON_NUMBER;
    v->has_parent = false;
    v->flags = flags;
    v->arena = arena;
    v->data.number_val.value = num;
    v->data.number_val.lexeme = json_small_uint_lexemes[(unsigned char)(lex[0] - '0')];
    v->data.number_val.lexeme_len = 1U;
    return v;
  }
  if (len == 2U && (unsigned char)(lex[0] - '1') <= 8U &&
      (unsigned char)(lex[1] - '0') <= 9U) {
    unsigned int idx =
        (unsigned int)(lex[0] - '0') * 10U + (unsigned int)(lex[1] - '0');
    json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
    if (!v) return NULL;
    v->type = JSON_NUMBER;
    v->has_parent = false;
    v->flags = flags;
    v->arena = arena;
    v->data.number_val.value = num;
    v->data.number_val.lexeme = json_small_uint_lexemes[idx];
    v->data.number_val.lexeme_len = 2U;
    return v;
  }
  json_value_t *v =
      (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t) + len + 1U);
  if (!v) return NULL;
  char *dst = (char *)(v + 1);
  if (len > 0U) memcpy(dst, lex, len);
  dst[len] = '\0';
  v->type = JSON_NUMBER;
  v->has_parent = false;
  v->flags = flags;
  v->arena = arena;
  v->data.number_val.value = num;
  v->data.number_val.lexeme = dst;
  v->data.number_val.lexeme_len = len;
  return v;
}

json_value_t *json_value_new_arena(json_arena_t *arena, json_type_t type);
json_value_t *json_value_null_arena(json_arena_t *arena);
json_value_t *json_value_bool_arena(json_arena_t *arena, bool val);
json_value_t *json_value_number_arena(json_arena_t *arena, double val);
json_value_t *json_value_string_arena(json_arena_t *arena, const char *str, size_t len);
json_value_t *json_value_array_arena(json_arena_t *arena);
json_value_t *json_value_object_arena(json_arena_t *arena);

bool json_array_append_arena(json_arena_t *arena, json_value_t *arr, json_value_t *val);
bool json_object_set_arena(json_arena_t *arena, json_value_t *obj, const char *key, size_t key_len,
                           json_value_t *val);
bool json_object_set_arena_owned_key(json_arena_t *arena, json_value_t *obj, const char *key,
                                     size_t key_len, json_value_t *val);
bool json_object_build_index(json_arena_t *arena, json_value_t *obj);
size_t json_object_key_hash(const char *key, size_t key_len);
json_value_t *json_object_get_hashed_v(const json_value_t *obj, vstr key,
                                       size_t key_hash);

json_value_t *json_parse_document(const char *content, size_t len, json_arena_t *arena,
                                  char *err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* JSON_TYPES_H */
