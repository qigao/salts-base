// re2c $INPUT -o $OUTPUT
/**
 * @file json_lexer.re
 * @brief JSON Lexer using re2c + SIMDe string/whitespace scanning
 *
 * Tokenizes JSON: { } [ ] : , string number true false null
 *
 * Build: re2c -o json_lexer_gen.c json_lexer.re
 */

#include "json_lexer.h"
#include "json_grammar_gen.h"
#include "json_lexer_whitespace.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void json_lexer_compute_location(const char *input, const char *pos,
                                        int *out_line, int *out_col) {
    int line = 1;
    int col = 1;
    if (input && pos && pos >= input) {
        for (const char *p = input; p < pos; ++p) {
            if (*p == '\n') {
                ++line;
                col = 1;
            } else {
                ++col;
            }
        }
    }
    if (out_line) *out_line = line;
    if (out_col) *out_col = col;
}

static void json_lexer_format_char_error(json_lexer_t *lexer, const char *pos,
                                         const char *prefix) {
    int line = 1;
    int col = 1;
    unsigned char ch = (unsigned char)*pos;
    json_lexer_compute_location(lexer->input, pos, &line, &col);
    lexer->line = line;
    lexer->column = col;
    if (ch >= 0x20U && ch < 0x7FU) {
        snprintf(lexer->error, sizeof(lexer->error),
                 "%s '%c' at line %d, column %d", prefix, (char)ch, line, col);
    } else {
        snprintf(lexer->error, sizeof(lexer->error),
                 "%s 0x%02x at line %d, column %d", prefix, (unsigned int)ch, line, col);
    }
}

static bool json_lexer_is_hex4(const char *s) {
    for (int i = 0; i < 4; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

static int parse_number(const char *start, const char *end, double *out, int *out_is_int) {
    return json_parse_number_fast(start, (size_t)(end - start), out, out_is_int);
}

static int json_lexer_scan_string(json_lexer_t *lexer, const char *quote_pos,
                                  const char *limit, json_token_t *token) {
    const char *p = quote_pos + 1;
    int has_escape = 0;

    for (;;) {
        p = json_scan_unescaped_string_simde(p, limit);
        if (p >= limit) {
            int line = 1, col = 1;
            json_lexer_compute_location(lexer->input, quote_pos, &line, &col);
            lexer->line = line;
            lexer->column = col;
            snprintf(lexer->error, sizeof(lexer->error),
                     "Unterminated string starting at line %d, column %d", line, col);
            token->type = 0;
            lexer->cursor = limit;
            return -1;
        }
        if (*p == '"') {
            token->type = JSON_TOKEN_STRING;
            token->value = quote_pos + 1;
            token->length = (size_t)(p - token->value);
            token->has_escape = has_escape;
            lexer->cursor = p + 1;
            return 1;
        }
        if (*p == '\\') {
            has_escape = 1;
            ++p;
            if (p >= limit) {
                int line = 1, col = 1;
                json_lexer_compute_location(lexer->input, p - 1, &line, &col);
                lexer->line = line;
                lexer->column = col;
                snprintf(lexer->error, sizeof(lexer->error),
                         "Incomplete escape sequence at line %d, column %d", line, col);
                token->type = 0;
                lexer->cursor = limit;
                return -1;
            }
            switch (*p) {
                case '"':
                case '\\':
                case '/':
                case 'b':
                case 'f':
                case 'n':
                case 'r':
                case 't':
                    ++p;
                    break;
                case 'u':
                    if ((size_t)(limit - p) < 5U || !json_lexer_is_hex4(p + 1)) {
                        int line = 1, col = 1;
                        json_lexer_compute_location(lexer->input, p - 1, &line, &col);
                        lexer->line = line;
                        lexer->column = col;
                        snprintf(lexer->error, sizeof(lexer->error),
                                 "Invalid unicode escape at line %d, column %d", line, col);
                        token->type = 0;
                        lexer->cursor = p;
                        return -1;
                    }
                    p += 5;
                    break;
                default:
                    json_lexer_format_char_error(lexer, p, "Invalid escape character");
                    token->type = 0;
                    lexer->cursor = p;
                    return -1;
            }
        } else {
            json_lexer_format_char_error(lexer, p, "Invalid control character in string");
            token->type = 0;
            lexer->cursor = p;
            return -1;
        }
    }
}

int json_lexer_next(json_lexer_t *lexer, json_token_t *token) {
    if (!lexer || !token) return -1;

    const char *YYCURSOR = lexer->cursor;
    const char *YYLIMIT = lexer->limit;

    if (YYCURSOR < YYLIMIT && (unsigned char)*YYCURSOR <= 0x20U) {
        YYCURSOR = json_skip_rfc_whitespace_simde(YYCURSOR, YYLIMIT);
    }

    if (YYCURSOR >= YYLIMIT) {
        token->type = 0;
        lexer->cursor = YYCURSOR;
        return 0;
    }

    switch (*YYCURSOR) {
        case '"':
            return json_lexer_scan_string(lexer, YYCURSOR, YYLIMIT, token);
        case '{':
            token->type = JSON_TOKEN_LBRACE;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        case '}':
            token->type = JSON_TOKEN_RBRACE;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        case '[':
            token->type = JSON_TOKEN_LBRACKET;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        case ']':
            token->type = JSON_TOKEN_RBRACKET;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        case ':':
            token->type = JSON_TOKEN_COLON;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        case ',':
            token->type = JSON_TOKEN_COMMA;
            lexer->cursor = YYCURSOR + 1;
            return 1;
        default:
            break;
    }

    const char *YYMARKER = YYCURSOR;
    const char *token_start = YYCURSOR;

    /*!re2c
        re2c:api = custom;
        re2c:api:style = free-form;
        re2c:define:YYCTYPE = "unsigned char";
        re2c:define:YYPEEK = "(YYCURSOR < YYLIMIT ? (unsigned char)*YYCURSOR : 0)";
        re2c:define:YYSKIP = "++YYCURSOR;";
        re2c:define:YYBACKUP = "YYMARKER = YYCURSOR;";
        re2c:define:YYRESTORE = "YYCURSOR = YYMARKER;";
        re2c:define:YYLESSTHAN = "YYLIMIT <= YYCURSOR";
        re2c:yyfill:enable = 0;
        re2c:eof = 0;

        digit   = [0-9];
        digit1  = [1-9];
        int     = "-"? ("0" | digit1 digit*);
        frac    = "." digit+;
        exp     = [eE] [+-]? digit+;
        number  = int frac? exp?;

        // End of input
        $ {
            token->type = 0;
            lexer->cursor = YYCURSOR;
            return 0;
        }

        // Structural characters
        "{" {
            token->type = JSON_TOKEN_LBRACE;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "}" {
            token->type = JSON_TOKEN_RBRACE;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "[" {
            token->type = JSON_TOKEN_LBRACKET;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "]" {
            token->type = JSON_TOKEN_RBRACKET;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        ":" {
            token->type = JSON_TOKEN_COLON;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "," {
            token->type = JSON_TOKEN_COMMA;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        // Keywords
        "true" {
            token->type = JSON_TOKEN_TRUE;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "false" {
            token->type = JSON_TOKEN_FALSE;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        "null" {
            token->type = JSON_TOKEN_NULL;
            lexer->cursor = YYCURSOR;
            return 1;
        }

        // Number
        number {
            if (parse_number(token_start, YYCURSOR, &token->num_value, &token->has_escape) != 0) {
                snprintf(lexer->error, sizeof(lexer->error), "Out of memory");
                token->type = 0;
                lexer->cursor = YYCURSOR;
                return -1;
            }
            token->type = JSON_TOKEN_NUMBER;
            token->value = token_start;
            token->length = (size_t)(YYCURSOR - token_start);
            lexer->cursor = YYCURSOR;
            return 1;
        }

        // Invalid character
        * {
            json_lexer_format_char_error(lexer, token_start, "Unexpected character");
            token->type = 0;
            lexer->cursor = YYCURSOR;
            return -1;
        }
    */
}

void json_lexer_init(json_lexer_t *lexer, const char *input, size_t length) {
    if (!lexer) return;
    lexer->input = input;
    lexer->cursor = input;
    lexer->limit = input ? input + length : NULL;
    lexer->line = 1;
    lexer->column = 1;
    lexer->error[0] = '\0';
}
