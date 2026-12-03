/*
 * Private declarations for the bounded PCRE2 adapter.
 */
#ifndef SALTS_PARSER_REGEX_INTERNAL_H
#define SALTS_PARSER_REGEX_INTERNAL_H

#include <salts_parser/regex.h>

#ifndef RE_DOT_MATCHES_NEWLINE
  #define RE_DOT_MATCHES_NEWLINE 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * NUL-terminated compatibility API. re_compile() returns an owned handle that
 * must be released with re_destroy(). Failure and no-match both map to -1.
 */
SALTS_PARSER_REGEX_API re_t re_compile(const char *pattern);
SALTS_PARSER_REGEX_API int re_matchp(re_t pattern, const char *text, int *matchlength);
SALTS_PARSER_REGEX_API int re_match(const char *pattern, const char *text, int *matchlength);

#ifdef __cplusplus
}
#endif

#endif /* SALTS_PARSER_REGEX_INTERNAL_H */
