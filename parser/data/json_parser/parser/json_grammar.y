/**
 * @file json_grammar.y
 * @brief JSON Parser Grammar (Lemon) with stack-allocated parser and staging stacks
 *
 * Build: lemon -Tlempar.c json_grammar.y
 */

%name JsonParse
%token_prefix JSON_TOKEN_
%token_type {json_token_t}
%default_type {json_value_t*}
%type members {size_t}
%type elements {size_t}
%stack_size 512

%extra_argument {json_parse_ctx_t *ctx}

%include {
#define YYNOERRORRECOVERY 1

#include "json_lexer.h"
#include "json_types.h"
#include "json_unicode.h"
#include <core/fmt.h>
#include <core/scan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void json_parse_set_oom(json_parse_ctx_t *ctx) {
    if (!ctx->error) {
        ctx->error = 1;
        snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Out of memory");
    }
}

static int json_unescape_into(json_parse_ctx_t *ctx, const char *src, size_t len, char *dst,
                              size_t *out_len) {
    size_t j = 0;
    size_t i = 0;
    const char *end = src + len;
    while (i < len) {
        const char *slash = scan_to_char(src + i, end, '\\');
        size_t plain = (size_t)(slash - (src + i));
        if (plain > 0U) {
            memcpy(dst + j, src + i, plain);
            j += plain;
            i += plain;
        }
        if (i >= len) break;

        if (i + 1U >= len) {
            ctx->error = 1;
            snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Incomplete escape sequence");
            return 0;
        }
        ++i;
        switch (src[i]) {
            case '"':  dst[j++] = '"';  ++i; break;
            case '\\': dst[j++] = '\\'; ++i; break;
            case '/':  dst[j++] = '/';  ++i; break;
            case 'b':  dst[j++] = '\b'; ++i; break;
            case 'f':  dst[j++] = '\f'; ++i; break;
            case 'n':  dst[j++] = '\n'; ++i; break;
            case 'r':  dst[j++] = '\r'; ++i; break;
            case 't':  dst[j++] = '\t'; ++i; break;
            case 'u': {
                size_t escape = i - 1U;
                uint32_t codepoint = 0;
                if (!json_unicode_decode_escape(src, len, &escape, &codepoint)) {
                    ctx->error = 1;
                    snprintf(ctx->error_msg, sizeof(ctx->error_msg),
                             "Invalid Unicode surrogate pair");
                    return 0;
                }
                j += json_unicode_append_utf8(dst + j, codepoint);
                i = escape;
                break;
            }
            default:
                dst[j++] = src[i++];
                break;
        }
    }
    dst[j] = '\0';
    if (out_len) *out_len = j;
    return 1;
}

static char *json_unescape_arena(json_parse_ctx_t *ctx, const char *src, size_t len,
                                 size_t *out_len) {
    if (out_len) *out_len = 0;
    if (len == SIZE_MAX) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    char *dst = (char *)json_arena_alloc_fast(ctx->arena, len + 1U);
    if (!dst) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    if (!json_unescape_into(ctx, src, len, dst, out_len)) return NULL;
    return dst;
}

static json_value_t *json_unescape_value_arena(json_parse_ctx_t *ctx, const char *src,
                                               size_t len) {
    if (len > SIZE_MAX - sizeof(json_value_t) - 8U) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    json_value_t *v =
        (json_value_t *)json_arena_alloc_fast(ctx->arena, sizeof(json_value_t) + len + 1U);
    if (!v) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    char *dst = (char *)(v + 1);
    size_t unescaped_len = 0;
    if (!json_unescape_into(ctx, src, len, dst, &unescaped_len)) return NULL;
    v->type = JSON_STRING;
    v->has_parent = false;
    v->flags = 0U;
    v->arena = ctx->arena;
    v->data.string_val.str = dst;
    v->data.string_val.len = unescaped_len;
    return v;
}

static bool json_ctx_push_elem(json_parse_ctx_t *ctx, json_value_t *val) {
    if (!val) {
        json_parse_set_oom(ctx);
        return false;
    }
    if (ctx->elem_top == ctx->elem_cap) {
        if (ctx->elem_cap > SIZE_MAX / (2U * sizeof(json_value_t *))) {
            json_parse_set_oom(ctx);
            return false;
        }
        size_t new_cap = ctx->elem_cap * 2U;
        json_value_t **next;
        if (ctx->elem_stack == ctx->elem_inline) {
            next = (json_value_t **)malloc(new_cap * sizeof(json_value_t *));
            if (!next) {
                json_parse_set_oom(ctx);
                return false;
            }
            memcpy(next, ctx->elem_inline, ctx->elem_top * sizeof(json_value_t *));
        } else {
            next = (json_value_t **)realloc(ctx->elem_stack, new_cap * sizeof(json_value_t *));
            if (!next) {
                json_parse_set_oom(ctx);
                return false;
            }
        }
        ctx->elem_stack = next;
        ctx->elem_cap = new_cap;
    }
    val->has_parent = true;
    ctx->elem_stack[ctx->elem_top++] = val;
    return true;
}

static json_value_t *json_array_finish_from_stack(json_parse_ctx_t *ctx, size_t mark) {
    size_t count = ctx->elem_top - mark;
    ctx->elem_top = mark;
    size_t header = (sizeof(json_value_t) + sizeof(void *) - 1U) & ~(sizeof(void *) - 1U);
    if (count > UINT32_MAX ||
        count > (SIZE_MAX - header - 8U) / sizeof(json_value_t *)) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    unsigned char *raw = (unsigned char *)json_arena_alloc_fast(
        ctx->arena, header + count * sizeof(json_value_t *));
    if (!raw) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    json_value_t *arr = (json_value_t *)raw;
    json_value_t **items = (json_value_t **)(raw + header);
    if (count > 0U) {
        memcpy(items, ctx->elem_stack + mark, count * sizeof(json_value_t *));
    }
    arr->type = JSON_ARRAY;
    arr->has_parent = false;
    arr->flags = 0U;
    arr->arena = ctx->arena;
    arr->data.array_val.items = items;
    arr->data.array_val.count = (uint32_t)count;
    arr->data.array_val.capacity = (uint32_t)count;
    return arr;
}

static bool json_ctx_push_member(json_parse_ctx_t *ctx, const json_token_t *key_tok,
                                 json_value_t *val) {
    if (!val) {
        json_parse_set_oom(ctx);
        return false;
    }
    size_t key_len = 0U;
    char *key = NULL;
    if (key_tok->has_escape) {
        key = json_unescape_arena(ctx, key_tok->value, key_tok->length, &key_len);
        if (!key) return false;
    } else {
        key_len = key_tok->length;
        key = json_arena_strdup_fast(ctx->arena, key_tok->value, key_len);
        if (!key) {
            json_parse_set_oom(ctx);
            return false;
        }
    }

    if (ctx->member_top == ctx->member_cap) {
        if (ctx->member_cap > SIZE_MAX / (2U * sizeof(json_member_t))) {
            json_parse_set_oom(ctx);
            return false;
        }
        size_t new_cap = ctx->member_cap * 2U;
        json_member_t *next;
        if (ctx->member_stack == ctx->member_inline) {
            next = (json_member_t *)malloc(new_cap * sizeof(json_member_t));
            if (!next) {
                json_parse_set_oom(ctx);
                return false;
            }
            memcpy(next, ctx->member_inline, ctx->member_top * sizeof(json_member_t));
        } else {
            next = (json_member_t *)realloc(ctx->member_stack, new_cap * sizeof(json_member_t));
            if (!next) {
                json_parse_set_oom(ctx);
                return false;
            }
        }
        ctx->member_stack = next;
        ctx->member_cap = new_cap;
    }

    val->has_parent = true;
    ctx->member_stack[ctx->member_top].key = key;
    ctx->member_stack[ctx->member_top].key_len = key_len;
    ctx->member_stack[ctx->member_top].value = val;
    ctx->member_top++;
    return true;
}

static json_value_t *json_object_finish_from_stack(json_parse_ctx_t *ctx, size_t mark) {
    size_t count = ctx->member_top - mark;
    ctx->member_top = mark;
    size_t header = (sizeof(json_value_t) + sizeof(void *) - 1U) & ~(sizeof(void *) - 1U);
    if (count > UINT32_MAX ||
        count > (SIZE_MAX - header - 8U) / sizeof(json_member_t)) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    unsigned char *raw = (unsigned char *)json_arena_alloc_fast(
        ctx->arena, header + count * sizeof(json_member_t));
    if (!raw) {
        json_parse_set_oom(ctx);
        return NULL;
    }
    json_value_t *obj = (json_value_t *)raw;
    json_member_t *members = (json_member_t *)(raw + header);
    if (count > 0U) {
        memcpy(members, ctx->member_stack + mark, count * sizeof(json_member_t));
    }
    obj->type = JSON_OBJECT;
    obj->has_parent = false;
    obj->flags = 0U;
    obj->arena = ctx->arena;
    obj->data.object_val.members = members;
    obj->data.object_val.index = NULL;
    obj->data.object_val.count = (uint32_t)count;
    obj->data.object_val.capacity = (uint32_t)count;
    if (count >= 16U) {
        (void)json_object_build_index(ctx->arena, obj);
    }
    return obj;
}
}

// No destructors needed - arena + staging stack cleanup handles all memory

%token LBRACE RBRACE LBRACKET RBRACKET COLON COMMA.
%token STRING NUMBER TRUE FALSE NULL.

%start_symbol start

start ::= value(V). {
    ctx->root = V;
}

value(A) ::= object(V). { (void)ctx; A = V; }
value(A) ::= array(V).  { (void)ctx; A = V; }
value(A) ::= STRING(T). {
    if (T.has_escape) {
        A = json_unescape_value_arena(ctx, T.value, T.length);
    } else {
        A = json_value_string_copy_fast(ctx->arena, T.value, T.length);
        if (!A) json_parse_set_oom(ctx);
    }
}
value(A) ::= NUMBER(T). {
    uint8_t flags = T.has_escape ? JSON_VALUE_FLAG_INT_LEXEME : JSON_VALUE_FLAG_FLOAT_LEXEME;
    A = json_value_number_token_fast(ctx->arena, T.num_value, T.value, T.length, flags);
    if (!A) json_parse_set_oom(ctx);
}
value(A) ::= TRUE. {
    A = json_value_bool_fast(ctx->arena, true);
    if (!A) json_parse_set_oom(ctx);
}
value(A) ::= FALSE. {
    A = json_value_bool_fast(ctx->arena, false);
    if (!A) json_parse_set_oom(ctx);
}
value(A) ::= NULL. {
    A = json_value_null_fast(ctx->arena);
    if (!A) json_parse_set_oom(ctx);
}

object(A) ::= LBRACE RBRACE. {
    A = json_value_object_arena(ctx->arena);
    if (!A) json_parse_set_oom(ctx);
}
object(A) ::= LBRACE members(M) RBRACE. {
    A = ctx->error ? NULL : json_object_finish_from_stack(ctx, M);
}

members(M) ::= STRING(K) COLON value(V). {
    M = ctx->member_top;
    (void)json_ctx_push_member(ctx, &K, V);
}
members(M) ::= members(M0) COMMA STRING(K) COLON value(V). {
    M = M0;
    (void)json_ctx_push_member(ctx, &K, V);
}

array(A) ::= LBRACKET RBRACKET. {
    A = json_value_array_arena(ctx->arena);
    if (!A) json_parse_set_oom(ctx);
}
array(A) ::= LBRACKET elements(M) RBRACKET. {
    A = ctx->error ? NULL : json_array_finish_from_stack(ctx, M);
}

elements(M) ::= value(V). {
    M = ctx->elem_top;
    (void)json_ctx_push_elem(ctx, V);
}
elements(M) ::= elements(M0) COMMA value(V). {
    M = M0;
    (void)json_ctx_push_elem(ctx, V);
}

%syntax_error {
    (void)yymajor;
    (void)yyminor;
    ctx->error = 1;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Syntax error");
}

%parse_failure {
    ctx->error = 1;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Parse failure");
}

%stack_overflow {
    ctx->error = 1;
    snprintf(ctx->error_msg, sizeof(ctx->error_msg), "Max parser stack depth exceeded");
}

%code {
static void json_parse_ctx_cleanup(json_parse_ctx_t *ctx) {
    if (ctx->elem_stack && ctx->elem_stack != ctx->elem_inline) {
        free(ctx->elem_stack);
        ctx->elem_stack = NULL;
    }
    if (ctx->member_stack && ctx->member_stack != ctx->member_inline) {
        free(ctx->member_stack);
        ctx->member_stack = NULL;
    }
}

json_value_t *json_parse_document(const char *content, size_t len, json_arena_t *arena,
                                  char *err_buf, size_t err_cap) {
    json_lexer_t lexer;
    json_lexer_init(&lexer, content, len);

    yyParser parser;
    JsonParseInit(&parser);

    json_parse_ctx_t ctx;
    ctx.root = NULL;
    ctx.arena = arena;
    ctx.elem_stack = ctx.elem_inline;
    ctx.elem_top = 0U;
    ctx.elem_cap = JSON_PARSE_INLINE_ELEMS;
    ctx.member_stack = ctx.member_inline;
    ctx.member_top = 0U;
    ctx.member_cap = JSON_PARSE_INLINE_MEMBERS;
    ctx.error = 0;
    ctx.error_msg[0] = '\0';

    json_token_t token = {0};
    int result;

    while ((result = json_lexer_next(&lexer, &token)) > 0) {
        JsonParse(&parser, token.type, token, &ctx);
        if (ctx.error) {
            fmt(err_buf, err_cap, "{}", ctx.error_msg);
            json_parse_ctx_cleanup(&ctx);
            return NULL;
        }
    }

    if (result < 0) {
        fmt(err_buf, err_cap, "{}", lexer.error);
        json_parse_ctx_cleanup(&ctx);
        return NULL;
    }

    JsonParse(&parser, 0, token, &ctx);
    json_parse_ctx_cleanup(&ctx);

    if (ctx.error || !ctx.root) {
        fmt(err_buf, err_cap, "{}", ctx.error ? ctx.error_msg : "Parse failure");
        return NULL;
    }

    return ctx.root;
}
}
