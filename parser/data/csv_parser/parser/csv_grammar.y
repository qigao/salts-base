/**
 * @file csv_grammar.y
 * @brief CSV Parser Grammar (Lemon) - RFC 4180 compliant
 *
 * Minimal grammar - structure logic is in semantic actions:
 *   csv   -> items
 *   items -> item | items item
 *   item  -> FIELD | COMMA | NEWLINE
 *
 * Build: lemon -Tlempar.c csv_grammar.y
 */

%name CsvParse
%token_prefix CSV_TOKEN_
%token_type {csv_token_t}
%default_type {void*}
%stack_size 256

%extra_argument {csv_parse_ctx_t *ctx}

%include {
#include "csv_lexer.h"
#include "csv_types.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static void add_field(csv_parse_ctx_t *ctx, const char *value, size_t len, int needs_unescape) {
    if (ctx->error) return;
    if (csv_row_builder_push(ctx->arena, &ctx->row, value, len, needs_unescape) != 0) {
        ctx->error = 1;
        snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Out of memory parsing CSV field");
    }
}

static void finish_row(csv_parse_ctx_t *ctx) {
    if (ctx->error) return;
    if (ctx->row.field_count > 0) {
        if (csv_doc_commit_row(ctx->doc, &ctx->row) != 0) {
            ctx->error = 1;
            snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Out of memory committing CSV row");
        }
    }
}
}

%token FIELD COMMA NEWLINE.

%start_symbol csv

csv ::= items. {
    finish_row(ctx);
}

items ::= item.
items ::= items item.

item ::= FIELD(T). {
    add_field(ctx, T.value, T.length, T.needs_unescape);
}

item ::= COMMA. {
    // Comma without preceding field means empty field handled by lexer
}

item ::= NEWLINE. {
    finish_row(ctx);
}

%syntax_error {
    ctx->error = 1;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "CSV syntax error");
}

%parse_failure {
    ctx->error = 1;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "CSV parse failure");
}
