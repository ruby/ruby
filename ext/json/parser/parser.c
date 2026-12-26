#include "../json.h"
#include "../vendor/fast_float_parser.h"
#include "../simd/simd.h"

static VALUE mJSON, eNestingError, eParserError, Encoding_UTF_8;
static VALUE CNaN, CInfinity, CMinusInfinity, JSON_empty_string;

static ID i_new, i_try_convert, i_encode, i_at_line, i_at_column, i_at_json_path;
#ifndef HAVE_RB_STR_TO_INTERNED_STR
static ID i_uminus;
#endif

static VALUE sym_max_nesting, sym_allow_nan, sym_allow_trailing_comma, sym_allow_comments,
             sym_allow_control_characters, sym_allow_invalid_escape, sym_symbolize_names,
             sym_freeze, sym_decimal_class, sym_on_load, sym_allow_duplicate_key;

static int binary_encindex;
static int utf8_encindex;

#ifndef HAVE_RB_HASH_BULK_INSERT
// For TruffleRuby
static void
rb_hash_bulk_insert(rb_len_t count, const VALUE *pairs, VALUE hash)
{
    rb_len_t index = 0;
    while (index < count) {
        VALUE name = pairs[index++];
        VALUE value = pairs[index++];
        rb_hash_aset(hash, name, value);
    }
    RB_GC_GUARD(hash);
}
#endif

#ifndef HAVE_RB_HASH_NEW_CAPA
#define rb_hash_new_capa(n) rb_hash_new()
#endif

#ifdef HAVE_RB_STR_SCRUB
#define json_str_scrub(str) rb_str_scrub(str, Qnil)
#else
// For TruffleRuby, which declares rb_str_scrub but doesn't implement it.
static VALUE json_str_scrub(VALUE str)
{
    return rb_funcall(str, rb_intern("scrub"), 0);
}
#endif

#ifndef HAVE_RB_STR_TO_INTERNED_STR
static VALUE rb_str_to_interned_str(VALUE str)
{
    return rb_funcall(rb_str_freeze(str), i_uminus, 0);
}
#endif

/* name cache */

#include <string.h>
#include <ctype.h>

#ifdef HAVE_RUBY_SCAN_FLOAT
#include "ruby/util.h"
#endif

// Object names are likely to be repeated, and are frozen.
// As such we can re-use them if we keep a cache of the ones we've seen so far,
// and save much more expensive lookups into the global fstring table.
// This cache implementation is deliberately simple, as we're optimizing for compactness,
// to be able to fit safely on the stack.
// As such, binary search into a sorted array gives a good tradeoff between compactness and
// performance.
#define JSON_RVALUE_CACHE_CAPA 63
typedef struct rvalue_cache_struct {
    int length;
    VALUE entries[JSON_RVALUE_CACHE_CAPA];
} rvalue_cache;

static void rvalue_cache_mark(rvalue_cache *cache)
{
    for (int index = 0; index < cache->length; index++) {
        rb_gc_mark_movable(cache->entries[index]);
    }
}

static void rvalue_cache_compact(rvalue_cache *cache)
{
    for (int index = 0; index < cache->length; index++) {
        cache->entries[index] = rb_gc_location(cache->entries[index]);
    }
}

static rb_encoding *enc_utf8;

#define JSON_RVALUE_CACHE_MAX_ENTRY_LENGTH 55

static inline VALUE build_interned_string(const char *str, const size_t length)
{
# ifdef HAVE_RB_ENC_INTERNED_STR
    return rb_enc_interned_str(str, (rb_len_t)length, enc_utf8);
# else
    VALUE rstring = rb_utf8_str_new(str, (rb_len_t)length);
    return rb_funcall(rb_str_freeze(rstring), i_uminus, 0);
# endif
}

// Returns the Symbol for an object key, or Qundef when the key is not valid
// UTF-8, for which rb_str_intern would raise EncodingError.
static inline VALUE json_symbolize_key(VALUE str)
{
    if (RB_UNLIKELY(rb_enc_str_coderange(str) == ENC_CODERANGE_BROKEN)) {
        return Qundef;
    }
    return rb_str_intern(str);
}

static inline VALUE build_symbol(const char *str, const size_t length)
{
    return json_symbolize_key(build_interned_string(str, length));
}

static void rvalue_cache_insert_at(rvalue_cache *cache, int index, VALUE rstring)
{
    MEMMOVE(&cache->entries[index + 1], &cache->entries[index], VALUE, cache->length - index);
    cache->length++;
    cache->entries[index] = rstring;
}

#define rstring_cache_memcmp memcmp

#if JSON_CPU_LITTLE_ENDIAN_64BITS
#if __has_builtin(__builtin_bswap64)
#undef rstring_cache_memcmp
ALWAYS_INLINE(static) int rstring_cache_memcmp(const char *str, const char *rptr, const size_t length)
{
    // The libc memcmp has numerous complex optimizations, but in this particular case,
    // we know the string is small (JSON_RVALUE_CACHE_MAX_ENTRY_LENGTH), so being able to
    // inline a simpler memcmp outperforms calling the libc version.
    size_t i = 0;

    for (; i + 8 <= length; i += 8) {
        uint64_t a, b;
        memcpy(&a, str + i, 8);
        memcpy(&b, rptr + i, 8);
        if (a != b) {
            a = __builtin_bswap64(a);
            b = __builtin_bswap64(b);
            return (a < b) ? -1 : 1;
        }
    }

    for (; i < length; i++) {
        if (str[i] != rptr[i]) {
            return (str[i] < rptr[i]) ? -1 : 1;
        }
    }

    return 0;
}
#endif
#endif

ALWAYS_INLINE(static) int rstring_cache_cmp(const char *str, const size_t length, VALUE rstring)
{
    const char *rstring_ptr;
    rb_len_t rstring_length;

    RSTRING_GETMEM(rstring, rstring_ptr, rstring_length);

    if (length == (size_t)rstring_length) {
        return rstring_cache_memcmp(str, rstring_ptr, length);
    } else {
        return length < (size_t)rstring_length ? -1 : 1;
    }
}

ALWAYS_INLINE(static) VALUE rstring_cache_fetch(rvalue_cache *cache, const char *str, const size_t length)
{
    int low = 0;
    int high = cache->length - 1;

    while (low <= high) {
        int mid = (high + low) >> 1;
        VALUE entry = cache->entries[mid];
        int cmp = rstring_cache_cmp(str, length, entry);

        if (cmp == 0) {
            return entry;
        } else if (cmp > 0) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }

    VALUE rstring = build_interned_string(str, length);

    if (cache->length < JSON_RVALUE_CACHE_CAPA) {
        rvalue_cache_insert_at(cache, low, rstring);
    }
    return rstring;
}

// Returns the Symbol for an object key from the cache, building and caching it
// on a miss. Returns Qundef, and caches nothing, when the key is not valid UTF-8.
static VALUE rsymbol_cache_fetch(rvalue_cache *cache, const char *str, const size_t length)
{
    int low = 0;
    int high = cache->length - 1;

    while (low <= high) {
        int mid = (high + low) >> 1;
        VALUE entry = cache->entries[mid];
        int cmp = rstring_cache_cmp(str, length, rb_sym2str(entry));

        if (cmp == 0) {
            return entry;
        } else if (cmp > 0) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }

    VALUE rsymbol = build_symbol(str, length);

    if (RB_LIKELY(!UNDEF_P(rsymbol)) && cache->length < JSON_RVALUE_CACHE_CAPA) {
        rvalue_cache_insert_at(cache, low, rsymbol);
    }
    return rsymbol;
}

/* rvalue stack */

#define RVALUE_STACK_INITIAL_CAPA 128

enum rvalue_stack_type {
    RVALUE_STACK_HEAP_ALLOCATED = 0,
    RVALUE_STACK_STACK_ALLOCATED = 1,
};

typedef struct rvalue_stack_struct {
    enum rvalue_stack_type type;
    size_t capa;
    size_t head;
    VALUE *ptr;
} rvalue_stack;

static rvalue_stack *rvalue_stack_spill(rvalue_stack *old_stack, VALUE *handle, rvalue_stack **stack_ref);

static rvalue_stack *rvalue_stack_grow(rvalue_stack *stack, VALUE *handle, rvalue_stack **stack_ref)
{
    size_t required = stack->capa ? stack->capa * 2 : RVALUE_STACK_INITIAL_CAPA;

    if (stack->type == RVALUE_STACK_STACK_ALLOCATED) {
        stack = rvalue_stack_spill(stack, handle, stack_ref);
    } else {
        JSON_SIZED_REALLOC_N(stack->ptr, VALUE, required, stack->capa);
        stack->capa = required;
    }
    return stack;
}

static VALUE rvalue_stack_push(rvalue_stack *stack, VALUE value, VALUE *handle, rvalue_stack **stack_ref)
{
    JSON_ASSERT(stack->type != RVALUE_STACK_STACK_ALLOCATED || handle);

    if (RB_UNLIKELY(stack->head >= stack->capa)) {
        stack = rvalue_stack_grow(stack, handle, stack_ref);
    }

    stack->ptr[stack->head] = value;
    stack->head++;

    return value;
}

static inline VALUE *rvalue_stack_peek(rvalue_stack *stack, size_t count)
{
    // stack->ptr may be NULL (e.g. a resumable parser that hasn't pushed anything yet),
    // in which case count is 0. `NULL + 0` is UB in C, so do the arithmetic on uintptr_t
    // to avoid both the UB and a branch.
    return (VALUE *)((uintptr_t)stack->ptr + (uintptr_t)(stack->head - count) * sizeof(VALUE));
}

static inline void rvalue_stack_pop(rvalue_stack *stack, size_t count)
{
    stack->head -= count;
}

static void rvalue_stack_mark(void *ptr)
{
    rvalue_stack *stack = (rvalue_stack *)ptr;
    size_t index;
    if (stack && stack->ptr) {
        for (index = 0; index < stack->head; index++) {
            rb_gc_mark_movable(stack->ptr[index]);
        }
    }
}

static void rvalue_stack_free_buffer(rvalue_stack *stack)
{
    JSON_SIZED_FREE_N(stack->ptr, stack->capa);
    stack->ptr = NULL;
}

static void rvalue_stack_free(void *ptr)
{
    rvalue_stack *stack = (rvalue_stack *)ptr;
    if (stack) {
        rvalue_stack_free_buffer(stack);
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
        JSON_SIZED_FREE(stack);
#endif
    }
}

static size_t rvalue_stack_memsize(const void *ptr)
{
    const rvalue_stack *stack = (const rvalue_stack *)ptr;
    size_t memsize = sizeof(VALUE) * stack->capa;
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    memsize += sizeof(rvalue_stack);
#endif
    return memsize;
}

static void rvalue_stack_compact(void *ptr)
{
    rvalue_stack *stack = (rvalue_stack *)ptr;
    size_t index;
    if (stack && stack->ptr) {
        for (index = 0; index < stack->head; index++) {
            stack->ptr[index] = rb_gc_location(stack->ptr[index]);
        }
    }
}

static const rb_data_type_t JSON_Parser_rvalue_stack_type = {
    .wrap_struct_name = "JSON::Ext::Parser/rvalue_stack",
    .function = {
        .dmark = rvalue_stack_mark,
        .dfree = rvalue_stack_free,
        .dsize = rvalue_stack_memsize,
        .dcompact = rvalue_stack_compact,
    },
    // We deliberately don't declare rvalue_stack as RUBY_TYPED_WB_PROTECTED
    // because it churns a lot of values so trigering write barriers every time is very costly.
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_EMBEDDABLE,
};

static rvalue_stack *rvalue_stack_spill(rvalue_stack *old_stack, VALUE *handle, rvalue_stack **stack_ref)
{
    rvalue_stack *stack;
    VALUE stack_handle = TypedData_Make_Struct(0, rvalue_stack, &JSON_Parser_rvalue_stack_type, stack);
    MEMCPY(stack, old_stack, rvalue_stack, 1);

    stack->capa = old_stack->capa << 1;
    stack->ptr = ALLOC_N(VALUE, stack->capa);
    stack->type = RVALUE_STACK_HEAP_ALLOCATED;
    MEMCPY(stack->ptr, old_stack->ptr, VALUE, old_stack->head);

    *handle = stack_handle;
    *stack_ref = stack;

    return stack;
}

static void rvalue_stack_eagerly_release(VALUE handle)
{
    if (handle) {
        rvalue_stack *stack;
        TypedData_Get_Struct(handle, rvalue_stack, &JSON_Parser_rvalue_stack_type, stack);
#ifdef HAVE_RUBY_TYPED_EMBEDDABLE
        rvalue_stack_free_buffer(stack);
#else
        rvalue_stack_free(stack);
        RTYPEDDATA_DATA(handle) = NULL;
#endif
    }
}

/* frame stack */

// Iterative (non-recursive) parsing keeps an explicit stack of the containers
// currently being built, instead of relying on the C call stack. Each frame
// only needs enough bookkeeping to close its container: which kind it is, the
// rvalue_stack position where its children start (so we know how many to pop),
// and the cursor at its opening brace (used to rewind for duplicate key
// errors). Frames hold no VALUEs, so this stack needs no GC marking; it reuses
// the same stack-allocated-with-heap-spill strategy as the rvalue_stack so that
// it's freed even if parsing raises.
//
// The lifecycle helpers below (grow/push/peek/pop/spill/free/eagerly_release
// and the rb_data_type_t) deliberately mirror their rvalue_stack counterparts
// -- the element type and the absence of a mark function are the only real
// differences. Keep the two in sync: a fix to the spill/release or
// HAVE_RUBY_TYPED_EMBEDDABLE handling in one almost certainly belongs in the
// other.
#define JSON_FRAME_STACK_INITIAL_CAPA 32

enum json_frame_type {
    JSON_FRAME_ROOT,   // == JSON_PHASE_DONE
    JSON_FRAME_ARRAY,  // == JSON_PHASE_ARRAY_COMMA
    JSON_FRAME_OBJECT, // = JSON_PHASE_OBJECT_COMMA
};

// Where a frame is within its container's grammar. This is the entirety of the
// parser's "what to do next" state: json_parse_any dispatches on the top
// frame's phase and holds no resume state in C locals, so a parse can stop at
// any value boundary and be resumed purely from the (persistable) frame stack.
//
// The first three phases are deliberately equal to the corresponding json_frame_type
// to simplify the transition of phase in json_value_completed.
enum json_frame_phase {
    JSON_PHASE_DONE         = JSON_FRAME_ROOT,   // root only: the document value has been parsed
    JSON_PHASE_ARRAY_COMMA  = JSON_FRAME_ARRAY,  // after a value: expecting ',' or the closing ']'
    JSON_PHASE_OBJECT_COMMA = JSON_FRAME_OBJECT,  // after a value: expecting ',' or the closing '}'
    JSON_PHASE_VALUE,  // expecting a value (document root, array element, or object value after ':')
    JSON_PHASE_OBJECT_KEY,    // expecting a '"' key (after '{' or ',')
    JSON_PHASE_OBJECT_COLON,  // object only: after a key, expecting ':'
};

typedef struct json_frame_struct {
    enum json_frame_type type;
    enum json_frame_phase phase;
    size_t value_stack_head;    // rvalue_stack->head when this container opened
    size_t start_offset; // object frames only (non-resumable, the '{'); 0 otherwise
} json_frame;

typedef struct json_frame_stack_struct {
    enum rvalue_stack_type type; // shared with rvalue_stack: is ptr stack- or heap-allocated
    size_t capa;
    size_t head;
    json_frame *ptr;
} json_frame_stack;

typedef struct JSON_ParserStruct {
    VALUE on_load_proc;
    VALUE decimal_class;
    ID decimal_method_id;
    size_t max_nesting;
    bool allow_comments;
    bool allow_duplicate_key;
    bool allow_nan;
    bool allow_trailing_comma;
    bool allow_control_characters;
    bool allow_invalid_escape;
    bool symbolize_names;
    bool freeze;
    bool initialized;
} JSON_ParserConfig;

typedef struct JSON_ParserStateStruct {
    VALUE *value_stack_handle;
    VALUE *frame_stack_handle;
    const char *start;
    const char *cursor;
    const char *end;
    rvalue_stack *value_stack;
    json_frame_stack *frames;
    rvalue_cache name_cache;
    size_t in_array;
    size_t current_nesting;
    VALUE parser;
    const char *resume_token;
    const char *resume_scan;
} JSON_ParserState;

static json_frame_stack *json_frame_stack_spill(json_frame_stack *old_stack, VALUE *handle, json_frame_stack **stack_ref);

static json_frame_stack *json_frame_stack_grow(json_frame_stack *stack, VALUE *handle, json_frame_stack **stack_ref)
{
    size_t required = stack->capa ? stack->capa * 2 : JSON_FRAME_STACK_INITIAL_CAPA;

    if (stack->type == RVALUE_STACK_STACK_ALLOCATED) {
        stack = json_frame_stack_spill(stack, handle, stack_ref);
    } else {
        JSON_SIZED_REALLOC_N(stack->ptr, json_frame, required, stack->capa);
        stack->capa = required;
    }
    return stack;
}

static json_frame *json_frame_stack_push(JSON_ParserState *state, json_frame frame)
{
    json_frame_stack *stack = state->frames;

    JSON_ASSERT(stack->type != RVALUE_STACK_STACK_ALLOCATED || state->frame_stack_handle);

    if (RB_UNLIKELY(stack->head >= stack->capa)) {
        stack = json_frame_stack_grow(stack, state->frame_stack_handle, &state->frames);
    }

    json_frame *frame_ptr = &stack->ptr[stack->head++];
    *frame_ptr = frame;
    return frame_ptr;
}

static inline json_frame *json_frame_stack_peek(json_frame_stack *stack)
{
    return &stack->ptr[stack->head - 1];
}

static inline void json_frame_stack_pop(json_frame_stack *stack)
{
    stack->head--;
}

static void json_frame_stack_free_buffer(json_frame_stack *stack)
{
    JSON_SIZED_FREE_N(stack->ptr, stack->capa);
    stack->ptr = NULL;
}

static void json_frame_stack_free(void *ptr)
{
    json_frame_stack *stack = (json_frame_stack *)ptr;
    if (stack) {
        json_frame_stack_free_buffer(stack);
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
        JSON_SIZED_FREE(stack);
#endif
    }
}

static size_t json_frame_stack_memsize(const void *ptr)
{
    const json_frame_stack *stack = (const json_frame_stack *)ptr;

    size_t memsize = sizeof(json_frame) * stack->capa;
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    memsize += sizeof(json_frame_stack);
#endif
    return memsize;
}

static const rb_data_type_t JSON_Parser_frame_stack_type = {
    .wrap_struct_name = "JSON::Ext::Parser/frame_stack",
    .function = {
        .dmark = NULL,
        .dfree = json_frame_stack_free,
        .dsize = json_frame_stack_memsize,
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_EMBEDDABLE,
};

static json_frame_stack *json_frame_stack_spill(json_frame_stack *old_stack, VALUE *handle, json_frame_stack **stack_ref)
{
    json_frame_stack *stack;
    *handle = TypedData_Make_Struct(0, json_frame_stack, &JSON_Parser_frame_stack_type, stack);
    *stack_ref = stack;
    MEMCPY(stack, old_stack, json_frame_stack, 1);

    stack->capa = old_stack->capa << 1;
    stack->ptr = ALLOC_N(json_frame, stack->capa);
    stack->type = RVALUE_STACK_HEAP_ALLOCATED;
    MEMCPY(stack->ptr, old_stack->ptr, json_frame, old_stack->head);
    return stack;
}

static void json_frame_stack_eagerly_release(VALUE handle)
{
    if (handle) {
        json_frame_stack *stack;
        TypedData_Get_Struct(handle, json_frame_stack, &JSON_Parser_frame_stack_type, stack);
#ifdef HAVE_RUBY_TYPED_EMBEDDABLE
        json_frame_stack_free_buffer(stack);
#else
        json_frame_stack_free(stack);
        RTYPEDDATA_DATA(handle) = NULL;
#endif
    }
}

static int convert_UTF32_to_UTF8(char *buf, uint32_t ch)
{
    int len = 1;
    if (ch <= 0x7F) {
        buf[0] = (char) ch;
    } else if (ch <= 0x07FF) {
        buf[0] = (char) ((ch >> 6) | 0xC0);
        buf[1] = (char) ((ch & 0x3F) | 0x80);
        len++;
    } else if (ch <= 0xFFFF) {
        buf[0] = (char) ((ch >> 12) | 0xE0);
        buf[1] = (char) (((ch >> 6) & 0x3F) | 0x80);
        buf[2] = (char) ((ch & 0x3F) | 0x80);
        len += 2;
    } else if (ch <= 0x1fffff) {
        buf[0] =(char) ((ch >> 18) | 0xF0);
        buf[1] =(char) (((ch >> 12) & 0x3F) | 0x80);
        buf[2] =(char) (((ch >> 6) & 0x3F) | 0x80);
        buf[3] =(char) ((ch & 0x3F) | 0x80);
        len += 3;
    } else {
        buf[0] = '?';
    }
    return len;
}

static inline size_t rest(JSON_ParserState *state) {
    return state->end - state->cursor;
}

static inline bool eos(JSON_ParserState *state) {
    return state->cursor >= state->end;
}

static inline char peek(JSON_ParserState *state)
{
    if (RB_UNLIKELY(eos(state))) {
        return 0;
    }
    return *state->cursor;
}

static inline void json_suspend_scan(JSON_ParserState *state, const char *token, const char *scanned)
{
    state->resume_token = token;
    state->resume_scan = scanned;
}

static inline bool json_resume_scan(JSON_ParserState *state, const char *token)
{
    if (token != state->resume_token) {
        return false;
    }
    state->cursor = state->resume_scan;
    state->resume_token = NULL;
    return true;
}

static inline void json_resume_whitespace(JSON_ParserState *state, const char *bracket)
{
    if (!json_resume_scan(state, bracket) && state->resume_token && state->resume_token > bracket) {
        state->cursor = state->resume_token;
    }
}

static void cursor_position(JSON_ParserState *state, size_t *line_out, rb_len_t *column_out)
{
    JSON_ASSERT(!state->parser);
    JSON_ASSERT(state->cursor);
    JSON_ASSERT(state->cursor <= state->end);

    // Redundant but helpful for hardening
    if (RB_UNLIKELY(state->cursor > state->end)) {
        state->cursor = state->end;
    }

    const char *cursor = state->cursor;
    size_t line = 1;

    while (cursor > state->start && cursor[-1] != '\n') {
        cursor--;
    }
    rb_len_t column = rb_enc_strlen(cursor, state->cursor, enc_utf8) + 1;

    while (cursor > state->start) {
        if (*--cursor == '\n') {
            line++;
        }
    }
    *line_out = line;
    *column_out = column;
}

#define PARSE_ERROR_FRAGMENT_LEN 32

// Appends source text to a parse error fragment, escaping control characters as
// JSON.generate would.
static void json_fragment_cat(VALUE fragment, const char *ptr, size_t len)
{
    static const char hexdig[] = "0123456789abcdef";
    const char *start = ptr;
    const char *end = ptr + len;

    for (; ptr < end; ptr++) {
        unsigned char ch = (unsigned char)*ptr;
        if (RB_LIKELY(ch >= 0x20)) {
            continue;
        }

        rb_str_cat(fragment, start, ptr - start);
        switch (ch) {
            case '\b': rb_str_cat(fragment, "\\b", 2); break;
            case '\t': rb_str_cat(fragment, "\\t", 2); break;
            case '\n': rb_str_cat(fragment, "\\n", 2); break;
            case '\f': rb_str_cat(fragment, "\\f", 2); break;
            case '\r': rb_str_cat(fragment, "\\r", 2); break;
            default: {
                char escaped[6] = {'\\', 'u', '0', '0', hexdig[ch >> 4], hexdig[ch & 0xf]};
                rb_str_cat(fragment, escaped, sizeof(escaped));
                break;
            }
        }
        start = ptr + 1;
    }
    rb_str_cat(fragment, start, end - start);
}

// Formats a parse error message, filling the format's %s with the source text
// at the cursor, quoted, or with EOF. The quoted text is always valid UTF-8:
// each invalid byte sequence is replaced with U+FFFD.
static VALUE build_parse_error_message(const char *format, JSON_ParserState *state)
{
    const char *ptr = "EOF";
    VALUE fragment = Qnil;
    if (state->cursor && state->cursor < state->end) {
        const char *cursor = state->cursor;
        size_t len = 0;
        while (len < PARSE_ERROR_FRAGMENT_LEN) {
            char ch = cursor[len];
            if (!ch || ch == '\n' || ch == ' ' || ch == '\t' || ch == '\r') {
                break;
            }
            len++;
        }

        if (len == 0) {
            // The cursor is on the byte that ends a fragment, e.g. a raw tab in a string.
            len = 1;
        } else if (len == PARSE_ERROR_FRAGMENT_LEN) {
            // Don't split a multibyte character at the byte limit; one has
            // at most 3 continuation bytes.
            size_t min_len = len - 3;
            while (len > min_len && (unsigned char)cursor[len] >= 0x80 && (unsigned char)cursor[len] < 0xC0) {
                len--;
            }
        }

        fragment = rb_utf8_str_new_cstr("'");
        json_fragment_cat(fragment, cursor, len);
        rb_str_cat_cstr(fragment, "'");
        if (RB_UNLIKELY(rb_enc_str_coderange(fragment) == ENC_CODERANGE_BROKEN)) {
            fragment = json_str_scrub(fragment);
        }
        ptr = StringValueCStr(fragment);
    }

    VALUE message = rb_enc_sprintf(enc_utf8, format, ptr);
    RB_GC_GUARD(fragment);
    return message;
}

static VALUE json_path_new(JSON_ParserState *state, VALUE duplicate_key)
{
    VALUE path = rb_ary_new_capa(state->current_nesting);

    json_frame_stack *frames = state->frames;
    rvalue_stack *values = state->value_stack;

    for (size_t depth = 1; depth < frames->head; depth++) {
        json_frame *frame = &frames->ptr[depth];

        bool innermost = depth == frames->head - 1;
        size_t child_head = innermost ? values->head : frames->ptr[depth + 1].value_stack_head;
        size_t count = child_head - frame->value_stack_head;

        if (frame->type == JSON_FRAME_ARRAY) {
            rb_ary_push(path, SIZET2NUM(frame->phase == JSON_PHASE_ARRAY_COMMA ? count - 1 : count));
        } else if (innermost && !UNDEF_P(duplicate_key)) {
            rb_ary_push(path, duplicate_key);
        } else if (count & 1) {
            rb_ary_push(path, values->ptr[child_head - 1]);
        } else if (frame->phase == JSON_PHASE_OBJECT_COMMA && count >= 2) {
            rb_ary_push(path, values->ptr[child_head - 2]);
        } else {
            break;
        }
    }

    return path;
}

static VALUE parse_error_new(JSON_ParserState *state, VALUE message, size_t line, rb_len_t column, bool eos)
{
    VALUE exc = rb_exc_new_str(eParserError, message);
    rb_ivar_set(exc, i_at_line, SIZET2NUM(line));
    rb_ivar_set(exc, i_at_column, LEN2NUM(column));
    rb_ivar_set(exc, i_at_json_path, json_path_new(state, Qundef));
    return exc;
}

NORETURN(static) void raise_parse_error(const char *format, JSON_ParserState *state, bool eos)
{
    if (state->parser) { 
        if (eos) {
            // the error will be swallowed by ResumableParser#parse, so no
            // point building a message or backtrace.
            rb_throw_obj(state->parser, state->parser);
        } else {
            // line and columns can't be accurate in resumable
            rb_exc_raise(parse_error_new(state, build_parse_error_message(format, state), 0, 0, eos));
        }
    } else {
        VALUE message = build_parse_error_message(format, state);
        size_t line;
        rb_len_t column;
        cursor_position(state, &line, &column);
        rb_str_catf(message, " at line %"PRIuSIZE" column %"PRIdLEN, line, column);
        rb_exc_raise(parse_error_new(state, message, line, column, eos));
    }
}

NORETURN(static) void raise_eos_error(const char *format, JSON_ParserState *state)
{
    raise_parse_error(format, state, true);
}

NORETURN(static) void raise_syntax_error(const char *format, JSON_ParserState *state)
{
    raise_parse_error(format, state, false);
}

NORETURN(static) void raise_parse_error_at(const char *format, JSON_ParserState *state, const char *at, bool eos)
{
    state->cursor = at;
    raise_parse_error(format, state, eos);
}

NORETURN(static) void raise_eos_error_at(const char *format, JSON_ParserState *state, const char *at)
{
    raise_parse_error_at(format, state, at, true);
}

NORETURN(static) void raise_syntax_error_at(const char *format, JSON_ParserState *state, const char *at)
{
    raise_parse_error_at(format, state, at, false);
}

/* unicode */

static const signed char digit_values[256] = {
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, -1,
    -1, -1, -1, -1, -1, -1, 10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    10, 11, 12, 13, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1
};

static uint32_t unescape_unicode(JSON_ParserState *state, const char *sp, const char *spe)
{
    if (RB_UNLIKELY(sp > spe - 4)) {
        raise_syntax_error_at("incomplete unicode character escape sequence at %s", state, sp - 2);
    }

    const unsigned char *p = (const unsigned char *)sp;

    const signed char b0 = digit_values[p[0]];
    const signed char b1 = digit_values[p[1]];
    const signed char b2 = digit_values[p[2]];
    const signed char b3 = digit_values[p[3]];

    if (RB_UNLIKELY((signed char)(b0 | b1 | b2 | b3) < 0)) {
        raise_syntax_error_at("incomplete unicode character escape sequence at %s", state, sp - 2);
    }

    return ((uint32_t)b0 << 12) | ((uint32_t)b1 << 8) | ((uint32_t)b2 << 4) | (uint32_t)b3;
}

#define GET_PARSER_CONFIG                          \
    JSON_ParserConfig *config;                      \
    TypedData_Get_Struct(self, JSON_ParserConfig, &JSON_ParserConfig_type, config)

static const rb_data_type_t JSON_ParserConfig_type;

NOINLINE(static) void
json_eat_comments(JSON_ParserState *state, JSON_ParserConfig *config, const char *resume_pos)
{
    if (!config->allow_comments) {
        raise_syntax_error("unexpected token %s", state);
    }

    const char *start = state->cursor;
    // An incomplete comment suspends a resumable parse by rewinding the cursor
    // and throwing. Callers that already consumed a token not yet committed to
    // the frame stack pass resume_pos so the rewind re-reads that token too.
    // Non-resumable error positions keep pointing at the comment either way.
    const char *rewind_pos = (state->parser && resume_pos) ? resume_pos : start;
    state->cursor++;

    switch (peek(state)) {
        case '/': {
            json_resume_scan(state, start);
            const char *newline = memchr(state->cursor, '\n', state->end - state->cursor);
            if (!newline) {
                // state->parser marks resumable mode, where the buffer end is only a
                // chunk boundary: the terminating newline may still arrive, so leave
                // the comment unterminated instead of consuming to end as a one-shot
                // parse would.
                if (state->parser) {
                    json_suspend_scan(state, start, state->end);
                    raise_eos_error_at("unterminated comment, expected end of line", state, rewind_pos);
                }
                state->cursor = state->end;
            } else {
                state->cursor = newline + 1;
            }
            break;
        }
        case '*': {
            state->cursor++;
            json_resume_scan(state, start);

            while (true) {
                const char *next_match = memchr(state->cursor, '*', state->end - state->cursor);
                if (!next_match) {
                    bool trailing_star = state->end - start > 2 && state->end[-1] == '*';
                    json_suspend_scan(state, start, trailing_star ? state->end - 1 : state->end);
                    raise_eos_error_at("unterminated comment, expected closing '*/'", state, rewind_pos);
                }

                state->cursor = next_match + 1;
                if (peek(state) == '/') {
                    state->cursor++;
                    break;
                }
            }
            break;
        }
        default:
            raise_parse_error_at("unexpected token %s", state, eos(state) ? rewind_pos : start, eos(state));
            break;
    }
}

ALWAYS_INLINE(static) void
json_eat_whitespace_resume_at(JSON_ParserState *state, JSON_ParserConfig *config, bool include_comments, const char *resume_pos)
{
    while (true) {
        switch (peek(state)) {
            case ' ':
                state->cursor++;
                break;
            case '\n':
                state->cursor++;

                // Heuristic: if we see a newline, there is likely consecutive spaces after it.
#if JSON_CPU_LITTLE_ENDIAN_64BITS
                while (rest(state) > 8) {
                    uint64_t chunk;
                    memcpy(&chunk, state->cursor, sizeof(uint64_t));
                    if (chunk == 0x2020202020202020) {
                        state->cursor += 8;
                        continue;
                    }

                    uint32_t consecutive_spaces = trailing_zeros64(chunk ^ 0x2020202020202020) / CHAR_BIT;
                    state->cursor += consecutive_spaces;
                    break;
                }
#endif
                break;
            case '\t':
            case '\r':
                state->cursor++;
                break;
            case '/':
                if (!include_comments) {
                    return;
                }

                json_eat_comments(state, config, resume_pos);
                break;

            default:
                return;
        }
    }
}

ALWAYS_INLINE(static) void
json_eat_whitespace(JSON_ParserState *state, JSON_ParserConfig *config, bool include_comments)
{
    json_eat_whitespace_resume_at(state, config, include_comments, NULL);
}

// Builds the value for a parsed string that has no escapes. Returns Qundef when
// symbolize is set and the bytes are not valid UTF-8.
static inline VALUE build_string(const char *start, const char *end, bool intern, bool symbolize)
{
    if (symbolize) {
        intern = true;
    }
    VALUE result;
# ifdef HAVE_RB_ENC_INTERNED_STR
    if (intern) {
      result = rb_enc_interned_str(start, (rb_len_t)(end - start), enc_utf8);
    } else {
      result = rb_utf8_str_new(start, (rb_len_t)(end - start));
    }
# else
    result = rb_utf8_str_new(start, (rb_len_t)(end - start));
    if (intern) {
        result = rb_funcall(rb_str_freeze(result), i_uminus, 0);
    }
# endif

    if (symbolize) {
      result = json_symbolize_key(result);
    }

    return result;
}

static inline bool json_string_cacheable_p(const char *string, size_t length)
{
    //  We mostly want to cache strings that are likely to be repeated.
    // Simple heuristics:
    //  - Common names aren't likely to be very long. So we just don't cache names above an arbitrary threshold.
    //  - If the first character isn't a letter, we're much less likely to see this string again.
    return length <= JSON_RVALUE_CACHE_MAX_ENTRY_LENGTH && rb_isalpha(string[0]);
}

// Raises the JSON::ParserError for a symbolized object key that is not valid
// UTF-8, positioned at key_start, the key's opening quote.
NORETURN(static) void raise_invalid_symbol_key(JSON_ParserState *state, const char *key_start)
{
    raise_syntax_error_at("invalid UTF-8 in object key: %s", state, key_start);
}

static inline VALUE json_string_fastpath(JSON_ParserState *state, JSON_ParserConfig *config, const char *string, const char *stringEnd, bool is_name)
{
    bool intern = is_name || config->freeze;
    bool symbolize = is_name && config->symbolize_names;
    size_t bufferSize = stringEnd - string;
    VALUE result;

    if (is_name && state->in_array && RB_LIKELY(json_string_cacheable_p(string, bufferSize))) {
        if (RB_UNLIKELY(symbolize)) {
            result = rsymbol_cache_fetch(&state->name_cache, string, bufferSize);
        } else {
            result = rstring_cache_fetch(&state->name_cache, string, bufferSize);
        }
    } else {
        result = build_string(string, stringEnd, intern, symbolize);
    }

    if (RB_UNLIKELY(UNDEF_P(result))) {
        raise_invalid_symbol_key(state, string - 1);
    }
    return result;
}

#define JSON_MAX_UNESCAPE_POSITIONS 16
typedef struct _json_unescape_positions {
    size_t size;
    const char **positions;
    size_t additional_backslashes;
} JSON_UnescapePositions;

static inline const char *json_next_backslash(const char *pe, const char *stringEnd, JSON_UnescapePositions *positions)
{
    while (positions->size) {
        positions->size--;
        const char *next_position = positions->positions[0];
        positions->positions++;
        if (next_position >= pe) {
            return next_position;
        }
    }

    if (positions->additional_backslashes) {
        positions->additional_backslashes--;
        return memchr(pe, '\\', stringEnd - pe);
    }

    return NULL;
}

NOINLINE(static) VALUE json_string_unescape(JSON_ParserState *state, JSON_ParserConfig *config, const char *string, const char *stringEnd, bool is_name, JSON_UnescapePositions *positions)
{
    bool intern = is_name || config->freeze;
    bool symbolize = is_name && config->symbolize_names;
    size_t bufferSize = stringEnd - string;
    const char *p = string, *pe = string, *bufferStart;
    char *buffer;

    VALUE result = rb_str_buf_new(bufferSize);
    rb_enc_associate_index(result, utf8_encindex);
    buffer = RSTRING_PTR(result);
    bufferStart = buffer;

#define APPEND_CHAR(chr) *buffer++ = chr; p = ++pe;

    while (pe < stringEnd && (pe = json_next_backslash(pe, stringEnd, positions))) {
        if (pe > p) {
          MEMCPY(buffer, p, char, pe - p);
          buffer += pe - p;
        }
        switch (*++pe) {
            case '"':
            case '/':
                p = pe; // nothing to unescape just need to skip the backslash
                break;
            case '\\':
                APPEND_CHAR('\\');
                break;
            case 'n':
                APPEND_CHAR('\n');
                break;
            case 'r':
                APPEND_CHAR('\r');
                break;
            case 't':
                APPEND_CHAR('\t');
                break;
            case 'b':
                APPEND_CHAR('\b');
                break;
            case 'f':
                APPEND_CHAR('\f');
                break;
            case 'u': {
                uint32_t ch = unescape_unicode(state, ++pe, stringEnd);
                pe += 3;
                /* To handle values above U+FFFF, we take a sequence of
                 * \uXXXX escapes in the U+D800..U+DBFF then
                 * U+DC00..U+DFFF ranges, take the low 10 bits from each
                 * to make a 20-bit number, then add 0x10000 to get the
                 * final codepoint.
                 *
                 * See Unicode 15: 3.8 "Surrogates", 5.3 "Handling
                 * Surrogate Pairs in UTF-16", and 23.6 "Surrogates
                 * Area".
                 */
                if ((ch & 0xFC00) == 0xD800) {
                    pe++;
                    if (RB_LIKELY((pe <= stringEnd - 6) && memcmp(pe, "\\u", 2) == 0)) {
                        uint32_t sur = unescape_unicode(state, pe + 2, stringEnd);

                        if (RB_UNLIKELY((sur & 0xFC00) != 0xDC00)) {
                            raise_syntax_error_at("invalid surrogate pair at %s", state, p);
                        }

                        ch = (((ch & 0x3F) << 10) | ((((ch >> 6) & 0xF) + 1) << 16) | (sur & 0x3FF));
                        pe += 5;
                    } else {
                        raise_syntax_error_at("incomplete surrogate pair at %s", state, p);
                        break;
                    }
                } else if ((ch & 0xFC00) == 0xDC00) {
                    raise_syntax_error_at("unpaired trailing surrogate at %s", state, p);
                    break;
                }

                int unescape_len = convert_UTF32_to_UTF8(buffer, ch);
                buffer += unescape_len;
                p = ++pe;
                break;
            }
            default:
                if ((unsigned char)*pe < 0x20) {
                    if (!config->allow_control_characters) {
                        if (*pe == '\n') {
                            raise_syntax_error_at("Invalid unescaped newline character (\\n) in string: %s", state, pe - 1);
                        } else if (*pe == '\0') {
                            raise_syntax_error_at("Invalid unescaped NULL character (\\0) in string: %s", state, pe - 1);
                        }
                        raise_syntax_error_at("invalid ASCII control character in string: %s", state, pe - 1);
                    }
                }

                if (config->allow_invalid_escape) {
                    APPEND_CHAR(*pe);
                } else {
                    raise_syntax_error_at("invalid escape character in string: %s", state, pe - 1);
                }
                break;
        }
    }
#undef APPEND_CHAR

    if (stringEnd > p) {
      MEMCPY(buffer, p, char, stringEnd - p);
      buffer += stringEnd - p;
    }
    rb_str_set_len(result, buffer - bufferStart);

    if (symbolize) {
        result = json_symbolize_key(result);
        if (RB_UNLIKELY(UNDEF_P(result))) {
            raise_invalid_symbol_key(state, string - 1);
        }
    } else if (intern) {
        result = rb_str_to_interned_str(result);
    }

    return result;
}

#define MAX_FAST_INTEGER_SIZE 19
#define MAX_FAST_UINT64_SIZE  20
#define MAX_NUMBER_STACK_BUFFER 128

typedef VALUE (*json_number_decode_func_t)(const char *ptr);

static inline VALUE json_decode_large_number(const char *start, rb_len_t len, json_number_decode_func_t func)
{
    if (RB_LIKELY(len < MAX_NUMBER_STACK_BUFFER)) {
        char buffer[MAX_NUMBER_STACK_BUFFER];
        MEMCPY(buffer, start, char, len);
        buffer[len] = '\0';
        return func(buffer);
    } else {
        VALUE buffer_v = rb_str_tmp_new(len);
        char *buffer = RSTRING_PTR(buffer_v);
        MEMCPY(buffer, start, char, len);
        buffer[len] = '\0';
        VALUE number = func(buffer);
        RB_GC_GUARD(buffer_v);
        return number;
    }
}

static VALUE json_decode_inum(const char *buffer)
{
    return rb_cstr2inum(buffer, 10);
}

NOINLINE(static) VALUE json_decode_large_integer(const char *start, rb_len_t len)
{
    return json_decode_large_number(start, len, json_decode_inum);
}

static inline VALUE json_decode_integer(uint64_t mantissa, ssize_t mantissa_digits, bool negative, const char *start, const char *end)
{
    if (RB_LIKELY(mantissa_digits <= MAX_FAST_INTEGER_SIZE)) {
        if (RB_LIKELY(!negative)) {
            return UINT64T2NUM(mantissa);
        }

        // For a negative number 19 digits in length, we only get half of the range,
        // so ensure this negative number is less than INT64_MAX. 
        //
        // Note: This does miss INT64_MIN as it's value is one past INT64_MAX
        // when converted to a uint64_t. It will still be parsed correctly by 
        // falling through to json_decode_large_integer.
        if (RB_LIKELY(mantissa <= (uint64_t)INT64_MAX)) {
            return INT64T2NUM(-((int64_t)mantissa));
        }
    }

    if (!negative && mantissa_digits == MAX_FAST_UINT64_SIZE) {
        // Not all 20 digit integers can be safely represented by a uint64_t but
        // some can. The memcmp with uint64_max is safe as we've rejected leading
        // zeros and we have guaranteed we're comparing it with a 20 digit number.
        static const char uint64_max[] = "18446744073709551615";
        if (memcmp(end - MAX_FAST_UINT64_SIZE, uint64_max, MAX_FAST_UINT64_SIZE) <= 0) {
            return UINT64T2NUM(mantissa);
        }
    }

    return json_decode_large_integer(start, end - start);
}

#ifdef HAVE_RUBY_SCAN_FLOAT
NOINLINE(static) VALUE json_decode_large_float(const char *start, rb_len_t len)
{
    size_t scanned;
    double value = ruby_scan_float(start, len, &scanned);
    JSON_ASSERT(scanned == (size_t)len);
    return DBL2NUM(value);
}
#else
static VALUE json_decode_dnum(const char *buffer)
{
    return DBL2NUM(rb_cstr_to_dbl(buffer, 1));
}

NOINLINE(static) VALUE json_decode_large_float(const char *start, rb_len_t len)
{
    return json_decode_large_number(start, len, json_decode_dnum);
}
#endif

/* Ruby JSON optimized float decoder using vendored Ryu algorithm
 * Accepts pre-extracted mantissa and exponent from first-pass validation
 */
static inline VALUE json_decode_float(JSON_ParserConfig *config, uint64_t mantissa, ssize_t mantissa_digits, int64_t exponent, bool negative,
                                          const char *start, const char *end)
{
    if (RB_UNLIKELY(config->decimal_class)) {
        VALUE text = rb_str_new(start, end - start);
        return rb_funcallv(config->decimal_class, config->decimal_method_id, 1, &text);
    }

    if (RB_UNLIKELY(exponent >= (int64_t)INT32_MAX)) {
        if (RB_UNLIKELY(mantissa == 0)) {
            // Either an actual zero, or a mantissa that wrapped around uint64_t.
            return json_decode_large_float(start, end - start);
        }
        return negative ? CMinusInfinity : CInfinity;
    }

    if (RB_UNLIKELY(exponent <= INT32_MIN)) {
        return rb_float_new(negative ? -0.0 : 0.0);
    }

    if (RB_UNLIKELY(mantissa_digits > 18 || mantissa_digits + exponent < -307)) {
        // If the value is so small that it definitely underflows to 0.0, return early
        // to avoid triggering a "Float out of range" warning from rb_cstr_to_dbl.
        // When mantissa_digits + exponent < -324, value < 10^(-324) < DBL_TRUE_MIN/2,
        // so it rounds to 0 in IEEE 754 round-to-nearest.
        if (RB_UNLIKELY(mantissa_digits + exponent < -324)) {
            return rb_float_new(negative ? -0.0 : 0.0);
        }
        return json_decode_large_float(start, end - start);
    }

    return DBL2NUM(ffp_s2d(exponent, mantissa, negative));
}

static inline VALUE json_decode_array(JSON_ParserState *state, JSON_ParserConfig *config, size_t count)
{
    VALUE array = rb_ary_new_from_values(count, rvalue_stack_peek(state->value_stack, count));
    rvalue_stack_pop(state->value_stack, count);

    if (config->freeze) {
        RB_OBJ_FREEZE(array);
    }

    return array;
}

static VALUE json_find_duplicated_key(size_t count, const VALUE *pairs)
{
    VALUE set = rb_hash_new_capa(count / 2);
    for (size_t index = 0; index < count; index += 2) {
        size_t before = RHASH_SIZE(set);
        VALUE key = pairs[index];
        rb_hash_aset(set, key, Qtrue);
        if (RHASH_SIZE(set) == before) {
            if (RB_SYMBOL_P(key)) {
                return rb_sym2str(key);
            }
            return key;
        }
    }
    return Qfalse;
}

NORETURN(static) void raise_duplicate_key_error(JSON_ParserState *state, VALUE duplicate_key)
{
    VALUE message = rb_sprintf(
        "duplicate key %"PRIsVALUE,
        rb_inspect(duplicate_key)
    );

    rb_str_concat(message, build_parse_error_message("", state));
    VALUE exc;
    if (state->parser) { // line and columns can't be accurate in resumable
        exc = parse_error_new(state, message, 0, 0, false);
    } else {
        size_t line;
        rb_len_t column;
        cursor_position(state, &line, &column);
        rb_str_catf(message, " at line %"PRIuSIZE" column %"PRIdLEN, line, column);
        exc = parse_error_new(state, message, line, column, false);
    }
    rb_ivar_set(exc, i_at_json_path, json_path_new(state, duplicate_key));
    rb_exc_raise(exc);
}

NOINLINE(static) void json_on_duplicate_key(JSON_ParserState *state, JSON_ParserConfig *config, size_t count, const VALUE *pairs)
{
    if (!config->allow_duplicate_key) {
        raise_duplicate_key_error(state, json_find_duplicated_key(count, pairs));
    }
}

static inline VALUE json_decode_object(JSON_ParserState *state, JSON_ParserConfig *config, size_t count)
{
    size_t entries_count = count / 2;
    VALUE object = rb_hash_new_capa(entries_count);
    const VALUE *pairs = rvalue_stack_peek(state->value_stack, count);
    rb_hash_bulk_insert(count, pairs, object);

    if (RB_UNLIKELY(RHASH_SIZE(object) < entries_count)) {
        json_on_duplicate_key(state, config, count, pairs);
    }

    rvalue_stack_pop(state->value_stack, count);

    if (config->freeze) {
        RB_OBJ_FREEZE(object);
    }

    return object;
}

static inline VALUE json_push_value(JSON_ParserState *state, JSON_ParserConfig *config, VALUE value)
{
    if (RB_UNLIKELY(config->on_load_proc)) {
        value = rb_proc_call_with_block(config->on_load_proc, 1, &value, Qnil);
    }
    rvalue_stack_push(state->value_stack, value, state->value_stack_handle, &state->value_stack);
    return value;
}

static const bool string_scan_table[256] = {
    // ASCII Control Characters
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // ASCII Characters
     0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // '"'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, // '\\'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

#ifdef HAVE_SIMD
static SIMD_Implementation simd_impl = SIMD_NONE;
#endif /* HAVE_SIMD */

ALWAYS_INLINE(static) bool string_scan(JSON_ParserState *state)
{
#ifdef HAVE_SIMD
#if defined(HAVE_SIMD_NEON)

    uint64_t mask = 0;
    if (string_scan_simd_neon(&state->cursor, state->end, &mask)) {
        state->cursor += trailing_zeros64(mask) >> 2;
        return true;
    }

#elif defined(HAVE_SIMD_SSE2)
    if (simd_impl == SIMD_SSE2) {
        int mask = 0;
        if (string_scan_simd_sse2(&state->cursor, state->end, &mask)) {
            state->cursor += trailing_zeros(mask);
            return true;
        }
    }
#endif /* HAVE_SIMD_NEON or HAVE_SIMD_SSE2 */
#endif /* HAVE_SIMD */

    while (!eos(state)) {
        if (RB_UNLIKELY(string_scan_table[(unsigned char)*state->cursor])) {
            return true;
        }
        state->cursor++;
    }

    return false;
}

static VALUE json_parse_escaped_string(JSON_ParserState *state, JSON_ParserConfig *config, bool is_name, const char *start, bool resumed)
{
    const char *backslashes[JSON_MAX_UNESCAPE_POSITIONS];
    JSON_UnescapePositions positions = {
        .size = 0,
        .positions = backslashes,
        .additional_backslashes = 0,
    };

    do {
        switch (*state->cursor) {
            case '"': {
                if (RB_UNLIKELY(resumed)) {
                    positions = (JSON_UnescapePositions){ .positions = backslashes, .additional_backslashes = SIZE_MAX };
                }
                VALUE string = json_string_unescape(state, config, start, state->cursor, is_name, &positions);
                state->cursor++;
                return string;
            }
            case '\\': {
                if (RB_LIKELY(positions.size < JSON_MAX_UNESCAPE_POSITIONS)) {
                    backslashes[positions.size] = state->cursor;
                    positions.size++;
                } else {
                    positions.additional_backslashes++;
                }
                state->cursor++;
                break;
            }
            default:
                if (!config->allow_control_characters) {
                    raise_syntax_error("invalid ASCII control character in string: %s", state);
                }
                break;
        }

        state->cursor++;
    } while (string_scan(state));

    json_suspend_scan(state, start - 1, state->cursor > state->end ? state->end - 1 : state->end);
    state->cursor = state->end;
    return Qundef;
}

ALWAYS_INLINE(static) VALUE json_parse_string(JSON_ParserState *state, JSON_ParserConfig *config, bool is_name, bool resumable)
{
    state->cursor++;
    const char *start = state->cursor;
    bool resumed = resumable && json_resume_scan(state, start - 1);

    if (RB_UNLIKELY(!string_scan(state))) {
        json_suspend_scan(state, start - 1, state->cursor);
        return Qundef;
    }

    VALUE string;
    if (RB_LIKELY(*state->cursor == '"' && !resumed)) {
        string = json_string_fastpath(state, config, start, state->cursor, is_name);
        state->cursor++;
    }
    else {
        string = json_parse_escaped_string(state, config, is_name, start, resumed);
    }

    return string;
}

#if JSON_CPU_LITTLE_ENDIAN_64BITS
// From: https://lemire.me/blog/2022/01/21/swar-explained-parsing-eight-digits/
// Additional References:
// https://johnnylee-sde.github.io/Fast-numeric-string-to-int/
// http://0x80.pl/notesen/2014-10-12-parsing-decimal-numbers-part-1-swar.html
static inline uint64_t decode_8digits_unrolled(uint64_t val) {
    const uint64_t mask = 0x000000FF000000FF;
    const uint64_t mul1 = 0x000F424000000064; // 100 + (1000000ULL << 32)
    const uint64_t mul2 = 0x0000271000000001; // 1 + (10000ULL << 32)
    val -= 0x3030303030303030;
    val = (val * 10) + (val >> 8); // val = (val * 2561) >> 8;
    val = (((val & mask) * mul1) + (((val >> 16) & mask) * mul2)) >> 32;
    return val;
}

static inline uint64_t decode_4digits_unrolled(uint32_t val) {
    const uint32_t mask = 0x000000FF;
    const uint32_t mul1 = 100;
    val -= 0x30303030;
    val = (val * 10) + (val >> 8); // val = (val * 2561) >> 8;
    val = ((val & mask) * mul1) + (((val >> 16) & mask));
    return val;
}
#endif

static inline ssize_t json_parse_digits(JSON_ParserState *state, uint64_t *accumulator)
{
    const char *start = state->cursor;

#if JSON_CPU_LITTLE_ENDIAN_64BITS
    while (rest(state) >= sizeof(uint64_t)) {
        uint64_t next_8bytes;
        memcpy(&next_8bytes, state->cursor, sizeof(uint64_t));

        // From: https://github.com/simdjson/simdjson/blob/32b301893c13d058095a07d9868edaaa42ee07aa/include/simdjson/generic/numberparsing.h#L333
        // Branchless version of: http://0x80.pl/articles/swar-digits-validate.html
        uint64_t match = (next_8bytes & 0xF0F0F0F0F0F0F0F0) | (((next_8bytes + 0x0606060606060606) & 0xF0F0F0F0F0F0F0F0) >> 4);

        if (match == 0x3333333333333333) { // 8 consecutive digits
            *accumulator = (*accumulator * 100000000) + decode_8digits_unrolled(next_8bytes);
            state->cursor += 8;
            continue;
        }

        uint32_t consecutive_digits = trailing_zeros64(match ^ 0x3333333333333333) / CHAR_BIT;

        if (consecutive_digits >= 4) {
            *accumulator = (*accumulator * 10000) + decode_4digits_unrolled((uint32_t)next_8bytes);
            state->cursor += 4;
            consecutive_digits -= 4;
        }

        while (consecutive_digits) {
            *accumulator = *accumulator * 10 + (*state->cursor - '0');
            consecutive_digits--;
            state->cursor++;
        }

        return (ssize_t)(state->cursor - start);
    }
#endif

    char next_char;
    while (rb_isdigit(next_char = peek(state))) {
        *accumulator = *accumulator * 10 + (next_char - '0');
        state->cursor++;
    }
    return (ssize_t)(state->cursor - start);
}

ALWAYS_INLINE(static) VALUE json_parse_number(JSON_ParserState *state, JSON_ParserConfig *config, bool negative, const char *start, bool resumable)
{
    if (RB_UNLIKELY(resumable && json_resume_scan(state, start))) {
        while (rb_isdigit(peek(state))) {
            state->cursor++;
        }
        if (eos(state)) {
            return Qundef;
        }
        state->cursor = negative ? start + 1 : start;
    }

    bool integer = true;
    const char first_digit = *state->cursor;

    // Variables for Ryu optimization - extract digits during parsing
    int64_t exponent = 0;
    ssize_t decimal_point_pos = -1;
    uint64_t mantissa = 0;

    // Parse integer part and extract mantissa digits
    ssize_t mantissa_digits = json_parse_digits(state, &mantissa);

    if (RB_UNLIKELY((first_digit == '0' && mantissa_digits > 1) || (negative && mantissa_digits == 0))) {
        return Qundef;
    }

    // Parse fractional part
    if (peek(state) == '.') {
        integer = false;
        decimal_point_pos = mantissa_digits;  // Remember position of decimal point
        state->cursor++;

        ssize_t fractional_digits = json_parse_digits(state, &mantissa);
        mantissa_digits += fractional_digits;

        if (RB_UNLIKELY(!fractional_digits)) {
            return Qundef;
        }
    }

    // Parse exponent
    if (rb_tolower(peek(state)) == 'e') {
        integer = false;
        state->cursor++;

        bool negative_exponent = false;
        const char next_char = peek(state);
        if (next_char == '-' || next_char == '+') {
            negative_exponent = next_char == '-';
            state->cursor++;
        }

        const char *exponent_start = state->cursor;
        while (peek(state) == '0') {
            state->cursor++;
        }

        uint64_t abs_exponent = 0;
        ssize_t exponent_digits = json_parse_digits(state, &abs_exponent);

        if (RB_UNLIKELY(state->cursor == exponent_start)) {
            return Qundef;
        }

        if (RB_UNLIKELY(exponent_digits >= 11 || abs_exponent > (uint64_t)INT32_MAX)) {
            exponent = negative_exponent ? INT32_MIN : INT32_MAX;
        } else {
            exponent = negative_exponent ? -(int64_t)abs_exponent : (int64_t)abs_exponent;
        }
    }

    // A number touching the end of the buffer may still grow in a later chunk,
    // so the caller will rewind and wait. Decoding it now would build a value
    // -- for a long run of digits, an expensive bignum -- only to discard it,
    // and repeating that on every resumed chunk is quadratic in the number's
    // length. The digit scan above already advanced the cursor, which is all
    // the caller needs to detect the incomplete number.
    if (RB_UNLIKELY(resumable && eos(state))) {
        return Qundef;
    }

    if (integer) {
        return json_decode_integer(mantissa, mantissa_digits, negative, start, state->cursor);
    }

    // Adjust exponent based on decimal point position
    if (decimal_point_pos >= 0) {
        exponent -= (mantissa_digits - decimal_point_pos);
    }

    return json_decode_float(config, mantissa, mantissa_digits, exponent, negative, start, state->cursor);
}

// How many values (array elements, or interleaved object keys+values) have been
// pushed onto the rvalue stack since this container opened. Used to size the
// bulk decode on close, and to tell the first key/colon from later ones.
static inline size_t json_frame_entry_count(const json_frame *frame, const rvalue_stack *value_stack)
{
    return value_stack->head - frame->value_stack_head;
}

// A complete value now sits on top of the rvalue stack. Advance the frame that
// was waiting for it: the root document is done, or the enclosing container
// moves on to expecting a ',' or its closing bracket. The caller passes the
// frame it already has in hand -- the one that was expecting the value -- which
// after a container close is the freshly re-exposed parent.
static inline enum json_frame_phase json_value_completed(json_frame *frame)
{
    JSON_ASSERT((int)JSON_PHASE_DONE         == (int)JSON_FRAME_ROOT);
    JSON_ASSERT((int)JSON_PHASE_ARRAY_COMMA  == (int)JSON_FRAME_ARRAY);
    JSON_ASSERT((int)JSON_PHASE_OBJECT_COMMA == (int)JSON_FRAME_OBJECT);

    return frame->phase = (enum json_frame_phase) frame->type;
}

ALWAYS_INLINE(static) void json_match_keyword(JSON_ParserState *state, const char *keyword, size_t offset)
{
    // It is assumed that since `keyword` is always a literal, the compiler is able to constantize this
    // `strlen` and several other computations in that routine.

    size_t len = strlen(keyword);

    // Note: memcmp with a small power of two and a literal string compile to an integer comparison /
    // That's why we sometime compare starting from the first byte and sometimes from the second.
    if (rest(state) >= len && (memcmp(state->cursor + offset, keyword + offset, len - offset) == 0)) {
        state->cursor += len;
        return;
    }

    bool eos = rest(state) < len && memcmp(state->cursor, keyword, rest(state)) == 0;
    raise_parse_error("unexpected token %s", state, eos);
}

// Parse an arbitrary JSON value iteratively. This is a state machine driven
// entirely by the top frame's phase so it can stop at any value boundary and
// resume purely from the frame stack. A JSON_FRAME_ROOT frame sits at the
// bottom of the stack, so the stack is never empty mid-parse and the document
// itself is just another frame whose value, once parsed, leaves its phase DONE.
// When invoked in resumable mode, it returns true after parsing a complete document.
// If reaching EOS without having parsed a complete document, either returns false
// of raise a JSON::ParserError tagged with `@eos=true`.
ALWAYS_INLINE(static) bool json_parse_any(JSON_ParserState *state, JSON_ParserConfig *config, bool resumable)
{
    json_frame *frame = json_frame_stack_peek(state->frames);

    switch (frame->phase) {
        case JSON_PHASE_DONE:           JSON_UNREACHABLE_RETURN(false);
        case JSON_PHASE_ARRAY_COMMA:    goto JSON_PHASE_ARRAY_COMMA;
        case JSON_PHASE_OBJECT_COMMA:   goto JSON_PHASE_OBJECT_COMMA;
        case JSON_PHASE_VALUE:          goto JSON_PHASE_VALUE;
        case JSON_PHASE_OBJECT_KEY:     goto JSON_PHASE_OBJECT_KEY;
        case JSON_PHASE_OBJECT_COLON:   goto JSON_PHASE_OBJECT_COLON;
    }
    JSON_UNREACHABLE_RETURN(false);

    JSON_PHASE_VALUE: {
        json_eat_whitespace(state, config, true);

        // A trailing comma lands us here expecting an element but finding the
        // closing bracket; hand off to ARRAY_COMMA to close. An empty array
        // closes inline at '[', so this position is only reached after a ','.
        if (config->allow_trailing_comma && frame->type == JSON_FRAME_ARRAY && peek(state) == ']') {
            goto JSON_PHASE_ARRAY_COMMA;
        }

        VALUE value;
        const char *value_start = state->cursor;

        switch (peek(state)) {
            case 'n':
                json_match_keyword(state, "null", 0);
                value = Qnil;
                break;

            case 't':
                json_match_keyword(state, "true", 0);
                value = Qtrue;
                break;

            case 'f':
                json_match_keyword(state, "false", 1);
                value = Qfalse;
                break;

            case 'N':
                if (!config->allow_nan) {
                    raise_syntax_error("unexpected token %s", state);
                }

                json_match_keyword(state, "NaN", 1);
                value = CNaN;
                break;

            case 'I':
                if (!config->allow_nan) {
                    raise_syntax_error("unexpected token %s", state);
                }

                json_match_keyword(state, "Infinity", 0);
                value = CInfinity;
                break;

            case '-': {
                state->cursor++;

                value = json_parse_number(state, config, true, value_start, resumable);

                if (RB_UNLIKELY(UNDEF_P(value) && config->allow_nan && peek(state) == 'I')) {
                    state->cursor = value_start;
                    json_match_keyword(state, "-Infinity", 1);
                    value = CMinusInfinity;
                    break;
                }

                // Top level numbers are ambiguous when parsing streams, we can't
                // know if we parsed all the digits if we hit EOS.
                if (RB_UNLIKELY(resumable && eos(state))) {
                    json_suspend_scan(state, value_start, state->cursor);
                    state->cursor = value_start;
                    return false;
                }

                if (RB_UNLIKELY(UNDEF_P(value))) {
                    raise_syntax_error_at("invalid number: %s", state, value_start);
                }
                break;
            }

            case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9': {
                value = json_parse_number(state, config, false, value_start, resumable);

                // Top level numbers are ambiguous when parsing streams, we can't
                // know if we parsed all the digits if we hit EOS.
                if (RB_UNLIKELY(resumable && eos(state))) {
                    json_suspend_scan(state, value_start, state->cursor);
                    state->cursor = value_start;
                    return false;
                }

                if (RB_UNLIKELY(UNDEF_P(value))) {
                    raise_syntax_error_at("invalid number: %s", state, value_start);
                }
                break;
            }

            case '"': {
                // %r{\A"[^"\\\t\n\x00]*(?:\\[bfnrtu\\/"][^"\\]*)*"}
                value = json_parse_string(state, config, false, resumable);

                if (RB_UNLIKELY(UNDEF_P(value))) {
                    bool is_eos = eos(state);
                    if (resumable && is_eos) {
                        state->cursor = value_start;
                        return false;
                    }
                    raise_parse_error("unexpected end of input, expected closing \"", state, is_eos);
                }
                break;
            }

            case '[': {
                state->cursor++;
                if (resumable) {
                    json_resume_whitespace(state, value_start);
                }
                // The '[' is consumed but its frame is only pushed below, so a
                // comment suspending here must resume from the bracket.
                json_eat_whitespace_resume_at(state, config, true, value_start);

                const char next = peek(state);
                if (next == ']') {
                    // Note: Yes nesting wasn't checked, it's a deliberate small performance
                    // optimization. `max_nesting` is meant to protect against resource
                    // exhaustion, not enforcing a precise depth.
                    state->cursor++;
                    value = json_decode_array(state, config, 0);
                    break;
                } else if (resumable && eos(state)) {
                    json_suspend_scan(state, value_start, state->cursor);
                    state->cursor = value_start;
                    return false;
                }

                if (RB_UNLIKELY(config->max_nesting && (config->max_nesting <= state->current_nesting))) {
                    rb_raise(eNestingError, "nesting of %"PRIuSIZE" is too deep", state->current_nesting + 1);
                }

                // Phase stays VALUE: the next iteration reads the first element.
                frame = json_frame_stack_push(state, (json_frame){
                    .type = JSON_FRAME_ARRAY,
                    .phase = JSON_PHASE_VALUE,
                    .value_stack_head = state->value_stack->head,
                });
                state->current_nesting++;
                state->in_array++;
                goto JSON_PHASE_VALUE;
            }

            case '{': {
                state->cursor++;
                if (resumable) {
                    json_resume_whitespace(state, value_start);
                }
                // Same as '[': the frame is only pushed below.
                json_eat_whitespace_resume_at(state, config, true, value_start);

                if (peek(state) == '}') {
                    // Note: Yes nesting wasn't checked, it's a deliberate small performance
                    // optimization. `max_nesting` is meant to protect against resource
                    // exhaustion, not enforcing a precise depth.
                    state->cursor++;
                    value = json_decode_object(state, config, 0);
                    break;
                } else if (resumable && eos(state)) {
                    json_suspend_scan(state, value_start, state->cursor);
                    state->cursor = value_start;
                    return false;
                }

                if (RB_UNLIKELY(config->max_nesting && (config->max_nesting <= state->current_nesting))) {
                    rb_raise(eNestingError, "nesting of %"PRIuSIZE" is too deep", state->current_nesting + 1);
                }

                // Phase KEY: the next iteration reads the first key.
                frame = json_frame_stack_push(state, (json_frame){
                    .type = JSON_FRAME_OBJECT,
                    .phase = JSON_PHASE_OBJECT_KEY,
                    .value_stack_head = state->value_stack->head,
                    .start_offset = resumable ? 0 : value_start - state->start,
                });
                state->current_nesting++;
                goto JSON_PHASE_OBJECT_KEY;
            }

            case 0:
                // peek() returns 0 both at end-of-stream and for a literal NUL byte in the
                // buffer. Only a genuine EOS means "feed me more"; a NUL byte that is not at
                // EOS is just an invalid character.
                if (eos(state)) {
                    return false;
                } else {
                    raise_syntax_error("unexpected NULL byte: %s", state);
                }
            default:
                raise_syntax_error("unexpected character: %s", state);
        }

        json_push_value(state, config, value);
        json_value_completed(frame);

        switch (frame->phase) {
            case JSON_PHASE_DONE:           return true;
            case JSON_PHASE_ARRAY_COMMA:    goto JSON_PHASE_ARRAY_COMMA;
            case JSON_PHASE_OBJECT_COMMA:   goto JSON_PHASE_OBJECT_COMMA;
            case JSON_PHASE_VALUE:          goto JSON_PHASE_VALUE;
            case JSON_PHASE_OBJECT_KEY:     JSON_UNREACHABLE_RETURN(false);
            case JSON_PHASE_OBJECT_COLON:   goto JSON_PHASE_OBJECT_COLON;
        }
        JSON_UNREACHABLE_RETURN(false);
    }

    JSON_PHASE_OBJECT_KEY: {
        JSON_ASSERT(frame->type == JSON_FRAME_OBJECT);

        json_eat_whitespace(state, config, true);

        // A trailing comma lands us here expecting a key but finding the closing
        // brace; hand off to OBJECT_COMMA to close. An empty object closes inline
        // at '{', so this position is only reached after a ','.
        if (config->allow_trailing_comma && peek(state) == '}') {
            goto JSON_PHASE_OBJECT_COMMA;
        }

        const char *start = state->cursor;

        if (RB_LIKELY(peek(state) == '"')) {
            VALUE string = json_parse_string(state, config, true, resumable);
            if (UNDEF_P(string)) {
                if (resumable && eos(state)) {
                    state->cursor = start;
                    return false;
                } else {
                    raise_syntax_error("unexpected end of input, expected closing \"", state);
                }
            }
            json_push_value(state, config, string);
            frame->phase = JSON_PHASE_OBJECT_COLON;
            goto JSON_PHASE_OBJECT_COLON;
        } else if (resumable && eos(state)) {
            return false;
        } else {
            // The message differs for the first key vs. a key after a
            // ',': the first is the only one reached with nothing pushed
            // for this object yet.
            if (json_frame_entry_count(frame, state->value_stack) == 0) {
                raise_syntax_error("expected object key, got %s", state);
            } else {
                raise_syntax_error("expected object key, got: %s", state);
            }
        }
        JSON_UNREACHABLE_RETURN(false);
    }

    JSON_PHASE_OBJECT_COLON: {
        JSON_ASSERT(frame->type == JSON_FRAME_OBJECT);

        json_eat_whitespace(state, config, true);

        if (RB_LIKELY(peek(state) == ':')) {
            state->cursor++;
            frame->phase = JSON_PHASE_VALUE;
            goto JSON_PHASE_VALUE;
        } else if (resumable && eos(state)) {
            return false;
        } else {
            // First colon (only the first pair's key is pushed, nothing
            // else) vs. a later one.
            if (json_frame_entry_count(frame, state->value_stack) == 1) {
                raise_syntax_error("expected ':' after object key", state);
            } else {
                raise_syntax_error("expected ':' after object key, got: %s", state);
            }
        }
        JSON_UNREACHABLE_RETURN(false);
    }

    JSON_PHASE_ARRAY_COMMA: {
        JSON_ASSERT(frame->type == JSON_FRAME_ARRAY);

        json_eat_whitespace(state, config, true);

        const char next_char = peek(state);

        if (RB_LIKELY(next_char == ',')) {
            state->cursor++;
            // Commit the phase before eating the whitespace that follows: an
            // incomplete comment there would suspend the parse, and a phase not
            // yet advanced past the ',' would drop it on resume. A trailing comma
            // is recognized in JSON_PHASE_VALUE once the ']' is in the buffer.
            frame->phase = JSON_PHASE_VALUE;
            goto JSON_PHASE_VALUE;
        } else if (next_char == ']') {
            state->cursor++;
            size_t count = json_frame_entry_count(frame, state->value_stack);
            VALUE array = json_decode_array(state, config, count);

            // Pop the closed frame and update nesting before json_push_value
            // (which may raise in user on_load) so the frame stack and counters
            // stay in sync if a resumable parse is resumed after an exception.
            state->current_nesting--;
            state->in_array--;
            json_frame_stack_pop(state->frames);
            frame = json_frame_stack_peek(state->frames);

            json_push_value(state, config, array);
            json_value_completed(frame);

            switch (frame->phase) {
                case JSON_PHASE_DONE:           return true;
                case JSON_PHASE_ARRAY_COMMA:    goto JSON_PHASE_ARRAY_COMMA;
                case JSON_PHASE_OBJECT_COMMA:   goto JSON_PHASE_OBJECT_COMMA;
                case JSON_PHASE_VALUE:          goto JSON_PHASE_VALUE;
                case JSON_PHASE_OBJECT_KEY:     JSON_UNREACHABLE_RETURN(false);
                case JSON_PHASE_OBJECT_COLON:   goto JSON_PHASE_OBJECT_COLON;
            }
        } else if (resumable && eos(state)) {
            return false;
        } else {
            raise_syntax_error("expected ',' or ']' after array value", state);
        }
        JSON_UNREACHABLE_RETURN(false);
    }

    JSON_PHASE_OBJECT_COMMA: {
        JSON_ASSERT(frame->type == JSON_FRAME_OBJECT);

        json_eat_whitespace(state, config, true);
        const char next_char = peek(state);

        if (RB_LIKELY(next_char == ',')) {
            state->cursor++;
            // Commit the phase before eating the whitespace that follows: an
            // incomplete comment there would suspend the parse, and a phase not
            // yet advanced past the ',' would drop it on resume. A trailing comma
            // is recognized in JSON_PHASE_OBJECT_KEY once the '}' is in the buffer.
            frame->phase = JSON_PHASE_OBJECT_KEY;
            goto JSON_PHASE_OBJECT_KEY;
        } else if (next_char == '}') {
            state->cursor++;
            size_t count = json_frame_entry_count(frame, state->value_stack);

            VALUE object;
            if (resumable) {
                // Line and column are not reported in resumable mode, and
                // frame->start_offset is only valid for a single fixed buffer.
                // Rewinding here would move the cursor to an unrelated or
                // out-of-bounds offset across chunk replacements/compactions,
                // or backwards past initial_cursor, corrupting parsed_bytes
                // and rest if json_decode_object raises on a duplicate key.
                object = json_decode_object(state, config, count);
            } else {
                // Temporary rewind cursor in case an error is raised
                const char *final_cursor = state->cursor;
                state->cursor = state->start + frame->start_offset;
                object = json_decode_object(state, config, count);
                state->cursor = final_cursor;
            }

            // Update nesting and pop the closed frame only after json_decode_object
            // succeeds (it can raise on duplicate keys and inspects state for
            // json_path) and before json_push_value (which may raise in on_load).
            state->current_nesting--;
            json_frame_stack_pop(state->frames);
            frame = json_frame_stack_peek(state->frames);

            json_push_value(state, config, object);
            json_value_completed(frame);

            switch (frame->phase) {
                case JSON_PHASE_DONE:           return true;
                case JSON_PHASE_ARRAY_COMMA:    goto JSON_PHASE_ARRAY_COMMA;
                case JSON_PHASE_OBJECT_COMMA:   goto JSON_PHASE_OBJECT_COMMA;
                case JSON_PHASE_VALUE:          goto JSON_PHASE_VALUE;
                case JSON_PHASE_OBJECT_KEY:     JSON_UNREACHABLE_RETURN(false);
                case JSON_PHASE_OBJECT_COLON:   goto JSON_PHASE_OBJECT_COLON;
            }
        } else if (resumable && eos(state)) {
            return false;
        } else {
            raise_syntax_error("expected ',' or '}' after object value, got: %s", state);
        }
        JSON_UNREACHABLE_RETURN(false);
    }

    JSON_UNREACHABLE_RETURN(false);
}

static void json_ensure_eof(JSON_ParserState *state, JSON_ParserConfig *config)
{
    json_eat_whitespace(state, config, true);
    if (!eos(state)) {
        raise_syntax_error("unexpected token at end of stream %s", state);
    }
}

/*
 * Document-class: JSON::Ext::Parser
 *
 * This is the JSON parser implemented as a C extension. It can be configured
 * to be used by setting
 *
 *  JSON.parser = JSON::Ext::Parser
 *
 * with the method parser= in JSON.
 *
 */

static VALUE convert_encoding(VALUE source)
{
    StringValue(source);
    int encindex = RB_ENCODING_GET(source);

    if (RB_LIKELY(encindex == utf8_encindex)) {
        return source;
    }

    if (encindex == binary_encindex) {
        // For historical reason, we silently reinterpret binary strings as UTF-8
        return rb_enc_associate_index(rb_str_dup(source), utf8_encindex);
    }

    source = rb_funcall(source, i_encode, 1, Encoding_UTF_8);
    StringValue(source);
    return source;
}

struct parser_config_init_args {
    JSON_ParserConfig *config;
    VALUE self;
    VALUE unknown_keywords;
    bool strict;
};

static void parser_config_wb_write(VALUE self, VALUE *dest, VALUE val)
{
    *dest = val;
    if (self) RB_OBJ_WRITTEN(self, Qundef, val);
}

static size_t max_nesting_config(VALUE num)
{
    return RTEST(num) ? json_num2size(num, "max_nesting") : 0;
}

static int parser_config_init_i(VALUE key, VALUE val, VALUE data)
{
    struct parser_config_init_args *args = (struct parser_config_init_args *)data;
    JSON_ParserConfig *config = args->config;
    VALUE self = args->self;

         if (key == sym_max_nesting)                { config->max_nesting = max_nesting_config(val); }
    else if (key == sym_allow_nan)                  { config->allow_nan = RTEST(val); }
    else if (key == sym_allow_trailing_comma)       { config->allow_trailing_comma = RTEST(val); }
    else if (key == sym_allow_comments)             { config->allow_comments = RTEST(val); }
    else if (key == sym_allow_control_characters)   { config->allow_control_characters = RTEST(val); }
    else if (key == sym_allow_invalid_escape)       { config->allow_invalid_escape = RTEST(val); }
    else if (key == sym_symbolize_names)            { config->symbolize_names = RTEST(val); }
    else if (key == sym_freeze)                     { config->freeze = RTEST(val); }
    else if (key == sym_on_load)                    {
        if (RTEST(val) && !rb_obj_is_proc(val)) {
            val = rb_check_funcall(val, rb_intern("to_proc"), 0, NULL);
            if (val == Qundef || !rb_obj_is_proc(val)) {
                rb_raise(rb_eTypeError, "on_load must be a Proc");
            }
        }
        parser_config_wb_write(self, &config->on_load_proc, RTEST(val) ? val : Qfalse);
    }
    else if (key == sym_allow_duplicate_key)        { config->allow_duplicate_key = RTEST(val); }
    else if (key == sym_decimal_class)              {
        if (RTEST(val)) {
            if (rb_respond_to(val, i_try_convert)) {
                parser_config_wb_write(self, &config->decimal_class, val);
                config->decimal_method_id = i_try_convert;
            } else if (rb_respond_to(val, i_new)) {
                parser_config_wb_write(self, &config->decimal_class, val);
                config->decimal_method_id = i_new;
            } else if (RB_TYPE_P(val, T_CLASS)) {
                VALUE name = rb_class_name(val);
                const char *name_cstr = RSTRING_PTR(name);
                const char *last_colon = strrchr(name_cstr, ':');
                if (last_colon) {
                    const char *mod_path_end = last_colon - 1;
                    VALUE mod_path = rb_str_substr(name, 0, mod_path_end - name_cstr);
                    parser_config_wb_write(self, &config->decimal_class, rb_path_to_class(mod_path));

                    const char *method_name_beg = last_colon + 1;
                    rb_len_t before_len = method_name_beg - name_cstr;
                    rb_len_t len = RSTRING_LEN(name) - before_len;
                    VALUE method_name = rb_str_substr(name, before_len, len);
                    config->decimal_method_id = SYM2ID(rb_str_intern(method_name));
                } else {
                    parser_config_wb_write(self, &config->decimal_class, rb_mKernel);
                    config->decimal_method_id = SYM2ID(rb_str_intern(name));
                }
            }
        }
    }
    else {
        if (!args->unknown_keywords) {
            args->unknown_keywords = rb_obj_hide(rb_ary_new());
        }
        rb_ary_push(args->unknown_keywords, key);
    }

    return ST_CONTINUE;
}

static void parser_config_reset(JSON_ParserConfig *config)
{
    *config = (JSON_ParserConfig){
        .on_load_proc = Qfalse,
        .decimal_class = Qfalse,
        .max_nesting = 100,
    };
}

static void parser_config_init(JSON_ParserConfig *config, VALUE opts, VALUE self, bool strict)
{
    parser_config_reset(config);

    struct parser_config_init_args args = {
        .config = config,
        .self = self,
        .strict = strict,
    };

    if (NIL_P(opts)) return;
    Check_Type(opts, T_HASH);
    if (RHASH_SIZE(opts) == 0) return;

    // We assume in most cases few keys are set so it's faster to go over
    // the provided keys than to check all possible keys.
    rb_hash_foreach(opts, parser_config_init_i, (VALUE)&args);

    raise_argument_error_on_unknown_keywords(args.unknown_keywords);
}

/*
 * call-seq: new(opts)
 *
 * Creates a new JSON::Ext::ParserConfig instance.
 *
 * Argument +opts+ is a \Hash of options for the parsing, or +nil+.
 * See {Parsing Options}[rdoc-ref:JSON@Parsing+Options].
 *
 */
static VALUE cParserConfig_initialize(VALUE self, VALUE opts)
{
    rb_check_frozen(self);
    GET_PARSER_CONFIG;

    if (config->initialized) {
        rb_raise(rb_eTypeError, "already initialized parser config");
    }
    parser_config_init(config, opts, self, false);
    config->initialized = true;

    return self;
}

static VALUE cParserConfig_init_copy(VALUE self, VALUE orig)
{
    rb_check_frozen(self);
    if (self == orig) return self;
    GET_PARSER_CONFIG;
    if (config->initialized) {
        rb_raise(rb_eTypeError, "already initialized parser config");
    }
    JSON_ParserConfig *orig_config;
    TypedData_Get_Struct(orig, JSON_ParserConfig, &JSON_ParserConfig_type, orig_config);

    MEMCPY(config, orig_config, JSON_ParserConfig, 1);
    RB_OBJ_WRITTEN(self, Qundef, config->on_load_proc);
    RB_OBJ_WRITTEN(self, Qundef, config->decimal_class);

    return self;
}

static VALUE cParser_parse(JSON_ParserConfig *config, VALUE src)
{
    VALUE Vsource = convert_encoding(src);

    // Ensure the string isn't mutated under us.
    // The classic API to use is `rb_str_locktmp`, but then we'd
    // need to use `rb_protect` to make sure we always unlock.
    Vsource = rb_str_new_frozen(Vsource);

    VALUE rvalue_stack_buffer[RVALUE_STACK_INITIAL_CAPA];
    rvalue_stack value_stack = {
        .type = RVALUE_STACK_STACK_ALLOCATED,
        .ptr = rvalue_stack_buffer,
        .capa = RVALUE_STACK_INITIAL_CAPA,
    };

    // Seed the frame stack with the root frame, establishing the invariant that
    // json_parse_any always has a top frame to dispatch on (so the stack is never
    // empty mid-parse).
    json_frame frame_stack_buffer[JSON_FRAME_STACK_INITIAL_CAPA];
    frame_stack_buffer[0] = (json_frame){
        .type = JSON_FRAME_ROOT,
        .phase = JSON_PHASE_VALUE,
    };
    json_frame_stack frames = {
        .type = RVALUE_STACK_STACK_ALLOCATED,
        .ptr = frame_stack_buffer,
        .capa = JSON_FRAME_STACK_INITIAL_CAPA,
        .head = 1,
    };

    rb_len_t len;
    const char *start;

    RSTRING_GETMEM(Vsource, start, len);

    VALUE value_stack_handle = 0;
    VALUE frame_stack_handle = 0;
    JSON_ParserState _state = {
        .start = start,
        .cursor = start,
        .end = start + len,
        .value_stack = &value_stack,
        .value_stack_handle = &value_stack_handle,
        .frames = &frames,
        .frame_stack_handle = &frame_stack_handle,
    };
    JSON_ParserState *state = &_state;

    bool complete = json_parse_any(state, config, false);

    // The root document value is parsed; it is the lone survivor on
    // the rvalue stack.
    VALUE result = complete ? *rvalue_stack_peek(state->value_stack, 1) : Qundef;

    if (complete) {
        json_ensure_eof(state, config);
    } else {
        raise_eos_error("unexpected end of input", state);
    }

    // This may be skipped in case of exception, but
    // it won't cause a leak.
    rvalue_stack_eagerly_release(value_stack_handle);
    json_frame_stack_eagerly_release(frame_stack_handle);
    RB_GC_GUARD(value_stack_handle);
    RB_GC_GUARD(frame_stack_handle);
    RB_GC_GUARD(Vsource);

    return result;
}

/*
 * call-seq: parse(source)
 *
 *  Parses the current JSON text _source_ and returns the complete data
 *  structure as a result.
 *  It raises JSON::ParserError if fail to parse.
 */
static VALUE cParserConfig_parse(VALUE self, VALUE Vsource)
{
    GET_PARSER_CONFIG;
    if (!config->initialized) {
        rb_raise(rb_eTypeError, "uninitialized parser config");
    }
    VALUE result = cParser_parse(config, Vsource);
    RB_GC_GUARD(self);
    return result;
}

static VALUE cParser_m_parse(VALUE klass, VALUE Vsource, VALUE opts)
{
    JSON_ParserConfig _config = {0};
    JSON_ParserConfig *config = &_config;
    parser_config_init(config, opts, Qfalse, false);

    return cParser_parse(config, Vsource);
}

static void JSON_ParserConfig_mark(void *ptr)
{
    JSON_ParserConfig *config = ptr;
    rb_gc_mark_movable(config->on_load_proc);
    rb_gc_mark_movable(config->decimal_class);
}

static size_t JSON_ParserConfig_memsize(const void *ptr)
{
#ifdef HAVE_RUBY_TYPED_EMBEDDABLE
    return 0;
#else
    return sizeof(JSON_ParserConfig);
#endif
}

static void JSON_ParserConfig_compact(void *ptr)
{
    JSON_ParserConfig *config = ptr;
    config->on_load_proc = rb_gc_location(config->on_load_proc);
    config->decimal_class = rb_gc_location(config->decimal_class);
}

static const rb_data_type_t JSON_ParserConfig_type = {
    .wrap_struct_name = "JSON::Ext::Parser/ParserConfig",
    .function = {
        .dmark = JSON_ParserConfig_mark,
        .dfree = RUBY_DEFAULT_FREE,
        .dsize = JSON_ParserConfig_memsize,
        .dcompact = JSON_ParserConfig_compact,
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_FROZEN_SHAREABLE | RUBY_TYPED_EMBEDDABLE,
};

static VALUE cJSON_parser_s_allocate(VALUE klass)
{
    JSON_ParserConfig *config;
    VALUE obj = TypedData_Make_Struct(klass, JSON_ParserConfig, &JSON_ParserConfig_type, config);
    parser_config_reset(config);
    return obj;
}

static void json_str_clear(VALUE str)
{
    if (RB_OBJ_FROZEN_RAW(str)) {
        return;
    }
    rb_str_replace(str, JSON_empty_string);
}

typedef struct JSON_ResumableParserStruct {
    JSON_ParserConfig config;
    JSON_ParserState state;
    rvalue_stack value_stack;
    json_frame_stack frames;
    VALUE buffer;
    size_t parsed_bytes;
    size_t incomplete_bytes;
    size_t resume_token;
    size_t resume_scan;
    bool complete;
    bool in_use;
    bool initialized;
} JSON_ResumableParser;

static void JSON_ResumableParser_mark(void *ptr)
{
    JSON_ResumableParser *parser = (JSON_ResumableParser *)ptr;
    JSON_ParserConfig_mark(&parser->config);
    rvalue_stack_mark(&parser->value_stack);
    rvalue_cache_mark(&parser->state.name_cache);
    rb_gc_mark(parser->buffer); // pin the buffer
    rb_gc_mark_movable(parser->state.parser);
}

static void JSON_ResumableParser_free(void *ptr)
{
    JSON_ResumableParser *parser = (JSON_ResumableParser *)ptr;
    rvalue_stack_free_buffer(&parser->value_stack);
    json_frame_stack_free_buffer(&parser->frames);
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    JSON_SIZED_FREE(parser);
#endif
}

static size_t JSON_ResumableParser_memsize(const void *ptr)
{
    const JSON_ResumableParser *parser = (const JSON_ResumableParser *)ptr;
    size_t memsize = JSON_ParserConfig_memsize(&parser->config);
    memsize += rvalue_stack_memsize(&parser->value_stack);
    memsize += json_frame_stack_memsize(&parser->frames);
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    memsize += (
        sizeof(JSON_ResumableParser)
        - sizeof(JSON_ParserState)
        - sizeof(JSON_ParserConfig)
        - sizeof(rvalue_stack)
        - sizeof(json_frame_stack)
    );
#endif
    return memsize;
}

static void JSON_ResumableParser_compact(void *ptr)
{
    JSON_ResumableParser *parser = (JSON_ResumableParser *)ptr;
    JSON_ParserConfig_compact(&parser->config);
    rvalue_stack_compact(&parser->value_stack);
    rvalue_cache_compact(&parser->state.name_cache);
    parser->buffer = rb_gc_location(parser->buffer);
    parser->state.parser = rb_gc_location(parser->state.parser);
}

static const rb_data_type_t JSON_ResumableParser_type = {
    .wrap_struct_name = "JSON::Ext::ResumableParser",
    .function = {
        JSON_ResumableParser_mark,
        JSON_ResumableParser_free,
        JSON_ResumableParser_memsize,
        JSON_ResumableParser_compact,
    },
    // RUBY_TYPED_WB_PROTECTED is deliberately not declared because
    // this is a superset of JSON_Parser_rvalue_stack_type, so we'd need
    // to trigger a lot of write barriers.
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_EMBEDDABLE,
};

static VALUE cResumableParser_allocate(VALUE klass)
{
    JSON_ResumableParser *parser;
    VALUE obj = TypedData_Make_Struct(klass, JSON_ResumableParser, &JSON_ResumableParser_type, parser);
    parser->state.in_array++;
    parser->state.parser = obj;
    return obj;
}

static inline JSON_ResumableParser *cResumableParser_get(VALUE self)
{
    JSON_ResumableParser *parser;
    TypedData_Get_Struct(self, JSON_ResumableParser, &JSON_ResumableParser_type, parser);
    if (!parser->config.initialized) {
        rb_raise(rb_eTypeError, "uninitialized parser");
    }
    return parser;
}

/*
 * call-seq: new(**opts)
 *
 * Creates a new JSON::ResumableParser instance.
 *
 * Keyword arguments +opts+, if given, are options for the parsing.
 * See {Parsing Options}[rdoc-ref:JSON@Parsing+Options].
 *
 * A ResumableParser is able to parse partial documents and resume parsing later
 * when more of the document is provided:
 *
 *   parser = JSON::ResumableParser.new
 *   parser << '{"user": "george", "role": "ad'
 *   parser.parse # => false
 *   parser.eos? # => false
 *   parser.partial_value # => { "user" => "george", "role" => nil }
 *   parser.rest # => '"ad'
 *
 *   parser << 'min" }[1, 2, 3]'
 *   parser.parse # => true
 *   parser.value # => { "user" => "george", "role" => "admin" }
 *
 *   parser.parse # => true
 *   parser.value # => [1, 2, 3]
 *
 * === Limitations
 *
 * While ResumableParser is able to parse streams of documents without any
 * explicit separators between them, it is highly recommended to separate documents
 * by either spaces or newlines, as otherwise the \JSON syntax for numbers may be ambiguous.
 * When parsing a number, ResumableParser will not consider the number complete until something follows:
 *
 *   parser << '123'
 *   parser.parse # => false
 *   parser << ' '
 *   parser.parse # => true
 *   parser.value # => 123
 *
 * === Security
 *
 * An incomplete document is buffered in full and there is no size limit, so when reading
 * from an untrusted source the caller is responsible for bounding how much data is fed,
 * and how long to wait for the complete document.
 *
 * For example:
 *
 *  deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + DOCUMENT_TIMEOUT
 *  loop do
 *    case chunk = socket.read_nonblock(4096, exception: false)
 *    when :wait_readable
 *      timeout = deadline - Process.clock_gettime(Process::CLOCK_MONOTONIC)
 *      if timeout <= 0 || !socket.wait_readable(timeout)
 *        raise "document took too long"
 *      end
 *    when nil
 *      break # EOF
 *    else
 *      parser << chunk
 *      while parser.parse
 *        process(parser.value)
 *        deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + DOCUMENT_TIMEOUT
 *      end
 *    end
 *  end
 */
static VALUE cResumableParser_initialize(int argc, VALUE *argv, VALUE self)
{
    rb_check_frozen(self);

    JSON_ResumableParser *parser;
    TypedData_Get_Struct(self, JSON_ResumableParser, &JSON_ResumableParser_type, parser);

    if (parser->initialized) {
        rb_raise(rb_eTypeError, "already initialized parser");
    }
    parser->initialized = true;

    VALUE opts = Qfalse;
    rb_scan_args_kw(RB_SCAN_ARGS_LAST_HASH_KEYWORDS, argc, argv, "0:", &opts);

    opts = argc > 0 ? argv[0] : Qnil;
    parser_config_init(&parser->config, opts, self, true);
    parser->config.initialized = true;

    return self;
}

static JSON_ResumableParser *ResumableParser_acquire(VALUE self, bool lock);

/*
 * call-seq: self << string -> self
 *
 * Appends the given string to the parser's buffer.
 */
static VALUE cResumableParser_feed(VALUE self, VALUE str)
{
    rb_check_frozen(self);

    JSON_ResumableParser *parser = ResumableParser_acquire(self, false);

    str = convert_encoding(str);
    if (!RSTRING_LEN(str)) {
        return self;
    }

    size_t offset = parser->state.cursor - parser->state.start;
    const size_t remaining = parser->state.end - parser->state.cursor;

    if (!remaining) {
        if (parser->buffer) {
            json_str_clear(parser->buffer);
        }
        parser->buffer = RB_OBJ_FROZEN_RAW(str) ? str : rb_obj_hide(rb_str_new_shared(str));
        offset = 0;
    } else {
        JSON_ASSERT(parser->buffer);

        const size_t size = parser->state.end - parser->state.start;
        const size_t consumed = size - remaining;

        if (RB_OBJ_FROZEN_RAW(parser->buffer)) {
            VALUE new_buffer = rb_obj_hide(rb_str_buf_new(remaining + RSTRING_LEN(str)));
            rb_enc_associate_index(new_buffer, utf8_encindex);

            char *old_ptr = RSTRING_PTR(parser->buffer);
            memcpy(RSTRING_PTR(new_buffer), old_ptr + consumed, remaining);
            rb_str_set_len(new_buffer, remaining);
            offset = 0;
            parser->buffer = new_buffer;
        } else if (consumed > (size / 2) && size >= 512) {
            rb_str_modify(parser->buffer);
            char *old_ptr = RSTRING_PTR(parser->buffer);
            memmove(old_ptr, old_ptr + consumed, remaining);
            rb_str_set_len(parser->buffer, remaining);
            offset = 0;
        }
        rb_str_append(parser->buffer, str);
    }

    rb_len_t len;
    const char *start;
    RSTRING_GETMEM(parser->buffer, start, len);
    parser->state.start = start;
    parser->state.end = start + len;
    parser->state.cursor = parser->state.start + offset;

    return self;
}

struct json_parse_any_args {
    JSON_ParserState *state;
    JSON_ParserConfig *config;
    VALUE parser;
};

static VALUE json_parse_any_resumable_safe0(RB_BLOCK_CALL_FUNC_ARGLIST(yielded_arg, _args))
{
    struct json_parse_any_args *args = (struct json_parse_any_args *)_args;
    return (VALUE)json_parse_any(args->state, args->config, true);
}

static VALUE json_parse_any_resumable_safe(VALUE _args)
{
    struct json_parse_any_args *args = (struct json_parse_any_args *)_args;
    VALUE result = rb_catch_obj(args->parser, json_parse_any_resumable_safe0, _args);
    return result == args->parser ? Qfalse : result;
}

static JSON_ResumableParser *ResumableParser_acquire(VALUE self, bool lock)
{
    JSON_ResumableParser *parser = cResumableParser_get(self);

    if (parser->in_use) {
        rb_raise(rb_eArgError, "ResumableParser can't be used recursively");
    }

    if (lock) {
        parser->in_use = true;
    }

    // self may have moved, so we need to update all pointers
    // Investigate: We might be better off keeping JSON_ParserState on the stack
    // and only persist what we need.
    parser->state.value_stack = &parser->value_stack;
    parser->state.frames = &parser->frames;

    return parser;
}

/*
 * call-seq: parse -> true or false
 *
 * Attemps to parse a JSON document from the internal buffer.
 * Returns whether a complete document could be parsed.
 *
 * It does raise +JSON::ParserError+ when encountering invalid \JSON syntax.
 *
 * The parsed object can be retrieved by calling #value
 */
static VALUE cResumableParser_parse(VALUE self)
{
    JSON_ResumableParser *parser = ResumableParser_acquire(self, true);

    if (parser->complete) {
        parser->parsed_bytes = 0;
        parser->incomplete_bytes = 0;
        parser->complete = false;
    }

    if (!parser->buffer) {
        parser->in_use = false;
        return Qfalse;
    }

    if (parser->frames.head == 0) {
        json_frame_stack_push(&parser->state, (json_frame){
            .type = JSON_FRAME_ROOT,
            .phase = JSON_PHASE_VALUE,
        });
    }

    VALUE Vsource = parser->buffer; // Prevent compaction

    json_frame *frame = json_frame_stack_peek(&parser->frames);

    if (frame->phase == JSON_PHASE_DONE) {
        JSON_ASSERT(parser->value_stack.head == 1);
        JSON_ASSERT(parser->frames.head == 1);

        frame->phase = JSON_PHASE_VALUE;
        rvalue_stack_pop(parser->state.value_stack, 1);
    }

    struct json_parse_any_args args = {
        .state = &parser->state,
        .config = &parser->config,
        .parser = self,
    };
    int status;
    const char *initial_cursor = parser->state.cursor;
    parser->state.resume_token = NULL;
    if (parser->resume_scan) {
        parser->state.resume_token = initial_cursor + parser->resume_token;
        parser->state.resume_scan = parser->state.resume_token + parser->resume_scan;
    }

    parser->complete = rb_protect(json_parse_any_resumable_safe, (VALUE)&args, &status);

    if (status) {
        parser->complete = true; // a parse error is considered complete
    }

    parser->resume_scan = 0;
    if (!parser->complete && parser->state.resume_token) {
        JSON_ASSERT(parser->state.resume_token >= parser->state.cursor && parser->state.resume_scan <= parser->state.end);
        parser->resume_token = parser->state.resume_token - parser->state.cursor;
        parser->resume_scan = parser->state.resume_scan - parser->state.resume_token;
    }

    JSON_ASSERT(parser->state.cursor >= initial_cursor && parser->state.cursor <= parser->state.end);
    parser->parsed_bytes += parser->state.cursor - initial_cursor;
    parser->incomplete_bytes = parser->complete ? 0 : parser->state.end - parser->state.cursor;

    json_eat_whitespace(&parser->state, &parser->config, false);
    if (eos(&parser->state)) {
        json_str_clear(parser->buffer);
        parser->buffer = Qfalse;
        parser->state.start = parser->state.cursor = parser->state.end = 0;
    }
    parser->in_use = false;

    if (status) {
        rb_jump_tag(status); // reraise
    }
    RB_GC_GUARD(Vsource);
    return parser->complete ? Qtrue : Qfalse;
}

/*
 * call-seq: value? -> true or false
 *
 * Returns whether a parsed value is available.
 */
static VALUE cResumableParser_value_p(VALUE self)
{
    JSON_ResumableParser *parser = ResumableParser_acquire(self, false);

    if (parser->value_stack.head > 0) {
        json_frame *frame = json_frame_stack_peek(&parser->frames);
        if (frame->phase == JSON_PHASE_DONE) {
            return Qtrue;
        }
    }
    return Qfalse;
}

/*
 * call-seq: value -> object
 *
 * Returns and consume the last parsed value.
 * Raises ArgumentError if there is no parsed value or if it was already retrieved:
 *   parser << '[1][2]'
 *   parser.value # ArgumentError no ready value
 *   parser.parse # => true
 *   parser.value # => [1]
 *   parser.value # ArgumentError no ready value
 */
static VALUE cResumableParser_value(VALUE self)
{
    JSON_ResumableParser *parser = ResumableParser_acquire(self, false);

    if (parser->frames.head > 0) {
        json_frame *frame = json_frame_stack_peek(&parser->frames);

        if (frame->phase == JSON_PHASE_DONE) {
            VALUE result = *rvalue_stack_peek(parser->state.value_stack, 1);
            rvalue_stack_pop(parser->state.value_stack, 1);
            json_frame_stack_pop(parser->state.frames);
            return result;
        }
    }
    rb_raise(rb_eArgError, "no ready value");
}

/*
 * call-seq: clear -> self
 *
 * Entirely reset the parser state and buffer.
 */
static VALUE cResumableParser_clear(VALUE self)
{
    JSON_ResumableParser *parser = ResumableParser_acquire(self, false);
    parser->buffer = 0;
    parser->complete = true;
    parser->parsed_bytes = 0;
    parser->incomplete_bytes = 0;
    parser->resume_scan = 0;
    parser->frames.head = 0;
    parser->value_stack.head = 0;
    parser->state.name_cache.length = 0;
    parser->state.current_nesting = 0;
    parser->state.in_array = 1;
    parser->state.start = parser->state.cursor = parser->state.end = NULL;
    return self;
}

static VALUE cResumableParser_partial_value_body(VALUE self)
{
    JSON_ResumableParser *original_parser = cResumableParser_get(self);
    JSON_ResumableParser parser = *original_parser;

    parser.state.frames = &parser.frames;
    parser.state.value_stack = &parser.value_stack;

    if (parser.value_stack.head == 0) {
        return Qnil;
    }

    json_frame *frame = json_frame_stack_peek(parser.state.frames);
    bool missing_object_value = frame->type == JSON_FRAME_OBJECT &&
        (frame->phase == JSON_PHASE_VALUE || frame->phase == JSON_PHASE_OBJECT_COLON);

    // Copy the value stack as we need to mutate it. The collapse loop folds each
    // open container by popping its entries and pushing the single result, so a
    // parent always reclaims its child's slot; head exceeds its live size by at
    // most one, either for the missing-value placeholder pushed below or for the
    // result of folding an empty innermost container. That one spare slot keeps
    // rvalue_stack_push from growing (reallocating) this ALLOCV buffer.
    size_t capa = parser.value_stack.head;
    parser.value_stack.capa = capa + 1;
    VALUE tmpbuf, *value_stack_buffer = ALLOCV_N(VALUE, tmpbuf, parser.value_stack.capa);
    MEMCPY(value_stack_buffer, parser.value_stack.ptr, VALUE, capa);
    parser.value_stack.ptr = value_stack_buffer;

    JSON_ParserState *state = &parser.state;
    JSON_ParserConfig *config = &parser.config;

    if (missing_object_value) {
        rvalue_stack_push(state->value_stack, Qnil, NULL, &state->value_stack);
    }

    VALUE partial_result = Qundef;

    while (UNDEF_P(partial_result)) {
        frame = json_frame_stack_peek(state->frames);

        switch (frame->type) {
            case JSON_FRAME_ROOT: {
                partial_result = *rvalue_stack_peek(state->value_stack, 1);
                break;
            }

            case JSON_FRAME_ARRAY: {
                size_t count = json_frame_entry_count(frame, state->value_stack);
                json_push_value(state, config, json_decode_array(state, config, count));
                json_frame_stack_pop(state->frames);

                break;
            }

            case JSON_FRAME_OBJECT: {
                size_t count = json_frame_entry_count(frame, state->value_stack);
                json_push_value(state, config, json_decode_object(state, config, count));
                json_frame_stack_pop(state->frames);
                break;
            }

            default: {
                JSON_UNREACHABLE_RETURN(Qundef);
                break;
            }
        }
    }

    ALLOCV_END(tmpbuf);
    return partial_result;
}

/*
 * call-seq: partial_value -> object
 *
 * Returns the Ruby objects parsed up to this point:
 *   parser << '[1, [2, 3,'
 *   parser.parse # => false
 *   parser.value # ArgumentError no ready value
 *   parser.partial_value # => [1, [2, 3]]
 */
static VALUE cResumableParser_partial_value(VALUE self)
{
    JSON_ResumableParser *parser = ResumableParser_acquire(self, true);

    int status;
    VALUE result = rb_protect(cResumableParser_partial_value_body, self, &status);
    parser->in_use = false;
    if (status) {
        rb_jump_tag(status);
    }
    return result;
}

/*
 * call-seq: rest -> string
 *
 * Returns a string containing what remains to be parsed in the buffer:
 *   parser << '{ "message": "unterminated message'
 *   parser.parse # => false
 *   parser.rest # => '"unterminated message'
 */
static VALUE cResumableParser_rest(VALUE self)
{
    JSON_ResumableParser *parser = cResumableParser_get(self);

    if (!parser->buffer) {
        return rb_utf8_str_new("", 0);
    }

    size_t offset = parser->state.cursor - parser->state.start;
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(parser->buffer, ptr, len);
    return rb_utf8_str_new(ptr + offset, len - offset);
}

/*
 * call-seq: eos? -> true or false
 *
 * Returns whether the internal buffer has been entirely consumed.
 */
static VALUE cResumableParser_eos_p(VALUE self)
{
    JSON_ResumableParser *parser = cResumableParser_get(self);
    return eos(&parser->state) ? Qtrue : Qfalse;
}

/*
 * call-seq: partial_value? -> true or false
 *
 * Returns whether a document is currently under construction: an unclosed
 * container, a key awaiting its value, etc.
 *
 * It answers the same question as <tt>!partial_value.nil?</tt>, but as a
 * cheap predicate on the parser's internal state, without materializing the
 * partially parsed Ruby objects:
 *   parser << '{"a":1,'
 *   parser.parse # => false
 *   parser.partial_value? # => true
 *
 * A fully parsed document whose value hasn't been retrieved yet is not under
 * construction: #value? returns true and #partial_value? returns false.
 */
static VALUE cResumableParser_partial_value_p(VALUE self)
{
    JSON_ResumableParser *parser = cResumableParser_get(self);

    // Mirror of #value?: values on the stack while the document isn't DONE
    // belong to a partially built document. A container whose first key or
    // element hasn't been parsed yet has no frame nor value registered (the
    // tokenizer rewinds to the container start on EOS), so that state is
    // observable through the buffer (#eos?/#rest) instead, keeping this
    // predicate consistent with #partial_value returning nil.
    if (parser->value_stack.head > 0) {
        json_frame *frame = json_frame_stack_peek(&parser->frames);
        if (frame->phase != JSON_PHASE_DONE) {
            return Qtrue;
        }
    }
    return Qfalse;
}

/*
 * call-seq: parsed_bytes -> integer
 *
 * Returns the number of bytes of the current document consumed by the last
 * call to #parse, including any incomplete value left in the buffer.
 * This is intended to be used for securing against untrusted input:
 *
 *  loop do
 *    if parser.parsed_bytes > DOCUMENT_MAX_SIZE
 *      raise "document too large"
 *    end
 *
 *    parser << read_chunk
 *    while parser.parse
 *      process(parser.value)
 *    end
 *  end
 */
static VALUE cResumableParser_parsed_bytes(VALUE self)
{
    JSON_ResumableParser *parser = cResumableParser_get(self);
    return ULL2NUM(parser->parsed_bytes + parser->incomplete_bytes);
}

void Init_parser(void)
{
#ifdef HAVE_RB_EXT_RACTOR_SAFE
    rb_ext_ractor_safe(true);
#endif

#undef rb_intern
    rb_require("json/common");
    mJSON = rb_define_module("JSON");
    VALUE mExt = rb_define_module_under(mJSON, "Ext");
    VALUE cParserConfig = rb_define_class_under(mExt, "ParserConfig", rb_cObject);

    rb_global_variable(&eParserError);
    eParserError = rb_path2class("JSON::ParserError");

    rb_global_variable(&eNestingError);
    eNestingError = rb_path2class("JSON::NestingError");

    rb_define_alloc_func(cParserConfig, cJSON_parser_s_allocate);
    rb_define_private_method(cParserConfig, "initialize", cParserConfig_initialize, 1);
    rb_define_method(cParserConfig, "initialize_copy", cParserConfig_init_copy, 1);
    rb_define_method(cParserConfig, "parse", cParserConfig_parse, 1);

    VALUE cParser = rb_define_class_under(mExt, "Parser", rb_cObject);
    rb_define_singleton_method(cParser, "parse", cParser_m_parse, 2);

    VALUE cResumableParser = rb_define_class_under(mJSON, "ResumableParser", rb_cObject);
    rb_define_alloc_func(cResumableParser, cResumableParser_allocate);
    rb_define_private_method(cResumableParser, "initialize", cResumableParser_initialize, -1);
    rb_undef_method(cResumableParser, "initialize_copy");
    rb_define_method(cResumableParser, "<<", cResumableParser_feed, 1);
    rb_define_method(cResumableParser, "parse", cResumableParser_parse, 0);
    rb_define_method(cResumableParser, "value", cResumableParser_value, 0);
    rb_define_method(cResumableParser, "value?", cResumableParser_value_p, 0);
    rb_define_method(cResumableParser, "partial_value", cResumableParser_partial_value, 0);
    rb_define_method(cResumableParser, "partial_value?", cResumableParser_partial_value_p, 0);
    rb_define_method(cResumableParser, "clear", cResumableParser_clear, 0);
    rb_define_method(cResumableParser, "rest", cResumableParser_rest, 0);
    rb_define_method(cResumableParser, "eos?", cResumableParser_eos_p, 0);
    rb_define_method(cResumableParser, "parsed_bytes", cResumableParser_parsed_bytes, 0);

    rb_global_variable(&CNaN);
    CNaN = rb_const_get(mJSON, rb_intern("NaN"));

    rb_global_variable(&CInfinity);
    CInfinity = rb_const_get(mJSON, rb_intern("Infinity"));

    rb_global_variable(&CMinusInfinity);
    CMinusInfinity = rb_const_get(mJSON, rb_intern("MinusInfinity"));

    rb_global_variable(&Encoding_UTF_8);
    Encoding_UTF_8 = rb_const_get(rb_path2class("Encoding"), rb_intern("UTF_8"));

    rb_global_variable(&JSON_empty_string);
    JSON_empty_string = rb_obj_hide(rb_utf8_str_new("", 0));

    sym_max_nesting = ID2SYM(rb_intern("max_nesting"));
    sym_allow_nan = ID2SYM(rb_intern("allow_nan"));
    sym_allow_trailing_comma = ID2SYM(rb_intern("allow_trailing_comma"));
    sym_allow_comments = ID2SYM(rb_intern("allow_comments"));
    sym_allow_control_characters = ID2SYM(rb_intern("allow_control_characters"));
    sym_allow_invalid_escape = ID2SYM(rb_intern("allow_invalid_escape"));
    sym_symbolize_names = ID2SYM(rb_intern("symbolize_names"));
    sym_freeze = ID2SYM(rb_intern("freeze"));
    sym_on_load = ID2SYM(rb_intern("on_load"));
    sym_decimal_class = ID2SYM(rb_intern("decimal_class"));
    sym_allow_duplicate_key = ID2SYM(rb_intern("allow_duplicate_key"));

    i_new = rb_intern("new");
    i_try_convert = rb_intern("try_convert");
#ifndef HAVE_RB_STR_TO_INTERNED_STR
    i_uminus = rb_intern("-@");
#endif
    i_encode = rb_intern("encode");
    i_at_line = rb_intern("@line");
    i_at_column = rb_intern("@column");
    i_at_json_path = rb_intern("@json_path");

    binary_encindex = rb_ascii8bit_encindex();
    utf8_encindex = rb_utf8_encindex();
    enc_utf8 = rb_utf8_encoding();

#ifdef HAVE_SIMD
    simd_impl = find_simd_implementation();
#endif
}
