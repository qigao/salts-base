/**
 * @file re.c
 * @brief PCRE2-backed (8-bit + JIT) bounded regular expression adapter for
 *        JSONPath, YPath, and XPath query evaluators.
 *
 * Design & ownership:
 * - `re_compile_n()` compiles an immutable `pcre2_code_8` object (byte-oriented
 *   8-bit mode with `PCRE2_DOTALL` when `RE_DOT_MATCHES_NEWLINE` is enabled,
 *   `PCRE2_DOLLAR_ENDONLY`, and `PCRE2_NEVER_BACKSLASH_C`) and eagerly compiles
 *   native machine code via `pcre2_jit_compile(..., PCRE2_JIT_COMPLETE)` when
 *   supported by the target architecture.
 * - Compiled `re_t` handles are immutable and safe for concurrent `re_matchn()`
 *   calls across threads without locking.
 * - Hot-path matching (`re_matchn` with default limits) reuses a thread-local
 *   scratch bundle (`pcre2_match_data_8`, `pcre2_match_context_8`, and a bounded
 *   `pcre2_jit_stack_8`) registered with `tss_create` so thread exit reclaims
 *   all per-thread PCRE2 state with zero per-match heap allocations.
 * - Custom `re_limits_t` budgets (`max_steps`, `max_depth`, `max_workspace_bytes`)
 *   and uncompiled one-shot `re_match_n()` execute through PCRE2's bounded
 *   interpreter (`pcre2_match_8`) so caller step/depth/heap limits are enforced
 *   deterministically.
 */

#define PCRE2_CODE_UNIT_WIDTH 8

#include "regex_internal.h"
#include "re_scan.h"

#include <core/api.h>
#include <pcre2.h>
#include <threads/threads.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

struct regex_t {
  pcre2_code *code;
  size_t min_length;
  int has_jit;
  int has_first_byte;
  uint8_t first_byte;
};

typedef struct re_tls_scratch_s {
  pcre2_match_data *match_data;
  pcre2_match_context *jit_ctx;
  pcre2_match_context *interp_ctx;
  pcre2_jit_stack *jit_stack;
  int active;
} re_tls_scratch_t;

#define RE_JIT_STACK_START_BYTES (32u * 1024u)

static once_flag g_re_tls_once = ONCE_FLAG_INIT;
static tss_t g_re_tls_key;
static int g_re_tls_ready = 0;
static SALTS_THREAD_LOCAL re_tls_scratch_t *t_re_scratch = NULL;

static void re_tls_scratch_free(void *ptr) {
  re_tls_scratch_t *scratch = (re_tls_scratch_t *)ptr;
  if (!scratch) return;
  if (scratch->match_data) pcre2_match_data_free(scratch->match_data);
  if (scratch->jit_ctx) pcre2_match_context_free(scratch->jit_ctx);
  if (scratch->interp_ctx) pcre2_match_context_free(scratch->interp_ctx);
  if (scratch->jit_stack) pcre2_jit_stack_free(scratch->jit_stack);
  free(scratch);
}

static void re_tls_init_once(void) {
  if (tss_create(&g_re_tls_key, re_tls_scratch_free) == thrd_success) {
    g_re_tls_ready = 1;
  }
}

static re_tls_scratch_t *re_tls_acquire(int *out_owned_temp) {
  re_tls_scratch_t *scratch;
  *out_owned_temp = 0;
  call_once(&g_re_tls_once, re_tls_init_once);

  scratch = t_re_scratch;
  if (scratch && !scratch->active) {
    scratch->active = 1;
    return scratch;
  }

  scratch = (re_tls_scratch_t *)calloc(1, sizeof(*scratch));
  if (!scratch) return NULL;

  scratch->match_data = pcre2_match_data_create(1u, NULL);
  scratch->jit_ctx = pcre2_match_context_create(NULL);
  scratch->interp_ctx = pcre2_match_context_create(NULL);
  scratch->jit_stack =
      pcre2_jit_stack_create(RE_JIT_STACK_START_BYTES, RE_DEFAULT_MAX_WORKSPACE_BYTES, NULL);
  if (!scratch->match_data || !scratch->jit_ctx || !scratch->interp_ctx) {
    re_tls_scratch_free(scratch);
    return NULL;
  }
  if (scratch->jit_stack) {
    pcre2_jit_stack_assign(scratch->jit_ctx, NULL, scratch->jit_stack);
  }

  if (!t_re_scratch && g_re_tls_ready && tss_set(g_re_tls_key, scratch) == thrd_success) {
    scratch->active = 1;
    t_re_scratch = scratch;
    return scratch;
  }

  *out_owned_temp = 1;
  scratch->active = 1;
  return scratch;
}

static void re_tls_release(re_tls_scratch_t *scratch, int owned_temp) {
  if (!scratch) return;
  scratch->active = 0;
  if (owned_temp) {
    re_tls_scratch_free(scratch);
  }
}

static size_t re_cstr_len(const char *text) {
  return text ? strlen(text) : 0u;
}

re_limits_t re_limits_default(void) {
  const re_limits_t limits = RE_LIMITS_INIT;
  return limits;
}

static re_status_t re_normalize_limits(const re_limits_t *input, re_limits_t *out) {
  if (out == NULL) return RE_STATUS_INVALID_ARGUMENT;
  if (input == NULL) {
    *out = re_limits_default();
    return RE_STATUS_OK;
  }
  if (input->struct_size < sizeof(*input) || input->max_pattern_bytes == 0 ||
      input->max_text_bytes == 0 || input->max_depth == 0 || input->max_workspace_bytes == 0 ||
      input->max_steps == 0) {
    return RE_STATUS_INVALID_ARGUMENT;
  }
  *out = *input;
  return RE_STATUS_OK;
}

static uint32_t re_compile_options(void) {
  uint32_t opts = PCRE2_DOLLAR_ENDONLY | PCRE2_NEVER_BACKSLASH_C;
#if defined(RE_DOT_MATCHES_NEWLINE) && (RE_DOT_MATCHES_NEWLINE == 1)
  opts |= PCRE2_DOTALL;
#endif
  return opts;
}

static re_status_t re_map_compile_error(int error_code) {
  switch (error_code) {
  case PCRE2_ERROR_HEAP_FAILED:
  case PCRE2_ERROR_NOMEMORY:
    return RE_STATUS_NO_MEMORY;
  case PCRE2_ERROR_PARENTHESES_NEST_TOO_DEEP:
  case PCRE2_ERROR_PARENTHESES_STACK_CHECK:
  case PCRE2_ERROR_QUERY_BARJX_NEST_TOO_DEEP:
  case PCRE2_ERROR_ECLASS_NEST_TOO_DEEP:
    return RE_STATUS_DEPTH_LIMIT;
  case PCRE2_ERROR_PATTERN_TOO_LARGE:
  case PCRE2_ERROR_PATTERN_STRING_TOO_LONG:
  case PCRE2_ERROR_PATTERN_COMPILED_SIZE_TOO_BIG:
    return RE_STATUS_PATTERN_LIMIT;
  default:
    return RE_STATUS_INVALID_PATTERN;
  }
}

static re_status_t re_map_match_error(int rc) {
  switch (rc) {
  case PCRE2_ERROR_NOMATCH:
  case PCRE2_ERROR_PARTIAL:
    return RE_STATUS_NO_MATCH;
  case PCRE2_ERROR_MATCHLIMIT:
    return RE_STATUS_STEP_LIMIT;
  case PCRE2_ERROR_DEPTHLIMIT:
  case PCRE2_ERROR_RECURSELOOP:
    return RE_STATUS_DEPTH_LIMIT;
  case PCRE2_ERROR_HEAPLIMIT:
  case PCRE2_ERROR_JIT_STACKLIMIT:
    return RE_STATUS_WORKSPACE_LIMIT;
  case PCRE2_ERROR_NOMEMORY:
    return RE_STATUS_NO_MEMORY;
  default:
    return RE_STATUS_INVALID_ARGUMENT;
  }
}

static re_status_t re_compile_pcre2(const char *pattern, size_t pattern_len,
                                    const re_limits_t *limits, int enable_jit,
                                    pcre2_code **out_code, int *out_has_jit) {
  static const PCRE2_UCHAR8 empty_pattern[1] = {0};
  pcre2_compile_context *cctx = NULL;
  pcre2_code *code = NULL;
  int error_code = 0;
  PCRE2_SIZE error_offset = 0;
  PCRE2_SPTR8 subject_pattern;
  uint32_t nest_limit;

  *out_code = NULL;
  if (out_has_jit) *out_has_jit = 0;
  if (pattern == NULL && pattern_len != 0u) return RE_STATUS_INVALID_ARGUMENT;
  if (pattern_len > limits->max_pattern_bytes) return RE_STATUS_PATTERN_LIMIT;

  cctx = pcre2_compile_context_create(NULL);
  if (!cctx) return RE_STATUS_NO_MEMORY;

  nest_limit = limits->max_depth > 1u ? limits->max_depth - 1u : 1u;
  pcre2_set_parens_nest_limit(cctx, nest_limit);
  pcre2_set_max_pattern_length(cctx, (PCRE2_SIZE)limits->max_pattern_bytes);
  if (limits->max_workspace_bytes < RE_DEFAULT_MAX_WORKSPACE_BYTES) {
    pcre2_set_max_pattern_compiled_length(cctx, (PCRE2_SIZE)limits->max_workspace_bytes);
  }

  subject_pattern = pattern ? (PCRE2_SPTR8)pattern : empty_pattern;
  code = pcre2_compile(subject_pattern, (PCRE2_SIZE)pattern_len, re_compile_options(), &error_code,
                       &error_offset, cctx);
  pcre2_compile_context_free(cctx);
  if (!code) {
    if (error_code == PCRE2_ERROR_PATTERN_COMPILED_SIZE_TOO_BIG &&
        limits->max_workspace_bytes < RE_DEFAULT_MAX_WORKSPACE_BYTES) {
      return RE_STATUS_WORKSPACE_LIMIT;
    }
    return re_map_compile_error(error_code);
  }

  if (enable_jit && out_has_jit) {
    if (pcre2_jit_compile(code, PCRE2_JIT_COMPLETE) == 0) {
      *out_has_jit = 1;
    }
  }

  *out_code = code;
  return RE_STATUS_OK;
}

re_status_t re_validate_n(const char *pattern, size_t pattern_len, const re_limits_t *limits) {
  re_limits_t normalized;
  pcre2_code *code = NULL;
  re_status_t status = re_normalize_limits(limits, &normalized);
  if (status != RE_STATUS_OK) return status;
  status = re_compile_pcre2(pattern, pattern_len, &normalized, 0, &code, NULL);
  if (code) pcre2_code_free(code);
  return status;
}

re_status_t re_compile_n(const char *pattern, size_t pattern_len, const re_limits_t *limits,
                         re_t *out_pattern) {
  struct regex_t *compiled = NULL;
  re_limits_t normalized;
  pcre2_code *code = NULL;
  int has_jit = 0;
  re_status_t status;

  if (out_pattern == NULL) return RE_STATUS_INVALID_ARGUMENT;
  *out_pattern = NULL;

  status = re_normalize_limits(limits, &normalized);
  if (status != RE_STATUS_OK) return status;

  status = re_compile_pcre2(pattern, pattern_len, &normalized, 1, &code, &has_jit);
  if (status != RE_STATUS_OK) return status;

  compiled = (struct regex_t *)calloc(1, sizeof(*compiled));
  if (!compiled) {
    pcre2_code_free(code);
    return RE_STATUS_NO_MEMORY;
  }
  compiled->code = code;
  compiled->has_jit = has_jit;
  {
    uint32_t min_len = 0u;
    uint32_t all_opts = 0u;
    uint32_t first_type = 0u;
    uint32_t first_cu = 0u;
    if (pcre2_pattern_info(code, PCRE2_INFO_MINLENGTH, &min_len) == 0) {
      compiled->min_length = (size_t)min_len;
    }
    if (pcre2_pattern_info(code, PCRE2_INFO_ALLOPTIONS, &all_opts) == 0 &&
        (all_opts & PCRE2_CASELESS) == 0u &&
        pcre2_pattern_info(code, PCRE2_INFO_FIRSTCODETYPE, &first_type) == 0 &&
        first_type == 1u &&
        pcre2_pattern_info(code, PCRE2_INFO_FIRSTCODEUNIT, &first_cu) == 0 &&
        first_cu < 256u) {
      int is_ascii_alpha =
          (first_cu >= 'a' && first_cu <= 'z') || (first_cu >= 'A' && first_cu <= 'Z');
      if (!is_ascii_alpha || pattern == NULL || memchr(pattern, '?', pattern_len) == NULL) {
        compiled->has_first_byte = 1;
        compiled->first_byte = (uint8_t)first_cu;
      }
    }
  }
  *out_pattern = compiled;
  return RE_STATUS_OK;
}

void re_destroy(re_t pattern) {
  if (!pattern) return;
  if (pattern->code) {
    pcre2_code_free(pattern->code);
    pattern->code = NULL;
  }
  pattern->has_jit = 0;
  free(pattern);
}

static re_status_t re_execute_code(const pcre2_code *code, int use_jit, const char *text,
                                   size_t text_len, size_t start_offset,
                                   const re_limits_t *limits,
                                   re_match_result_t *out_match) {
  static const PCRE2_UCHAR8 empty_text[1] = {0};
  re_tls_scratch_t *scratch;
  int owned_temp = 0;
  PCRE2_SPTR8 subject;
  int rc;

  out_match->index = RE_NPOS;
  out_match->length = 0u;
  if (text == NULL && text_len != 0u) return RE_STATUS_INVALID_ARGUMENT;
  if (text_len > limits->max_text_bytes) return RE_STATUS_TEXT_LIMIT;

  scratch = re_tls_acquire(&owned_temp);
  if (!scratch) return RE_STATUS_NO_MEMORY;

  subject = text ? (PCRE2_SPTR8)text : empty_text;
  if (use_jit) {
    rc = pcre2_jit_match(code, subject, (PCRE2_SIZE)text_len, (PCRE2_SIZE)start_offset, 0u,
                         scratch->match_data, scratch->jit_ctx);
  } else {
    uint32_t match_limit =
        limits->max_steps > (uint64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)limits->max_steps;
    uint32_t heap_kib = limits->max_workspace_bytes / 1024u;
    pcre2_set_match_limit(scratch->interp_ctx, match_limit);
    pcre2_set_depth_limit(scratch->interp_ctx, limits->max_depth);
    pcre2_set_heap_limit(scratch->interp_ctx, heap_kib);
    rc = pcre2_match(code, subject, (PCRE2_SIZE)text_len, (PCRE2_SIZE)start_offset, PCRE2_NO_JIT,
                     scratch->match_data, scratch->interp_ctx);
  }

  if (rc >= 0) {
    PCRE2_SIZE *ovector = pcre2_get_ovector_pointer(scratch->match_data);
    out_match->index = (size_t)ovector[0];
    out_match->length = (size_t)(ovector[1] - ovector[0]);
    re_tls_release(scratch, owned_temp);
    return RE_STATUS_OK;
  }

  re_tls_release(scratch, owned_temp);
  return re_map_match_error(rc);
}

re_status_t re_matchn(re_t pattern, const char *text, size_t text_len, const re_limits_t *limits,
                      re_match_result_t *out_match) {
  if (out_match == NULL || pattern == NULL || pattern->code == NULL) {
    if (out_match) {
      out_match->index = RE_NPOS;
      out_match->length = 0u;
    }
    return RE_STATUS_INVALID_ARGUMENT;
  }

  /* Fast path: default limits + PCRE2 metadata pre-check + JIT execution. */
  if (limits == NULL) {
    const re_limits_t defaults = RE_LIMITS_INIT;
    size_t start_offset = 0u;
    out_match->index = RE_NPOS;
    out_match->length = 0u;
    if (text == NULL && text_len != 0u) return RE_STATUS_INVALID_ARGUMENT;
    if (text_len > defaults.max_text_bytes) return RE_STATUS_TEXT_LIMIT;
    if (text_len < pattern->min_length) return RE_STATUS_NO_MATCH;
    if (pattern->has_first_byte) {
      const void *hit;
      if (text_len == 0u || !text) return RE_STATUS_NO_MATCH;
      hit = memchr(text, pattern->first_byte, text_len);
      if (!hit) return RE_STATUS_NO_MATCH;
      start_offset = (size_t)((const char *)hit - text);
      if (text_len - start_offset < pattern->min_length) return RE_STATUS_NO_MATCH;
    }
    return re_execute_code(pattern->code, pattern->has_jit, text, text_len, start_offset,
                           &defaults, out_match);
  }

  {
    re_limits_t normalized;
    re_status_t status = re_normalize_limits(limits, &normalized);
    if (status != RE_STATUS_OK) {
      out_match->index = RE_NPOS;
      out_match->length = 0u;
      return status;
    }
    return re_execute_code(pattern->code, 0, text, text_len, 0u, &normalized, out_match);
  }
}

re_status_t re_match_n(const char *pattern, size_t pattern_len, const char *text, size_t text_len,
                       const re_limits_t *limits, re_match_result_t *out_match) {
  re_limits_t normalized;
  pcre2_code *code = NULL;
  re_status_t status;

  if (out_match == NULL) return RE_STATUS_INVALID_ARGUMENT;
  out_match->index = RE_NPOS;
  out_match->length = 0u;

  status = re_normalize_limits(limits, &normalized);
  if (status != RE_STATUS_OK) return status;

  status = re_compile_pcre2(pattern, pattern_len, &normalized, 0, &code, NULL);
  if (status != RE_STATUS_OK) return status;

  status = re_execute_code(code, 0, text, text_len, 0u, &normalized, out_match);
  pcre2_code_free(code);
  return status;
}

const char *re_status_string(re_status_t status) {
  switch (status) {
  case RE_STATUS_OK:
    return "ok";
  case RE_STATUS_NO_MATCH:
    return "no match";
  case RE_STATUS_INVALID_ARGUMENT:
    return "invalid argument";
  case RE_STATUS_INVALID_PATTERN:
    return "invalid pattern";
  case RE_STATUS_PATTERN_LIMIT:
    return "pattern limit exceeded";
  case RE_STATUS_TEXT_LIMIT:
    return "text limit exceeded";
  case RE_STATUS_DEPTH_LIMIT:
    return "depth limit exceeded";
  case RE_STATUS_STEP_LIMIT:
    return "step limit exceeded";
  case RE_STATUS_WORKSPACE_LIMIT:
    return "workspace limit exceeded";
  case RE_STATUS_NO_MEMORY:
    return "out of memory";
  default:
    return "unknown regex status";
  }
}

re_t re_compile(const char *pattern) {
  re_t compiled = NULL;
  if (pattern == NULL ||
      re_compile_n(pattern, re_cstr_len(pattern), NULL, &compiled) != RE_STATUS_OK) {
    return NULL;
  }
  return compiled;
}

int re_matchp(re_t pattern, const char *text, int *matchlength) {
  re_match_result_t match;
  if (matchlength == NULL || text == NULL) return -1;
  *matchlength = 0;
  if (re_matchn(pattern, text, re_cstr_len(text), NULL, &match) != RE_STATUS_OK) return -1;
  if (match.index > (size_t)INT_MAX || match.length > (size_t)INT_MAX) return -1;
  *matchlength = (int)match.length;
  return (int)match.index;
}

int re_match(const char *pattern, const char *text, int *matchlength) {
  re_match_result_t match;
  if (matchlength == NULL || pattern == NULL || text == NULL) return -1;
  *matchlength = 0;
  if (re_match_n(pattern, re_cstr_len(pattern), text, re_cstr_len(text), NULL, &match) !=
      RE_STATUS_OK) {
    return -1;
  }
  if (match.index > (size_t)INT_MAX || match.length > (size_t)INT_MAX) return -1;
  *matchlength = (int)match.length;
  return (int)match.index;
}
