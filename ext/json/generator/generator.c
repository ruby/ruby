#include "../json.h"
#include "../fbuffer/fbuffer.h"
#include "../vendor/fpconv.c"

#include <math.h>
#include <ctype.h>

#include "../simd/simd.h"

/* ruby api and some helpers */

typedef struct JSON_Generator_StateStruct {
    VALUE indent;
    VALUE space;
    VALUE space_before;
    VALUE object_nl;
    VALUE array_nl;
    VALUE as_json;

    size_t max_nesting;
    size_t depth;
    size_t buffer_initial_length;

    bool allow_duplicate_key;
    bool allow_nan;
    bool ascii_only;
    bool script_safe;
    bool strict;
    bool rfc8785;
    VALUE sort_keys;
} JSON_Generator_State;

static VALUE mJSON, cState, cFragment, eGeneratorError, eNestingError, Encoding_UTF_8, default_sort_keys_proc,
             rfc8785_number_formatter_proc, rfc8785_sort_keys_proc;

static ID i_to_s, i_to_json, i_new, i_encode;
static VALUE sym_indent, sym_space, sym_space_before, sym_object_nl, sym_array_nl, sym_max_nesting, sym_allow_nan, sym_allow_duplicate_key,
             sym_ascii_only, sym_depth, sym_buffer_initial_length, sym_script_safe, sym_strict, sym_as_json, sym_sort_keys, sym_rfc8785;


#define GET_STATE_TO(self, state) \
    TypedData_Get_Struct(self, JSON_Generator_State, &JSON_Generator_State_type, state)

#define GET_STATE(self)                       \
    JSON_Generator_State *state;              \
    GET_STATE_TO(self, state)

struct generate_json_data;

typedef void (*generator_func)(FBuffer *buffer, struct generate_json_data *data, VALUE obj);

struct generate_json_data {
    FBuffer *buffer;
    VALUE vstate;
    JSON_Generator_State *state;
    VALUE obj;
    generator_func func;
    size_t depth;
    size_t stack_checked;
};

#if defined(HAVE_SIMD) && defined(HAVE_SIMD_SSE2)
static SIMD_Implementation simd_impl;
# define init_simd_impl() (simd_impl = find_simd_implementation())
#else
# define init_simd_impl() (void)0
#endif

static VALUE cState_from_state_s(VALUE self, VALUE opts);
static VALUE cState_partial_generate(VALUE self, VALUE obj, generator_func, VALUE io);
static void generate_json(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_object(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_array(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_null(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_false(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_true(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_fixnum(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_bignum(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_float(FBuffer *buffer, struct generate_json_data *data, VALUE obj);
static void generate_json_fragment(FBuffer *buffer, struct generate_json_data *data, VALUE obj);

static int usascii_encindex, utf8_encindex;

NORETURN(static void) raise_generator_error_str(VALUE invalid_object, VALUE str)
{
    rb_enc_associate_index(str, utf8_encindex);
    VALUE exc = rb_exc_new_str(eGeneratorError, str);
    rb_ivar_set(exc, rb_intern("@invalid_object"), invalid_object);
    rb_exc_raise(exc);
}

#ifdef RBIMPL_ATTR_FORMAT
RBIMPL_ATTR_FORMAT(RBIMPL_PRINTF_FORMAT, 2, 3)
#endif
NORETURN(static void) raise_generator_error(VALUE invalid_object, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    VALUE str = rb_vsprintf(fmt, args);
    va_end(args);
    raise_generator_error_str(invalid_object, str);
}

// 0 - single byte char that don't need to be escaped.
// (x | 8) - char that needs to be escaped.
#define CHAR_LENGTH_MASK    7
#define ESCAPE_MASK         8
#define HTML_ESCAPE_MASK   16
#define ESCAPE_LEN_1        9 // ESCAPE_MASK | 1
#define HTML_ESCAPE_LEN_1  25 // HTML_ESCAPE_MASK | ESCAPE_LEN_1

typedef struct _search_state {
    const char *ptr;
    const char *end;
    const char *cursor;
    FBuffer *buffer;

#ifdef HAVE_SIMD
    const char *chunk_base;
    const char *chunk_end;
    bool has_matches;

#if defined(HAVE_SIMD_NEON)
    uint64_t matches_mask;
#elif defined(HAVE_SIMD_SSE2)
    int matches_mask;
#else
#error "Unknown SIMD Implementation."
#endif /* HAVE_SIMD_NEON */
#endif /* HAVE_SIMD */
} search_state;

ALWAYS_INLINE(static) void search_flush(search_state *search)
{
    // Do not remove this conditional without profiling, specifically escape-heavy text.
    // escape_UTF8_char_basic will advance search->ptr and search->cursor (effectively a search_flush).
    // For back-to-back characters that need to be escaped, specifically for the SIMD code paths, this method
    // will be called just before calling escape_UTF8_char_basic. There will be no characters to append for the
    // consecutive characters that need to be escaped. While the fbuffer_append is a no-op if
    // nothing needs to be flushed, we can save a few memory references with this conditional.
    if (search->ptr > search->cursor) {
        fbuffer_append(search->buffer, search->cursor, search->ptr - search->cursor);
        search->cursor = search->ptr;
    }
}

static const unsigned char escape_table_basic[256] = {
    // ASCII Control Characters
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
    // ASCII Characters
     0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // '"'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, // '\\'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
};

static const unsigned char script_safe_escape_table[256] = {
    // ASCII Control Characters
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
    // ASCII Characters
     0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // '"'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,25, 0, 0, 0, // '<'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, // '\\'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // Continuation byte
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // First byte of a  2-byte code point
     2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
     2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    // First byte of a 3-byte code point
     3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    //First byte of a 4+ byte code point
     4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 9, 9,
};

static const unsigned char ascii_only_escape_table[256] = {
    // ASCII Control Characters
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
     9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9,
    // ASCII Characters
     0, 0, 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // '"'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 0, 0, 0, // '\\'
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // Continuation byte
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
     1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    // First byte of a  2-byte code point
     2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
     2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    // First byte of a 3-byte code point
     3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
    //First byte of a 4+ byte code point
     4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 9, 9,
};

static inline bool unsafe_html_tag_p(const char *ptr, const char *end)
{
    size_t remaining = end - ptr;

    if (remaining < 4) return false;
    if (memcmp(ptr, "<!--", 4) == 0) return true;

    union { uint64_t num; char bytes[8]; } chunk;
    if (remaining >= 8) {
        memcpy(chunk.bytes, ptr, 8);
    }
    else if (remaining == 7) {
        chunk.num = 0;
        memcpy(chunk.bytes, ptr, 7);
    }
    else {
        return false;
    }

    chunk.num |= 0x2020202020202020;

    if (memcmp(chunk.bytes, "</script", 8) == 0) return true;

    chunk.bytes[7] = 0;

    return memcmp(chunk.bytes, "<script\0", 8) == 0;
}

static inline unsigned char search_escape_basic(search_state *search)
{
    while (search->ptr < search->end) {
        if (RB_UNLIKELY(escape_table_basic[(const unsigned char)*search->ptr])) {
            search_flush(search);
            return 1;
        } else {
            search->ptr++;
        }
    }
    search_flush(search);
    return 0;
}

ALWAYS_INLINE(static) void escape_UTF8_char_basic(search_state *search)
{
    const unsigned char ch = (unsigned char)*search->ptr;
    switch (ch) {
        case '"':  fbuffer_append(search->buffer, "\\\"", 2); break;
        case '\\': fbuffer_append(search->buffer, "\\\\", 2); break;
        case '/':  fbuffer_append(search->buffer, "\\/", 2);  break;
        case '\b': fbuffer_append(search->buffer, "\\b", 2);  break;
        case '\f': fbuffer_append(search->buffer, "\\f", 2);  break;
        case '\n': fbuffer_append(search->buffer, "\\n", 2);  break;
        case '\r': fbuffer_append(search->buffer, "\\r", 2);  break;
        case '\t': fbuffer_append(search->buffer, "\\t", 2);  break;
        default: {
            const char *hexdig = "0123456789abcdef";
            char scratch[6] = { '\\', 'u', '0', '0', 0, 0 };
            scratch[4] = hexdig[(ch >> 4) & 0xf];
            scratch[5] = hexdig[ch & 0xf];
            fbuffer_append(search->buffer, scratch, 6);
            break;
        }
    }
    search->ptr++;
    search->cursor = search->ptr;
}

/* Converts in_string to a JSON string (without the wrapping '"'
 * characters) in FBuffer out_buffer.
 *
 * Character are JSON-escaped according to:
 *
 * - Always: ASCII control characters (0x00-0x1F), dquote, and
 *   backslash.
 *
 * - If out_ascii_only: non-ASCII characters (>0x7F)
 *
 * - If script_safe: script tags (`<script`, `</script`) and HTML comments (`<!--`).
 *
 * Everything else (should be UTF-8) is just passed through and
 * appended to the result.
 */


#if defined(HAVE_SIMD_NEON)
static inline unsigned char search_escape_basic_neon(search_state *search);
#elif defined(HAVE_SIMD_SSE2)
static inline unsigned char search_escape_basic_sse2(search_state *search);
#endif

static inline unsigned char search_escape_basic(search_state *search);

static inline void convert_UTF8_to_JSON(search_state *search)
{
#ifdef HAVE_SIMD
#if defined(HAVE_SIMD_NEON)
    while (search_escape_basic_neon(search)) {
        escape_UTF8_char_basic(search);
    }
#elif defined(HAVE_SIMD_SSE2)
    if (simd_impl == SIMD_SSE2) {
        while (search_escape_basic_sse2(search)) {
            escape_UTF8_char_basic(search);
        }
        return;
    }
    while (search_escape_basic(search)) {
        escape_UTF8_char_basic(search);
    }
#endif
#else
    while (search_escape_basic(search)) {
        escape_UTF8_char_basic(search);
    }
#endif /* HAVE_SIMD */
}

static inline void escape_UTF8_char(search_state *search, unsigned char ch_len)
{
    const unsigned char ch = (unsigned char)*search->ptr;
    switch (ch_len) {
        case ESCAPE_LEN_1: {
            search_flush(search);

            switch (ch) {
                case '"':  fbuffer_append(search->buffer, "\\\"", 2); break;
                case '\\': fbuffer_append(search->buffer, "\\\\", 2); break;
                case '/':  fbuffer_append(search->buffer, "\\/", 2);  break;
                case '\b': fbuffer_append(search->buffer, "\\b", 2);  break;
                case '\f': fbuffer_append(search->buffer, "\\f", 2);  break;
                case '\n': fbuffer_append(search->buffer, "\\n", 2);  break;
                case '\r': fbuffer_append(search->buffer, "\\r", 2);  break;
                case '\t': fbuffer_append(search->buffer, "\\t", 2);  break;
                default: {
                    const char *hexdig = "0123456789abcdef";
                    char scratch[6] = { '\\', 'u', '0', '0', 0, 0 };
                    scratch[4] = hexdig[(ch >> 4) & 0xf];
                    scratch[5] = hexdig[ch & 0xf];
                    fbuffer_append(search->buffer, scratch, 6);
                    break;
                }
            }
            break;
        }
        case HTML_ESCAPE_LEN_1: {
            if (unsafe_html_tag_p(search->ptr, search->end)) {
                search_flush(search);
                fbuffer_append(search->buffer, "\\u003c", 6);
            } else {
                search->ptr++;
                return; // no escape needed, resume search without updating cursor.
            }
            break;
        }
    }
    search->cursor = (search->ptr += (ch_len & CHAR_LENGTH_MASK));
}

#ifdef HAVE_SIMD

ALWAYS_INLINE(static) char *copy_remaining_bytes(search_state *search, size_t vec_len, size_t len)
{
    RBIMPL_ASSERT_OR_ASSUME(len < vec_len);

    // Flush the buffer so everything up until the last 'len' characters are unflushed.
    search_flush(search);

    FBuffer *buf = search->buffer;
    fbuffer_inc_capa(buf, vec_len);

    char *s = (buf->ptr + buf->len);

    // Pad the buffer with dummy characters that won't need escaping.
    // This seem wasteful at first sight, but memset of vector length is very fast.
    // This is a space as it can be directly represented as an immediate on AArch64.
    memset(s, ' ', vec_len);

    // Optimistically copy the remaining 'len' characters to the output FBuffer. If there are no characters
    // to escape, then everything ends up in the correct spot. Otherwise it was convenient temporary storage.
    if (vec_len == 16) {
        RBIMPL_ASSERT_OR_ASSUME(len >= SIMD_MINIMUM_THRESHOLD);
        json_fast_memcpy16(s, search->ptr, len);
    } else {
        MEMCPY(s, search->ptr, char, len);
    }

    return s;
}

#ifdef HAVE_SIMD_NEON

ALWAYS_INLINE(static) unsigned char neon_next_match(search_state *search)
{
    uint64_t mask = search->matches_mask;
    uint32_t index = trailing_zeros64(mask) >> 2;

    // It is assumed escape_UTF8_char_basic will only ever increase search->ptr by at most one character.
    // If we want to use a similar approach for full escaping we'll need to ensure:
    //     search->chunk_base + index >= search->ptr
    // However, since we know escape_UTF8_char_basic only increases search->ptr by one, if the next match
    // is one byte after the previous match then:
    //     search->chunk_base + index == search->ptr
    search->ptr = search->chunk_base + index;
    mask &= mask - 1;
    search->matches_mask = mask;
    search_flush(search);
    return 1;
}

static inline unsigned char search_escape_basic_neon(search_state *search)
{
    if (RB_UNLIKELY(search->has_matches)) {
        // There are more matches if search->matches_mask > 0.
        if (search->matches_mask > 0) {
            return neon_next_match(search);
        } else {
            // neon_next_match will only advance search->ptr up to the last matching character.
            // Skip over any characters in the last chunk that occur after the last match.
            search->has_matches = false;
            search->ptr = search->chunk_end;
        }
    }

    /*
    * The code below implements an SIMD-based algorithm to determine if N bytes at a time
    * need to be escaped.
    *
    * Assume the ptr = "Te\sting!" (the double quotes are included in the string)
    *
    * The explanation will be limited to the first 8 bytes of the string for simplicity. However
    * the vector insructions may work on larger vectors.
    *
    * First, we load three constants 'lower_bound', 'backslash' and 'dblquote" in vector registers.
    *
    * lower_bound: [20 20 20 20 20 20 20 20]
    * backslash:   [5C 5C 5C 5C 5C 5C 5C 5C]
    * dblquote:    [22 22 22 22 22 22 22 22]
    *
    * Next we load the first chunk of the ptr:
    * [22 54 65 5C 73 74 69 6E] ("  T  e  \  s  t  i  n)
    *
    * First we check if any byte in chunk is less than 32 (0x20). This returns the following vector
    * as no bytes are less than 32 (0x20):
    * [0 0 0 0 0 0 0 0]
    *
    * Next, we check if any byte in chunk is equal to a backslash:
    * [0 0 0 FF 0 0 0 0]
    *
    * Finally we check if any byte in chunk is equal to a double quote:
    * [FF 0 0 0 0 0 0 0]
    *
    * Now we have three vectors where each byte indicates if the corresponding byte in chunk
    * needs to be escaped. We combine these vectors with a series of logical OR instructions.
    * This is the needs_escape vector and it is equal to:
    * [FF 0 0 FF 0 0 0 0]
    *
    * Next we compute the bitwise AND between each byte and 0x1 and compute the horizontal sum of
    * the values in the vector. This computes how many bytes need to be escaped within this chunk.
    *
    * Finally we compute a mask that indicates which bytes need to be escaped. If the mask is 0 then,
    * no bytes need to be escaped and we can continue to the next chunk. If the mask is not 0 then we
    * have at least one byte that needs to be escaped.
    */

    if (string_scan_simd_neon(&search->ptr, search->end, &search->matches_mask)) {
        search->has_matches = true;
        search->chunk_base = search->ptr;
        search->chunk_end = search->ptr + sizeof(uint8x16_t);
        return neon_next_match(search);
    }

    // There are fewer than 16 bytes left.
    size_t remaining = (search->end - search->ptr);
    if (remaining >= SIMD_MINIMUM_THRESHOLD) {
        char *s = copy_remaining_bytes(search, sizeof(uint8x16_t), remaining);

        uint64_t mask = compute_chunk_mask_neon(s);

        if (!mask) {
            // Nothing to escape, ensure search_flush doesn't do anything by setting
            // search->cursor to search->ptr.
            fbuffer_consumed(search->buffer, remaining);
            search->ptr = search->end;
            search->cursor = search->end;
            return 0;
        }

        search->matches_mask = mask;
        search->has_matches = true;
        search->chunk_end = search->end;
        search->chunk_base = search->ptr;
        return neon_next_match(search);
    }

    if (search->ptr < search->end) {
        return search_escape_basic(search);
    }

    search_flush(search);
    return 0;
}
#endif /* HAVE_SIMD_NEON */

#ifdef HAVE_SIMD_SSE2

ALWAYS_INLINE(static) unsigned char sse2_next_match(search_state *search)
{
    int mask = search->matches_mask;
    int index = trailing_zeros(mask);

    // It is assumed escape_UTF8_char_basic will only ever increase search->ptr by at most one character.
    // If we want to use a similar approach for full escaping we'll need to ensure:
    //     search->chunk_base + index >= search->ptr
    // However, since we know escape_UTF8_char_basic only increases search->ptr by one, if the next match
    // is one byte after the previous match then:
    //     search->chunk_base + index == search->ptr
    search->ptr = search->chunk_base + index;
    mask &= mask - 1;
    search->matches_mask = mask;
    search_flush(search);
    return 1;
}

#if defined(__clang__) || defined(__GNUC__)
#define TARGET_SSE2 __attribute__((target("sse2")))
#else
#define TARGET_SSE2
#endif

ALWAYS_INLINE(static) TARGET_SSE2 unsigned char search_escape_basic_sse2(search_state *search)
{
    if (RB_UNLIKELY(search->has_matches)) {
        // There are more matches if search->matches_mask > 0.
        if (search->matches_mask > 0) {
            return sse2_next_match(search);
        } else {
            // sse2_next_match will only advance search->ptr up to the last matching character.
            // Skip over any characters in the last chunk that occur after the last match.
            search->has_matches = false;
            if (RB_UNLIKELY(search->chunk_base + sizeof(__m128i) >= search->end)) {
                search->ptr = search->end;
            } else {
                search->ptr = search->chunk_base + sizeof(__m128i);
            }
        }
    }

    if (string_scan_simd_sse2(&search->ptr, search->end, &search->matches_mask)) {
        search->has_matches = true;
        search->chunk_base = search->ptr;
        search->chunk_end = search->ptr + sizeof(__m128i);
        return sse2_next_match(search);
    }

    // There are fewer than 16 bytes left.
    size_t remaining = (search->end - search->ptr);
    if (remaining >= SIMD_MINIMUM_THRESHOLD) {
        char *s = copy_remaining_bytes(search, sizeof(__m128i), remaining);

        int needs_escape_mask = compute_chunk_mask_sse2(s);

        if (needs_escape_mask == 0) {
            // Nothing to escape, ensure search_flush doesn't do anything by setting
            // search->cursor to search->ptr.
            fbuffer_consumed(search->buffer, remaining);
            search->ptr = search->end;
            search->cursor = search->end;
            return 0;
        }

        search->has_matches = true;
        search->matches_mask = needs_escape_mask;
        search->chunk_base = search->ptr;
        return sse2_next_match(search);
    }

    if (search->ptr < search->end) {
        return search_escape_basic(search);
    }

    search_flush(search);
    return 0;
}

#endif /* HAVE_SIMD_SSE2 */

#endif /* HAVE_SIMD */

static inline unsigned char search_script_safe_escape(search_state *search)
{
    while (search->ptr < search->end) {
        unsigned char ch = (unsigned char)*search->ptr;
        unsigned char ch_len = script_safe_escape_table[ch];

        if (RB_UNLIKELY(ch_len)) {
            if (ch_len & ESCAPE_MASK) {
                return ch_len;
            }
            else {
                search->ptr += ch_len;
            }
        } else {
            search->ptr++;
        }
    }
    search_flush(search);
    return 0;
}

static void convert_UTF8_to_script_safe_JSON(search_state *search)
{
    unsigned char ch_len;
    while ((ch_len = search_script_safe_escape(search))) {
        escape_UTF8_char(search, ch_len);
    }
}

static inline unsigned char search_ascii_only_escape(search_state *search, const unsigned char escape_table[256])
{
    while (search->ptr < search->end) {
        unsigned char ch = (unsigned char)*search->ptr;
        unsigned char ch_len = escape_table[ch];

        if (RB_UNLIKELY(ch_len)) {
            return ch_len;
        } else {
            search->ptr++;
        }
    }
    search_flush(search);
    return 0;
}

static inline void full_escape_UTF8_char(search_state *search, unsigned char ch_len)
{
    const unsigned char ch = (unsigned char)*search->ptr;
    switch (ch_len) {
        case ESCAPE_LEN_1: {
            search_flush(search);

            switch (ch) {
                case '"':  fbuffer_append(search->buffer, "\\\"", 2); break;
                case '\\': fbuffer_append(search->buffer, "\\\\", 2); break;
                case '/':  fbuffer_append(search->buffer, "\\/", 2);  break;
                case '\b': fbuffer_append(search->buffer, "\\b", 2);  break;
                case '\f': fbuffer_append(search->buffer, "\\f", 2);  break;
                case '\n': fbuffer_append(search->buffer, "\\n", 2);  break;
                case '\r': fbuffer_append(search->buffer, "\\r", 2);  break;
                case '\t': fbuffer_append(search->buffer, "\\t", 2);  break;
                default: {
                    const char *hexdig = "0123456789abcdef";
                    char scratch[6] = { '\\', 'u', '0', '0', 0, 0 };
                    scratch[4] = hexdig[(ch >> 4) & 0xf];
                    scratch[5] = hexdig[ch & 0xf];
                    fbuffer_append(search->buffer, scratch, 6);
                    break;
                }
            }
            break;
        }
        case HTML_ESCAPE_LEN_1: {
            if (unsafe_html_tag_p(search->ptr, search->end)) {
                search_flush(search);
                fbuffer_append(search->buffer, "\\u003c", 6);
            } else {
                search->ptr++;
                return; // no escape needed, resume search without updating cursor.
            }
            break;
        }
        default: {
            search_flush(search);

            const char *hexdig = "0123456789abcdef";
            char scratch[12] = { '\\', 'u', 0, 0, 0, 0, '\\', 'u' };

            uint32_t wchar = 0;

            switch (ch_len) {
                case 2:
                    wchar = ch & 0x1F;
                    break;
                case 3:
                    wchar = ch & 0x0F;
                    break;
                case 4:
                    wchar = ch & 0x07;
                    break;
            }

            for (short i = 1; i < ch_len; i++) {
                wchar = (wchar << 6) | (search->ptr[i] & 0x3F);
            }

            if (wchar <= 0xFFFF) {
                scratch[2] = hexdig[wchar >> 12];
                scratch[3] = hexdig[(wchar >> 8) & 0xf];
                scratch[4] = hexdig[(wchar >> 4) & 0xf];
                scratch[5] = hexdig[wchar & 0xf];
                fbuffer_append(search->buffer, scratch, 6);
            } else {
                uint16_t hi, lo;
                wchar -= 0x10000;
                hi = 0xD800 + (uint16_t)(wchar >> 10);
                lo = 0xDC00 + (uint16_t)(wchar & 0x3FF);

                scratch[2] = hexdig[hi >> 12];
                scratch[3] = hexdig[(hi >> 8) & 0xf];
                scratch[4] = hexdig[(hi >> 4) & 0xf];
                scratch[5] = hexdig[hi & 0xf];

                scratch[8] = hexdig[lo >> 12];
                scratch[9] = hexdig[(lo >> 8) & 0xf];
                scratch[10] = hexdig[(lo >> 4) & 0xf];
                scratch[11] = hexdig[lo & 0xf];

                fbuffer_append(search->buffer, scratch, 12);
            }

            break;
        }
    }
    search->cursor = (search->ptr += (ch_len & CHAR_LENGTH_MASK));
}

static void convert_UTF8_to_ASCII_only_JSON(search_state *search, const unsigned char escape_table[256])
{
    unsigned char ch_len;
    while ((ch_len = search_ascii_only_escape(search, escape_table))) {
        full_escape_UTF8_char(search, ch_len);
    }
}

static void State_mark(void *ptr)
{
    JSON_Generator_State *state = ptr;
    rb_gc_mark_movable(state->indent);
    rb_gc_mark_movable(state->space);
    rb_gc_mark_movable(state->space_before);
    rb_gc_mark_movable(state->object_nl);
    rb_gc_mark_movable(state->array_nl);
    rb_gc_mark_movable(state->as_json);
    rb_gc_mark_movable(state->sort_keys);
}

static void State_compact(void *ptr)
{
    JSON_Generator_State *state = ptr;
    state->indent = rb_gc_location(state->indent);
    state->space = rb_gc_location(state->space);
    state->space_before = rb_gc_location(state->space_before);
    state->object_nl = rb_gc_location(state->object_nl);
    state->array_nl = rb_gc_location(state->array_nl);
    state->as_json = rb_gc_location(state->as_json);
    state->sort_keys = rb_gc_location(state->sort_keys);
}

static size_t State_memsize(const void *ptr)
{
#ifdef HAVE_RUBY_TYPED_EMBEDDABLE
    return 0;
#else
    return sizeof(JSON_Generator_State);
#endif
}

static const rb_data_type_t JSON_Generator_State_type = {
    .wrap_struct_name = "JSON/Generator/State",
    .function = {
        .dmark = State_mark,
        .dfree = RUBY_DEFAULT_FREE,
        .dsize = State_memsize,
        .dcompact = State_compact,
    },
    .flags = RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_FROZEN_SHAREABLE | RUBY_TYPED_EMBEDDABLE,
};

static void state_init(JSON_Generator_State *state)
{
    state->max_nesting = 100;
    state->buffer_initial_length = FBUFFER_INITIAL_LENGTH_DEFAULT;
}

static VALUE cState_s_allocate(VALUE klass)
{
    JSON_Generator_State *state;
    VALUE obj = TypedData_Make_Struct(klass, JSON_Generator_State, &JSON_Generator_State_type, state);
    state_init(state);
    return obj;
}

static void vstate_spill(struct generate_json_data *data)
{
    VALUE vstate = cState_s_allocate(cState);
    GET_STATE(vstate);
    MEMCPY(state, data->state, JSON_Generator_State, 1);
    data->state = state;
    data->vstate = vstate;
    RB_OBJ_WRITTEN(vstate, Qundef, state->indent);
    RB_OBJ_WRITTEN(vstate, Qundef, state->space);
    RB_OBJ_WRITTEN(vstate, Qundef, state->space_before);
    RB_OBJ_WRITTEN(vstate, Qundef, state->object_nl);
    RB_OBJ_WRITTEN(vstate, Qundef, state->array_nl);
    RB_OBJ_WRITTEN(vstate, Qundef, state->as_json);
    RB_OBJ_WRITTEN(vstate, Qundef, state->sort_keys);
}

static inline VALUE json_to_s(VALUE obj)
{
    VALUE tmp = rb_funcall(obj, i_to_s, 0);
    return StringValue(tmp);
}

static inline VALUE json_call_to_json(struct generate_json_data *data, VALUE obj)
{
    if (RB_UNLIKELY(!data->vstate)) {
        vstate_spill(data);
    }
    GET_STATE(data->vstate);
    state->depth = data->depth;
    VALUE tmp = rb_funcall(obj, i_to_json, 1, data->vstate);
    // no need to restore state->depth, vstate is just a temporary State
    return tmp;
}

static VALUE
json_call_as_json(JSON_Generator_State *state, VALUE object, VALUE is_key)
{
    VALUE proc_args[2] = {object, is_key};
    return rb_proc_call_with_block(state->as_json, 2, proc_args, Qnil);
}

static VALUE
convert_string_subclass(VALUE key)
{
    VALUE key_to_s = rb_funcall(key, i_to_s, 0);

    if (RB_UNLIKELY(!RB_TYPE_P(key_to_s, T_STRING))) {
        VALUE cname = rb_obj_class(key);
        rb_raise(rb_eTypeError,
                 "can't convert %"PRIsVALUE" to %s (%"PRIsVALUE"#%s gives %"PRIsVALUE")",
                 cname, "String", cname, "to_s", rb_obj_class(key_to_s));
    }

    return key_to_s;
}

static bool enc_utf8_compatible_p(int enc_idx)
{
    if (enc_idx == usascii_encindex) return true;
    if (enc_idx == utf8_encindex) return true;
    return false;
}

static VALUE encode_json_string_try(VALUE str)
{
    return rb_funcall(str, i_encode, 1, Encoding_UTF_8);
}

static VALUE encode_json_string_rescue(VALUE str, VALUE exception)
{
    raise_generator_error_str(str, rb_funcall(exception, rb_intern("message"), 0));
    return Qundef;
}

static inline int json_str_coderange(VALUE str) {
    int coderange = RB_ENC_CODERANGE(str);
    if (coderange == RUBY_ENC_CODERANGE_UNKNOWN) {
        coderange = rb_enc_str_coderange(str);
    }
    return coderange;
}

static inline bool valid_json_string_p(VALUE str)
{
    int coderange = json_str_coderange(str);

    if (RB_LIKELY(coderange == ENC_CODERANGE_7BIT)) {
        return true;
    }

    if (RB_LIKELY(coderange == ENC_CODERANGE_VALID)) {
        return enc_utf8_compatible_p(RB_ENCODING_GET_INLINED(str));
    }

    return false;
}

NOINLINE(static) VALUE convert_invalid_encoding(struct generate_json_data *data, VALUE str, bool *as_json_called, bool is_key)
{
    if (!*as_json_called && data->state->strict && RTEST(data->state->as_json)) {
        VALUE coerced_str = json_call_as_json(data->state, str, is_key ? Qtrue : Qfalse);
        *as_json_called = true;
        if (coerced_str != str) {
            if (RB_TYPE_P(coerced_str, T_STRING)) {
                if (!valid_json_string_p(coerced_str)) {
                    raise_generator_error(str, "source sequence is illegal/malformed utf-8");
                }
            } else {
                // as_json could return another type than T_STRING
                if (is_key) {
                    raise_generator_error(coerced_str, "%"PRIsVALUE" not allowed as object key in JSON", CLASS_OF(coerced_str));
                }
            }

            return coerced_str;
        }
    }

    str = rb_rescue(encode_json_string_try, str, encode_json_string_rescue, str);
    Check_Type(str, T_STRING);
    if (!valid_json_string_p(str)) {
        raise_generator_error(str, "source sequence is illegal/malformed utf-8");
    }
    return str;
}

ALWAYS_INLINE(static) VALUE ensure_valid_encoding(struct generate_json_data *data, VALUE str, bool *as_json_called, bool is_key)
{
    if (RB_LIKELY(valid_json_string_p(str))) {
        return str;
    }
    else {
        return convert_invalid_encoding(data, str, as_json_called, is_key);
    }
}

static void raw_generate_json_string(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    VALUE str = obj;
    if (RB_UNLIKELY(buffer->io)) {
        // IO writes can mutate the original string while we are reading it.
        str = rb_str_new_frozen(str);
    }
    fbuffer_append_char(buffer, '"');

    rb_len_t len;
    search_state search;
    search.buffer = buffer;
    RSTRING_GETMEM(str, search.ptr, len);
    search.cursor = search.ptr;
    search.end = search.ptr + len;

#ifdef HAVE_SIMD
    search.matches_mask = 0;
    search.has_matches = false;
    search.chunk_base = NULL;
    search.chunk_end = NULL;
#endif /* HAVE_SIMD */

    switch (json_str_coderange(str)) {
        case ENC_CODERANGE_7BIT:
        case ENC_CODERANGE_VALID:
            if (RB_UNLIKELY(data->state->ascii_only)) {
                convert_UTF8_to_ASCII_only_JSON(&search, data->state->script_safe ? script_safe_escape_table : ascii_only_escape_table);
            } else if (RB_UNLIKELY(data->state->script_safe)) {
                convert_UTF8_to_script_safe_JSON(&search);
            } else {
                convert_UTF8_to_JSON(&search);
            }
            break;
        default:
            raise_generator_error(obj, "source sequence is illegal/malformed utf-8");
            break;
    }
    fbuffer_append_char(buffer, '"');
    RB_GC_GUARD(str);
}

struct hash_foreach_arg {
    VALUE hash;
    struct generate_json_data *data;
    // Written names of the keys converted by user code, by key identity, so the duplicate key check
    // doesn't run that code again.
    VALUE converted_keys;
    int first_key_type;
    bool first;
    bool check_keys;
};

NOINLINE(static) void
json_record_converted_key(struct hash_foreach_arg *arg, VALUE key, VALUE key_to_s)
{
    arg->check_keys = true;
    if (arg->data->state->allow_duplicate_key) {
        return;
    }
    if (!arg->converted_keys) {
        arg->converted_keys = rb_funcall(rb_hash_new(), rb_intern("compare_by_identity"), 0);
    }
    rb_hash_aset(arg->converted_keys, key, key_to_s);
}

static int
json_object_i(VALUE key, VALUE val, VALUE _arg)
{
    struct hash_foreach_arg *arg = (struct hash_foreach_arg *)_arg;
    struct generate_json_data *data = arg->data;

    FBuffer *buffer = data->buffer;
    JSON_Generator_State *state = data->state;

    size_t depth = data->depth;
    int key_type = rb_type(key);

    if (arg->first) {
        arg->first = false;
        arg->first_key_type = key_type;
    }
    else {
        fbuffer_append_char(buffer, ',');
    }

    if (RB_UNLIKELY(data->state->object_nl)) {
        fbuffer_append_str(buffer, data->state->object_nl);
        if (data->state->indent) {
            fbuffer_append_str_repeat(buffer, data->state->indent, depth);
        }
    }

    VALUE original_key = key;
    VALUE key_to_s;
    bool as_json_called = false;
    bool converted = false;

  start:
    switch (key_type) {
        case T_STRING:
            if (RB_UNLIKELY(arg->first_key_type != T_STRING)) {
                arg->check_keys = true;
            }

            if (RB_LIKELY(RBASIC_CLASS(key) == rb_cString)) {
                key_to_s = key;
            } else {
                key_to_s = convert_string_subclass(key);
                converted = true;
            }
            break;
        case T_SYMBOL:
            if (RB_UNLIKELY(arg->first_key_type != T_SYMBOL)) {
                arg->check_keys = true;
            }

            key_to_s = rb_sym2str(key);
            break;
        default:
            if (data->state->strict) {
                if (RTEST(data->state->as_json) && !as_json_called) {
                    key = json_call_as_json(data->state, key, Qtrue);
                    key_type = rb_type(key);
                    as_json_called = true;
                    goto start;
                } else {
                    raise_generator_error(key, "%"PRIsVALUE" not allowed as object key in JSON", CLASS_OF(key));
                }
            }

            key_to_s = rb_convert_type(key, T_STRING, "String", "to_s");
            converted = true;
            break;
    }

    key_to_s = ensure_valid_encoding(data, key_to_s, &as_json_called, true);

    if (RB_UNLIKELY(converted || as_json_called)) {
        json_record_converted_key(arg, original_key, key_to_s);
    }

    if (RB_LIKELY(RBASIC_CLASS(key_to_s) == rb_cString)) {
        raw_generate_json_string(buffer, data, key_to_s);
    } else {
        generate_json(buffer, data, key_to_s);
    }
    if (RB_UNLIKELY(state->space_before)) fbuffer_append_str(buffer, data->state->space_before);
    fbuffer_append_char(buffer, ':');
    if (RB_UNLIKELY(state->space)) fbuffer_append_str(buffer, data->state->space);
    generate_json(buffer, data, val);

    return ST_CONTINUE;
}

static inline size_t increase_depth(struct generate_json_data *data)
{
    JSON_Generator_State *state = data->state;
    if (RB_UNLIKELY(data->depth >= state->max_nesting && state->max_nesting)) {
        rb_raise(eNestingError, "nesting of %"PRIuSIZE" is too deep. Did you try to serialize objects with circular references?", data->depth + 1);
    }
    // A passing check leaves a 16KB reserve, so check again only after the stack grows 4KB past the deepest point
    // checked, measured from data on the caller's stack. Counting bytes instead of levels matters because a hash level
    // uses several times more than an array level.
    char here;
    uintptr_t sp = (uintptr_t)&here, base = (uintptr_t)data;
    size_t used = sp < base ? base - sp : sp - base;
    if (RB_UNLIKELY(used > data->stack_checked + 4096)) {
        if (ruby_stack_check()) {
            rb_raise(rb_eSysStackError, "stack level too deep");
        }
        data->stack_checked = used;
    }
    return ++data->depth;
}

static void generate_json_object(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    if (RB_UNLIKELY(data->state->rfc8785)) {
        VALUE args[3] = {
            obj,
            data->state->strict ? Qtrue : Qfalse,
            RTEST(data->state->as_json) ? data->state->as_json : Qnil,
        };
        obj = rb_proc_call_with_block(rfc8785_sort_keys_proc, 3, args, Qnil);
        Check_Type(obj, T_HASH);
    } else if (RB_UNLIKELY(data->state->sort_keys)) {
        obj = rb_proc_call_with_block(data->state->sort_keys, 1, &obj, Qnil);
        Check_Type(obj, T_HASH);
    }

    size_t depth = increase_depth(data);

    if (RHASH_SIZE(obj) == 0) {
        fbuffer_append(buffer, "{}", 2);
        --data->depth;
        return;
    }

    fbuffer_append_char(buffer, '{');

    struct hash_foreach_arg arg = {
        .hash = obj,
        .data = data,
        .first = true,
    };
    rb_hash_foreach(obj, json_object_i, (VALUE)&arg);

    if (RB_UNLIKELY(arg.check_keys) && !data->state->allow_duplicate_key) {
        rb_funcall(mJSON, rb_intern("on_mixed_keys_hash"), 2, obj, arg.converted_keys ? arg.converted_keys : Qnil);
    }

    depth = --data->depth;
    if (RB_UNLIKELY(data->state->object_nl)) {
        fbuffer_append_str(buffer, data->state->object_nl);
        if (data->state->indent) {
            fbuffer_append_str_repeat(buffer, data->state->indent, depth);
        }
    }
    fbuffer_append_char(buffer, '}');
}

static void generate_json_array(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    size_t depth = increase_depth(data);

    if (RARRAY_LEN(obj) == 0) {
        fbuffer_append(buffer, "[]", 2);
        --data->depth;
        return;
    }

    fbuffer_append_char(buffer, '[');
    if (RB_UNLIKELY(data->state->array_nl)) fbuffer_append_str(buffer, data->state->array_nl);
    for (rb_len_t i = 0; i < RARRAY_LEN(obj); i++) {
        // Appending may flush to the IO and run Ruby code that shrinks the array, so read the element first.
        VALUE element = RARRAY_AREF(obj, i);
        if (i > 0) {
            fbuffer_append_char(buffer, ',');
            if (RB_UNLIKELY(data->state->array_nl)) fbuffer_append_str(buffer, data->state->array_nl);
        }
        if (RB_UNLIKELY(data->state->array_nl && data->state->indent)) {
            fbuffer_append_str_repeat(buffer, data->state->indent, depth);
        }
        generate_json(buffer, data, element);
    }
    data->depth = --depth;
    if (RB_UNLIKELY(data->state->array_nl)) {
        fbuffer_append_str(buffer, data->state->array_nl);
        if (data->state->indent) {
            fbuffer_append_str_repeat(buffer, data->state->indent, depth);
        }
    }
    fbuffer_append_char(buffer, ']');
}

static bool generate_call_to_json(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    if (rb_respond_to(obj, i_to_json)) {
        VALUE tmp = json_call_to_json(data, obj);
        Check_Type(tmp, T_STRING);
        fbuffer_append_str(buffer, tmp);
        return true;
    }
    return false;
}

static void generate_json_null(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    fbuffer_append(buffer, "null", 4);
}

static void generate_json_false(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    fbuffer_append(buffer, "false", 5);
}

static void generate_json_true(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    fbuffer_append(buffer, "true", 4);
}

static void generate_json_rfc8785_number(FBuffer *buffer, VALUE obj)
{
    VALUE str = rb_proc_call_with_block(rfc8785_number_formatter_proc, 1, &obj, Qnil);
    Check_Type(str, T_STRING);
    fbuffer_append_str(buffer, str);
}

static void generate_json_fixnum(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    if (RB_UNLIKELY(data->state->rfc8785)) {
        generate_json_rfc8785_number(buffer, obj);
        return;
    }
    fbuffer_append_len(buffer, FIX2LEN(obj));
}

static void generate_json_bignum(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    if (RB_UNLIKELY(data->state->rfc8785)) {
        generate_json_rfc8785_number(buffer, obj);
        return;
    }
    fbuffer_append_str(buffer, json_to_s(obj));
}

static void generate_json_float(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    double value = RFLOAT_VALUE(obj);
    char allow_nan = data->state->allow_nan;
    if (isinf(value) || isnan(value)) {
        /* for NaN and Infinity values we either raise an error or rely on Float#to_s. */
        if (!allow_nan) {
            if (data->state->strict && data->state->as_json) {
                VALUE casted_obj = json_call_as_json(data->state, obj, Qfalse);
                if (casted_obj != obj) {
                    increase_depth(data);
                    generate_json(buffer, data, casted_obj);
                    data->depth--;
                    return;
                }
            }
            raise_generator_error(obj, "%"PRIsVALUE" not allowed in JSON", json_to_s(obj));
        }

        fbuffer_append_str(buffer, json_to_s(obj));
        return;
    }

    if (RB_UNLIKELY(data->state->rfc8785)) {
        generate_json_rfc8785_number(buffer, obj);
        return;
    }

    /* This implementation writes directly into the buffer. We reserve
     * the 32 characters that fpconv_dtoa states as its maximum.
     */
    fbuffer_inc_capa(buffer, 32);
    char* d = buffer->ptr + buffer->len;
    int len = fpconv_dtoa(value, d);
    /* fpconv_dtoa converts a float to its shortest string representation,
     * but it adds a ".0" if this is a plain integer.
     */
    fbuffer_consumed(buffer, len);
}

static void generate_json_fragment(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    VALUE fragment = RSTRUCT_GET(obj, 0);
    Check_Type(fragment, T_STRING);
    fbuffer_append_str(buffer, fragment);
}

static inline void generate_json_general(FBuffer *buffer, struct generate_json_data *data, VALUE obj, bool fallback)
{
    bool as_json_called = false;
start:
    if (obj == Qnil) {
        generate_json_null(buffer, data, obj);
    } else if (obj == Qfalse) {
        generate_json_false(buffer, data, obj);
    } else if (obj == Qtrue) {
        generate_json_true(buffer, data, obj);
    } else if (RB_SPECIAL_CONST_P(obj)) {
        if (RB_FIXNUM_P(obj)) {
            generate_json_fixnum(buffer, data, obj);
        } else if (RB_FLONUM_P(obj)) {
            generate_json_float(buffer, data, obj);
        } else if (RB_STATIC_SYM_P(obj)) {
            if (data->state->strict) {
                obj = rb_sym2str(obj);
                JSON_ASSERT(RBASIC_CLASS(obj) == rb_cString);
                goto generate_string;
            }

            if (!generate_call_to_json(buffer, data, obj)) {
                // Goes through generate_string so as_json is called at most once for the to_s result.
                obj = json_to_s(obj);
                goto generate_string;
            }
        } else {
            goto general;
        }
    } else {
        VALUE klass = RBASIC_CLASS(obj);
        switch (RB_BUILTIN_TYPE(obj)) {
            case T_BIGNUM:
                generate_json_bignum(buffer, data, obj);
                break;
            case T_HASH:
                if (fallback && klass != rb_cHash) goto general;
                generate_json_object(buffer, data, obj);
                break;
            case T_ARRAY:
                if (fallback && klass != rb_cArray) goto general;
                generate_json_array(buffer, data, obj);
                break;
            case T_STRING:
                if (fallback && klass != rb_cString) goto general;

            generate_string:
                if (RB_LIKELY(valid_json_string_p(obj))) {
                    raw_generate_json_string(buffer, data, obj);
                } else if (as_json_called) {
                    raise_generator_error(obj, "source sequence is illegal/malformed utf-8");
                } else {
                    obj = ensure_valid_encoding(data, obj, &as_json_called, false);
                    as_json_called = true;
                    goto start;
                }
                break;
            case T_SYMBOL:
                if (data->state->strict) {
                    obj = rb_sym2str(obj);
                    JSON_ASSERT(RBASIC_CLASS(obj) == rb_cString);
                    goto generate_string;
                }

                if (!generate_call_to_json(buffer, data, obj)) {
                    obj = json_to_s(obj);
                    goto generate_string;
                }
                break;
            case T_FLOAT:
                if (fallback && klass != rb_cFloat) goto general;
                generate_json_float(buffer, data, obj);
                break;
            case T_STRUCT:
                if (klass != cFragment) goto general;
                generate_json_fragment(buffer, data, obj);
                break;
            default:
            general:
                if (data->state->strict) {
                    if (RTEST(data->state->as_json) && !as_json_called) {
                        obj = json_call_as_json(data->state, obj, Qfalse);
                        as_json_called = true;
                        goto start;
                    } else {
                        raise_generator_error(obj, "%"PRIsVALUE" not allowed in JSON", CLASS_OF(obj));
                    }
                } else {
                    if (!generate_call_to_json(buffer, data, obj)) {
                        obj = json_to_s(obj);
                        goto generate_string;
                    }
                }
        }
    }
}

static void generate_json(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    generate_json_general(buffer, data, obj, true);
}

static void generate_json_no_fallback(FBuffer *buffer, struct generate_json_data *data, VALUE obj)
{
    generate_json_general(buffer, data, obj, false);
}

static void validate_rfc8785(JSON_Generator_State *state)
{
    if (!state->rfc8785) return;

    const char *option = state->indent ? "indent" :
        state->space ? "space" :
        state->space_before ? "space_before" :
        state->object_nl ? "object_nl" :
        state->array_nl ? "array_nl" :
        state->ascii_only ? "ascii_only" :
        state->script_safe ? "script_safe" :
        state->allow_nan ? "allow_nan" : NULL;
    if (option) {
        rb_raise(rb_eArgError, "%s cannot be used with rfc8785", option);
    }
}

static VALUE generate_json_try(VALUE d)
{
    struct generate_json_data *data = (struct generate_json_data *)d;

    validate_rfc8785(data->state);
    data->func(data->buffer, data, data->obj);

    return fbuffer_finalize(data->buffer);
}

static VALUE generate_json_ensure(VALUE d)
{
    struct generate_json_data *data = (struct generate_json_data *)d;
    fbuffer_free(data->buffer);

    return Qundef;
}

static inline VALUE cState_partial_generate(VALUE self, VALUE obj, generator_func func, VALUE io)
{
    GET_STATE(self);

    char stack_buffer[FBUFFER_STACK_SIZE];
    FBuffer buffer = { 0 };
    fbuffer_init(&buffer, state->buffer_initial_length, io, stack_buffer, FBUFFER_STACK_SIZE);

    struct generate_json_data data = {
        .buffer = &buffer,
        .vstate = Qfalse, // don't use self as it may be frozen and its depth is mutated when calling to_json
        .state = state,
        .depth = state->depth,
        .obj = obj,
        .func = func
    };
    VALUE result = rb_ensure(generate_json_try, (VALUE)&data, generate_json_ensure, (VALUE)&data);
    RB_GC_GUARD(self);
    return result;
}

/* call-seq:
 *   generate(obj) -> String
 *   generate(obj, anIO) -> anIO
 *
 * Generates a valid JSON document from object +obj+ and returns the
 * result. If no valid JSON document can be created this method raises a
 * GeneratorError exception, or a NestingError if +obj+ is nested deeper
 * than #max_nesting.
 */
static VALUE cState_generate(int argc, VALUE *argv, VALUE self)
{
    rb_check_arity(argc, 1, 2);
    VALUE obj = argv[0];
    VALUE io = argc > 1 ? argv[1] : Qnil;
    return cState_partial_generate(self, obj, generate_json, io);
}

/* :nodoc: */
static VALUE cState_generate_no_fallback(int argc, VALUE *argv, VALUE self)
{
    rb_check_arity(argc, 1, 2);
    VALUE obj = argv[0];
    VALUE io = argc > 1 ? argv[1] : Qnil;
    return cState_partial_generate(self, obj, generate_json_no_fallback, io);
}

static VALUE cState_initialize(int argc, VALUE *argv, VALUE self)
{
    rb_warn("The json gem extension was loaded with the stdlib ruby code. You should upgrade rubygems with `gem update --system`");
    return self;
}

/*
 * call-seq: initialize_copy(orig)
 *
 * Initializes this object from orig if it can be duplicated/cloned and returns
 * it.
*/
static VALUE cState_init_copy(VALUE obj, VALUE orig)
{
    JSON_Generator_State *objState, *origState;

    rb_check_frozen(obj);
    if (obj == orig) return obj;
    GET_STATE_TO(obj, objState);
    GET_STATE_TO(orig, origState);
    if (!objState) rb_raise(rb_eArgError, "unallocated JSON::State");

    MEMCPY(objState, origState, JSON_Generator_State, 1);

    RB_OBJ_WRITTEN(obj, Qundef, objState->indent);
    RB_OBJ_WRITTEN(obj, Qundef, objState->space);
    RB_OBJ_WRITTEN(obj, Qundef, objState->space_before);
    RB_OBJ_WRITTEN(obj, Qundef, objState->object_nl);
    RB_OBJ_WRITTEN(obj, Qundef, objState->array_nl);
    RB_OBJ_WRITTEN(obj, Qundef, objState->as_json);
    RB_OBJ_WRITTEN(obj, Qundef, objState->sort_keys);

    return obj;
}

/*
 * call-seq: from_state(opts)
 *
 * Creates a State object from _opts_, which ought to be Hash to create a
 * new State instance configured by _opts_, something else to create an
 * unconfigured instance. If _opts_ is a State object, it is just returned.
 */
static VALUE cState_from_state_s(VALUE self, VALUE opts)
{
    if (rb_obj_is_kind_of(opts, self)) {
        return opts;
    } else if (rb_obj_is_kind_of(opts, rb_cHash)) {
        return rb_funcall(self, i_new, 1, opts);
    } else {
        return rb_class_new_instance(0, NULL, cState);
    }
}

/*
 * call-seq: indent()
 *
 * Returns the string that is used to indent levels in the JSON text.
 */
static VALUE cState_indent(VALUE self)
{
    GET_STATE(self);
    return state->indent ? state->indent : rb_str_freeze(rb_utf8_str_new("", 0));
}

static VALUE string_config(VALUE config)
{
    if (RTEST(config)) {
        Check_Type(config, T_STRING);
        if (RSTRING_LEN(config)) {
            return rb_str_new_frozen(config);
        }
    }
    return Qfalse;
}

/*
 * call-seq: indent=(indent)
 *
 * Sets the string that is used to indent levels in the JSON text.
 */
static VALUE cState_indent_set(VALUE self, VALUE indent)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->indent, string_config(indent));
    return Qnil;
}

/*
 * call-seq: space()
 *
 * Returns the string inserted after the ':' in each JSON object pair.
 */
static VALUE cState_space(VALUE self)
{
    GET_STATE(self);
    return state->space ? state->space : rb_str_freeze(rb_utf8_str_new("", 0));
}

/*
 * call-seq: space=(space)
 *
 * Sets the string inserted after the ':' in each JSON object pair.
 */
static VALUE cState_space_set(VALUE self, VALUE space)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->space, string_config(space));
    return Qnil;
}

/*
 * call-seq: space_before()
 *
 * Returns the string inserted before the ':' in each JSON object pair.
 */
static VALUE cState_space_before(VALUE self)
{
    GET_STATE(self);
    return state->space_before ? state->space_before : rb_str_freeze(rb_utf8_str_new("", 0));
}

/*
 * call-seq: space_before=(space_before)
 *
 * Sets the string inserted before the ':' in each JSON object pair.
 */
static VALUE cState_space_before_set(VALUE self, VALUE space_before)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->space_before, string_config(space_before));
    return Qnil;
}

/*
 * call-seq: object_nl()
 *
 * Returns the string inserted after the opening brace, after each comma, and
 * before the closing brace of each non-empty JSON object.
 */
static VALUE cState_object_nl(VALUE self)
{
    GET_STATE(self);
    return state->object_nl ? state->object_nl : rb_str_freeze(rb_utf8_str_new("", 0));
}

/*
 * call-seq: object_nl=(object_nl)
 *
 * Sets the string inserted after the opening brace, after each comma, and
 * before the closing brace of each non-empty JSON object.
 */
static VALUE cState_object_nl_set(VALUE self, VALUE object_nl)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->object_nl, string_config(object_nl));
    return Qnil;
}

/*
 * call-seq: array_nl()
 *
 * Returns the string inserted after the opening bracket, after each comma, and
 * before the closing bracket of each non-empty JSON array.
 */
static VALUE cState_array_nl(VALUE self)
{
    GET_STATE(self);
    return state->array_nl ? state->array_nl : rb_str_freeze(rb_utf8_str_new("", 0));
}

/*
 * call-seq: array_nl=(array_nl)
 *
 * Sets the string inserted after the opening bracket, after each comma, and
 * before the closing bracket of each non-empty JSON array.
 */
static VALUE cState_array_nl_set(VALUE self, VALUE array_nl)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->array_nl, string_config(array_nl));
    return Qnil;
}

/*
 * call-seq: as_json()
 *
 * Returns the callback used to convert unsupported objects in strict mode.
 */
static VALUE cState_as_json(VALUE self)
{
    GET_STATE(self);
    return state->as_json;
}

static VALUE as_json_config(VALUE value)
{
    if (rb_obj_is_proc(value)) {
        return value;
    }
    VALUE proc = rb_check_funcall(value, rb_intern("to_proc"), 0, NULL);
    if (proc == Qundef || !rb_obj_is_proc(proc)) {
        rb_raise(rb_eTypeError, "as_json must be a Proc");
    }
    return proc;
}

/*
 * call-seq: as_json=(as_json)
 *
 * Sets the Proc used to convert unsupported objects in strict mode.
 */
static VALUE cState_as_json_set(VALUE self, VALUE as_json)
{
    rb_check_frozen(self);
    GET_STATE(self);
    VALUE proc = as_json_config(as_json);
    rb_check_frozen(self);
    RB_OBJ_WRITE(self, &state->as_json, proc);
    return Qnil;
}

/*
* call-seq: check_circular?
*
* Returns true, if circular data structures should be checked,
* otherwise returns false.
*/
static VALUE cState_check_circular_p(VALUE self)
{
    GET_STATE(self);
    return state->max_nesting ? Qtrue : Qfalse;
}

/*
 * call-seq: max_nesting
 *
 * This integer returns the maximum level of data structure nesting in
 * the generated JSON, max_nesting = 0 if no maximum is checked.
 */
static VALUE cState_max_nesting(VALUE self)
{
    GET_STATE(self);
    return SIZET2NUM(state->max_nesting);
}

static size_t max_nesting_config(VALUE num)
{
    return RTEST(num) ? json_num2size(num, "max_nesting") : 0;
}

static size_t depth_config(VALUE num)
{
    return RTEST(num) ? json_num2size(num, "depth") : 0;
}

/*
 * call-seq: max_nesting=(depth)
 *
 * This sets the maximum level of data structure nesting in the generated JSON
 * to the integer depth, max_nesting = 0 if no maximum should be checked.
 */
static VALUE cState_max_nesting_set(VALUE self, VALUE depth)
{
    rb_check_frozen(self);
    GET_STATE(self);
    size_t value = max_nesting_config(depth);
    rb_check_frozen(self);
    state->max_nesting = value;
    return Qnil;
}

/*
 * call-seq: script_safe
 *
 * If this boolean is true, script tags and HTML comments will be escaped in
 * the json output.
 */
static VALUE cState_script_safe(VALUE self)
{
    GET_STATE(self);
    return state->script_safe ? Qtrue : Qfalse;
}

/*
 * call-seq: script_safe=(enable)
 *
 * This sets whether or not script tags and HTML comments will be escaped in
 * the json output.
 */
static VALUE cState_script_safe_set(VALUE self, VALUE enable)
{
    rb_check_frozen(self);
    GET_STATE(self);
    state->script_safe = RTEST(enable);
    return Qnil;
}

/*
 * call-seq: strict
 *
 * If this boolean is false, types unsupported by the JSON format will
 * be serialized as strings.
 * If this boolean is true, types unsupported by the JSON format will
 * raise a JSON::GeneratorError.
 */
static VALUE cState_strict(VALUE self)
{
    GET_STATE(self);
    return state->strict ? Qtrue : Qfalse;
}

/*
 * call-seq: strict=(enable)
 *
 * This sets whether or not to serialize types unsupported by the
 * JSON format as strings.
 * If this boolean is false, types unsupported by the JSON format will
 * be serialized as strings.
 * If this boolean is true, types unsupported by the JSON format will
 * raise a JSON::GeneratorError.
 */
static VALUE cState_strict_set(VALUE self, VALUE enable)
{
    rb_check_frozen(self);
    GET_STATE(self);
    state->strict = RTEST(enable);
    return Qnil;
}

/*
 * call-seq: allow_nan?
 *
 * Returns true, if NaN, Infinity, and -Infinity should be generated, otherwise
 * returns false.
 */
static VALUE cState_allow_nan_p(VALUE self)
{
    GET_STATE(self);
    return state->allow_nan ? Qtrue : Qfalse;
}

/*
 * call-seq: allow_nan=(enable)
 *
 * This sets whether or not to serialize NaN, Infinity, and -Infinity
 */
static VALUE cState_allow_nan_set(VALUE self, VALUE enable)
{
    rb_check_frozen(self);
    GET_STATE(self);
    state->allow_nan = RTEST(enable);
    return Qnil;
}

/*
 * call-seq: ascii_only?
 *
 * Returns true, if only ASCII characters should be generated. Otherwise
 * returns false.
 */
static VALUE cState_ascii_only_p(VALUE self)
{
    GET_STATE(self);
    return state->ascii_only ? Qtrue : Qfalse;
}

/*
 * call-seq: ascii_only=(enable)
 *
 * This sets whether only ASCII characters should be generated.
 */
static VALUE cState_ascii_only_set(VALUE self, VALUE enable)
{
    rb_check_frozen(self);
    GET_STATE(self);
    state->ascii_only = RTEST(enable);
    return Qnil;
}

static VALUE cState_set_default_sort_keys_proc(VALUE self, VALUE proc)
{
    if (!rb_obj_is_proc(proc)) {
        rb_raise(rb_eTypeError, "sort_key_proc must be a Proc");
    }
    if (default_sort_keys_proc) {
        rb_raise(rb_eArgError, "sort_key_proc can only be set once");
    }
    return default_sort_keys_proc = proc;
}

static VALUE cState_set_rfc8785_number_formatter_proc(VALUE self, VALUE proc)
{
    if (!rb_obj_is_proc(proc)) {
        rb_raise(rb_eTypeError, "rfc8785_number_formatter_proc must be a Proc");
    }
    if (rfc8785_number_formatter_proc) {
        rb_raise(rb_eArgError, "rfc8785_number_formatter_proc can only be set once");
    }
    return rfc8785_number_formatter_proc = proc;
}

static VALUE cState_set_rfc8785_sort_keys_proc(VALUE self, VALUE proc)
{
    if (!rb_obj_is_proc(proc)) {
        rb_raise(rb_eTypeError, "rfc8785_sort_keys_proc must be a Proc");
    }
    if (rfc8785_sort_keys_proc) {
        rb_raise(rb_eArgError, "rfc8785_sort_keys_proc can only be set once");
    }
    return rfc8785_sort_keys_proc = proc;
}

static VALUE normalize_sort_keys(VALUE value)
{
    if (rb_obj_is_proc(value)) {
        return value;
    } else if (value == Qtrue) {
        return default_sort_keys_proc;
    } else if (RTEST(value)) {
        rb_raise(rb_eTypeError, "The `sort_keys` argument must be a boolean or a Proc");
    } else {
        return Qfalse;
    }
}

/*
 * call-seq: sort_keys
 *
 * Returns +false+ if keys are not sorted, the proc passed to #sort_keys=, or,
 * after <tt>state.sort_keys = true</tt>, the default proc, which orders the
 * pairs with Hash#sort.
 * When #rfc8785? is true, keys are sorted as RFC 8785 requires, whatever
 * this value is.
 */
static VALUE cState_sort_keys(VALUE self)
{
    GET_STATE(self);
    return state->sort_keys;
}

/*
 * call-seq: sort_keys=(value)
 *
 * value is a boolean or a proc. If the value is the boolean true, the pairs
 * of each object are ordered with Hash#sort.
 *
 * If the value is a proc, it receives the entire Hash and must return a Hash
 * with its pairs in the desired order, allowing for arbitrary sorting.
 */
static VALUE cState_sort_keys_set(VALUE self, VALUE value)
{
    rb_check_frozen(self);
    GET_STATE(self);
    RB_OBJ_WRITE(self, &state->sort_keys, normalize_sort_keys(value));
    return state->sort_keys;
}


/*
 * call-seq: rfc8785?
 *
 * Get whether RFC8785 (canonicalization) is enabled.
 */
static VALUE cState_rfc8785_p(VALUE self)
{
    GET_STATE(self);
    return state->rfc8785 ? Qtrue : Qfalse;
}

/*
 * call-seq: rfc8785=
 *
 * Sets whether RFC8785 (canonicalization) is enabled.
 */

static VALUE cState_rfc8785_set(VALUE self, VALUE value)
{
    rb_check_frozen(self);
    GET_STATE(self);
    state->rfc8785 = RTEST(value);
    return state->rfc8785 ? Qtrue : Qfalse;
}

static VALUE cState_allow_duplicate_key_p(VALUE self)
{
    GET_STATE(self);
    return state->allow_duplicate_key ? Qtrue : Qfalse;
}

/*
 * call-seq: depth
 *
 * This integer returns the current depth of data structure nesting.
 */
static VALUE cState_depth(VALUE self)
{
    GET_STATE(self);
    return SIZET2NUM(state->depth);
}

/*
 * call-seq: depth=(depth)
 *
 * Sets the current depth of data structure nesting to the integer +depth+.
 */
static VALUE cState_depth_set(VALUE self, VALUE depth)
{
    rb_check_frozen(self);
    GET_STATE(self);
    size_t value = depth_config(depth);
    rb_check_frozen(self);
    state->depth = value;
    return Qnil;
}

/*
 * call-seq: buffer_initial_length
 *
 * This integer returns the current initial length of the buffer.
 */
static VALUE cState_buffer_initial_length(VALUE self)
{
    GET_STATE(self);
    return SIZET2NUM(state->buffer_initial_length);
}

static void buffer_initial_length_set(JSON_Generator_State *state, VALUE buffer_initial_length)
{
    Check_Type(buffer_initial_length, T_FIXNUM);
    ssize_t initial_length = NUM2SSIZET(buffer_initial_length);
    if (initial_length > 0) {
        state->buffer_initial_length = (size_t)initial_length;
    }
}

/*
 * call-seq: buffer_initial_length=(length)
 *
 * This sets the initial length of the buffer to +length+, if +length+ > 0,
 * otherwise its value isn't changed.
 */
static VALUE cState_buffer_initial_length_set(VALUE self, VALUE buffer_initial_length)
{
    rb_check_frozen(self);
    GET_STATE(self);
    buffer_initial_length_set(state, buffer_initial_length);
    return Qnil;
}

struct configure_state_data {
    JSON_Generator_State *state;
    VALUE vstate;  // Ruby object that owns the state, or Qfalse if stack-allocated
    VALUE unknown_keywords;
};

static inline void state_write_value(struct configure_state_data *data, VALUE *field, VALUE value)
{
    if (RTEST(data->vstate)) {
        RB_OBJ_WRITE(data->vstate, field, value);
    } else {
        *field = value;
    }
}

// Option conversions can call user code (`to_proc`, `to_int`) which may
// freeze the receiver, so recheck right before writing.
static inline void configure_check_frozen(struct configure_state_data *data)
{
    if (RTEST(data->vstate)) rb_check_frozen(data->vstate);
}

static int configure_state_i(VALUE key, VALUE val, VALUE _arg)
{
    struct configure_state_data *data = (struct configure_state_data *)_arg;
    JSON_Generator_State *state = data->state;

         if (key == sym_indent)                { state_write_value(data, &state->indent, string_config(val)); }
    else if (key == sym_space)                 { state_write_value(data, &state->space, string_config(val)); }
    else if (key == sym_space_before)          { state_write_value(data, &state->space_before, string_config(val)); }
    else if (key == sym_object_nl)             { state_write_value(data, &state->object_nl, string_config(val)); }
    else if (key == sym_array_nl)              { state_write_value(data, &state->array_nl, string_config(val)); }
    else if (key == sym_max_nesting)           {
        size_t max_nesting = max_nesting_config(val);
        configure_check_frozen(data);
        state->max_nesting = max_nesting;
    }
    else if (key == sym_allow_nan)             { state->allow_nan = RTEST(val); }
    else if (key == sym_ascii_only)            { state->ascii_only = RTEST(val); }
    else if (key == sym_depth)                 {
        size_t depth = depth_config(val);
        configure_check_frozen(data);
        state->depth = depth;
    }
    else if (key == sym_buffer_initial_length) { buffer_initial_length_set(state, val); }
    else if (key == sym_script_safe)           { state->script_safe = RTEST(val); }
    else if (key == sym_strict)                { state->strict = RTEST(val); }
    else if (key == sym_allow_duplicate_key)   { state->allow_duplicate_key = RTEST(val); }
    else if (key == sym_rfc8785)               { state->rfc8785 = RTEST(val); }
    else if (key == sym_as_json)               {
        VALUE proc = RTEST(val) ? as_json_config(val) : Qfalse;
        configure_check_frozen(data);
        state_write_value(data, &state->as_json, proc);
    }
    else if (key == sym_sort_keys)             {
        state_write_value(data, &state->sort_keys, normalize_sort_keys(val));
    }
    else {
        if (!data->unknown_keywords) {
            data->unknown_keywords = rb_obj_hide(rb_ary_new());
        }
        rb_ary_push(data->unknown_keywords, key);
    }
    return ST_CONTINUE;
}

static void configure_state(JSON_Generator_State *state, VALUE vstate, VALUE config)
{
    if (!RTEST(config)) return;

    Check_Type(config, T_HASH);

    if (!RHASH_SIZE(config)) return;

    struct configure_state_data data = {
        .state = state,
        .vstate = vstate,
        .unknown_keywords = Qfalse,
    };

    // We assume in most cases few keys are set so it's faster to go over
    // the provided keys than to check all possible keys.
    rb_hash_foreach(config, configure_state_i, (VALUE)&data);

    raise_argument_error_on_unknown_keywords(data.unknown_keywords);
    validate_rfc8785(state);
}

static VALUE cState_configure(VALUE self, VALUE opts)
{
    rb_check_frozen(self);
    GET_STATE(self);
    configure_state(state, self, opts);
    return self;
}

static VALUE cState_m_do_generate(VALUE klass, VALUE obj, VALUE opts, VALUE io, generator_func func)
{
    JSON_Generator_State state = {0};
    state_init(&state);
    configure_state(&state, Qfalse, opts);

    char stack_buffer[FBUFFER_STACK_SIZE];
    FBuffer buffer = { 0 };
    fbuffer_init(&buffer, state.buffer_initial_length, io, stack_buffer, FBUFFER_STACK_SIZE);

    struct generate_json_data data = {
        .buffer = &buffer,
        .vstate = Qfalse,
        .state = &state,
        .depth = state.depth,
        .obj = obj,
        .func = func,
    };
    return rb_ensure(generate_json_try, (VALUE)&data, generate_json_ensure, (VALUE)&data);
}

static VALUE cState_m_generate(VALUE klass, VALUE obj, VALUE opts, VALUE io)
{
    return cState_m_do_generate(klass, obj, opts, io, generate_json);
}

static VALUE cState_m_generate_no_fallback(VALUE klass, VALUE obj, VALUE opts, VALUE io)
{
    return cState_m_do_generate(klass, obj, opts, io, generate_json_no_fallback);
}

void Init_generator(void)
{
#ifdef HAVE_RB_EXT_RACTOR_SAFE
    rb_ext_ractor_safe(true);
#endif

#undef rb_intern
    rb_require("json/common");

    mJSON = rb_define_module("JSON");

    rb_global_variable(&cFragment);
    cFragment = rb_const_get(mJSON, rb_intern("Fragment"));

    VALUE mExt = rb_define_module_under(mJSON, "Ext");
    VALUE mGenerator = rb_define_module_under(mExt, "Generator");

    rb_global_variable(&default_sort_keys_proc);
    rb_global_variable(&rfc8785_number_formatter_proc);
    rb_global_variable(&rfc8785_sort_keys_proc);

    rb_global_variable(&eGeneratorError);
    eGeneratorError = rb_path2class("JSON::GeneratorError");

    rb_global_variable(&eNestingError);
    eNestingError = rb_path2class("JSON::NestingError");

    cState = rb_define_class_under(mGenerator, "State", rb_cObject);
    rb_define_alloc_func(cState, cState_s_allocate);
    rb_define_singleton_method(cState, "from_state", cState_from_state_s, 1);
    rb_define_singleton_method(cState, "default_sort_keys_proc=", cState_set_default_sort_keys_proc, 1);
    rb_define_singleton_method(cState, "rfc8785_number_formatter_proc=", cState_set_rfc8785_number_formatter_proc, 1);
    rb_define_singleton_method(cState, "rfc8785_sort_keys_proc=", cState_set_rfc8785_sort_keys_proc, 1);

    rb_define_method(cState, "initialize", cState_initialize, -1);
    rb_define_alias(cState, "initialize", "initialize"); // avoid method redefinition warnings
    rb_define_private_method(cState, "_configure", cState_configure, 1);

    rb_define_method(cState, "initialize_copy", cState_init_copy, 1);
    rb_define_method(cState, "indent", cState_indent, 0);
    rb_define_method(cState, "indent=", cState_indent_set, 1);
    rb_define_method(cState, "space", cState_space, 0);
    rb_define_method(cState, "space=", cState_space_set, 1);
    rb_define_method(cState, "space_before", cState_space_before, 0);
    rb_define_method(cState, "space_before=", cState_space_before_set, 1);
    rb_define_method(cState, "object_nl", cState_object_nl, 0);
    rb_define_method(cState, "object_nl=", cState_object_nl_set, 1);
    rb_define_method(cState, "array_nl", cState_array_nl, 0);
    rb_define_method(cState, "array_nl=", cState_array_nl_set, 1);
    rb_define_method(cState, "as_json", cState_as_json, 0);
    rb_define_method(cState, "as_json=", cState_as_json_set, 1);
    rb_define_method(cState, "max_nesting", cState_max_nesting, 0);
    rb_define_method(cState, "max_nesting=", cState_max_nesting_set, 1);
    rb_define_method(cState, "script_safe", cState_script_safe, 0);
    rb_define_method(cState, "script_safe?", cState_script_safe, 0);
    rb_define_method(cState, "script_safe=", cState_script_safe_set, 1);
    rb_define_method(cState, "strict", cState_strict, 0);
    rb_define_method(cState, "strict?", cState_strict, 0);
    rb_define_method(cState, "strict=", cState_strict_set, 1);
    rb_define_method(cState, "check_circular?", cState_check_circular_p, 0);
    rb_define_method(cState, "allow_nan?", cState_allow_nan_p, 0);
    rb_define_method(cState, "allow_nan=", cState_allow_nan_set, 1);
    rb_define_method(cState, "ascii_only?", cState_ascii_only_p, 0);
    rb_define_method(cState, "ascii_only=", cState_ascii_only_set, 1);
    rb_define_method(cState, "depth", cState_depth, 0);
    rb_define_method(cState, "depth=", cState_depth_set, 1);
    rb_define_method(cState, "buffer_initial_length", cState_buffer_initial_length, 0);
    rb_define_method(cState, "buffer_initial_length=", cState_buffer_initial_length_set, 1);
    rb_define_method(cState, "generate", cState_generate, -1);
    rb_define_method(cState, "_generate_no_fallback", cState_generate_no_fallback, -1);
    rb_define_method(cState, "sort_keys", cState_sort_keys, 0);
    rb_define_method(cState, "sort_keys=", cState_sort_keys_set, 1);
    rb_define_method(cState, "rfc8785?", cState_rfc8785_p, 0);
    rb_define_method(cState, "rfc8785=", cState_rfc8785_set, 1);

    rb_define_private_method(cState, "allow_duplicate_key?", cState_allow_duplicate_key_p, 0);

    rb_define_singleton_method(cState, "generate", cState_m_generate, 3);
    rb_define_singleton_method(cState, "_generate_no_fallback", cState_m_generate_no_fallback, 3);

    rb_global_variable(&Encoding_UTF_8);
    Encoding_UTF_8 = rb_const_get(rb_path2class("Encoding"), rb_intern("UTF_8"));

    i_to_s = rb_intern("to_s");
    i_to_json = rb_intern("to_json");
    i_new = rb_intern("new");
    i_encode = rb_intern("encode");

    sym_indent = ID2SYM(rb_intern("indent"));
    sym_space = ID2SYM(rb_intern("space"));
    sym_space_before = ID2SYM(rb_intern("space_before"));
    sym_object_nl = ID2SYM(rb_intern("object_nl"));
    sym_array_nl = ID2SYM(rb_intern("array_nl"));
    sym_max_nesting = ID2SYM(rb_intern("max_nesting"));
    sym_allow_nan = ID2SYM(rb_intern("allow_nan"));
    sym_ascii_only = ID2SYM(rb_intern("ascii_only"));
    sym_depth = ID2SYM(rb_intern("depth"));
    sym_buffer_initial_length = ID2SYM(rb_intern("buffer_initial_length"));
    sym_script_safe = ID2SYM(rb_intern("script_safe"));
    sym_strict = ID2SYM(rb_intern("strict"));
    sym_as_json = ID2SYM(rb_intern("as_json"));
    sym_allow_duplicate_key = ID2SYM(rb_intern("allow_duplicate_key"));
    sym_sort_keys = ID2SYM(rb_intern("sort_keys"));
    sym_rfc8785 = ID2SYM(rb_intern("rfc8785"));

    usascii_encindex = rb_usascii_encindex();
    utf8_encindex = rb_utf8_encindex();

    rb_require("json/ext/generator/state");

    init_simd_impl();
}
