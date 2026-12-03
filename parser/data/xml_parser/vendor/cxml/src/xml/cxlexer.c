/*
 * Copyright © 2021 Jeremiah Ikosin
 * Distributed under the terms of the MIT license.
 */

#include "core/cxdefs.h"
#include "xml/cxlexer.h"
#include "utils/cxutf8hook.h"

#define TOKENTYPE_TO_STR(token_type)    (#token_type)

/********************stream***********************/
extern void _cxml__adjust_stream_buffer(_cxml_lexer *cxlexer);

extern void _cxml__reset_stream_buffer(_cxml_lexer *cxlexer);
/*******************************************/

inline static char get_char(_cxml_lexer *cxlexer);

inline static void cxml__move(_cxml_lexer *cxlexer);

static void skip_whitespace(_cxml_lexer *cxlexer);

static _cxml_token new_cxml_token(_cxml_lexer *cxlexer, _cxml_token_t type);

static _cxml_token_t lex_attr_identifier(_cxml_lexer *cxlexer);

static _cxml_token_t lex_value(_cxml_lexer *cxlexer);

static _cxml_token lex_string(_cxml_lexer *cxlexer);

static _cxml_token new_cxml_err_token(_cxml_lexer *cxlexer, const char *msg);

static _cxml_token lex_comment(_cxml_lexer *cxlexer);

static void _cxml__read(_cxml_lexer *cxlexer);

enum {
    CXML_CHAR_ALPHA = 1u,
    CXML_CHAR_IDENT = 2u,
    CXML_CHAR_SPACE = 4u
};

#define CXML_A_I (CXML_CHAR_ALPHA | CXML_CHAR_IDENT)
#define CXML_UTF8_4(b) \
    [(b)] = CXML_A_I, [(b) + 1] = CXML_A_I, [(b) + 2] = CXML_A_I, [(b) + 3] = CXML_A_I

static const uint8_t k_cxml_char_flags[256] = {
    ['\t'] = CXML_CHAR_SPACE,
    ['\n'] = CXML_CHAR_SPACE,
    ['\v'] = CXML_CHAR_SPACE,
    ['\f'] = CXML_CHAR_SPACE,
    ['\r'] = CXML_CHAR_SPACE,
    [' ']  = CXML_CHAR_SPACE,
    ['-']  = CXML_CHAR_IDENT,
    ['.']  = CXML_CHAR_IDENT,
    ['0']  = CXML_CHAR_IDENT, ['1'] = CXML_CHAR_IDENT, ['2'] = CXML_CHAR_IDENT,
    ['3']  = CXML_CHAR_IDENT, ['4'] = CXML_CHAR_IDENT, ['5'] = CXML_CHAR_IDENT,
    ['6']  = CXML_CHAR_IDENT, ['7'] = CXML_CHAR_IDENT, ['8'] = CXML_CHAR_IDENT,
    ['9']  = CXML_CHAR_IDENT,
    ['A']  = CXML_A_I, ['B'] = CXML_A_I, ['C'] = CXML_A_I, ['D'] = CXML_A_I,
    ['E']  = CXML_A_I, ['F'] = CXML_A_I, ['G'] = CXML_A_I, ['H'] = CXML_A_I,
    ['I']  = CXML_A_I, ['J'] = CXML_A_I, ['K'] = CXML_A_I, ['L'] = CXML_A_I,
    ['M']  = CXML_A_I, ['N'] = CXML_A_I, ['O'] = CXML_A_I, ['P'] = CXML_A_I,
    ['Q']  = CXML_A_I, ['R'] = CXML_A_I, ['S'] = CXML_A_I, ['T'] = CXML_A_I,
    ['U']  = CXML_A_I, ['V'] = CXML_A_I, ['W'] = CXML_A_I, ['X'] = CXML_A_I,
    ['Y']  = CXML_A_I, ['Z'] = CXML_A_I,
    ['_']  = CXML_A_I,
    ['a']  = CXML_A_I, ['b'] = CXML_A_I, ['c'] = CXML_A_I, ['d'] = CXML_A_I,
    ['e']  = CXML_A_I, ['f'] = CXML_A_I, ['g'] = CXML_A_I, ['h'] = CXML_A_I,
    ['i']  = CXML_A_I, ['j'] = CXML_A_I, ['k'] = CXML_A_I, ['l'] = CXML_A_I,
    ['m']  = CXML_A_I, ['n'] = CXML_A_I, ['o'] = CXML_A_I, ['p'] = CXML_A_I,
    ['q']  = CXML_A_I, ['r'] = CXML_A_I, ['s'] = CXML_A_I, ['t'] = CXML_A_I,
    ['u']  = CXML_A_I, ['v'] = CXML_A_I, ['w'] = CXML_A_I, ['x'] = CXML_A_I,
    ['y']  = CXML_A_I, ['z'] = CXML_A_I,
    CXML_UTF8_4(0xC0), CXML_UTF8_4(0xC4), CXML_UTF8_4(0xC8), CXML_UTF8_4(0xCC),
    CXML_UTF8_4(0xD0), CXML_UTF8_4(0xD4), CXML_UTF8_4(0xD8), CXML_UTF8_4(0xDC),
    CXML_UTF8_4(0xE0), CXML_UTF8_4(0xE4), CXML_UTF8_4(0xE8), CXML_UTF8_4(0xEC),
    CXML_UTF8_4(0xF0), CXML_UTF8_4(0xF4), CXML_UTF8_4(0xF8), CXML_UTF8_4(0xFC),
};

#undef CXML_UTF8_4
#undef CXML_A_I

inline static bool cxml__is_space(char ch) {
    return (k_cxml_char_flags[(unsigned char)ch] & CXML_CHAR_SPACE) != 0u;
}

inline static void cxml__advance_to(_cxml_lexer *cxlexer, char *target) {
    char *p = cxlexer->current;
    size_t delta = (size_t)(target - p);
    if (delta == 0u) return;
    cxlexer->byte_offset += delta;
    while (p < target) {
        char *nl = (char *)memchr(p, '\n', (size_t)(target - p));
        if (!nl) {
            cxlexer->column += (int)(target - p);
            break;
        }
        cxlexer->line++;
        cxlexer->column = 1;
        p = nl + 1;
    }
    cxlexer->current = target;
}


inline static bool is_digit(char ch) {
    return (ch >= '0' && ch <= '9');
}

inline static bool is_at_end(_cxml_lexer *cxlexer) {
    return *(cxlexer->current) == '\0';
}

inline static char peek(_cxml_lexer *cxlexer) {
    return *cxlexer->current;
}

inline static char peek_next(_cxml_lexer *cxlexer, int i) {
    if (is_at_end(cxlexer)) return *(cxlexer->current);
    return *(cxlexer->current + i);
}

inline static char peek_prev(_cxml_lexer *cxlexer, int i) {
    return *(cxlexer->current - i);
}

inline static bool has_utf8_bom(const char *str){
    int idx = 0;
    // 0xEF -> 0b11101111
    // 0xBB -> 0b10111011
    // 0xBF -> 0b10111111
    return (((unsigned char)str[idx++] & 0XFF)    == 0xEF
            && ((unsigned char)str[idx++] & 0XFF) == 0xBB
            && ((unsigned char)str[idx] & 0XFF)   == 0xBF);
}

void _cxml_lexer_init_len(
        _cxml_lexer *cxlexer,
        const char *source,
        size_t source_len,
        const char *filename,
        bool stream)
{
    cxlexer->cfg = cxml_get_config();
    if (stream && filename){
        _cxml_stream_init(&cxlexer->_stream_obj, filename, cxlexer->cfg.chunk_size);
        cxlexer->start = cxlexer->current = cxlexer->_stream_obj._stream_buff;
        cxlexer->end = NULL;
        // copy some (_cxml_config_gb.chunk_size) bytes into the buffer in preparation for lexing.
        _cxml__read(cxlexer);
    }else{
        cxlexer->start = (void*)source;
        cxlexer->current = (void*)source;
        cxlexer->end = source ? (char *)(source + source_len) : NULL;
    }
    cxlexer->line = 1;
    cxlexer->column = 1;
    cxlexer->byte_offset = 0u;
    // escape utf-8 byte order mark if present.
    if (cxlexer->current && has_utf8_bom(cxlexer->current)){
        cxlexer->current += 3;
        cxlexer->start = cxlexer->current;
        cxlexer->column += 3;
        cxlexer->byte_offset += 3u;
    }
    cxlexer->start_line = cxlexer->line;
    cxlexer->start_column = cxlexer->column;
    cxlexer->start_byte_offset = cxlexer->byte_offset;
    cxlexer->document_start_byte_offset = cxlexer->byte_offset;
    cxlexer->error = 0;
    cxlexer->vflag = 0;
    cxlexer->preserve_sp = cxlexer->cfg.preserve_space;
    cxlexer->preserve_cm = cxlexer->cfg.preserve_comment;
    cxlexer->preserve_cd = cxlexer->cfg.preserve_cdata;
    cxlexer->_should_stream = stream;
    cxlexer->_stream = stream;
    cxlexer->_returned = 0;
}

void _cxml_lexer_init(
        _cxml_lexer *cxlexer,
        const char *source,
        const char *filename,
        bool stream)
{
    size_t len = (!stream && source) ? strlen(source) : 0u;
    _cxml_lexer_init_len(cxlexer, source, len, filename, stream);
}

void _cxml_lexer_close(_cxml_lexer *cxlexer){
    if (cxlexer->_stream){
        _cxml__close_stream(&cxlexer->_stream_obj);
    }
    _cxml_lexer_init(cxlexer, NULL, NULL, 0);
}

void _cxml_token_init(_cxml_token *token) {
    memset(token, 0, sizeof(*token));
    token->literal_type = CXML_NON_LITERAL;
    token->owns_start = false;
}

inline static int get_length(_cxml_lexer *cxlexer) {
    if (!cxlexer->preserve_sp) {
        int spaces = 0, len = _cxml_int_cast(cxlexer->current - cxlexer->start);
        for (int i = len, j = 1; i > 0; i--, j++) { // trim ending spaces
            if (cxml__is_space(*(cxlexer->current - j )))
            {
                spaces++;
            } else {
                break;
            }
        }
        while (cxml__is_space(*cxlexer->start)) {  // trim beginning spaces
            cxlexer->start++;
        }
        return _cxml_int_cast(cxlexer->current - cxlexer->start - spaces);
    }
    return _cxml_int_cast(cxlexer->current - cxlexer->start);
}

inline static bool is_volatile_type(_cxml_token_t type){
    // types whose values (`start` field) might still be needed/useful after the
    // tokens have been consumed.
    return (type == CXML_TOKEN_IDENTIFIER)
            || (type == CXML_TOKEN_STRING);
}

static _cxml_token new_cxml_token(_cxml_lexer *cxlexer, _cxml_token_t type) {
    _cxml_token token;
    char *untrimmed_start = cxlexer->start;
    token.type = type;
    if (type == CXML_TOKEN_TEXT) {
        token.length = get_length(cxlexer);
        while (untrimmed_start < cxlexer->start) {
            if (*untrimmed_start++ == '\n') {
                cxlexer->start_line++;
                cxlexer->start_column = 1;
            } else {
                cxlexer->start_column++;
            }
            cxlexer->start_byte_offset++;
        }
    } else {
        token.length = _cxml_int_cast(cxlexer->current - cxlexer->start);
    }
    token.line = cxlexer->start_line;
    token.column = cxlexer->start_column;
    token.byte_offset = cxlexer->start_byte_offset;
    token.owns_start = false;
    if (cxlexer->_stream && is_volatile_type(type))
    {
        /*
         * since in `stream` mode, the stream buffer might be resized.
         * which might cause the previously created tokens to point to garbage,
         * we allocate the value of each `volatile` token type, in order to prevent
         * this. There's no need for this in regular mode, since we have a
         * pointer to the entire string in memory.
        */
        token.start = ALLOC(char, (token.length + 1));
        memcpy(token.start, cxlexer->start, token.length);
        token.owns_start = true;
    }else{
        token.start = cxlexer->start;
    }
    if (token.type == CXML_TOKEN_STRING){
        token.length--;  // escape ending quotation '"' | '\''
    }
    token.literal_type = CXML_NON_LITERAL;
    return token;
}

static _cxml_token new_cxml_err_token(_cxml_lexer *cxlexer, const char *msg) {
    cxlexer->error = true;
    _cxml_token token = new_cxml_token(cxlexer, CXML_TOKEN_ERROR);
    int msg_len = _cxml_int_cast strlen(msg);
    int len =  msg_len + token.length + 2;
    char *temp = CALLOC(char, len);
    memcpy(temp, msg, msg_len);
    strncat(temp + msg_len, token.start, token.length);
    token.start = temp;
    token.length = len;
    token.owns_start = true;
    return token;
}

//<!-- comment -- >
static _cxml_token lex_comment(_cxml_lexer *cxlexer) {
    _cxml_token dummy_tok = {
        .line=cxlexer->start_line,
        .column=cxlexer->start_column,
        .byte_offset=cxlexer->start_byte_offset,
        .owns_start=false
    };

     /*
      * start_offset simply stores the byte offset between
      * current and start, which would later be used to
      * set start to `current`'s previous position after the
      * comment has been successfully lexed.
      * We could simply set a char* start to cxlexer.current here,
      * however, we run the risk of invalidating such pointer when
      * cxml__move() is called in stream mode (due to reallocation/resizing)
      */

    // move from ! to --
    cxml__move(cxlexer);
    if ((peek(cxlexer) == '-' && peek_next(cxlexer, 1) == '-')) {
        // - - - -
        cxml__move(cxlexer);
        cxml__move(cxlexer);

        if (!cxlexer->_should_stream && cxlexer->end) {
            while (cxlexer->current < cxlexer->end) {
                char *dash = (char *)memchr(
                    cxlexer->current, '-', (size_t)(cxlexer->end - cxlexer->current));
                if (!dash) {
                    cxml__advance_to(cxlexer, cxlexer->end);
                    break;
                }
                if (dash + 1 < cxlexer->end && dash[1] == '-') {
                    cxml__advance_to(cxlexer, dash);
                    break;
                }
                cxml__advance_to(cxlexer, dash + 1);
            }
        } else {
            while (peek(cxlexer) != '-' && !is_at_end(cxlexer)) {
                cxml__move(cxlexer);

                if (*cxlexer->current == '-' && *(cxlexer->current + 1) != '-') {
                    cxml__move(cxlexer);
                }
            }
        }
        if (is_at_end(cxlexer)) {
            cxlexer->error = true;
            return dummy_tok;
        }
        if (peek(cxlexer) == '-' && peek_next(cxlexer, 1) == '-') {
            // - - - -
            cxml__move(cxlexer);
            cxml__move(cxlexer);

            // some comments may not be fully closed e.g. <!---- missing '>'
            if (peek(cxlexer) != '>'){
                cxlexer->error = true;
            }else{
                cxml__move(cxlexer); // move past '>'
            }
        } else {
            cxlexer->error = true;
        }
    }
    // stop lexing immediately
    if (cxlexer->error) return dummy_tok;
    if (cxlexer->preserve_cm) {
        dummy_tok = new_cxml_token(cxlexer, CXML_TOKEN_COMMENT);
    }
    !cxlexer->preserve_cm ? skip_whitespace(cxlexer) : (void)0;
    return dummy_tok;
}

static void skip_whitespace(_cxml_lexer *cxlexer) {
    // if we're at the start of a value (text), and
    // the preserve space flag is on, we do not skip spaces
    if (cxlexer->vflag == '>' && cxlexer->preserve_sp) return;
    if (!cxlexer->_should_stream) {
        char *p = cxlexer->current;
        while (cxml__is_space(*p)) {
            if (*p == '\n') {
                cxlexer->line++;
                cxlexer->column = 1;
            } else {
                cxlexer->column++;
            }
            ++p;
        }
        cxlexer->byte_offset += (size_t)(p - cxlexer->current);
        cxlexer->current = p;
        return;
    }
    while (cxml__is_space(peek(cxlexer))) {
        cxml__move(cxlexer);
    }
}

static void _cxml__read(_cxml_lexer *cxlexer){
     /*
      * we need to read from file when cxlexer.current approaches
      * end of valid text in the stream buffer (already read from file)
      * which is when the lexer's current position (cxlexer.current) from the
      * beginning of the stream buffer is less than about 10 bytes when subtracted from
      * chars_read_into_sbuff (which represents the number of chars already read into the buffer)
      * used       --> (cxlexer.current - cxlexer._stream_obj._stream_buff)
      * total read --> (cxlexer._stream_obj._nbytes_read_into_sbuff)
      * total read - used = amount/bytes left
      */
    if ((cxlexer->_stream_obj._nbytes_read_into_sbuff - (cxlexer->current - cxlexer->_stream_obj._stream_buff)) <= 10)
    {
        _cxml_stream* stream_obj = &cxlexer->_stream_obj;
        size_t byte_count = cxlexer->_stream_obj._chunk_start_size, actual_byte_count = 0;
        /*
         * on resize,
         *  `stream_obj->_chunk_curr_size` is set to at least `stream_obj->_chunk_start_size`.
         * Thus, the extra condition "&& stream_obj->_nbytes_read_into_sbuff", prevents us from
         * resizing/adjusting the stream buffer when there's still very much space, that is,
         * when byte_count is same as stream_obj->_chunk_curr_size and no chars has been read yet,
         * (stream_obj->_nbytes_read_into_sbuff is a count of how chars has been read from the
         * file into the stream buffer)
         */
        if (((stream_obj->_nbytes_read_into_sbuff + byte_count)
            >= stream_obj->_chunk_curr_size)
            && stream_obj->_nbytes_read_into_sbuff)
        {
            _cxml__adjust_stream_buffer(cxlexer);
        }

        if ((actual_byte_count = fread((stream_obj->_stream_buff + stream_obj->_nbytes_read_into_sbuff),
                                       sizeof(char), byte_count, stream_obj->_file)) < byte_count)
        {
            if (feof(stream_obj->_file)){
                stream_obj->_stream_buff[(stream_obj->_nbytes_read_into_sbuff + actual_byte_count)] = '\0';
                cxlexer->_should_stream = 0;
            }else{
                cxml_error("CXML Error: Error occurred while streaming file\n");
            }
        }
        stream_obj->_nbytes_read_into_sbuff += actual_byte_count;
    }
}

inline static void cxml__move(_cxml_lexer *cxlexer) {
    cxlexer->_should_stream ? _cxml__read(cxlexer) : (void)0;
    if (*(cxlexer->current) == '\n') {
        cxlexer->line++;
        cxlexer->column = 1;
    } else {
        cxlexer->column++;
    }
    cxlexer->byte_offset++;
    cxlexer->current++;
}

_cxml_token _cxml_move_until(_cxml_lexer *lexer, char target,
                             _cxml_token_t type, const char *msg)
{
    if (!lexer->_should_stream && lexer->end) {
        char *hit = (char *)memchr(
            lexer->current, (unsigned char)target,
            (size_t)(lexer->end - lexer->current));
        cxml__advance_to(lexer, hit ? hit : lexer->end);
    } else {
        while (peek(lexer) != target){
            if (is_at_end(lexer)) break;
            cxml__move(lexer);
        }
    }
    return is_at_end(lexer) ?
           new_cxml_err_token(lexer, msg) :
           new_cxml_token(lexer, type);
}

static char get_char(_cxml_lexer *cxlexer) {
    if (!is_at_end(cxlexer)){
        cxml__move(cxlexer);
        return *(cxlexer->current - 1);
    }
    return *cxlexer->current;
}

inline static bool is_comment(_cxml_lexer *cxlexer) {
    // *cxlexer->current == '!'
    return (memcmp(cxlexer->current, "!--", 3) == 0);
}

inline static bool is_dtd(_cxml_lexer *cxlexer) {
    if (peek_next(cxlexer, 1) == 'D') {
        return (memcmp(cxlexer->current, "!DOCTYPE", 8) == 0);
    }
    return false;
}

inline static bool is_cdata(_cxml_lexer *cxlexer) {
    if (peek_next(cxlexer, 1) == '[') {
        return (memcmp(cxlexer->current, "![CDATA[", 8) == 0);
    }
    return false;
}

inline static bool is_id_symbol(char ch) {
    switch (ch) {
        case '_':
        case '-':
        case '.':
            return true;
        default:
            return false;
    }
}

bool _cxml__is_alpha(char ch) {
    return (k_cxml_char_flags[(unsigned char)ch] & CXML_CHAR_ALPHA) != 0u;
}

bool _cxml__is_identifier(char ch){
    return (k_cxml_char_flags[(unsigned char)ch] & CXML_CHAR_IDENT) != 0u;
}

inline static bool is_open_or_close(_cxml_lexer *cxlexer, char ch) {
    return (ch == '>' || ch == '<') || is_at_end(cxlexer);
}

//<tag attr="value">real value</tag>
static _cxml_token_t lex_attr_identifier(_cxml_lexer *cxlexer) {
    if (!cxlexer->_should_stream) {
        char *p = cxlexer->current;
        while ((k_cxml_char_flags[(unsigned char)*p] & CXML_CHAR_IDENT) != 0u) {
            ++p;
        }
        size_t n = (size_t)(p - cxlexer->current);
        cxlexer->current = p;
        cxlexer->column += (int)n;
        cxlexer->byte_offset += n;
        return CXML_TOKEN_IDENTIFIER;
    }
    while (_cxml__is_identifier(peek(cxlexer)))
    {
        cxml__move(cxlexer);
    }
    return CXML_TOKEN_IDENTIFIER;
}

//** dtd lexing
// the lexer lexes an xml dtd structure, in a very forgiving style,
// i.e. it doesn't care too much about exactness, and only ensures
// that the dtd structure provided "matches" (even if partially)
// the dtd structure defined by the xml ebnf grammar.
// [PS: This lexing could still fail.]
// **//
static void _identifier(_cxml_lexer *lexer){
    while (_cxml__is_alpha(*lexer->current)
           || is_digit(*lexer->current)
           || is_id_symbol(*lexer->current))
    {
        cxml__move(lexer);
    }
}

inline static void _space(_cxml_lexer *lexer){
    while (isspace((unsigned char)*lexer->current)) {
        cxml__move(lexer);
    }
}

_CX_ATR_NORETURN inline static void _err(_cxml_lexer *lexer, const char *msg){
    cxml_error("Error occurred at line %d\n%s\nSource: `%.*s`",
            lexer->line, msg, 20, lexer->current);
}

inline static void _move(_cxml_lexer *lexer, int n){
    for (int i = 0; i < n; i++) cxml__move(lexer);
}

inline static bool _is_id(char ch){
    return _cxml__is_alpha(ch) || ch == ':';
}

inline static void _pereference(_cxml_lexer *lexer){
    // PEReference  ::=  '%' Name ';'
    // skip '%'
    cxml__move(lexer);
    if (_is_id(*lexer->current)) {
        _identifier(lexer);
        // skip ';'
        if (*lexer->current == ';'){
            cxml__move(lexer);
        }else{
            _err(lexer, "Invalid PEReference");
        }
    }else{
        _err(lexer, "Expected identifier");
    }
}

inline static void _consume_char(_cxml_lexer *lexer, char expected, const char *msg){
    // S? '>'
    if (isspace((unsigned char)*lexer->current)) _space(lexer);
    if (*lexer->current == expected) cxml__move(lexer);
    else _err(lexer, msg);
}

inline static void _literal(_cxml_lexer *lexer){
    char expect = *lexer->current;
    // skip ' | "
    cxml__move(lexer);
    while (*lexer->current != expect && !is_at_end(lexer)){
        cxml__move(lexer);
    }
    // skip ' | "
    if (*lexer->current != expect) _err(lexer, "Unterminated literal");
    cxml__move(lexer);
    _space(lexer);
}

static void _externalid(_cxml_lexer *lexer, int type){
    // ExternalID ::=  'SYSTEM' S SystemLiteral
    //              |  'PUBLIC' S PubidLiteral S SystemLiteral

    // skip 'SYSTEM' or 'PUBLIC'
    _move(lexer, 6);
    _space(lexer);
    bool end = false;
    if (*lexer->current == '\'' || *lexer->current == '"'){
        lex: ;
        _literal(lexer);
        if (end) return;
        if (type == 2){  // 'PUBLIC'
            _space(lexer);
            end = true;
            goto lex;
        }
    }else{
        _err(lexer, "Expected literal");
    }
}

inline static void _choice(_cxml_lexer *lexer);
inline static void _seq(_cxml_lexer *lexer);

inline static void _cp(_cxml_lexer *lexer){
    /*
     * cp           ::=  (Name | choice | seq) ('?' | '*' | '+')?
     * choice       ::=  '(' S? cp ( S? '|' S? cp )+ S? ')'
     * seq          ::=  '(' S? cp ( S? ',' S? cp )* S? ')'
     */
    _identifier(lexer);
    if (*lexer->current == '('){
        _choice(lexer);
    }
    switch (*lexer->current)
    {
        case '?':
        case '*':
        case '+':
            cxml__move(lexer);
    }
}

inline static void _choice(_cxml_lexer *lexer){
    /*
     * cp           ::=  (Name | choice | seq) ('?' | '*' | '+')?
     * choice       ::=  '(' S? cp ( S? '|' S? cp )+ S? ')'
     * seq          ::=  '(' S? cp ( S? ',' S? cp )* S? ')'
     */

    if (*lexer->current == '('){
        cxml__move(lexer);
        _space(lexer);
    }
    _cp(lexer);
    _space(lexer);
    if (*lexer->current == ','){  // dispatch to _seq()
        _seq(lexer);
        _space(lexer);
        if (*lexer->current != '|') return;
    }
    while (*lexer->current == '|'){
        cxml__move(lexer);
        _space(lexer);
        _cp(lexer);
    }
    // S? is handled in _consume_char()
    _consume_char(lexer, ')', "Expected ')'");
}

inline static void _seq(_cxml_lexer *lexer){
    /*
     * cp           ::=  (Name | choice | seq) ('?' | '*' | '+')?
     * choice       ::=  '(' S? cp ( S? '|' S? cp )+ S? ')'
     * seq          ::=  '(' S? cp ( S? ',' S? cp )* S? ')'
     */
    if (*lexer->current == '('){
        cxml__move(lexer);
        _space(lexer);
        _cp(lexer);
    }

    while (*lexer->current == ','){
        cxml__move(lexer);
        _space(lexer);
        _cp(lexer);
    }
    // S? is handled in _consume_char()
    _consume_char(lexer, ')', "Expected ')'");
}

inline static void _children(_cxml_lexer *lexer){
    /*
     * children     ::=  (choice | seq) ('?' | '*' | '+')?
     * cp           ::=  (Name | choice | seq) ('?' | '*' | '+')?
     * choice       ::=  '(' S? cp ( S? '|' S? cp )+ S? ')'
     * seq          ::=  '(' S? cp ( S? ',' S? cp )* S? ')'
    */
    // we already consumed '(' S? in _contentspec() - so we call these functions directly
    _choice(lexer);
    switch (*lexer->current)
    {
        case '?':
        case '*':
        case '+':
            cxml__move(lexer);
    }
}

inline static void _mixed(_cxml_lexer *lexer){
    // Mixed  ::=  '(' S? '#PCDATA' (S? '|' S? Name)* S? ')*'
    //          |  '(' S? '#PCDATA' S? ')'

    cxml__move(lexer);
    _identifier(lexer);
    while (*lexer->current != ')' && !is_at_end(lexer))
    {
        _space(lexer);
        if (*lexer->current == '|') cxml__move(lexer);
        _space(lexer);
        _identifier(lexer);
    }
    // skip ')'
    _consume_char(lexer, ')', "Expected ')'");
    if (*lexer->current == '*') cxml__move(lexer);
}

inline static void _contentspec(_cxml_lexer *lexer){
    /*
     * contentspec  ::=  'EMPTY' | 'ANY' | Mixed | children
     * children     ::=  (choice | seq) ('?' | '*' | '+')?
     * cp           ::=  (Name | choice | seq) ('?' | '*' | '+')?
     * choice       ::=  '(' S? cp ( S? '|' S? cp )+ S? ')'
     * seq          ::=  '(' S? cp ( S? ',' S? cp )* S? ')'
     * Mixed        ::=  '(' S? '#PCDATA' (S? '|' S? Name)* S? ')*'
     *               |  '(' S? '#PCDATA' S? ')'
     */
    // skip '('
    cxml__move(lexer);
    _space(lexer);
    // Mixed
    if (*lexer->current == '#'){
        _mixed(lexer);
        return;
    }
    // children
    _children(lexer);
}

static void _elementdecl(_cxml_lexer *lexer){
    // elementdecl -> '<!ELEMENT' S Name S contentspec S? '>'
    if (strncmp(lexer->current, "ELEMENT", 7)==0){
        _move(lexer, 7);
        _space(lexer);
        _identifier(lexer);
        _space(lexer);
        // contentspec -> 'EMPTY' | 'ANY' | Mixed | children
        if (*lexer->current == 'E'){
            _move(lexer, 5);
        }else if (*lexer->current == 'A'){
            _move(lexer, 3);
        }else if (*lexer->current == '('){
            _contentspec(lexer);
        }else{
            _err(lexer, "Expected DTD content specification");
        }
        // S? '>'
        _consume_char(lexer, '>', "Expected '>'");
    }else{
        _err(lexer, "Unknown DTD markup declaration");
    }
}

inline static void _enumeration(_cxml_lexer *lexer){
    // Enumeration  ::= '(' S? Name (S? '|' S? Name)* S? ')'
    // skip '('
    cxml__move(lexer);
    _space(lexer);          // S?
    _identifier(lexer);     // Name
    while (*lexer->current != ')' && !is_at_end(lexer))
    {
        _space(lexer);
        if (*lexer->current == '|') cxml__move(lexer);
        _space(lexer);
        _identifier(lexer);
    }
    // skip ')'
    _consume_char(lexer, ')', "Expected ')'");
}

static void _atttype(_cxml_lexer *lexer){
    /*
     * AttType  ::= 'CDATA' | 'ID' | 'IDREF' | 'IDREFS' | 'ENTITY'
     *          |  'ENTITIES' | 'NMTOKEN' | 'NMTOKENS'
     *          |   ('NOTATION' S) ? '(' S? Name (S? '|' S? Name)* S? ')'
     *          |  '(' S? Nmtoken (S? '|' S? Nmtoken)* S? ')'
     */
    if (*lexer->current == 'C'){
        _move(lexer, 5);
    }
    else if (*lexer->current == 'N' && peek_next(lexer, 1) == 'O')
    {
        // ('NOTATION' S) ? '(' S? Name (S? '|' S? Name)* S? ')'
        if (strncmp(lexer->current, "NOTATION", 8) == 0){
            _move(lexer, 8);
            _space(lexer);
            if (*lexer->current == '('){
                _enumeration(lexer);
            }else{
                _err(lexer, "Expected '('");
            }
        }else{
            _err(lexer, "Expected 'NOTATION'");
        }
    }else if (*lexer->current == '('){
        // '(' S? Nmtoken (S? '|' S? Nmtoken)* S? ')'
        _enumeration(lexer);
    }
    else if (*lexer->current == 'I')
    {
        // ID
        _move(lexer, 2);
        if (*lexer->current == 'R'){
            // REF
            _move(lexer, 3);
            if (*lexer->current == 'S') cxml__move(lexer);
        }
    }
    else if (*lexer->current == 'E'){
        // ENTIT
        _move(lexer, 5);
        if (*lexer->current == 'Y') cxml__move(lexer); // Y
        else _move(lexer, 3);  // IES
    }
    else if (*lexer->current == 'N'){
        // 'NMTOKEN' | 'NMTOKENS'
        _move(lexer, 7);
        if (*lexer->current == 'S') cxml__move(lexer);
    }
}

static void _defaultdecl(_cxml_lexer *lexer){
    // DefaultDecl ->  '#REQUIRED' | '#IMPLIED' | (('#FIXED' S)? AttValue)
    _space(lexer);
    if (*lexer->current == '#')
    {
        cxml__move(lexer);
        switch (*lexer->current)
        {
            case 'R':   // #REQUIRED
                _move(lexer, 8);
                break;
            case 'I':   // #IMPLIED
                _move(lexer, 7);
                break;
            case 'F':   // #FIXED
                _move(lexer, 5);
                _space(lexer);
                // AttValue -> '...' | "..."
                _literal(lexer);
                break;
            default:
                _err(lexer, "Unknown DTD default declaration");
        }
        _space(lexer);
    }else{
        _err(lexer, "Expected DTD default declaration");
    }
}

static void _attlistdecl(_cxml_lexer *lexer){
    // AttlistDecl -> '<!ATTLIST' S Name AttDef* S? '>'
    if (strncmp(lexer->current, "ATTLIST", 7)==0){
        _move(lexer, 7);
        _space(lexer);
        _identifier(lexer);
        // AttDef ->  S Name S AttType S DefaultDecl
        _space(lexer);
        _identifier(lexer);
        _space(lexer);
        /*
         * AttType  ::=  'CDATA' | 'ID' | 'IDREF' | 'IDREFS' | 'ENTITY'
         *              |  'ENTITIES' | 'NMTOKEN' | 'NMTOKENS'
         *              | ('NOTATION' S) ? '(' S? Name (S? '|' S? Name)* S? ')'
         *              | '(' S? Nmtoken (S? '|' S? Nmtoken)* S? ')'
         */
        _atttype(lexer);
        _defaultdecl(lexer);
        _consume_char(lexer, '>', "Expected '>'");
    }else{
        _err(lexer, "Unknown DTD markup declaration");
    }
}

static void _entitydecl(_cxml_lexer *lexer){
    // GEDecl -> '<!ENTITY' S Name S EntityDef S? '>'
    // PEDecl ->  '<!ENTITY' S '%' S Name S PEDef S? '>'
    if (strncmp(lexer->current, "ENTITY", 6) == 0){
        _move(lexer, 6);
        _space(lexer);
        if (*lexer->current == '%'){
            cxml__move(lexer);
            _space(lexer);
        }
        _identifier(lexer);
        _space(lexer);
        // EntityDef ->  EntityValue | (ExternalID NDataDecl?)
        // 'SYSTEM' S SystemLiteral |  'PUBLIC' S PubidLiteral S SystemLiteral (S 'NDATA' S Name)?
        if (strncmp(lexer->current, "SYSTEM", 6) == 0)
        {
            _externalid(lexer, 1);
        }else if (strncmp(lexer->current, "PUBLIC", 6) == 0){
            _externalid(lexer, 2);
            _space(lexer);
            // (S 'NDATA' S Name)?
            if (*lexer->current == 'N'){
                _move(lexer, 4);
                _space(lexer);
                _identifier(lexer);
            }
        }else if (*lexer->current == '\'' || *lexer->current == '"'){
            _literal(lexer);
        }else{
            _err(lexer, "Expected EntityDef");
        }
        _consume_char(lexer, '>', "Expected '>'");
    }else{
        _err(lexer, "Unknown DTD markup declaration");
    }
}

static void _notationdecl(_cxml_lexer *lexer){
    /*
     * NotationDecl  ::=  '<!NOTATION' S Name S (ExternalID | PublicID) S? '>'
     * ExternalID    ::=  'SYSTEM' S SystemLiteral |  'PUBLIC' S PubidLiteral S SystemLiteral
     * PublicID      ::=  'PUBLIC' S PubidLiteral
     */
    if (strncmp(lexer->current, "NOTATION", 8)==0){
        _move(lexer, 8);
        _space(lexer);
        _identifier(lexer);
        _space(lexer);
        if (strncmp(lexer->current, "SYSTEM", 6)==0)
        {
            _externalid(lexer, 1);
        }else if (strncmp(lexer->current, "PUBLIC", 6)==0){
            _externalid(lexer, 1);  // 'PUBLIC' S PubidLiteral
            _space(lexer);
            // S SystemLiteral
            char expect = *lexer->current;
            if (expect == '\'' || expect == '"'){
                _literal(lexer);
            }
        }else{
            _err(lexer, "Expected ExternalID or PublicID");
        }
        // S? '>'
        _consume_char(lexer, '>', "Expected '>'");
    }else{
        _err(lexer, "Unknown DTD markup declaration");
    }
}

static void _pi(_cxml_lexer *lexer){
    // skip '<?'
    _move(lexer, 2);
    while (*lexer->current != '?' && !is_at_end(lexer)){
        cxml__move(lexer);
    }
    if (*lexer->current != '?' || *(lexer->current + 1) != '>'){
        _err(lexer, "Invalid processing instruction");
    }
    // escape '?>'
    _move(lexer, 2);
}

static void _comment(_cxml_lexer *lexer){
    // skip <!--
    _move(lexer, 4);
    while (*lexer->current != '-' && !is_at_end(lexer)) {
        cxml__move(lexer);

        if (*lexer->current == '-' && *(lexer->current + 1) != '-') {
            cxml__move(lexer);
        }
    }
    if ((*lexer->current) == '-'
        && *(lexer->current + 1) == '-'
        && *(lexer->current + 2) == '>')
    {
        // escape '-->'
        _move(lexer, 3);
    }else{
        _err(lexer, "Improperly terminated comment");
    }
}

static void _markupdecl(_cxml_lexer *lexer){
    // markupdecl -> elementdecl | AttlistDecl | EntityDecl
    //             | NotationDecl |  PI | Comment
    char next_ch = peek_next(lexer, 1);
    if (next_ch == '?'){
        // processing-instruction
        _pi(lexer);
    }else if ((next_ch == '!')    // <! - -
            && (peek_next(lexer, 2) == '-')
            && peek_next(lexer, 3) == '-')
    {
        // comment
        _comment(lexer);
    }else{
        // escape '<!'
        _move(lexer, 2);
        char next = peek_next(lexer, 1);
        switch (next)
        {
            case 'L':   // ELEMENT (elementdecl)
                _elementdecl(lexer);
                break;
            case 'T':   // ATTLIST (AttlistDecl)
                _attlistdecl(lexer);
                break;
            case 'N':   // ENTITY (EntityDecl)
                _entitydecl(lexer);
                break;
            case 'O':   // NOTATION (NotationDecl)
                _notationdecl(lexer);
                break;
            default:
                _err(lexer, "Unknown markup declaration");
        }
    }
}

static void _intsubset(_cxml_lexer *lexer){
    // intSubset   ::= (markupdecl | PEReference | S)*

    // skip '[' -> ('[' (markupdecl | PEReference | S)* ']' S?)? from lex_dtd()
    cxml__move(lexer);
    _space(lexer);
    while ((*lexer->current == '%' || *lexer->current == '<') && !is_at_end(lexer)){
        if (*lexer->current == '%'){
            _pereference(lexer);
        }else{
            _markupdecl(lexer);
        }
        _space(lexer);
    }
}

static _cxml_token lex_dtd(_cxml_lexer *lexer){
    // doctypedecl -> '<!DOCTYPE' S Name (S ExternalID)? S? ('[' intSubset* ']' S?)? '>'
    // escape '!DOCTYPE'
    int line = lexer->line;
    _move(lexer, 8);
    _space(lexer);
    if (_is_id(*lexer->current)){ // NAME
        // reset start to the beginning of the dtd name.
        // this is done because the beginning '<!DOCTYPE' would be added by the parser.
        lexer->start = lexer->current;
        lexer->start_line = lexer->line;
        lexer->start_column = lexer->column;
        lexer->start_byte_offset = lexer->byte_offset;
        _cxml_token token;
        token.type = CXML_TOKEN_DOCTYPE;
        _identifier(lexer);
        int short_len = _cxml_int_cast(lexer->current - lexer->start);
        // (S ExternalID)? S?
        // ExternalID -> 'SYSTEM' S SystemLiteral | 'PUBLIC' S PubidLiteral S SystemLiteral
        _space(lexer);
        if (strncmp(lexer->current, "SYSTEM", 6) == 0)
        {
            _externalid(lexer, 1);
        }else if (strncmp(lexer->current, "PUBLIC", 6) == 0){
            _externalid(lexer, 2);
        }
        // ('[' intSubset* ']' S?)?
        if (*lexer->current == '['){
            _intsubset(lexer);
            if (*lexer->current == ']'){
                cxml__move(lexer);
            }else {
                _err(lexer, "Expected ']'");
            }
        }
        // S? '>'
        _consume_char(lexer, '>', "Expected '>' at end of DTD");
        token.start = lexer->start;
        token.line = line;
        token.column = lexer->start_column;
        token.byte_offset = lexer->start_byte_offset;
        token.literal_type = CXML_NON_LITERAL;
        if (!lexer->cfg.preserve_dtd_structure){
            token.length = short_len;
        }else{
            // do not include '>', since the parser would add it itself -> - 1.
            token.length = _cxml_int_cast(lexer->current - lexer->start) - 1;
        }
        return token;
    }else{
        // first 20 chars
        _err(lexer, "Invalid DTD NAME");
        return new_cxml_token(lexer, CXML_TOKEN_ERROR);
    }
}


static _cxml_token_t lex_value(_cxml_lexer *cxlexer) {
    if (!cxlexer->_should_stream && cxlexer->end) {
        char *lt = (char *)memchr(
            cxlexer->current, '<', (size_t)(cxlexer->end - cxlexer->current));
        cxml__advance_to(cxlexer, lt ? lt : cxlexer->end);
        return CXML_TOKEN_TEXT;
    }
    while (!is_at_end(cxlexer) && peek(cxlexer) != '<') {
        cxml__move(cxlexer);
    }
    return CXML_TOKEN_TEXT;
}


static _cxml_token lex_string(_cxml_lexer *cxlexer) {
    char ch = peek_prev(cxlexer, 1) == '\'' ? '\'' : '"';
    if (!cxlexer->_should_stream && cxlexer->end) {
        char *q = (char *)memchr(
            cxlexer->current, (unsigned char)ch,
            (size_t)(cxlexer->end - cxlexer->current));
        if (!q) {
            cxml__advance_to(cxlexer, cxlexer->end);
            return new_cxml_err_token(cxlexer, "Unterminated string -> ");
        }
        cxml__advance_to(cxlexer, q + 1);
        cxlexer->start++;  // escape beginning quotation '"' | '\''
        cxlexer->start_column++;
        cxlexer->start_byte_offset++;
        return new_cxml_token(cxlexer, CXML_TOKEN_STRING);
    }
    while (!is_at_end(cxlexer) && *cxlexer->current != ch) {
        cxml__move(cxlexer);
    }
    if (is_at_end(cxlexer))
        return new_cxml_err_token(cxlexer, "Unterminated string -> ");
    cxml__move(cxlexer);
    cxlexer->start++;  // escape beginning quotation '"' | '\''
    cxlexer->start_column++;
    cxlexer->start_byte_offset++;
    return new_cxml_token(cxlexer, CXML_TOKEN_STRING);
}


static _cxml_token_t lex_cdata(_cxml_lexer *cxlexer){
    _move(cxlexer, 8);
    if (!cxlexer->_should_stream && cxlexer->end) {
        while (cxlexer->current < cxlexer->end) {
            char *br = (char *)memchr(
                cxlexer->current, ']', (size_t)(cxlexer->end - cxlexer->current));
            if (!br) {
                cxml__advance_to(cxlexer, cxlexer->end);
                cxlexer->error = true;
                return CXML_TOKEN_CDATA;
            }
            if (br + 2 < cxlexer->end && br[1] == ']' && br[2] == '>') {
                cxml__advance_to(cxlexer, br + 3);
                return CXML_TOKEN_CDATA;
            }
            cxml__advance_to(cxlexer, br + 1);
        }
        cxlexer->error = true;
        return CXML_TOKEN_CDATA;
    }
    while (!is_at_end(cxlexer)){
        // handle ']' in cdata when ']' doesn't terminate the cdata
        if ((*cxlexer->current == ']' && *(cxlexer->current + 1) != ']'))
        {
            cxml__move(cxlexer);
        }else if ((*cxlexer->current == ']' && *(cxlexer->current + 1) == ']'))
        {
            if (*(cxlexer->current + 2) != '>'){
                cxml__move(cxlexer);
            }else{
                break;
            }
        }else{
            cxml__move(cxlexer);
        }
    }
    if (is_at_end(cxlexer)){
        cxlexer->error = true;
        return CXML_TOKEN_CDATA;
    }
    cxml__move(cxlexer);
    if (*cxlexer->current == ']'){
        cxml__move(cxlexer);
        if (*cxlexer->current == '>'){
            cxml__move(cxlexer);
            return CXML_TOKEN_CDATA;
        }
    }
    cxlexer->error = true;
    return CXML_TOKEN_CDATA;
}


_cxml_token cxml_get_token(_cxml_lexer *cxlexer) {
#define RETURN(val)     \
    if (cxlexer->_should_stream) cxlexer->_returned++;    \
    return val;

    // reset the buffer after a _cxml_token has been created and
    // returned (to the parser) successfully.
    if (cxlexer->_should_stream && cxlexer->_returned){
        // we only try to reset (resize and adjust the stream buffer)
        // when the amount of bytes consumed >= 75% of the buffer's original size
        if ((cxlexer->current - cxlexer->_stream_obj._stream_buff)
             >= (long) (cxlexer->_stream_obj._chunk_start_size * 0.75))
        {
            _cxml__reset_stream_buffer(cxlexer);
        }
        cxlexer->_returned = 0;
    }

    start:
    // In "preserve space" option,
    // this could potentially be a value (text), may be valid (text) or
    // invalid (spaces separating two different tags/elements)
    if (cxml__is_space(*cxlexer->current)) skip_whitespace(cxlexer);

    cxlexer->start = cxlexer->current;
    cxlexer->start_line = cxlexer->line;
    cxlexer->start_column = cxlexer->column;
    cxlexer->start_byte_offset = cxlexer->byte_offset;

    char ch = get_char(cxlexer);

    if (!is_open_or_close(cxlexer, ch) && (cxlexer->vflag == '>')){
        RETURN (new_cxml_token(cxlexer, lex_value(cxlexer)))
    }
    if (_cxml__is_alpha(ch)) {
        RETURN (new_cxml_token(cxlexer, lex_attr_identifier(cxlexer)))
    }
    switch (ch)
    {
        case '<':
        {
            if ((unsigned char)(*cxlexer->current) == '!')
            {
                if (is_comment(cxlexer)){
                    _cxml_token comment_tok = lex_comment(cxlexer);
                    if (cxlexer->preserve_cm) {
                        RETURN (cxlexer->error ?
                                new_cxml_err_token(cxlexer, "Comment not properly closed! -> ") :
                                comment_tok)
                    }
                    goto start;
                }
                else if (is_cdata(cxlexer)){
                    _cxml_token_t cdata = lex_cdata(cxlexer);
                    if (cxlexer->preserve_cd){
                        RETURN(cxlexer->error ?
                               new_cxml_err_token(cxlexer, "CDATA-SECT not properly closed! -> ") :
                               new_cxml_token(cxlexer, cdata))
                    }
                    goto start;
                }
                else if (is_dtd(cxlexer)) {
                    RETURN (lex_dtd(cxlexer))
                }
                else{
                    RETURN(new_cxml_err_token(cxlexer, "Invalid token -> "))
                }
            }
            else {
                cxlexer->vflag = 0;
                RETURN (new_cxml_token(cxlexer, CXML_TOKEN_L_THAN))
            }
        }
        case '>':
            // catch false positives. '>' could be the first char in a text
            // so if value flag (`vflag`) was just previously set, then the
            // current '>' is actually part of a text value
            if (cxlexer->vflag == '>'){
                // false positive; it's just a text
                RETURN (new_cxml_token(cxlexer, lex_value(cxlexer)))
            }
            // <f>...value...</f>.. set value flag
            cxlexer->vflag = '>';
            RETURN (new_cxml_token(cxlexer, CXML_TOKEN_G_THAN))
        case '\'':
        case '"':
            RETURN (lex_string(cxlexer))
        case '?':
            RETURN (new_cxml_token(cxlexer, CXML_TOKEN_Q_MARK))
        case '=':
            RETURN (new_cxml_token(cxlexer, CXML_TOKEN_EQUAL))
        case '/':
            RETURN (new_cxml_token(cxlexer, CXML_TOKEN_F_SLASH))
        case ':':
            RETURN (new_cxml_token(cxlexer, CXML_TOKEN_COLON))
        default:
            if (is_at_end(cxlexer)) return new_cxml_token(cxlexer, CXML_TOKEN_EOF);
            // eof' any unknown character, and rely on the parser for
            // figuring out if parsing can continue of not.
            RETURN (isdigit((unsigned char)ch)                  ?  // text at wrong position?
                    new_cxml_token(cxlexer, lex_value(cxlexer)) :
                    new_cxml_err_token(cxlexer, "Unrecognized character found -> "))
    }
#undef RETURN
}

char* cxml_token_type_as_str(_cxml_token_t type){
    char* type_str = NULL;
    switch (type) {
        case CXML_TOKEN_G_THAN:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-GREATER-THAN);
            break;
        case CXML_TOKEN_L_THAN:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-LESS-THAN);
            break;
        case CXML_TOKEN_Q_MARK:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-QUESTION-MARK);
            break;
        case CXML_TOKEN_EQUAL:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-EQUAL);
            break;
        case CXML_TOKEN_TEXT:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-TEXT);
            break;
        case CXML_TOKEN_F_SLASH:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-FORWARD-SLASH);
            break;
        case CXML_TOKEN_STRING:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-STRING);
            break;
        case CXML_TOKEN_VALUE:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-VALUE);
            break;
        case CXML_TOKEN_IDENTIFIER:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-IDENTIFIER);
            break;
        case CXML_TOKEN_COMMENT:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-COMMENT);
            break;
        case CXML_TOKEN_DOCTYPE:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-DOCTYPE);
            break;
        case CXML_TOKEN_EOF:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-EOF);
            break;
        case CXML_TOKEN_ERROR:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-ERROR);
            break;
        case CXML_TOKEN_CDATA:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-CDATA);
            break;
        case CXML_TOKEN_COLON:
            type_str = TOKENTYPE_TO_STR(CXML-TOKEN-COLON);
            break;
        default:
            type_str = TOKENTYPE_TO_STR(CXML-UNKNOWN-TOKEN);
            break;
    }
    return type_str;
}

void cxml_print_tokens(const char *src) {
    if (!src) return;
    _cxml_lexer lexer;
    _cxml_lexer_init(&lexer, src, NULL, 0);
    _cxml_token token;
    int line = 0;

    printf("-----------------------------------------------------------\n");

    //Line_No   TokenType   Token_Value

    while (true) {
        token = cxml_get_token(&lexer);
        if (line != token.line) {
            line = token.line;
            printf("%04d\t\t", token.line);
        } else {
            printf("%4s\t\t", "|");
        }
        printf("%02d\t\t", token.type);
        printf("%*s\t\t", 0x1e, cxml_token_type_as_str(token.type));
        printf("'%.*s'\n", token.length, token.start);
        if (token.type == CXML_TOKEN_ERROR || token.type == CXML_TOKEN_EOF) {
            if (token.owns_start) FREE(token.start);
            break;
        }
    }
}
