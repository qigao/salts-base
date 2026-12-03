/*
 * Bounded, byte-oriented regular expressions.
 *
 * Supports . ^ $ * + ? {m} {m,} {m,n}, lazy repeats, character classes,
 * alternation, groups ( ) and (?: ), word boundaries \b \B, lookahead
 * (?= ... ) and (?! ... ), and the \s \S \w \W \d \D escapes.
 * Groups can be used for grouping and alternation. Match results report
 * the complete match as a byte index and length.
 */

#ifndef SALTS_PARSER_REGEX_H
#define SALTS_PARSER_REGEX_H

#include <stddef.h>
#include <stdint.h>

#define RE_DEFAULT_MAX_PATTERN_BYTES 255u
#define RE_DEFAULT_MAX_TEXT_BYTES (1024u * 1024u)
#define RE_DEFAULT_MAX_DEPTH 256u
#define RE_DEFAULT_MAX_WORKSPACE_BYTES (1024u * 1024u)
#define RE_DEFAULT_MAX_STEPS 1000000ull

#ifdef _WIN32
  #ifdef SALTS_PARSER_REGEX_BUILD
    #define SALTS_PARSER_REGEX_API __declspec(dllexport)
  #else
    #define SALTS_PARSER_REGEX_API __declspec(dllimport)
  #endif
#elif defined(__GNUC__) || defined(__clang__)
  #define SALTS_PARSER_REGEX_API __attribute__((visibility("default")))
#else
  #define SALTS_PARSER_REGEX_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct regex_t *re_t;

typedef enum re_status {
  RE_STATUS_OK = 0,
  RE_STATUS_NO_MATCH = 1,
  RE_STATUS_INVALID_ARGUMENT = 2,
  RE_STATUS_INVALID_PATTERN = 3,
  RE_STATUS_PATTERN_LIMIT = 4,
  RE_STATUS_TEXT_LIMIT = 5,
  RE_STATUS_DEPTH_LIMIT = 6,
  RE_STATUS_STEP_LIMIT = 7,
  RE_STATUS_WORKSPACE_LIMIT = 8,
  RE_STATUS_NO_MEMORY = 9
} re_status_t;

typedef struct re_limits {
  uint32_t struct_size;
  uint32_t max_pattern_bytes;
  uint32_t max_text_bytes;
  uint32_t max_depth;
  uint32_t max_workspace_bytes;
  uint64_t max_steps;
} re_limits_t;

#define RE_LIMITS_INIT                                                                             \
  {sizeof(re_limits_t),  RE_DEFAULT_MAX_PATTERN_BYTES,   RE_DEFAULT_MAX_TEXT_BYTES,                \
   RE_DEFAULT_MAX_DEPTH, RE_DEFAULT_MAX_WORKSPACE_BYTES, RE_DEFAULT_MAX_STEPS}

typedef struct re_match_result {
  size_t index;
  size_t length;
} re_match_result_t;

#define RE_NPOS ((size_t)-1)

/* Returns the default limits by value. Pass NULL limits to use these defaults. */
SALTS_PARSER_REGEX_API re_limits_t re_limits_default(void);

/* Borrows and validates exactly pattern_len bytes. */
SALTS_PARSER_REGEX_API re_status_t re_validate_n(const char *pattern, size_t pattern_len,
                                                 const re_limits_t *limits);

/*
 * Copies a pattern and returns an owned, immutable handle in out_pattern.
 * On failure, a provided out_pattern is set to NULL.
 */
SALTS_PARSER_REGEX_API re_status_t re_compile_n(const char *pattern, size_t pattern_len,
                                                const re_limits_t *limits, re_t *out_pattern);

/*
 * Releases a compiled pattern. The owner must wait for all matching calls
 * using this handle to return. NULL is allowed.
 */
SALTS_PARSER_REGEX_API void re_destroy(re_t pattern);

/*
 * Borrows text_len bytes for the call. A handle can be used concurrently
 * with separate match outputs. out_match describes the match on RE_STATUS_OK.
 */
SALTS_PARSER_REGEX_API re_status_t re_matchn(re_t pattern, const char *text, size_t text_len,
                                             const re_limits_t *limits, re_match_result_t *out_match);

/* Validates and searches borrowed byte ranges without returning a handle. */
SALTS_PARSER_REGEX_API re_status_t re_match_n(const char *pattern, size_t pattern_len,
                                              const char *text, size_t text_len,
                                              const re_limits_t *limits, re_match_result_t *out_match);

/* Returns a static message for the status. */
SALTS_PARSER_REGEX_API const char *re_status_string(re_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* SALTS_PARSER_REGEX_H */
