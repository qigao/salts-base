// re2c $INPUT -o $OUTPUT
/**
 * @file csv_lexer.re
 * @brief CSV Lexer using re2c + SIMDe fast paths (RFC 4180 compliant)
 *
 * RFC 4180 Summary:
 * - Fields separated by commas
 * - Records separated by CRLF (also accepts LF)
 * - Fields may be quoted with double quotes
 * - Quoted fields may contain commas, newlines, and escaped quotes ("")
 *
 * State is stored per csv_lexer_t instance so multiple lexers / iterators on
 * the same thread are fully reentrant without TLS overhead.
 *
 * Build: re2c -o csv_lexer_gen.c csv_lexer.re
 */

#include "csv_lexer.h"
#include "csv_lexer_simde.h"
#include "csv_grammar_gen.h"
#include <stdio.h>
#include <string.h>

void csv_lexer_init(csv_lexer_t *lexer, const char *input, size_t length) {
    if (!lexer) return;
    lexer->input  = input;
    lexer->cursor = input;
    lexer->limit  = input ? (input + length) : NULL;
    lexer->marker = input;
    lexer->line   = 1;
    lexer->column = 1;
    lexer->state  = CSV_LEXER_STATE_ROW_START;
    lexer->error[0] = '\0';
}

int csv_lexer_next(csv_lexer_t *lexer, csv_token_t *token) {
    if (!lexer || !token) return -1;

    const char *YYCURSOR = lexer->cursor;
    const char *YYMARKER = lexer->marker;
    const char *YYLIMIT  = lexer->limit;
    const char *token_start;
    int state = lexer->state;

    if (state == CSV_LEXER_STATE_AFTER_COMMA) {
        if (YYCURSOR >= YYLIMIT || *YYCURSOR == ',' || *YYCURSOR == '\n' || *YYCURSOR == '\r') {
            token->type = CSV_TOKEN_FIELD;
            token->value = "";
            token->length = 0;
            token->needs_unescape = 0;
            lexer->state = (YYCURSOR >= YYLIMIT) ? CSV_LEXER_STATE_ROW_START
                                                 : CSV_LEXER_STATE_AFTER_FIELD;
            return 1;
        }
    } else if (YYCURSOR >= YYLIMIT) {
        token->type = 0;
        token->value = NULL;
        token->length = 0;
        token->needs_unescape = 0;
        lexer->state = CSV_LEXER_STATE_ROW_START;
        return 0;
    } else if (state == CSV_LEXER_STATE_ROW_START && *YYCURSOR == ',') {
        token->type = CSV_TOKEN_FIELD;
        token->value = "";
        token->length = 0;
        token->needs_unescape = 0;
        lexer->state = CSV_LEXER_STATE_AFTER_FIELD;
        return 1;
    }

    token_start = YYCURSOR;
    unsigned char first = (unsigned char)*YYCURSOR;

    /* Fast 1-byte structural dispatch avoids SIMD setup on delimiters and newlines. */
    if (first == ',') {
        token->type = CSV_TOKEN_COMMA;
        token->value = token_start;
        token->length = 1;
        token->needs_unescape = 0;
        lexer->cursor = YYCURSOR + 1;
        lexer->column += 1;
        lexer->state = CSV_LEXER_STATE_AFTER_COMMA;
        return 1;
    }

    if (first == '\n') {
        token->type = CSV_TOKEN_NEWLINE;
        token->value = token_start;
        token->length = 1;
        token->needs_unescape = 0;
        lexer->cursor = YYCURSOR + 1;
        lexer->line += 1;
        lexer->column = 1;
        lexer->state = CSV_LEXER_STATE_ROW_START;
        return 1;
    }

    if (first == '\r') {
        if (YYCURSOR + 1 < YYLIMIT && YYCURSOR[1] == '\n') {
            token->type = CSV_TOKEN_NEWLINE;
            token->value = token_start;
            token->length = 2;
            token->needs_unescape = 0;
            lexer->cursor = YYCURSOR + 2;
            lexer->line += 1;
            lexer->column = 1;
            lexer->state = CSV_LEXER_STATE_ROW_START;
            return 1;
        }
        /* Bare '\r' falls through to re2c error path below. */
    } else if (first == '"') {
        int needs_unescape = 0;
        const char *quoted_end = csv_scan_quoted_field_simde(
            token_start, YYLIMIT, &lexer->line, &lexer->column, &needs_unescape);
        if (quoted_end != NULL) {
            token->type = CSV_TOKEN_FIELD;
            token->value = token_start + 1;
            token->length = (size_t)(quoted_end - token_start - 2);
            token->needs_unescape = needs_unescape;
            lexer->cursor = quoted_end;
            lexer->state = CSV_LEXER_STATE_AFTER_FIELD;
            return 1;
        }
        /* Unclosed quote or embedded NUL falls through to re2c error path. */
    } else if (first != '\0') {
        const char *unquoted_end = csv_find_unquoted_field_end_simde(YYCURSOR + 1, YYLIMIT);
        token->type = CSV_TOKEN_FIELD;
        token->value = token_start;
        token->length = (size_t)(unquoted_end - token_start);
        token->needs_unescape = 0;
        lexer->column += (int)token->length;
        lexer->cursor = unquoted_end;
        lexer->state = CSV_LEXER_STATE_AFTER_FIELD;
        return 1;
    }

    token->value = NULL;
    token->length = 0;
    token->needs_unescape = 0;

    /*!re2c
        re2c:define:YYCTYPE = "unsigned char";
        re2c:yyfill:enable = 0;
        re2c:eof = 0;

        crlf    = "\r\n" | "\n";
        textdata = [^\x00\x2c\x22\x0d\x0a];
        unquoted = textdata+;
        quoted_char = [^\x00\x22] | "\x22\x22";
        quoted = "\x22" quoted_char* "\x22";

        $ {
            token->type = 0;
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            lexer->state = CSV_LEXER_STATE_ROW_START;
            return 0;
        }

        "," {
            token->type = CSV_TOKEN_COMMA;
            token->value = token_start;
            token->length = 1;
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            lexer->column++;
            lexer->state = CSV_LEXER_STATE_AFTER_COMMA;
            return 1;
        }

        crlf {
            token->type = CSV_TOKEN_NEWLINE;
            token->value = token_start;
            token->length = (size_t)(YYCURSOR - token_start);
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            lexer->line++;
            lexer->column = 1;
            lexer->state = CSV_LEXER_STATE_ROW_START;
            return 1;
        }

        quoted {
            token->type = CSV_TOKEN_FIELD;
            token->value = token_start + 1;
            token->length = (size_t)(YYCURSOR - token_start - 2);
            token->needs_unescape = 0;
            for (const char *p = token_start; p < YYCURSOR; ++p) {
                if (*p == '\n') {
                    lexer->line++;
                    lexer->column = 1;
                } else {
                    lexer->column++;
                }
            }
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            lexer->state = CSV_LEXER_STATE_AFTER_FIELD;
            return 1;
        }

        unquoted {
            token->type = CSV_TOKEN_FIELD;
            token->value = token_start;
            token->length = (size_t)(YYCURSOR - token_start);
            token->needs_unescape = 0;
            lexer->column += (int)token->length;
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            lexer->state = CSV_LEXER_STATE_AFTER_FIELD;
            return 1;
        }

        * {
            snprintf(lexer->error, sizeof(lexer->error),
                     "Unexpected character 0x%02X at line %d, column %d",
                     (unsigned char)*token_start, lexer->line, lexer->column);
            token->type = 0;
            lexer->cursor = YYCURSOR;
            lexer->marker = YYMARKER;
            return -1;
        }
    */
}

void csv_lexer_reset_state(void) {
    /* Lexer state is per-instance in csv_lexer_t.state; kept for compatibility. */
}
