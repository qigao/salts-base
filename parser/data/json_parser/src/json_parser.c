/**
 * @file json_parser.c
 * @brief JSON Parser Implementation with monotonic bump-slab arenas and SIMDe scanning
 */

#include <json_parser.h>
#include "json_grammar_gen.h"
#include "json_lexer.h"
#include "json_lexer_whitespace.h"
#include "json_types.h"
#include "json_unicode.h"
#include <core/fmt.h>
#include <core/scan.h>
#include <core/tstr.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads/threads.h>

#define MAX_ERROR_LEN 512
#define JSON_OBJECT_INDEX_THRESHOLD 16U
#define JSON_OBJECT_INDEX_MIN_CAPACITY 16U
static SALTS_THREAD_LOCAL char g_error[MAX_ERROR_LEN] = {0};

_Static_assert(sizeof(((json_value_t *)0)->data.object_val) <=
                   sizeof(((json_value_t *)0)->data.number_val),
               "object layout must not exceed number_val union arm");

const char json_small_uint_lexemes[100][4] = {
    "0",  "1",  "2",  "3",  "4",  "5",  "6",  "7",  "8",  "9",  "10", "11", "12", "13", "14",
    "15", "16", "17", "18", "19", "20", "21", "22", "23", "24", "25", "26", "27", "28", "29",
    "30", "31", "32", "33", "34", "35", "36", "37", "38", "39", "40", "41", "42", "43", "44",
    "45", "46", "47", "48", "49", "50", "51", "52", "53", "54", "55", "56", "57", "58", "59",
    "60", "61", "62", "63", "64", "65", "66", "67", "68", "69", "70", "71", "72", "73", "74",
    "75", "76", "77", "78", "79", "80", "81", "82", "83", "84", "85", "86", "87", "88", "89",
    "90", "91", "92", "93", "94", "95", "96", "97", "98", "99"};

/* ============================================================================
 * Monotonic Bump-Slab Arena Allocator (1 malloc for arena + initial slab)
 * ============================================================================ */

static void json_arena_destroy_self(json_arena_t *arena) {
  json_slab_t *embedded = (json_slab_t *)(arena + 1);
  json_slab_t *slab = arena->head;
  while (slab) {
    json_slab_t *next = slab->next;
    if (slab != embedded) {
      free(slab);
    }
    slab = next;
  }
  free(arena);
}

static bool json_arena_can_adopt(const json_arena_t *dst, const json_arena_t *src) {
  if (!dst || !src) return false;
  if (dst == src || src->parent != NULL) return false;

  for (const json_arena_t *parent = dst; parent; parent = parent->parent) {
    if (parent == src) return false;
  }
  return true;
}

static bool json_arena_adopt(json_arena_t *dst, json_arena_t *src) {
  if (!json_arena_can_adopt(dst, src)) return false;

  src->adopted_next = dst->adopted_head;
  src->parent = dst;
  dst->adopted_head = src;
  return true;
}

static json_arena_t *json_arena_alloc_block(size_t initial_cap) {
  initial_cap = (initial_cap + 7U) & ~((size_t)7U);
  if (initial_cap > SIZE_MAX - sizeof(json_arena_t) - offsetof(json_slab_t, data)) {
    return NULL;
  }

  json_arena_t *arena = (json_arena_t *)malloc(
      sizeof(json_arena_t) + offsetof(json_slab_t, data) + initial_cap);
  if (!arena) return NULL;

  json_slab_t *slab = (json_slab_t *)(arena + 1);
  slab->next = NULL;
  slab->capacity = initial_cap;
  slab->used = 0U;

  arena->head = slab;
  arena->current = slab;
  arena->next_slab_size = initial_cap;
  arena->used = 0U;
  arena->adopted_head = NULL;
  arena->adopted_next = NULL;
  arena->parent = NULL;
  return arena;
}

json_arena_t *json_arena_create(void) {
  return json_arena_alloc_block(JSON_BUILDER_ARENA_MIN_SIZE);
}

json_arena_t *json_arena_create_sized(size_t hint_size) {
  if (hint_size < JSON_BUILDER_ARENA_MIN_SIZE) hint_size = JSON_BUILDER_ARENA_MIN_SIZE;
  if (hint_size > JSON_POOL_MAX_SIZE) hint_size = JSON_POOL_MAX_SIZE;
  return json_arena_alloc_block(hint_size);
}

json_arena_t *json_arena_create_for_input(size_t input_len) {
  size_t cap;
  if (input_len <= 8192U) {
    cap = input_len * 8U + 256U;
  } else if (input_len <= 65536U) {
    cap = input_len * 4U + 256U;
  } else if (input_len <= JSON_POOL_MAX_SIZE - 20480U) {
    cap = input_len + 20480U;
  } else {
    cap = JSON_POOL_MAX_SIZE;
  }
  return json_arena_alloc_block(cap);
}

void *json_arena_alloc_slow(json_arena_t *arena, size_t aligned_size) {
  if (!arena || aligned_size == 0U ||
      aligned_size > SIZE_MAX - offsetof(json_slab_t, data)) {
    return NULL;
  }

  size_t new_cap = arena->next_slab_size <= JSON_POOL_MAX_SIZE / 2U
                       ? arena->next_slab_size * 2U
                       : JSON_POOL_MAX_SIZE;
  if (new_cap < aligned_size) new_cap = aligned_size;
  if (new_cap > SIZE_MAX - offsetof(json_slab_t, data)) return NULL;

  json_slab_t *slab = (json_slab_t *)malloc(offsetof(json_slab_t, data) + new_cap);
  if (!slab) return NULL;

  slab->next = NULL;
  slab->capacity = new_cap;
  slab->used = aligned_size;

  if (arena->current) {
    arena->current->next = slab;
  } else {
    arena->head = slab;
  }
  arena->current = slab;
  arena->next_slab_size = new_cap <= JSON_POOL_MAX_SIZE ? new_cap : JSON_POOL_MAX_SIZE;
  arena->used += aligned_size;
  return slab->data;
}

void *json_arena_alloc(json_arena_t *arena, size_t size) {
  return json_arena_alloc_fast(arena, size);
}

char *json_arena_strdup(json_arena_t *arena, const char *str, size_t len) {
  return json_arena_strdup_fast(arena, str, len);
}

void json_arena_free(json_arena_t *arena) {
  if (!arena) return;

  while (arena->parent) {
    arena = arena->parent;
  }

  /* Iterative worklist destruction avoids recursion overflow on deep builder chains. */
  json_arena_t *worklist = arena;
  arena->adopted_next = NULL;
  while (worklist) {
    json_arena_t *current = worklist;
    worklist = current->adopted_next;

    json_arena_t *child = current->adopted_head;
    while (child) {
      json_arena_t *next_child = child->adopted_next;
      child->parent = NULL;
      child->adopted_next = worklist;
      worklist = child;
      child = next_child;
    }
    json_arena_destroy_self(current);
  }
}

size_t json_arena_used(json_arena_t *arena) {
  if (!arena) return 0U;

  size_t total = 0U;
  for (const json_arena_t *cur = arena; cur;) {
    total += cur->used;
    if (cur->adopted_head) {
      cur = cur->adopted_head;
    } else {
      while (cur && cur != arena && !cur->adopted_next) {
        cur = cur->parent;
      }
      cur = (cur && cur != arena) ? cur->adopted_next : NULL;
    }
  }
  return total;
}

size_t json_arena_peak(json_arena_t *arena) { return json_arena_used(arena); }

/* ============================================================================
 * Value Construction & Contiguous Container Operations (Arena)
 * ============================================================================ */

json_value_t *json_value_new_arena(json_arena_t *arena, json_type_t type) {
  json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
  if (!v) return NULL;
  memset(v, 0, sizeof(json_value_t));
  v->type = type;
  v->arena = arena;
  return v;
}

json_value_t *json_value_null_arena(json_arena_t *arena) { return json_value_null_fast(arena); }

json_value_t *json_value_bool_arena(json_arena_t *arena, bool val) {
  return json_value_bool_fast(arena, val);
}

json_value_t *json_value_number_arena(json_arena_t *arena, double val) {
  json_value_t *v = (json_value_t *)json_arena_alloc_fast(arena, sizeof(json_value_t));
  if (!v) return NULL;
  v->type = JSON_NUMBER;
  v->has_parent = false;
  v->flags = 0U;
  v->arena = arena;
  v->data.number_val.value = val;
  v->data.number_val.lexeme = NULL;
  v->data.number_val.lexeme_len = 0U;
  return v;
}

json_value_t *json_value_string_arena(json_arena_t *arena, const char *str, size_t len) {
  return json_value_string_copy_fast(arena, str, len);
}

json_value_t *json_value_array_arena(json_arena_t *arena) {
  return json_value_new_arena(arena, JSON_ARRAY);
}

json_value_t *json_value_object_arena(json_arena_t *arena) {
  return json_value_new_arena(arena, JSON_OBJECT);
}

static bool json_arena_try_extend_in_place(json_arena_t *arena, void *ptr, size_t old_bytes,
                                           size_t new_bytes) {
  if (!arena || !arena->current || !ptr || new_bytes < old_bytes) return false;
  json_slab_t *slab = arena->current;
  size_t old_aligned = (old_bytes + 7U) & ~((size_t)7U);
  size_t new_aligned = (new_bytes + 7U) & ~((size_t)7U);
  if ((unsigned char *)ptr + old_aligned != slab->data + slab->used) return false;
  size_t extra = new_aligned - old_aligned;
  if (extra > slab->capacity - slab->used) return false;
  slab->used += extra;
  arena->used += extra;
  return true;
}

bool json_array_append_arena(json_arena_t *arena, json_value_t *arr, json_value_t *val) {
  if (!arena || !arr || arr->type != JSON_ARRAY || !val ||
      arr->data.array_val.count == UINT32_MAX) {
    return false;
  }

  uint32_t count = arr->data.array_val.count;
  uint32_t cap = arr->data.array_val.capacity;
  if (count == cap) {
    size_t new_cap = cap == 0U ? 4U : (cap > UINT32_MAX / 2U ? (size_t)UINT32_MAX : (size_t)cap * 2U);
    if (new_cap <= cap || new_cap > SIZE_MAX / sizeof(json_value_t *)) return false;

    size_t old_bytes = (size_t)cap * sizeof(json_value_t *);
    size_t new_bytes = new_cap * sizeof(json_value_t *);
    if (cap > 0U && json_arena_try_extend_in_place(arena, arr->data.array_val.items,
                                                   old_bytes, new_bytes)) {
      arr->data.array_val.capacity = (uint32_t)new_cap;
    } else {
      json_value_t **items = (json_value_t **)json_arena_alloc_fast(arena, new_bytes);
      if (!items) return false;
      if (count > 0U) {
        memcpy(items, arr->data.array_val.items, (size_t)count * sizeof(json_value_t *));
      }
      arr->data.array_val.items = items;
      arr->data.array_val.capacity = (uint32_t)new_cap;
    }
  }

  val->has_parent = true;
  arr->data.array_val.items[count] = val;
  arr->data.array_val.count = count + 1U;
  return true;
}

size_t json_object_key_hash(const char *key, size_t key_len) {
  const unsigned char *p = (const unsigned char *)key;
  uint64_t h = UINT64_C(0x9E3779B97F4A7C15) ^ ((uint64_t)key_len * UINT64_C(0xBF58476D1CE4E5B9));

  if (key_len >= 8U) {
    if (key_len <= 16U) {
      uint64_t lo, hi;
      memcpy(&lo, p, 8U);
      memcpy(&hi, p + key_len - 8U, 8U);
      h ^= lo;
      h *= UINT64_C(0xBF58476D1CE4E5B9);
      h ^= hi;
    } else {
      size_t rem = key_len;
      while (rem >= 8U) {
        uint64_t word;
        memcpy(&word, p, 8U);
        h ^= word;
        h *= UINT64_C(0x94D049BB133111EB);
        p += 8U;
        rem -= 8U;
      }
      if (rem > 0U) {
        uint64_t tail;
        memcpy(&tail, key + key_len - 8U, 8U);
        h ^= tail;
      }
    }
  } else if (key_len >= 4U) {
    uint32_t lo, hi;
    memcpy(&lo, p, 4U);
    memcpy(&hi, p + key_len - 4U, 4U);
    h ^= ((uint64_t)lo << 32U) | (uint64_t)hi;
  } else if (key_len > 0U) {
    h ^= ((uint64_t)p[0] << 16U) | ((uint64_t)p[key_len >> 1U] << 8U) |
         (uint64_t)p[key_len - 1U];
  }

  h ^= h >> 30U;
  h *= UINT64_C(0xBF58476D1CE4E5B9);
  h ^= h >> 27U;
  return (size_t)(h == 0U ? 1U : h);
}

static int json_object_index_capacity_for(size_t count, size_t *capacity) {
  size_t wanted;
  size_t value = JSON_OBJECT_INDEX_MIN_CAPACITY;
  if (!capacity || count > (SIZE_MAX - 1U) / 10U) return 0;
  wanted = (count * 10U) / 7U + 1U;
  while (value < wanted) {
    if (value > SIZE_MAX / 2U) return 0;
    value *= 2U;
  }
  *capacity = value;
  return 1;
}

static json_object_index_slot_t *json_object_index_find_slot_hashed(
    const json_value_t *obj, const char *key, size_t key_len, size_t hash) {
  const json_object_index_t *index = obj->data.object_val.index;
  if (!index || index->lookup_capacity == 0U || !key || hash == 0U || key_len > UINT32_MAX) {
    return NULL;
  }
  json_object_index_slot_t *slots = index->lookup;
  size_t capacity = index->lookup_capacity;
  size_t mask = capacity - 1U;
  uint32_t klen32 = (uint32_t)key_len;
  for (size_t i = 0U; i < capacity; ++i) {
    json_object_index_slot_t *slot = &slots[(hash + i) & mask];
    if (!slot->value) return NULL;
    if (slot->key_len == klen32 &&
        (klen32 == 0U || (slot->key[0] == key[0] && memcmp(slot->key, key, key_len) == 0))) {
      return slot;
    }
  }
  return NULL;
}

static int json_object_index_insert(json_object_index_slot_t *slots, size_t capacity,
                                    const char *key, size_t key_len, json_value_t *val,
                                    uint32_t member_idx, size_t *entry_count) {
  if (!slots || capacity == 0U || !key || !val || key_len > UINT32_MAX) {
    return 0;
  }
  size_t hash = json_object_key_hash(key, key_len);
  size_t mask = capacity - 1U;
  uint32_t klen32 = (uint32_t)key_len;
  for (size_t i = 0U; i < capacity; ++i) {
    json_object_index_slot_t *slot = &slots[(hash + i) & mask];
    if (!slot->value) {
      slot->key = key;
      slot->value = val;
      slot->key_len = klen32;
      slot->member_idx = member_idx;
      if (entry_count) ++(*entry_count);
      return 1;
    }
    /* Duplicate JSON members retain the first member, matching list lookup. */
    if (slot->key_len == klen32 && memcmp(slot->key, key, key_len) == 0) {
      return 1;
    }
  }
  return 0;
}

static void json_object_index_invalidate(json_value_t *obj) {
  obj->data.object_val.index = NULL;
}

static int json_object_index_rehash(json_arena_t *arena, json_value_t *obj,
                                    size_t capacity) {
  json_object_index_t *index = obj->data.object_val.index;
  if (!arena || !obj || obj->type != JSON_OBJECT || !index || capacity == 0U ||
      capacity > SIZE_MAX / sizeof(json_object_index_slot_t)) {
    return 0;
  }
  json_object_index_slot_t *slots = (json_object_index_slot_t *)json_arena_alloc_fast(
      arena, capacity * sizeof(json_object_index_slot_t));
  if (!slots) return 0;
  memset(slots, 0, capacity * sizeof(*slots));

  size_t entries = 0U;
  uint32_t count = obj->data.object_val.count;
  const json_member_t *members = obj->data.object_val.members;
  for (uint32_t i = 0U; i < count; ++i) {
    if (!json_object_index_insert(slots, capacity, members[i].key, members[i].key_len,
                                  members[i].value, i, &entries)) {
      return 0;
    }
  }
  index->lookup = slots;
  index->lookup_capacity = capacity;
  index->lookup_count = entries;
  return 1;
}

bool json_object_build_index(json_arena_t *arena, json_value_t *obj) {
  size_t capacity;
  size_t entries = 0U;

  if (!arena || !obj || obj->type != JSON_OBJECT) return false;
  uint32_t count = obj->data.object_val.count;
  if (count < JSON_OBJECT_INDEX_THRESHOLD) return true;
  if (obj->data.object_val.index) return true;
  if (!json_object_index_capacity_for(count, &capacity) ||
      capacity > SIZE_MAX / sizeof(json_object_index_slot_t)) {
    return false;
  }

  json_object_index_t *index =
      (json_object_index_t *)json_arena_alloc_fast(arena, sizeof(*index));
  json_object_index_slot_t *slots = (json_object_index_slot_t *)json_arena_alloc_fast(
      arena, capacity * sizeof(*slots));
  if (!index || !slots) return false;
  memset(slots, 0, capacity * sizeof(*slots));

  const json_member_t *members = obj->data.object_val.members;
  for (uint32_t i = 0U; i < count; ++i) {
    if (!json_object_index_insert(slots, capacity, members[i].key, members[i].key_len,
                                  members[i].value, i, &entries)) {
      return false;
    }
  }
  index->lookup = slots;
  index->lookup_capacity = capacity;
  index->lookup_count = entries;
  obj->data.object_val.index = index;
  return true;
}

static void json_object_index_append(json_arena_t *arena, json_value_t *obj,
                                     uint32_t member_idx) {
  json_object_index_t *index = obj->data.object_val.index;
  if (!arena || !obj) return;
  if (!index) {
    (void)json_object_build_index(arena, obj);
    return;
  }
  if (index->lookup_count == SIZE_MAX ||
      index->lookup_count + 1U > index->lookup_capacity - index->lookup_capacity / 4U) {
    if (index->lookup_capacity > SIZE_MAX / 2U ||
        !json_object_index_rehash(arena, obj, index->lookup_capacity * 2U)) {
      json_object_index_invalidate(obj);
    }
    return;
  }
  const json_member_t *m = &obj->data.object_val.members[member_idx];
  if (!json_object_index_insert(index->lookup, index->lookup_capacity, m->key, m->key_len,
                                m->value, member_idx, &index->lookup_count)) {
    json_object_index_invalidate(obj);
  }
}

static ptrdiff_t json_object_find_member_linear(const json_member_t *members, uint32_t count,
                                                const char *key, size_t key_len) {
  if (key_len == 0U) {
    for (uint32_t i = 0U; i < count; ++i) {
      if (members[i].key_len == 0U) return (ptrdiff_t)i;
    }
    return -1;
  }
  char first = key[0];
  char last = key[key_len - 1U];
  for (uint32_t i = 0U; i < count; ++i) {
    if (members[i].key_len == key_len && members[i].key[0] == first &&
        members[i].key[key_len - 1U] == last &&
        (key_len <= 2U || memcmp(members[i].key + 1U, key + 1U, key_len - 2U) == 0)) {
      return (ptrdiff_t)i;
    }
  }
  return -1;
}

static void json_object_prune_duplicate_keys(json_arena_t *arena, json_value_t *obj,
                                             uint32_t primary_idx) {
  json_member_t *members = obj->data.object_val.members;
  uint32_t count = obj->data.object_val.count;
  const char *pkey = members[primary_idx].key;
  size_t plen = members[primary_idx].key_len;
  uint32_t write = primary_idx + 1U;

  for (uint32_t read = primary_idx + 1U; read < count; ++read) {
    if (members[read].key_len == plen && memcmp(members[read].key, pkey, plen) == 0) {
      continue;
    }
    if (write != read) {
      members[write] = members[read];
    }
    ++write;
  }

  if (write < count) {
    obj->data.object_val.count = write;
    if (obj->data.object_val.index) {
      json_object_index_invalidate(obj);
      (void)json_object_build_index(arena, obj);
    }
  }
}

bool json_object_set_arena_owned_key(json_arena_t *arena, json_value_t *obj, const char *key,
                                     size_t key_len, json_value_t *val) {
  if (!arena || !obj || obj->type != JSON_OBJECT || !key || !val) return false;

  ptrdiff_t found = -1;
  json_object_index_slot_t *found_slot = NULL;
  if (obj->data.object_val.index && key_len <= UINT32_MAX) {
    found_slot = json_object_index_find_slot_hashed(
        obj, key, key_len, json_object_key_hash(key, key_len));
    if (found_slot) {
      found = (ptrdiff_t)found_slot->member_idx;
    }
  } else {
    found = json_object_find_member_linear(obj->data.object_val.members,
                                           obj->data.object_val.count, key, key_len);
  }

  if (found >= 0) {
    uint32_t idx = (uint32_t)found;
    obj->data.object_val.members[idx].value = val;
    if (found_slot) found_slot->value = val;
    val->has_parent = true;
    if (!obj->data.object_val.index ||
        obj->data.object_val.index->lookup_count < obj->data.object_val.count) {
      json_object_prune_duplicate_keys(arena, obj, idx);
    }
    return true;
  }

  uint32_t count = obj->data.object_val.count;
  uint32_t cap = obj->data.object_val.capacity;
  if (count == UINT32_MAX) return false;

  if (count == cap) {
    size_t new_cap = cap == 0U ? 4U : (cap > UINT32_MAX / 2U ? (size_t)UINT32_MAX : (size_t)cap * 2U);
    if (new_cap <= cap || new_cap > SIZE_MAX / sizeof(json_member_t)) return false;

    size_t old_bytes = (size_t)cap * sizeof(json_member_t);
    size_t new_bytes = new_cap * sizeof(json_member_t);
    if (cap > 0U && json_arena_try_extend_in_place(arena, obj->data.object_val.members,
                                                   old_bytes, new_bytes)) {
      obj->data.object_val.capacity = (uint32_t)new_cap;
    } else {
      json_member_t *members = (json_member_t *)json_arena_alloc_fast(arena, new_bytes);
      if (!members) return false;
      if (count > 0U) {
        memcpy(members, obj->data.object_val.members, (size_t)count * sizeof(json_member_t));
      }
      obj->data.object_val.members = members;
      obj->data.object_val.capacity = (uint32_t)new_cap;
    }
  }

  val->has_parent = true;
  obj->data.object_val.members[count].key = key;
  obj->data.object_val.members[count].key_len = key_len;
  obj->data.object_val.members[count].value = val;
  obj->data.object_val.count = count + 1U;

  if (obj->data.object_val.count >= JSON_OBJECT_INDEX_THRESHOLD) {
    json_object_index_append(arena, obj, count);
  }
  return true;
}

bool json_object_set_arena(json_arena_t *arena, json_value_t *obj, const char *key, size_t key_len,
                           json_value_t *val) {
  if (!arena || !obj || obj->type != JSON_OBJECT || !key || !val) return false;
  char *key_copy = json_arena_strdup_fast(arena, key, key_len);
  if (!key_copy) return false;
  return json_object_set_arena_owned_key(arena, obj, key_copy, key_len, val);
}

/* ============================================================================
 * Parser Entry Point
 * ============================================================================ */

json_value_t *json_parse(const char *content, size_t len) {
  if (!content || len == 0U) {
    fmt_text(g_error, sizeof(g_error), "Empty input");
    return NULL;
  }

  json_arena_t *arena = json_arena_create_for_input(len);
  if (!arena) {
    fmt_text(g_error, sizeof(g_error), "Failed to create arena");
    return NULL;
  }

  json_value_t *root = json_parse_document(content, len, arena, g_error, sizeof(g_error));
  if (!root) {
    json_arena_free(arena);
    return NULL;
  }

  g_error[0] = '\0';
  return root;
}

json_value_t *json_parse_file(const char *filename) {
  if (!filename) {
    fmt_text(g_error, sizeof(g_error), "NULL filename");
    return NULL;
  }

  FILE *f = fopen(filename, "rb");
  if (!f) {
    fmt(g_error, sizeof(g_error), "Cannot open file: {}", filename);
    return NULL;
  }

  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    fmt_text(g_error, sizeof(g_error), "Failed to seek file");
    return NULL;
  }
  long size = ftell(f);
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    fmt_text(g_error, sizeof(g_error), "Failed to seek file");
    return NULL;
  }

  if (size <= 0 || size > 100 * 1024 * 1024) {
    fclose(f);
    fmt(g_error, sizeof(g_error), "Invalid file size: {}", size);
    return NULL;
  }

  char *buf = (char *)malloc((size_t)size);
  if (!buf) {
    fclose(f);
    fmt_text(g_error, sizeof(g_error), "Memory allocation failed");
    return NULL;
  }

  size_t read = fread(buf, 1, (size_t)size, f);
  fclose(f);

  if (read != (size_t)size) {
    free(buf);
    fmt_text(g_error, sizeof(g_error), "Failed to read file");
    return NULL;
  }

  json_value_t *result = json_parse(buf, (size_t)size);
  free(buf);

  return result;
}

void json_free(json_value_t *value) {
  if (!value) return;
  json_arena_free(value->arena);
}

/* ============================================================================
 * Accessor Functions
 * ============================================================================ */

json_type_t json_type(const json_value_t *value) { return value ? value->type : JSON_NULL; }

bool json_is_null(const json_value_t *value) { return !value || value->type == JSON_NULL; }

bool json_bool(const json_value_t *value) {
  return value && value->type == JSON_BOOL ? value->data.bool_val : false;
}

double json_number(const json_value_t *value) {
  return value && value->type == JSON_NUMBER ? value->data.number_val.value : 0.0;
}

const char *json_number_text(const json_value_t *value, size_t *len) {
  if (len) *len = 0;
  if (!value || value->type != JSON_NUMBER || !value->data.number_val.lexeme) return NULL;
  if (len) *len = value->data.number_val.lexeme_len;
  return value->data.number_val.lexeme;
}

const char *json_string(const json_value_t *value) {
  return value && value->type == JSON_STRING ? value->data.string_val.str : NULL;
}

size_t json_string_len(const json_value_t *value) {
  return value && value->type == JSON_STRING ? value->data.string_val.len : 0;
}

vstr json_string_v(const json_value_t *value) {
  if (!value || value->type != JSON_STRING) return vstr_from_buf(NULL, 0);
  return vstr_from_buf(value->data.string_val.str, value->data.string_val.len);
}

size_t json_object_size(const json_value_t *obj) {
  return obj && obj->type == JSON_OBJECT ? obj->data.object_val.count : 0U;
}

const char *json_object_key(const json_value_t *obj, size_t index) {
  if (!obj || obj->type != JSON_OBJECT || index >= obj->data.object_val.count) return NULL;
  return obj->data.object_val.members[index].key;
}

size_t json_object_key_len(const json_value_t *obj, size_t index) {
  if (!obj || obj->type != JSON_OBJECT || index >= obj->data.object_val.count) return 0U;
  return obj->data.object_val.members[index].key_len;
}

vstr json_object_key_v(const json_value_t *obj, size_t index) {
  if (!obj || obj->type != JSON_OBJECT || index >= obj->data.object_val.count) {
    return vstr_from_buf(NULL, 0U);
  }
  const json_member_t *m = &obj->data.object_val.members[index];
  return vstr_from_buf(m->key, m->key_len);
}

json_value_t *json_object_value(const json_value_t *obj, size_t index) {
  if (!obj || obj->type != JSON_OBJECT || index >= obj->data.object_val.count) return NULL;
  return obj->data.object_val.members[index].value;
}

json_value_t *json_object_get(const json_value_t *obj, const char *key) {
  if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
  return json_object_get_v(obj, vstr_from_cstr(key));
}

json_value_t *json_object_get_v(const json_value_t *obj, vstr key) {
  if (!obj || obj->type != JSON_OBJECT || !key.data) return NULL;
  if (obj->data.object_val.index && key.len <= UINT32_MAX) {
    const json_object_index_slot_t *slot = json_object_index_find_slot_hashed(
        obj, key.data, key.len, json_object_key_hash(key.data, key.len));
    return slot ? slot->value : NULL;
  }
  ptrdiff_t idx = json_object_find_member_linear(
      obj->data.object_val.members, obj->data.object_val.count, key.data, key.len);
  return idx >= 0 ? obj->data.object_val.members[idx].value : NULL;
}

json_value_t *json_object_get_hashed_v(const json_value_t *obj, vstr key,
                                       size_t key_hash) {
  if (!obj || obj->type != JSON_OBJECT || !key.data) return NULL;
  if (obj->data.object_val.index && key.len <= UINT32_MAX) {
    const json_object_index_slot_t *slot =
        json_object_index_find_slot_hashed(obj, key.data, key.len, key_hash);
    return slot ? slot->value : NULL;
  }
  ptrdiff_t idx = json_object_find_member_linear(
      obj->data.object_val.members, obj->data.object_val.count, key.data, key.len);
  return idx >= 0 ? obj->data.object_val.members[idx].value : NULL;
}

size_t json_array_size(const json_value_t *arr) {
  return arr && arr->type == JSON_ARRAY ? arr->data.array_val.count : 0U;
}

json_value_t *json_array_get(const json_value_t *arr, size_t index) {
  if (!arr || arr->type != JSON_ARRAY || index >= arr->data.array_val.count) return NULL;
  return arr->data.array_val.items[index];
}

static int json_value_to_int_or_default(const json_value_t *v, int def) {
  if (!v || v->type != JSON_NUMBER) return def;
  double num = v->data.number_val.value;
  if (!isfinite(num) || num < (double)INT_MIN || num > (double)INT_MAX) return def;
  return (int)num;
}

int json_get_int(const json_value_t *obj, const char *key, int def) {
  return json_value_to_int_or_default(json_object_get(obj, key), def);
}

bool json_get_bool(const json_value_t *obj, const char *key, bool def) {
  json_value_t *v = json_object_get(obj, key);
  return v && v->type == JSON_BOOL ? v->data.bool_val : def;
}

double json_get_double(const json_value_t *obj, const char *key, double def) {
  json_value_t *v = json_object_get(obj, key);
  return v && v->type == JSON_NUMBER ? v->data.number_val.value : def;
}

const char *json_get_string(const json_value_t *obj, const char *key) {
  json_value_t *v = json_object_get(obj, key);
  return v && v->type == JSON_STRING ? v->data.string_val.str : NULL;
}

vstr json_get_string_v(const json_value_t *obj, const char *key) {
  json_value_t *v = json_object_get(obj, key);
  return json_string_v(v);
}

int json_get_int_v(const json_value_t *obj, vstr key, int def) {
  return json_value_to_int_or_default(json_object_get_v(obj, key), def);
}

bool json_get_bool_v(const json_value_t *obj, vstr key, bool def) {
  json_value_t *v = json_object_get_v(obj, key);
  return v && v->type == JSON_BOOL ? v->data.bool_val : def;
}

double json_get_double_v(const json_value_t *obj, vstr key, double def) {
  json_value_t *v = json_object_get_v(obj, key);
  return v && v->type == JSON_NUMBER ? v->data.number_val.value : def;
}

vstr json_get_string_vv(const json_value_t *obj, vstr key) {
  json_value_t *v = json_object_get_v(obj, key);
  return json_string_v(v);
}

const char *json_get_error(void) { return g_error[0] ? g_error : NULL; }

/* ============================================================================
 * Serializer (SIMDe-accelerated span escaping + contiguous iteration)
 * ============================================================================ */

typedef struct {
  char *data;
  size_t size;
  size_t capacity;
} json_buffer_t;

static bool json_buffer_init_for(json_buffer_t *buf, const json_value_t *value) {
  size_t initial = 256U;
  if (value && (value->type == JSON_ARRAY || value->type == JSON_OBJECT) && value->arena) {
    size_t hint = value->arena->used;
    if (hint > initial) {
      initial = hint > (1024U * 1024U) ? (1024U * 1024U) : hint;
    }
  }
  buf->capacity = initial;
  buf->size = 0U;
  buf->data = (char *)malloc(buf->capacity);
  return buf->data != NULL;
}

static bool json_buffer_grow(json_buffer_t *buf, size_t extra) {
  if (extra > SIZE_MAX - buf->size - 1U) return false;
  size_t needed = buf->size + extra + 1U;
  size_t new_cap = buf->capacity;
  while (new_cap < needed) {
    if (new_cap > SIZE_MAX / 2U) {
      new_cap = needed;
      break;
    }
    new_cap *= 2U;
  }
  char *new_data = (char *)realloc(buf->data, new_cap);
  if (!new_data) return false;
  buf->data = new_data;
  buf->capacity = new_cap;
  return true;
}

static inline bool json_buffer_reserve(json_buffer_t *buf, size_t extra) {
  if (extra <= buf->capacity - buf->size - 1U) return true;
  return json_buffer_grow(buf, extra);
}

static inline bool json_buffer_putc(json_buffer_t *buf, char c) {
  if (!json_buffer_reserve(buf, 1U)) return false;
  buf->data[buf->size++] = c;
  return true;
}

static inline bool json_buffer_append(json_buffer_t *buf, const char *str, size_t len) {
  if (!str && len > 0U) return false;
  if (!json_buffer_reserve(buf, len)) return false;
  if (len > 0U) memcpy(buf->data + buf->size, str, len);
  buf->size += len;
  return true;
}

static bool json_serialize_string(const char *str, size_t len, json_buffer_t *buf) {
  static const char hex[] = "0123456789abcdef";
  if (!str && len > 0U) return false;

  const char *p = str;
  const char *end = str ? str + len : NULL;
  const char *stop = (p && p < end) ? json_scan_unescaped_string_simde(p, end) : end;
  if (stop == end) {
    if (len > SIZE_MAX - 2U || !json_buffer_reserve(buf, len + 2U)) return false;
    char *dst = buf->data + buf->size;
    dst[0] = '"';
    if (len > 0U) memcpy(dst + 1U, str, len);
    dst[len + 1U] = '"';
    buf->size += len + 2U;
    return true;
  }

  if (!json_buffer_putc(buf, '"')) return false;
  for (;;) {
    if (stop > p) {
      if (!json_buffer_append(buf, p, (size_t)(stop - p))) return false;
      p = stop;
      if (p >= end) break;
    }

    unsigned char c = (unsigned char)*p++;
    switch (c) {
    case '"':
      if (!json_buffer_append(buf, "\\\"", 2U)) return false;
      break;
    case '\\':
      if (!json_buffer_append(buf, "\\\\", 2U)) return false;
      break;
    case '\b':
      if (!json_buffer_append(buf, "\\b", 2U)) return false;
      break;
    case '\f':
      if (!json_buffer_append(buf, "\\f", 2U)) return false;
      break;
    case '\n':
      if (!json_buffer_append(buf, "\\n", 2U)) return false;
      break;
    case '\r':
      if (!json_buffer_append(buf, "\\r", 2U)) return false;
      break;
    case '\t':
      if (!json_buffer_append(buf, "\\t", 2U)) return false;
      break;
    default: {
      char uesc[6] = {'\\', 'u', '0', '0', hex[(c >> 4U) & 0x0FU], hex[c & 0x0FU]};
      if (!json_buffer_append(buf, uesc, sizeof(uesc))) return false;
      break;
    }
    }
    if (p >= end) break;
    stop = json_scan_unescaped_string_simde(p, end);
  }
  return json_buffer_putc(buf, '"');
}

static bool json_serialize_number(const json_value_t *v, json_buffer_t *buf) {
  if (!isfinite(v->data.number_val.value)) return false;
  if (v->data.number_val.lexeme) {
    return json_buffer_append(buf, v->data.number_val.lexeme, v->data.number_val.lexeme_len);
  }
  char tmp[64];
  int len = snprintf(tmp, sizeof(tmp), "%.17g", v->data.number_val.value);
  if (len <= 0 || (size_t)len >= sizeof(tmp)) return false;
  return json_buffer_append(buf, tmp, (size_t)len);
}

static bool json_serialize_value_depth(const json_value_t *v, json_buffer_t *buf, unsigned depth) {
  if (!v) return json_buffer_append(buf, "null", 4U);
  if (depth > JSON_MAX_TRAVERSAL_DEPTH) return false;

  switch (v->type) {
  case JSON_NULL:
    return json_buffer_append(buf, "null", 4U);
  case JSON_BOOL:
    return v->data.bool_val ? json_buffer_append(buf, "true", 4U)
                            : json_buffer_append(buf, "false", 5U);
  case JSON_NUMBER:
    return json_serialize_number(v, buf);
  case JSON_STRING:
    return json_serialize_string(v->data.string_val.str, v->data.string_val.len, buf);
  case JSON_ARRAY: {
    uint32_t count = v->data.array_val.count;
    if (count == 0U) return json_buffer_append(buf, "[]", 2U);
    if (!json_buffer_putc(buf, '[')) return false;
    json_value_t *const *items = v->data.array_val.items;
    for (uint32_t i = 0U; i < count; ++i) {
      if (i > 0U && !json_buffer_putc(buf, ',')) return false;
      if (!json_serialize_value_depth(items[i], buf, depth + 1U)) return false;
    }
    return json_buffer_putc(buf, ']');
  }
  case JSON_OBJECT: {
    uint32_t count = v->data.object_val.count;
    if (count == 0U) return json_buffer_append(buf, "{}", 2U);
    if (!json_buffer_putc(buf, '{')) return false;
    const json_member_t *members = v->data.object_val.members;
    for (uint32_t i = 0U; i < count; ++i) {
      if (i > 0U && !json_buffer_putc(buf, ',')) return false;
      if (!json_serialize_string(members[i].key, members[i].key_len, buf)) return false;
      if (!json_buffer_putc(buf, ':')) return false;
      if (!json_serialize_value_depth(members[i].value, buf, depth + 1U)) return false;
    }
    return json_buffer_putc(buf, '}');
  }
  default:
    return false;
  }
}

char *json_serialize(const json_value_t *value, size_t *out_len) {
  json_buffer_t buf;
  if (!json_buffer_init_for(&buf, value)) return NULL;

  if (!json_serialize_value_depth(value, &buf, 0U)) {
    free(buf.data);
    return NULL;
  }

  buf.data[buf.size] = '\0';
  if (out_len) *out_len = buf.size;
  return buf.data;
}

static bool json_serialize_indent(json_buffer_t *buf, unsigned level) {
  size_t spaces = (size_t)level * 2U;
  if (spaces == 0U) return true;
  if (!json_buffer_reserve(buf, spaces)) return false;
  memset(buf->data + buf->size, ' ', spaces);
  buf->size += spaces;
  return true;
}

static bool json_serialize_pretty_value_ex(const json_value_t *v, json_buffer_t *buf,
                                           unsigned level, const char *newline,
                                           size_t newline_len) {
  if (!v) return json_buffer_append(buf, "null", 4U);
  if (level > JSON_MAX_TRAVERSAL_DEPTH) return false;

  switch (v->type) {
  case JSON_NULL:
    return json_buffer_append(buf, "null", 4U);
  case JSON_BOOL:
    return v->data.bool_val ? json_buffer_append(buf, "true", 4U)
                            : json_buffer_append(buf, "false", 5U);
  case JSON_NUMBER:
    return json_serialize_number(v, buf);
  case JSON_STRING:
    return json_serialize_string(v->data.string_val.str, v->data.string_val.len, buf);
  case JSON_ARRAY: {
    uint32_t count = v->data.array_val.count;
    if (count == 0U) return json_buffer_append(buf, "[]", 2U);

    if (!json_buffer_putc(buf, '[') || !json_buffer_append(buf, newline, newline_len))
      return false;
    json_value_t *const *items = v->data.array_val.items;
    for (uint32_t i = 0U; i < count; ++i) {
      if (!json_serialize_indent(buf, level + 1U) ||
          !json_serialize_pretty_value_ex(items[i], buf, level + 1U, newline, newline_len))
        return false;
      if (i + 1U < count && !json_buffer_putc(buf, ',')) return false;
      if (!json_buffer_append(buf, newline, newline_len)) return false;
    }
    if (!json_serialize_indent(buf, level)) return false;
    return json_buffer_putc(buf, ']');
  }
  case JSON_OBJECT: {
    uint32_t count = v->data.object_val.count;
    if (count == 0U) return json_buffer_append(buf, "{}", 2U);

    if (!json_buffer_putc(buf, '{') || !json_buffer_append(buf, newline, newline_len))
      return false;
    const json_member_t *members = v->data.object_val.members;
    for (uint32_t i = 0U; i < count; ++i) {
      if (!json_serialize_indent(buf, level + 1U) ||
          !json_serialize_string(members[i].key, members[i].key_len, buf) ||
          !json_buffer_append(buf, ": ", 2U) ||
          !json_serialize_pretty_value_ex(members[i].value, buf, level + 1U, newline, newline_len))
        return false;
      if (i + 1U < count && !json_buffer_putc(buf, ',')) return false;
      if (!json_buffer_append(buf, newline, newline_len)) return false;
    }
    if (!json_serialize_indent(buf, level)) return false;
    return json_buffer_putc(buf, '}');
  }
  default:
    return false;
  }
}

char *json_serialize_pretty(const json_value_t *value, size_t *out_len) {
  json_buffer_t buf;
  if (!json_buffer_init_for(&buf, value)) return NULL;

  if (!json_serialize_pretty_value_ex(value, &buf, 0U, "\n", 1U)) {
    free(buf.data);
    return NULL;
  }

  buf.data[buf.size] = '\0';
  if (out_len) *out_len = buf.size;
  return buf.data;
}

char *json_serialize_pretty_crlf(const json_value_t *value, size_t *out_len) {
  json_buffer_t buf;
  if (!json_buffer_init_for(&buf, value)) return NULL;

  if (!json_serialize_pretty_value_ex(value, &buf, 0U, "\r\n", 2U)) {
    free(buf.data);
    return NULL;
  }

  buf.data[buf.size] = '\0';
  if (out_len) *out_len = buf.size;
  return buf.data;
}

void json_serialize_free(char *str) { free(str); }

/* ============================================================================
 * Builder Implementation
 * ============================================================================ */

static json_value_t *json_create_root(json_type_t type) {
  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;

  json_value_t *value = json_value_new_arena(arena, type);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_object(void) { return json_create_root(JSON_OBJECT); }

json_value_t *json_create_array(void) { return json_create_root(JSON_ARRAY); }

json_value_t *json_create_string(const char *str) {
  return str ? json_create_string_n(str, strlen(str)) : NULL;
}

json_value_t *json_create_string_n(const char *str, size_t len) {
  if (!str) return NULL;
  size_t hint = len < JSON_BUILDER_ARENA_MIN_SIZE ? JSON_BUILDER_ARENA_MIN_SIZE
                                                  : sizeof(json_value_t) + len + 16U;
  json_arena_t *arena = json_arena_create_sized(hint);
  if (!arena) return NULL;
  json_value_t *value = json_value_string_copy_fast(arena, str, len);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_number(double num) {
  if (!isfinite(num)) {
    /* Non-finite builders retain no decimal lexeme so CSerde and serializers
     * observe them consistently and never emit non-RFC 'inf'/'nan' tokens. */
    json_arena_t *arena = json_arena_create();
    if (!arena) return NULL;
    json_value_t *value = json_value_number_arena(arena, num);
    if (!value) json_arena_free(arena);
    return value;
  }

  char text[64];
  int len = snprintf(text, sizeof(text), "%.17g", num);
  if (len <= 0 || (size_t)len >= sizeof(text)) return NULL;

  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;
  json_value_t *value = json_value_number_token_fast(arena, num, text, (size_t)len, 0U);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_int64(int64_t num) {
  char text[32];
  int len = snprintf(text, sizeof(text), "%lld", (long long)num);
  if (len <= 0 || (size_t)len >= sizeof(text)) return NULL;

  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;
  json_value_t *value = json_value_number_token_fast(
      arena, (double)num, text, (size_t)len, JSON_VALUE_FLAG_INT_LEXEME);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_uint64(uint64_t num) {
  char text[32];
  int len = snprintf(text, sizeof(text), "%llu", (unsigned long long)num);
  if (len <= 0 || (size_t)len >= sizeof(text)) return NULL;

  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;
  json_value_t *value = json_value_number_token_fast(
      arena, (double)num, text, (size_t)len, JSON_VALUE_FLAG_INT_LEXEME);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_bool(bool val) {
  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;
  json_value_t *value = json_value_bool_fast(arena, val);
  if (!value) json_arena_free(arena);
  return value;
}

json_value_t *json_create_null(void) {
  json_arena_t *arena = json_arena_create();
  if (!arena) return NULL;
  json_value_t *value = json_value_null_fast(arena);
  if (!value) json_arena_free(arena);
  return value;
}

static json_value_t *json_clone_into_arena(json_arena_t *arena, const json_value_t *value,
                                           unsigned depth) {
  if (!value || depth > JSON_MAX_TRAVERSAL_DEPTH) return NULL;

  switch (value->type) {
  case JSON_NULL:
    return json_value_null_fast(arena);
  case JSON_BOOL:
    return json_value_bool_fast(arena, value->data.bool_val);
  case JSON_NUMBER:
    if (value->data.number_val.lexeme) {
      return json_value_number_token_fast(arena, value->data.number_val.value,
                                          value->data.number_val.lexeme,
                                          value->data.number_val.lexeme_len, value->flags);
    }
    if (!isfinite(value->data.number_val.value)) {
      return json_value_number_arena(arena, value->data.number_val.value);
    } else {
      char text[64];
      int len = snprintf(text, sizeof(text), "%.17g", value->data.number_val.value);
      if (len <= 0 || (size_t)len >= sizeof(text)) return NULL;
      return json_value_number_token_fast(arena, value->data.number_val.value, text,
                                          (size_t)len, 0U);
    }
  case JSON_STRING:
    return json_value_string_copy_fast(
        arena, value->data.string_val.str ? value->data.string_val.str : "",
        value->data.string_val.len);
  case JSON_ARRAY: {
    uint32_t count = value->data.array_val.count;
    size_t header = (sizeof(json_value_t) + sizeof(void *) - 1U) & ~(sizeof(void *) - 1U);
    if ((size_t)count > (SIZE_MAX - header - 8U) / sizeof(json_value_t *)) return NULL;
    unsigned char *raw =
        (unsigned char *)json_arena_alloc_fast(arena, header + (size_t)count * sizeof(json_value_t *));
    if (!raw) return NULL;
    json_value_t *copy = (json_value_t *)raw;
    json_value_t **items = (json_value_t **)(raw + header);
    copy->type = JSON_ARRAY;
    copy->has_parent = false;
    copy->flags = 0U;
    copy->arena = arena;
    copy->data.array_val.items = items;
    copy->data.array_val.count = count;
    copy->data.array_val.capacity = count;
    for (uint32_t i = 0U; i < count; ++i) {
      json_value_t *child =
          json_clone_into_arena(arena, value->data.array_val.items[i], depth + 1U);
      if (!child) return NULL;
      child->has_parent = true;
      items[i] = child;
    }
    return copy;
  }
  case JSON_OBJECT: {
    uint32_t count = value->data.object_val.count;
    size_t header = (sizeof(json_value_t) + sizeof(void *) - 1U) & ~(sizeof(void *) - 1U);
    if ((size_t)count > (SIZE_MAX - header - 8U) / sizeof(json_member_t)) return NULL;
    unsigned char *raw =
        (unsigned char *)json_arena_alloc_fast(arena, header + (size_t)count * sizeof(json_member_t));
    if (!raw) return NULL;
    json_value_t *copy = (json_value_t *)raw;
    json_member_t *members = (json_member_t *)(raw + header);
    copy->type = JSON_OBJECT;
    copy->has_parent = false;
    copy->flags = 0U;
    copy->arena = arena;
    copy->data.object_val.members = members;
    copy->data.object_val.index = NULL;
    copy->data.object_val.count = count;
    copy->data.object_val.capacity = count;
    const json_member_t *src = value->data.object_val.members;
    for (uint32_t i = 0U; i < count; ++i) {
      char *key_copy = json_arena_strdup_fast(arena, src[i].key, src[i].key_len);
      json_value_t *child = json_clone_into_arena(arena, src[i].value, depth + 1U);
      if (!key_copy || !child) return NULL;
      child->has_parent = true;
      members[i].key = key_copy;
      members[i].key_len = src[i].key_len;
      members[i].value = child;
    }
    if (count >= JSON_OBJECT_INDEX_THRESHOLD) {
      (void)json_object_build_index(arena, copy);
    }
    return copy;
  }
  default:
    return NULL;
  }
}

json_value_t *json_clone(const json_value_t *value) {
  if (!value) return NULL;
  size_t hint = value->arena ? json_arena_used(value->arena) : JSON_BUILDER_ARENA_MIN_SIZE;
  json_arena_t *arena = json_arena_create_sized(hint);
  if (!arena) return NULL;

  json_value_t *copy = json_clone_into_arena(arena, value, 0U);
  if (!copy) {
    json_arena_free(arena);
    return NULL;
  }
  return copy;
}

static bool json_can_attach_child(const json_value_t *container, const json_value_t *val) {
  if (!container || !val || container == val || val->has_parent) return false;
  return json_arena_can_adopt(container->arena, val->arena);
}

bool json_object_add_n(json_value_t *obj, const char *key, size_t key_len, json_value_t *val) {
  if (!obj || obj->type != JSON_OBJECT || !key || !val || !json_can_attach_child(obj, val))
    return false;

  char *key_copy = json_arena_strdup_fast(obj->arena, key, key_len);
  if (!key_copy) return false;

  if (!json_object_set_arena_owned_key(obj->arena, obj, key_copy, key_len, val)) return false;
  return json_arena_adopt(obj->arena, val->arena);
}

bool json_object_add_checked(json_value_t *obj, const char *key, json_value_t *val) {
  return key ? json_object_add_n(obj, key, strlen(key), val) : false;
}

bool json_array_add_checked(json_value_t *arr, json_value_t *val) {
  if (!arr || arr->type != JSON_ARRAY || !val || !json_can_attach_child(arr, val))
    return false;

  if (!json_array_append_arena(arr->arena, arr, val)) return false;
  return json_arena_adopt(arr->arena, val->arena);
}

bool json_object_set_string(json_value_t *obj, const char *key, const char *val) {
  if (!obj || obj->type != JSON_OBJECT || !key || !val) return false;
  json_value_t *v = json_value_string_arena(obj->arena, val, strlen(val));
  return v ? json_object_set_arena(obj->arena, obj, key, strlen(key), v) : false;
}

bool json_object_set_number(json_value_t *obj, const char *key, double val) {
  if (!obj || obj->type != JSON_OBJECT || !key) return false;
  json_value_t *v = json_value_number_arena(obj->arena, val);
  return v ? json_object_set_arena(obj->arena, obj, key, strlen(key), v) : false;
}

bool json_object_set_bool(json_value_t *obj, const char *key, bool val) {
  if (!obj || obj->type != JSON_OBJECT || !key) return false;
  json_value_t *v = json_value_bool_arena(obj->arena, val);
  return v ? json_object_set_arena(obj->arena, obj, key, strlen(key), v) : false;
}

bool json_object_set_null(json_value_t *obj, const char *key) {
  if (!obj || obj->type != JSON_OBJECT || !key) return false;
  json_value_t *v = json_value_null_arena(obj->arena);
  return v ? json_object_set_arena(obj->arena, obj, key, strlen(key), v) : false;
}

/* ============================================================================
 * SAX/Stream Parser - zero-copy slice execution + O(N) incremental resume
 * ============================================================================ */

typedef enum {
  SAX_STATE_VALUE,
  SAX_STATE_OBJECT_KEY,
  SAX_STATE_OBJECT_COLON,
  SAX_STATE_OBJECT_VALUE,
  SAX_STATE_OBJECT_COMMA,
  SAX_STATE_ARRAY_VALUE,
  SAX_STATE_ARRAY_COMMA
} sax_state_t;

#define SAX_MAX_DEPTH 256

struct json_sax_parser_s {
  json_sax_handler_t handler;
  int (*on_number_raw)(void *ctx, const char *val, size_t len);
  void *ctx;
  sax_state_t state_stack[SAX_MAX_DEPTH];
  int depth;
  sax_state_t state;
  bool root_seen;
  bool done;
  bool failed;
  bool finished;
  size_t string_scan_offset;
  bool string_has_escape;
  tstr buffer;
  size_t pos;
  tstr scratch;
  char error[MAX_ERROR_LEN];
};

static void json_sax_set_error(json_sax_parser_t *parser, const char *fmt_str, ...) {
  if (!parser) {
    va_list ap;
    va_start(ap, fmt_str);
    vsnprintf(g_error, sizeof(g_error), fmt_str, ap);
    va_end(ap);
    return;
  }

  va_list ap;
  va_start(ap, fmt_str);
  vsnprintf(parser->error, sizeof(parser->error), fmt_str, ap);
  va_end(ap);
  parser->failed = true;
}

static bool json_sax_is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static bool json_sax_is_delim(char c) {
  return json_sax_is_ws(c) || c == ',' || c == ']' || c == '}';
}

static bool json_sax_is_hex4(const char *src) {
  for (int i = 0; i < 4; ++i) {
    char c = src[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

static int sax_unescape_to_buffer(json_sax_parser_t *parser, const char *src, size_t len,
                                  const char **out, size_t *out_len) {
  if (!parser || !out || !out_len) return -1;

  if (!parser->scratch) {
    parser->scratch = tstr_new_len(NULL, len);
  } else {
    tstr_clear(parser->scratch);
    tstr next = tstr_reserve(parser->scratch, len);
    if (!next) {
      json_sax_set_error(parser, "Out of memory");
      return -1;
    }
    parser->scratch = next;
  }
  if (!parser->scratch) {
    json_sax_set_error(parser, "Out of memory");
    return -1;
  }

  char *buf = parser->scratch;
  size_t j = 0;
  size_t i = 0;
  const char *end = src + len;
  while (i < len) {
    const char *slash = scan_to_char(src + i, end, '\\');
    size_t plain = (size_t)(slash - (src + i));
    if (plain > 0U) {
      memcpy(buf + j, src + i, plain);
      j += plain;
      i += plain;
    }
    if (i >= len) break;

    if (i + 1U >= len) {
      json_sax_set_error(parser, "Incomplete escape sequence");
      return -1;
    }
    ++i;
    switch (src[i]) {
    case '"':  buf[j++] = '"';  ++i; break;
    case '\\': buf[j++] = '\\'; ++i; break;
    case '/':  buf[j++] = '/';  ++i; break;
    case 'b':  buf[j++] = '\b'; ++i; break;
    case 'f':  buf[j++] = '\f'; ++i; break;
    case 'n':  buf[j++] = '\n'; ++i; break;
    case 'r':  buf[j++] = '\r'; ++i; break;
    case 't':  buf[j++] = '\t'; ++i; break;
    case 'u': {
      size_t escape = i - 1U;
      uint32_t codepoint = 0;
      if (!json_unicode_decode_escape(src, len, &escape, &codepoint)) {
        json_sax_set_error(parser, "Invalid Unicode surrogate pair");
        return -1;
      }
      j += json_unicode_append_utf8(buf + j, codepoint);
      i = escape;
      break;
    }
    default:
      buf[j++] = src[i++];
      break;
    }
  }
  if (!tstr_set_len_checked(parser->scratch, j)) {
    json_sax_set_error(parser, "Out of memory");
    return -1;
  }
  *out = parser->scratch;
  *out_len = j;
  return 0;
}

static int json_sax_emit_string(json_sax_parser_t *parser, const json_token_t *token, bool is_key) {
  const char *value = token->value;
  size_t len = token->length;

  if (token->has_escape &&
      sax_unescape_to_buffer(parser, token->value, token->length, &value, &len) != 0) {
    return -1;
  }

  if (is_key) {
    if (parser->handler.on_object_key &&
        parser->handler.on_object_key(parser->ctx, value, len) != 0) {
      json_sax_set_error(parser, "SAX callback failed");
      return -1;
    }
  } else if (parser->handler.on_string && parser->handler.on_string(parser->ctx, value, len) != 0) {
    json_sax_set_error(parser, "SAX callback failed");
    return -1;
  }
  return 0;
}

static void json_sax_mark_value_complete(json_sax_parser_t *parser) {
  if (parser->state == SAX_STATE_OBJECT_VALUE) {
    parser->state = SAX_STATE_OBJECT_COMMA;
  } else if (parser->state == SAX_STATE_ARRAY_VALUE) {
    parser->state = SAX_STATE_ARRAY_COMMA;
  } else {
    parser->root_seen = true;
    parser->done = true;
  }
}

static int json_sax_after_container_end(json_sax_parser_t *parser) {
  parser->state = (parser->depth > 0) ? parser->state_stack[--parser->depth] : SAX_STATE_VALUE;
  if (parser->depth == 0 && parser->state == SAX_STATE_VALUE) {
    parser->root_seen = true;
    parser->done = true;
  }
  return 0;
}

static int json_sax_push_container(json_sax_parser_t *parser, sax_state_t next_state) {
  if (parser->depth >= SAX_MAX_DEPTH) {
    json_sax_set_error(parser, "Max depth exceeded");
    return -1;
  }
  parser->state_stack[parser->depth++] =
      (parser->state == SAX_STATE_OBJECT_VALUE)  ? SAX_STATE_OBJECT_COMMA
      : (parser->state == SAX_STATE_ARRAY_VALUE) ? SAX_STATE_ARRAY_COMMA
                                                 : SAX_STATE_VALUE;
  parser->root_seen = true;
  parser->state = next_state;
  return 0;
}

static int json_sax_process_token(json_sax_parser_t *parser, const json_token_t *token) {
  if (parser->done) {
    json_sax_set_error(parser, "Unexpected data after JSON value");
    return -1;
  }

  switch (parser->state) {
  case SAX_STATE_VALUE:
  case SAX_STATE_OBJECT_VALUE:
  case SAX_STATE_ARRAY_VALUE:
    switch (token->type) {
    case JSON_TOKEN_NULL:
      if (parser->handler.on_null && parser->handler.on_null(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      json_sax_mark_value_complete(parser);
      break;

    case JSON_TOKEN_TRUE:
      if (parser->handler.on_bool && parser->handler.on_bool(parser->ctx, true) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      json_sax_mark_value_complete(parser);
      break;

    case JSON_TOKEN_FALSE:
      if (parser->handler.on_bool && parser->handler.on_bool(parser->ctx, false) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      json_sax_mark_value_complete(parser);
      break;

    case JSON_TOKEN_NUMBER:
      if ((parser->on_number_raw &&
           parser->on_number_raw(parser->ctx, token->value, token->length) != 0) ||
          (!parser->on_number_raw && parser->handler.on_number &&
           parser->handler.on_number(parser->ctx, token->num_value) != 0)) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      json_sax_mark_value_complete(parser);
      break;

    case JSON_TOKEN_STRING:
      if (json_sax_emit_string(parser, token, false) != 0) return -1;
      json_sax_mark_value_complete(parser);
      break;

    case JSON_TOKEN_LBRACE:
      if (parser->handler.on_object_start && parser->handler.on_object_start(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      return json_sax_push_container(parser, SAX_STATE_OBJECT_KEY);

    case JSON_TOKEN_LBRACKET:
      if (parser->handler.on_array_start && parser->handler.on_array_start(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      return json_sax_push_container(parser, SAX_STATE_ARRAY_VALUE);

    case JSON_TOKEN_RBRACKET:
      if (parser->state == SAX_STATE_ARRAY_VALUE) {
        if (parser->handler.on_array_end && parser->handler.on_array_end(parser->ctx) != 0) {
          json_sax_set_error(parser, "SAX callback failed");
          return -1;
        }
        return json_sax_after_container_end(parser);
      }
      json_sax_set_error(parser, "Unexpected ]");
      return -1;

    case JSON_TOKEN_RBRACE:
      if (parser->state == SAX_STATE_OBJECT_VALUE) {
        json_sax_set_error(parser, "Expected value before }");
        return -1;
      }
      json_sax_set_error(parser, "Unexpected }");
      return -1;

    default:
      json_sax_set_error(parser, "Unexpected token in value context");
      return -1;
    }
    break;

  case SAX_STATE_OBJECT_KEY:
    if (token->type == JSON_TOKEN_STRING) {
      if (json_sax_emit_string(parser, token, true) != 0) return -1;
      parser->state = SAX_STATE_OBJECT_COLON;
    } else if (token->type == JSON_TOKEN_RBRACE) {
      if (parser->handler.on_object_end && parser->handler.on_object_end(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      return json_sax_after_container_end(parser);
    } else {
      json_sax_set_error(parser, "Expected string key or }");
      return -1;
    }
    break;

  case SAX_STATE_OBJECT_COLON:
    if (token->type == JSON_TOKEN_COLON) {
      parser->state = SAX_STATE_OBJECT_VALUE;
    } else {
      json_sax_set_error(parser, "Expected :");
      return -1;
    }
    break;

  case SAX_STATE_OBJECT_COMMA:
    if (token->type == JSON_TOKEN_COMMA) {
      parser->state = SAX_STATE_OBJECT_KEY;
    } else if (token->type == JSON_TOKEN_RBRACE) {
      if (parser->handler.on_object_end && parser->handler.on_object_end(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      return json_sax_after_container_end(parser);
    } else {
      json_sax_set_error(parser, "Expected , or }");
      return -1;
    }
    break;

  case SAX_STATE_ARRAY_COMMA:
    if (token->type == JSON_TOKEN_COMMA) {
      parser->state = SAX_STATE_ARRAY_VALUE;
    } else if (token->type == JSON_TOKEN_RBRACKET) {
      if (parser->handler.on_array_end && parser->handler.on_array_end(parser->ctx) != 0) {
        json_sax_set_error(parser, "SAX callback failed");
        return -1;
      }
      return json_sax_after_container_end(parser);
    } else {
      json_sax_set_error(parser, "Expected , or ]");
      return -1;
    }
    break;
  }
  return 0;
}

static int json_sax_parse_number_token(const char *start, size_t len, double *out) {
  return json_parse_number_fast(start, len, out, NULL);
}

static int json_sax_scan_number(json_sax_parser_t *parser, json_token_t *token, bool final,
                                const char *base, size_t len, size_t *pos_io) {
  size_t start = *pos_io;
  size_t i = start;

  if (i < len && base[i] == '-') {
    ++i;
    if (i == len) return final ? (json_sax_set_error(parser, "Invalid number"), -1) : 0;
  }

  if (i >= len) return final ? (json_sax_set_error(parser, "Invalid number"), -1) : 0;

  if (base[i] == '0') {
    ++i;
    if (i < len && base[i] >= '0' && base[i] <= '9') {
      json_sax_set_error(parser, "Invalid number");
      return -1;
    }
  } else if (base[i] >= '1' && base[i] <= '9') {
    do {
      ++i;
    } while (i < len && base[i] >= '0' && base[i] <= '9');
  } else {
    json_sax_set_error(parser, "Invalid number");
    return -1;
  }

  if (i < len && base[i] == '.') {
    ++i;
    if (i == len) return final ? (json_sax_set_error(parser, "Invalid number"), -1) : 0;
    if (base[i] < '0' || base[i] > '9') {
      json_sax_set_error(parser, "Invalid number");
      return -1;
    }
    do {
      ++i;
    } while (i < len && base[i] >= '0' && base[i] <= '9');
  }

  if (i < len && (base[i] == 'e' || base[i] == 'E')) {
    ++i;
    if (i == len) return final ? (json_sax_set_error(parser, "Invalid number"), -1) : 0;
    if (base[i] == '+' || base[i] == '-') {
      ++i;
      if (i == len) return final ? (json_sax_set_error(parser, "Invalid number"), -1) : 0;
    }
    if (base[i] < '0' || base[i] > '9') {
      json_sax_set_error(parser, "Invalid number");
      return -1;
    }
    do {
      ++i;
    } while (i < len && base[i] >= '0' && base[i] <= '9');
  }

  if (i == len && !final) return 0;
  if (i < len && !json_sax_is_delim(base[i])) {
    json_sax_set_error(parser, "Invalid number terminator");
    return -1;
  }

  token->type = JSON_TOKEN_NUMBER;
  token->value = base + start;
  token->length = i - start;
  token->has_escape = 0;
  token->num_value = 0.0;
  if (!parser->on_number_raw && parser->handler.on_number &&
      json_sax_parse_number_token(token->value, token->length, &token->num_value) != 0) {
    json_sax_set_error(parser, "Invalid number");
    return -1;
  }
  *pos_io = i;
  return 1;
}

static int json_sax_scan_string(json_sax_parser_t *parser, json_token_t *token, bool final,
                                const char *base, size_t len, size_t *pos_io) {
  size_t start = *pos_io;
  size_t resume = parser->string_scan_offset > 0U ? parser->string_scan_offset : 1U;
  size_t i = start + resume;
  bool has_escape = parser->string_has_escape;
  const char *end = base + len;

  while (i < len) {
    const char *stop = json_scan_unescaped_string_simde(base + i, end);
    i = (size_t)(stop - base);
    if (i >= len) break;

    unsigned char c = (unsigned char)base[i];
    if (c == '"') {
      token->type = JSON_TOKEN_STRING;
      token->value = base + start + 1U;
      token->length = i - start - 1U;
      token->num_value = 0.0;
      token->has_escape = has_escape ? 1 : 0;
      *pos_io = i + 1U;
      parser->string_scan_offset = 0U;
      parser->string_has_escape = false;
      return 1;
    }
    if (c == '\\') {
      size_t escape_pos = i;
      has_escape = true;
      ++i;
      if (i == len) {
        if (final) {
          json_sax_set_error(parser, "Incomplete escape sequence");
          return -1;
        }
        parser->string_scan_offset = escape_pos - start;
        parser->string_has_escape = true;
        return 0;
      }
      switch (base[i]) {
      case '"':
      case '\\':
      case '/':
      case 'b':
      case 'f':
      case 'n':
      case 'r':
      case 't':
        ++i;
        break;
      case 'u':
        if (len - i < 5U) {
          if (final) {
            json_sax_set_error(parser, "Incomplete unicode escape");
            return -1;
          }
          parser->string_scan_offset = escape_pos - start;
          parser->string_has_escape = true;
          return 0;
        }
        if (!json_sax_is_hex4(base + i + 1U)) {
          json_sax_set_error(parser, "Invalid unicode escape");
          return -1;
        }
        i += 5U;
        break;
      default:
        json_sax_set_error(parser, "Invalid escape sequence");
        return -1;
      }
    } else {
      json_sax_set_error(parser, "Invalid control character in string");
      return -1;
    }
  }

  if (final) {
    json_sax_set_error(parser, "Unterminated string");
    return -1;
  }
  parser->string_scan_offset = i - start;
  parser->string_has_escape = has_escape;
  return 0;
}

static int json_sax_scan_literal(json_sax_parser_t *parser, json_token_t *token, bool final,
                                 const char *base, size_t len, size_t *pos_io,
                                 const char *literal, size_t literal_len, int token_type) {
  size_t start = *pos_io;
  size_t available = len - start;
  size_t cmp_len = available < literal_len ? available : literal_len;

  if (memcmp(base + start, literal, cmp_len) != 0) {
    json_sax_set_error(parser, "Unexpected character '%c'", base[start]);
    return -1;
  }
  if (available < literal_len)
    return final ? (json_sax_set_error(parser, "Incomplete literal"), -1) : 0;
  if (start + literal_len < len && !json_sax_is_delim(base[start + literal_len])) {
    json_sax_set_error(parser, "Invalid literal terminator");
    return -1;
  }

  token->type = token_type;
  token->value = base + start;
  token->length = literal_len;
  token->num_value = 0.0;
  token->has_escape = 0;
  *pos_io = start + literal_len;
  return 1;
}

static int json_sax_next_token_slice(json_sax_parser_t *parser, json_token_t *token, bool final,
                                     const char *base, size_t len, size_t *pos_io) {
  const char *p = base + *pos_io;
  const char *end = base + len;

  p = json_skip_rfc_whitespace_simde(p, end);
  *pos_io = (size_t)(p - base);
  if (*pos_io >= len) return 0;

  char ch = base[*pos_io];
  switch (ch) {
  case '{':
    token->type = JSON_TOKEN_LBRACE;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case '}':
    token->type = JSON_TOKEN_RBRACE;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case '[':
    token->type = JSON_TOKEN_LBRACKET;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case ']':
    token->type = JSON_TOKEN_RBRACKET;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case ':':
    token->type = JSON_TOKEN_COLON;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case ',':
    token->type = JSON_TOKEN_COMMA;
    token->value = base + *pos_io;
    token->length = 1U;
    token->num_value = 0.0;
    token->has_escape = 0;
    ++(*pos_io);
    return 1;
  case '"':
    return json_sax_scan_string(parser, token, final, base, len, pos_io);
  case 't':
    return json_sax_scan_literal(parser, token, final, base, len, pos_io, "true", 4U,
                                 JSON_TOKEN_TRUE);
  case 'f':
    return json_sax_scan_literal(parser, token, final, base, len, pos_io, "false", 5U,
                                 JSON_TOKEN_FALSE);
  case 'n':
    return json_sax_scan_literal(parser, token, final, base, len, pos_io, "null", 4U,
                                 JSON_TOKEN_NULL);
  default:
    if (ch == '-' || (ch >= '0' && ch <= '9'))
      return json_sax_scan_number(parser, token, final, base, len, pos_io);
    if ((unsigned char)ch >= 0x20U && (unsigned char)ch < 0x7FU) {
      json_sax_set_error(parser, "Unexpected character '%c'", ch);
    } else {
      json_sax_set_error(parser, "Unexpected character 0x%02x", (unsigned int)(unsigned char)ch);
    }
    return -1;
  }
}

static int json_sax_run_slice(json_sax_parser_t *parser, const char *base, size_t len,
                              bool final, size_t *pos_io) {
  json_token_t token;
  int result;

  while ((result = json_sax_next_token_slice(parser, &token, final, base, len, pos_io)) > 0) {
    if (json_sax_process_token(parser, &token) != 0) {
      return -1;
    }
  }
  return result < 0 ? -1 : 0;
}

static void json_sax_compact_buffer(json_sax_parser_t *parser) {
  size_t len = tstr_len(parser->buffer);
  if (!parser->buffer || parser->pos == 0U) return;
  if (parser->pos >= len) {
    tstr_clear(parser->buffer);
    parser->pos = 0U;
    return;
  }

  size_t remaining = len - parser->pos;
  memmove(parser->buffer, parser->buffer + parser->pos, remaining);
  (void)tstr_set_len_checked(parser->buffer, remaining);
  parser->pos = 0U;
}

static void json_sax_parser_init_handlers(json_sax_parser_t *parser,
                                          const json_sax_handler_t *handler,
                                          const json_sax_handler_raw_t *raw_handler,
                                          void *ctx) {
  memset(parser, 0, sizeof(*parser));
  if (handler != NULL) {
    parser->handler = *handler;
  } else {
    parser->handler.on_null = raw_handler->on_null;
    parser->handler.on_bool = raw_handler->on_bool;
    parser->handler.on_string = raw_handler->on_string;
    parser->handler.on_object_start = raw_handler->on_object_start;
    parser->handler.on_object_key = raw_handler->on_object_key;
    parser->handler.on_object_end = raw_handler->on_object_end;
    parser->handler.on_array_start = raw_handler->on_array_start;
    parser->handler.on_array_end = raw_handler->on_array_end;
    parser->on_number_raw = raw_handler->on_number;
  }
  parser->ctx = ctx;
  parser->state = SAX_STATE_VALUE;
}

static json_sax_parser_t *json_sax_parser_create_common(
    const json_sax_handler_t *handler, const json_sax_handler_raw_t *raw_handler, void *ctx) {
  if ((handler == NULL) == (raw_handler == NULL)) {
    fmt_text(g_error, sizeof(g_error), "Invalid arguments");
    return NULL;
  }

  json_sax_parser_t *parser = (json_sax_parser_t *)malloc(sizeof(*parser));
  if (!parser) {
    fmt_text(g_error, sizeof(g_error), "Out of memory");
    return NULL;
  }

  json_sax_parser_init_handlers(parser, handler, raw_handler, ctx);
  parser->buffer = tstr_new();
  if (!parser->buffer) {
    free(parser);
    fmt_text(g_error, sizeof(g_error), "Out of memory");
    return NULL;
  }
  return parser;
}

json_sax_parser_t *json_sax_parser_create(const json_sax_handler_t *handler, void *ctx) {
  return json_sax_parser_create_common(handler, NULL, ctx);
}

json_sax_parser_t *json_sax_parser_create_raw(const json_sax_handler_raw_t *handler, void *ctx) {
  return json_sax_parser_create_common(NULL, handler, ctx);
}

int json_sax_parser_feed(json_sax_parser_t *parser, const char *data, size_t len) {
  if (!parser || (!data && len > 0U)) {
    if (parser) json_sax_set_error(parser, "Invalid arguments");
    else fmt_text(g_error, sizeof(g_error), "Invalid arguments");
    return -1;
  }
  if (parser->failed) return -1;
  if (parser->finished) {
    json_sax_set_error(parser, "Parser already finished");
    return -1;
  }
  if (len == 0U) return 0;

  /* Zero-copy fast path: when no partial token is buffered, scan directly out
   * of the caller chunk and only buffer any trailing incomplete token tail. */
  if (tstr_len(parser->buffer) == 0U) {
    size_t consumed = 0U;
    if (json_sax_run_slice(parser, data, len, false, &consumed) != 0) {
      return -1;
    }
    if (consumed < len) {
      tstr next = tstr_cat_len(parser->buffer, data + consumed, len - consumed);
      if (!next) {
        json_sax_set_error(parser, "Out of memory");
        return -1;
      }
      parser->buffer = next;
      parser->pos = 0U;
    }
    return 0;
  }

  tstr next = tstr_cat_len(parser->buffer, data, len);
  if (!next) {
    json_sax_set_error(parser, "Out of memory");
    return -1;
  }
  parser->buffer = next;

  int rc = json_sax_run_slice(parser, parser->buffer, tstr_len(parser->buffer), false,
                              &parser->pos);
  json_sax_compact_buffer(parser);
  return rc;
}

int json_sax_parser_finish(json_sax_parser_t *parser) {
  if (!parser) {
    fmt_text(g_error, sizeof(g_error), "Invalid arguments");
    return -1;
  }
  if (parser->failed) return -1;
  if (parser->finished) {
    json_sax_set_error(parser, "Parser already finished");
    return -1;
  }

  parser->finished = true;
  const char *base = parser->buffer ? parser->buffer : "";
  size_t len = tstr_len(parser->buffer);
  int rc = json_sax_run_slice(parser, base, len, true, &parser->pos);
  json_sax_compact_buffer(parser);
  if (rc != 0) return -1;

  if (!parser->done) {
    if (!parser->root_seen) {
      json_sax_set_error(parser, "Expected JSON value");
    } else {
      json_sax_set_error(parser, "Unclosed object or array");
    }
    return -1;
  }
  return 0;
}

const char *json_sax_parser_error(const json_sax_parser_t *parser) {
  if (!parser) return json_get_error();
  return parser->failed && parser->error[0] ? parser->error : NULL;
}

void json_sax_parser_destroy(json_sax_parser_t *parser) {
  if (!parser) return;
  tstr_free(parser->buffer);
  tstr_free(parser->scratch);
  free(parser);
}

static int json_parse_sax_oneshot(const char *content, size_t len,
                                  const json_sax_handler_t *handler,
                                  const json_sax_handler_raw_t *raw_handler,
                                  void *ctx) {
  if (!content || len == 0U || ((handler == NULL) == (raw_handler == NULL))) {
    fmt_text(g_error, sizeof(g_error), "Invalid arguments");
    return -1;
  }

  json_sax_parser_t parser;
  json_sax_parser_init_handlers(&parser, handler, raw_handler, ctx);

  size_t pos = 0U;
  int rc = json_sax_run_slice(&parser, content, len, true, &pos);
  if (rc == 0 && !parser.done) {
    json_sax_set_error(&parser, parser.root_seen ? "Unclosed object or array"
                                                 : "Expected JSON value");
    rc = -1;
  }
  if (rc != 0) {
    fmt(g_error, sizeof(g_error), "{}", parser.error);
  } else {
    g_error[0] = '\0';
  }
  tstr_free(parser.scratch);
  return rc;
}

int json_parse_sax(const char *content, size_t len, const json_sax_handler_t *handler, void *ctx) {
  return json_parse_sax_oneshot(content, len, handler, NULL, ctx);
}

int json_parse_sax_raw(const char *content, size_t len,
                       const json_sax_handler_raw_t *handler, void *ctx) {
  return json_parse_sax_oneshot(content, len, NULL, handler, ctx);
}
