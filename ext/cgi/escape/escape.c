#include "ruby.h"
#include "ruby/encoding.h"
#include "ruby/util.h"

#ifndef HAVE_RB_LEN_T
typedef long rb_len_t;
# define RB_LEN_MAX LONG_MAX
#endif

#define lower_hexdigits (ruby_hexdigits+0)
#define upper_hexdigits (ruby_hexdigits+16)
#define char_to_number(c) ruby_digit36_to_number_table[(unsigned char)(c)]

static VALUE rb_cCGI, rb_mEscape, rb_mEscapeExt;
static ID id_accept_charset;

#define HTML_ESCAPE_MAX_LEN 6

static const bool html_escape_table[UCHAR_MAX+1] = {
    ['\''] = true,
    ['&'] = true,
    ['"'] = true,
    ['<'] = true,
    ['>'] = true,
};

static inline void
preserve_original_state(VALUE orig, VALUE dest)
{
    rb_enc_associate(dest, rb_enc_get(orig));
}

static inline rb_len_t
escaped_length(VALUE str)
{
    const rb_len_t len = RSTRING_LEN(str);
    if (len >= RB_LEN_MAX / HTML_ESCAPE_MAX_LEN) {
        ruby_malloc_size_overflow(len, HTML_ESCAPE_MAX_LEN);
    }
    return len * HTML_ESCAPE_MAX_LEN;
}

#ifdef __clang__
# if __has_builtin(__builtin_ctzll)
#   define HAVE_BUILTIN_CTZLL 1
# else
#   define HAVE_BUILTIN_CTZLL 0
# endif
#elif defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
# define HAVE_BUILTIN_CTZLL 1
#else
# define HAVE_BUILTIN_CTZLL 0
#endif

#ifdef CGI_ENABLE_SIMD
#if defined(__amd64__) || defined(__amd64) || defined(__x86_64__) || defined(__x86_64) || defined(_M_X64) || defined(_M_AMD64)
#ifdef HAVE_X86INTRIN_H
#include <x86intrin.h>
#define HAVE_SIMD 1
#define HAVE_SIMD_SSE2 1
#endif
#endif

#if (defined(__aarch64__) || defined(_M_ARM64)) && !defined(WORDS_BIGENDIAN)
#define HAVE_SIMD 1
#define HAVE_SIMD_NEON 1
#include <arm_neon.h>
#endif
#endif

typedef struct {
    const unsigned char *cstr;
    const unsigned char *end;
#if defined(HAVE_SIMD_NEON)
    uint64_t matches_bitmap;
#elif defined(HAVE_SIMD_SSE2)
    int matches_bitmap;
#endif
} html_search_state;

static inline bool
html_find_next_basic(html_search_state *search)
{
    while (search->cstr < search->end) {
        if (html_escape_table[*search->cstr]) {
            return true;
        }
        search->cstr++;
    }
    return false;
}

#ifdef HAVE_SIMD_SSE2
static inline int
html_trailing_zeros32(int input)
{
    RUBY_ASSERT(input > 0);
#if HAVE_BUILTIN_CTZLL
    return __builtin_ctz(input);
#else
    int trailing_zeros = 0;
    int temp = input;
    while ((temp & 1) == 0 && temp > 0) {
        trailing_zeros++;
        temp >>= 1;
    }
    return trailing_zeros;
#endif
}

static inline bool
html_find_next_match_sse2(html_search_state *search)
{
    uint32_t trailing_zeros = (uint32_t)html_trailing_zeros32(search->matches_bitmap);
    search->matches_bitmap >>= trailing_zeros;
    search->cstr += trailing_zeros;
    RUBY_ASSERT(search->cstr <= search->end);
    return true;
}

static inline bool
html_find_next_sse2(html_search_state *search)
{
    if (search->matches_bitmap) {
        return html_find_next_match_sse2(search);
    }

    const __m128i single_quote = _mm_set1_epi8('\'');
    const __m128i double_quote = _mm_set1_epi8('"');
    const __m128i ampersand = _mm_set1_epi8('&');
    const __m128i lt = _mm_set1_epi8('<');
    const __m128i gt = _mm_set1_epi8('>');

    while ((size_t)(search->end - search->cstr) >= sizeof(__m128i)) {
        const __m128i bytes = _mm_loadu_si128((__m128i const *)search->cstr);
        const __m128i match1 = _mm_cmpeq_epi8(bytes, single_quote);
        const __m128i match2 = _mm_cmpeq_epi8(bytes, double_quote);
        const __m128i match3 = _mm_cmpeq_epi8(bytes, ampersand);
        const __m128i match4 = _mm_cmpeq_epi8(bytes, lt);
        const __m128i match5 = _mm_cmpeq_epi8(bytes, gt);

        const __m128i mask1 = _mm_or_si128(match1, match2);
        const __m128i mask2 = _mm_or_si128(match3, match4);
        const __m128i mask3 = _mm_or_si128(mask1, match5);
        const __m128i matches = _mm_or_si128(mask2, mask3);

        const int bitmap = _mm_movemask_epi8(matches);
        if (bitmap) {
            search->matches_bitmap = bitmap;
            return html_find_next_match_sse2(search);
        }
        search->cstr += sizeof(__m128i);
    }

    return html_find_next_basic(search);
}
#define html_find_next html_find_next_sse2
#endif

#ifdef HAVE_SIMD_NEON
static inline uint32_t
html_trailing_zeros64(uint64_t input)
{
    RUBY_ASSERT(input > 0);
#if HAVE_BUILTIN_CTZLL
    return (uint32_t)__builtin_ctzll(input);
#else
    uint32_t trailing_zeros = 0;
    uint64_t temp = input;
    while ((temp & 1) == 0 && temp > 0) {
        trailing_zeros++;
        temp >>= 1;
    }
    return trailing_zeros;
#endif
}

static inline bool
html_find_next_match_neon(html_search_state *search)
{
    uint32_t trailing_zeros = html_trailing_zeros64(search->matches_bitmap);
    RUBY_ASSERT(trailing_zeros < 64);
    search->matches_bitmap >>= trailing_zeros;
    search->cstr += trailing_zeros;
    RUBY_ASSERT(search->cstr <= search->end);
    return true;
}

/*
 * 16-byte lookup table indexed by the low nibble of each input byte.
 * Index 0 is intentionally set to '\'' (low nibble 7) so NUL bytes (0x00)
 * do not falsely match.
 */
static const uint8x16_t html_escape_char_by_low_nibble = {
    '\'', 0,    '"',  0,
    0,    0,    '&',  '\'',
    0,    0,    0,    0,
    '<',  0,    '>',  0,
};

static inline uint8x16_t
html_neon_escape_matches(const uint8x16_t bytes)
{
    const uint8x16_t low_nibbles = vandq_u8(bytes, vdupq_n_u8(0x0F));
    const uint8x16_t looked_up = vqtbl1q_u8(html_escape_char_by_low_nibble, low_nibbles);
    return vceqq_u8(looked_up, bytes);
}

static inline uint64_t
html_neon_matches_to_bitmap16(const uint8x16_t matches)
{
    static const uint8x16_t bit_mask = {
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
    };

    uint8x16_t folded = vandq_u8(matches, bit_mask);
    folded = vpaddq_u8(folded, folded);
    folded = vpaddq_u8(folded, folded);
    folded = vpaddq_u8(folded, folded);

    return vgetq_lane_u16(vreinterpretq_u16_u8(folded), 0);
}

static inline uint64_t
html_neon_matches_to_bitmap64(const uint8x16_t m0, const uint8x16_t m1,
                              const uint8x16_t m2, const uint8x16_t m3)
{
    static const uint8x16_t bit_mask = {
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
    };

    const uint8x16_t t0 = vandq_u8(m0, bit_mask);
    const uint8x16_t t1 = vandq_u8(m1, bit_mask);
    const uint8x16_t t2 = vandq_u8(m2, bit_mask);
    const uint8x16_t t3 = vandq_u8(m3, bit_mask);

    uint8x16_t folded = vpaddq_u8(vpaddq_u8(t0, t1), vpaddq_u8(t2, t3));
    folded = vpaddq_u8(folded, folded);

    return vgetq_lane_u64(vreinterpretq_u64_u8(folded), 0);
}

static inline bool
html_find_next_neon(html_search_state *search)
{
    if (search->matches_bitmap) {
        return html_find_next_match_neon(search);
    }

    while ((size_t)(search->end - search->cstr) >= sizeof(uint8x16x4_t)) {
        const uint8x16_t bytes0 = vld1q_u8(search->cstr +  0);
        const uint8x16_t bytes1 = vld1q_u8(search->cstr + 16);
        const uint8x16_t bytes2 = vld1q_u8(search->cstr + 32);
        const uint8x16_t bytes3 = vld1q_u8(search->cstr + 48);

        const uint8x16_t m0 = html_neon_escape_matches(bytes0);
        const uint8x16_t m1 = html_neon_escape_matches(bytes1);
        const uint8x16_t m2 = html_neon_escape_matches(bytes2);
        const uint8x16_t m3 = html_neon_escape_matches(bytes3);

        const uint64_t bitmap = html_neon_matches_to_bitmap64(m0, m1, m2, m3);
        if (bitmap) {
            search->matches_bitmap = bitmap;
            return html_find_next_match_neon(search);
        }

        search->cstr += 64;
    }

    while ((size_t)(search->end - search->cstr) >= sizeof(uint8x16_t)) {
        const uint8x16_t bytes = vld1q_u8(search->cstr);
        const uint8x16_t matches = html_neon_escape_matches(bytes);
        const uint64_t bitmap = html_neon_matches_to_bitmap16(matches);
        if (bitmap) {
            search->matches_bitmap = bitmap;
            return html_find_next_match_neon(search);
        }
        search->cstr += sizeof(uint8x16_t);
    }

    return html_find_next_basic(search);
}
#define html_find_next html_find_next_neon
#endif

static inline void
html_consume_match(html_search_state *search)
{
#ifdef HAVE_SIMD
    search->matches_bitmap >>= 1;
#endif
    search->cstr++;
}

#ifndef html_find_next
#define html_find_next html_find_next_basic
#endif

static inline char *
html_append_segment(char *dest, const unsigned char *segment_start, const html_search_state *search)
{
    size_t segment_len = (size_t)(search->cstr - segment_start);
    if (segment_len) {
        memcpy(dest, segment_start, segment_len);
        dest += segment_len;
    }
    return dest;
}

static VALUE
optimized_escape_html(VALUE str)
{
    html_search_state search = {
        .cstr = (const unsigned char *)RSTRING_PTR(str),
    };
    search.end = search.cstr + RSTRING_LEN(str);

    const unsigned char *segment_start = search.cstr;
    if (!html_find_next(&search)) {
        return rb_str_dup(str);
    }

    size_t first_offset = (size_t)(search.cstr - segment_start);
    VALUE vbuf;
    char *buf = ALLOCV_N(char, vbuf, escaped_length(str));
    char *dest = buf;

    segment_start = (const unsigned char *)RSTRING_PTR(str);
    search.cstr = segment_start + first_offset;
    search.end = segment_start + RSTRING_LEN(str);

    do {
        const unsigned char c = *search.cstr;
        dest = html_append_segment(dest, segment_start, &search);

        switch (c) {
          case '\'': memcpy(dest, "&#39;",  5); dest += 5; break;
          case '&':  memcpy(dest, "&amp;",  5); dest += 5; break;
          case '"':  memcpy(dest, "&quot;", 6); dest += 6; break;
          case '<':  memcpy(dest, "&lt;",   4); dest += 4; break;
          case '>':  memcpy(dest, "&gt;",   4); dest += 4; break;
          default:
            UNREACHABLE_RETURN(Qundef);
        }
        html_consume_match(&search);
        segment_start = search.cstr;
    } while (html_find_next(&search));

    dest = html_append_segment(dest, segment_start, &search);

    VALUE escaped = rb_enc_str_new(buf, dest - buf, rb_enc_get(str));
    ALLOCV_END(vbuf);
    return escaped;
}

static VALUE
optimized_unescape_html(VALUE str)
{
    enum {UNICODE_MAX = 0x10ffff};
    rb_encoding *enc = rb_enc_get(str);
    unsigned long charlimit = (strcasecmp(rb_enc_name(enc), "UTF-8") == 0 ? UNICODE_MAX :
                               strcasecmp(rb_enc_name(enc), "ISO-8859-1") == 0 ? 256 :
                               128);
    rb_len_t i, j, len, beg = 0;
    size_t clen, plen;
    int overflow;
    const char *cstr;
    char buf[6];
    VALUE dest = 0;

    len  = RSTRING_LEN(str);
    cstr = RSTRING_PTR(str);

    for (i = 0; i < len; i++) {
        unsigned long cc;
        char c = cstr[i];
        if (c != '&') continue;
        plen = i - beg;
        if (++i >= len) break;
        c = (unsigned char)cstr[i];
        j = i;
#define MATCH(s) (len - i >= (int)rb_strlen_lit(s) && \
                  memcmp(&cstr[i], s, rb_strlen_lit(s)) == 0 && \
                  (i += rb_strlen_lit(s) - 1, 1))
        switch (c) {
          case 'a':
            ++i;
            if (MATCH("pos;")) {
                c = '\'';
            }
            else if (MATCH("mp;")) {
                c = '&';
            }
            else {
                i = j;
                continue;
            }
            break;
          case 'q':
            ++i;
            if (MATCH("uot;")) {
                c = '"';
            }
            else {
                i = j;
                continue;
            }
            break;
          case 'g':
            ++i;
            if (MATCH("t;")) {
                c = '>';
            }
            else {
                i = j;
                continue;
            }
            break;
          case 'l':
            ++i;
            if (MATCH("t;")) {
                c = '<';
            }
            else {
                i = j;
                continue;
            }
            break;
          case '#':
            if (len - ++i >= 2 && ISDIGIT(cstr[i])) {
                cc = ruby_scan_digits(&cstr[i], len-i, 10, &clen, &overflow);
            }
            else if ((cstr[i] == 'x' || cstr[i] == 'X') && len - ++i >= 2 && ISXDIGIT(cstr[i])) {
                cc = ruby_scan_digits(&cstr[i], len-i, 16, &clen, &overflow);
            }
            else {
                i = j;
                continue;
            }
            i += clen;
            if (overflow || cc >= charlimit || cstr[i] != ';') {
                i = j;
                continue;
            }
            if (!dest) {
                dest = rb_str_buf_new(len);
            }
            rb_str_cat(dest, cstr + beg, plen);
            if (charlimit > 256) {
                rb_str_cat(dest, buf, rb_enc_mbcput((OnigCodePoint)cc, buf, enc));
            }
            else {
                c = (unsigned char)cc;
                rb_str_cat(dest, &c, 1);
            }
            beg = i + 1;
            continue;
          default:
            --i;
            continue;
        }
        if (!dest) {
            dest = rb_str_buf_new(len);
        }
        rb_str_cat(dest, cstr + beg, plen);
        rb_str_cat(dest, &c, 1);
        beg = i + 1;
    }

    if (dest) {
        rb_str_cat(dest, cstr + beg, len - beg);
        preserve_original_state(str, dest);
        return dest;
    }
    else {
        return rb_str_dup(str);
    }
}

static unsigned char
url_unreserved_char(unsigned char c)
{
    switch (c) {
      case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
      case 'a': case 'b': case 'c': case 'd': case 'e': case 'f': case 'g': case 'h': case 'i': case 'j':
      case 'k': case 'l': case 'm': case 'n': case 'o': case 'p': case 'q': case 'r': case 's': case 't':
      case 'u': case 'v': case 'w': case 'x': case 'y': case 'z':
      case 'A': case 'B': case 'C': case 'D': case 'E': case 'F': case 'G': case 'H': case 'I': case 'J':
      case 'K': case 'L': case 'M': case 'N': case 'O': case 'P': case 'Q': case 'R': case 'S': case 'T':
      case 'U': case 'V': case 'W': case 'X': case 'Y': case 'Z':
      case '-': case '.': case '_': case '~':
        return 1;
      default:
        break;
    }
    return 0;
}

static VALUE
optimized_escape(VALUE str, int plus_escape)
{
    rb_len_t i, len, beg = 0;
    VALUE dest = 0;
    const char *cstr;
    char buf[4] = {'%'};

    len  = RSTRING_LEN(str);
    cstr = RSTRING_PTR(str);

    for (i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)cstr[i];
        if (!url_unreserved_char(c)) {
            if (!dest) {
                dest = rb_str_buf_new(len);
            }

            rb_str_cat(dest, cstr + beg, i - beg);
            beg = i + 1;

            if (plus_escape && c == ' ') {
                rb_str_cat_cstr(dest, "+");
            }
            else {
                buf[1] = upper_hexdigits[(c >> 4) & 0xf];
                buf[2] = upper_hexdigits[c & 0xf];
                rb_str_cat(dest, buf, 3);
            }
        }
    }

    if (dest) {
        rb_str_cat(dest, cstr + beg, len - beg);
        preserve_original_state(str, dest);
        return dest;
    }
    else {
        return rb_str_dup(str);
    }
}

static VALUE
optimized_unescape(VALUE str, VALUE encoding, int unescape_plus)
{
    rb_len_t i, len, beg = 0;
    VALUE dest = 0;
    const char *cstr;
    rb_encoding *enc = rb_to_encoding(encoding);
    int cr, origenc, encidx = rb_enc_to_index(enc);

    len  = RSTRING_LEN(str);
    cstr = RSTRING_PTR(str);

    for (i = 0; i < len; ++i) {
        char buf[1];
        const char c = cstr[i];
        int clen = 0;
        if (c == '%') {
            if (i + 3 > len) break;
            if (!ISXDIGIT(cstr[i+1])) continue;
            if (!ISXDIGIT(cstr[i+2])) continue;
            buf[0] = ((char_to_number(cstr[i+1]) << 4)
                      | char_to_number(cstr[i+2]));
            clen = 2;
        }
        else if (unescape_plus && c == '+') {
            buf[0] = ' ';
        }
        else {
            continue;
        }

        if (!dest) {
            dest = rb_str_buf_new(len);
        }

        rb_str_cat(dest, cstr + beg, i - beg);
        i += clen;
        beg = i + 1;

        rb_str_cat(dest, buf, 1);
    }

    if (dest) {
        rb_str_cat(dest, cstr + beg, len - beg);
        preserve_original_state(str, dest);
        cr = ENC_CODERANGE_UNKNOWN;
    }
    else {
        dest = rb_str_dup(str);
        cr = ENC_CODERANGE(str);
    }
    origenc = rb_enc_get_index(str);
    if (origenc != encidx) {
        rb_enc_associate_index(dest, encidx);
        if (!ENC_CODERANGE_CLEAN_P(rb_enc_str_coderange(dest))) {
            rb_enc_associate_index(dest, origenc);
            if (cr != ENC_CODERANGE_UNKNOWN)
                ENC_CODERANGE_SET(dest, cr);
        }
    }
    return dest;
}

/*
 *  call-seq:
 *     CGI.escapeHTML(string) -> string
 *
 *  Returns HTML-escaped string.
 *
 */
static VALUE
cgiesc_escape_html(VALUE self, VALUE str)
{
    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        return optimized_escape_html(str);
    }
    else {
        return rb_call_super(1, &str);
    }
}

/*
 *  call-seq:
 *     CGI.unescapeHTML(string) -> string
 *
 *  Returns HTML-unescaped string.
 *
 */
static VALUE
cgiesc_unescape_html(VALUE self, VALUE str)
{
    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        return optimized_unescape_html(str);
    }
    else {
        return rb_call_super(1, &str);
    }
}

/*
 *  call-seq:
 *     CGI.escape(string) -> string
 *
 *  Returns URL-escaped string (+application/x-www-form-urlencoded+).
 *
 */
static VALUE
cgiesc_escape(VALUE self, VALUE str)
{
    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        return optimized_escape(str, 1);
    }
    else {
        return rb_call_super(1, &str);
    }
}

static VALUE
accept_charset(int argc, VALUE *argv, VALUE self)
{
    if (argc > 0)
        return argv[0];
    return rb_cvar_get(CLASS_OF(self), id_accept_charset);
}

/*
 *  call-seq:
 *     CGI.unescape(string, encoding=@@accept_charset) -> string
 *
 *  Returns URL-unescaped string (+application/x-www-form-urlencoded+).
 *
 */
static VALUE
cgiesc_unescape(int argc, VALUE *argv, VALUE self)
{
    VALUE str = (rb_check_arity(argc, 1, 2), argv[0]);

    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        VALUE enc = accept_charset(argc-1, argv+1, self);
        return optimized_unescape(str, enc, 1);
    }
    else {
        return rb_call_super(argc, argv);
    }
}

/*
 *  call-seq:
 *     CGI.escapeURIComponent(string) -> string
 *
 *  Returns URL-escaped string following RFC 3986.
 *
 */
static VALUE
cgiesc_escape_uri_component(VALUE self, VALUE str)
{
    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        return optimized_escape(str, 0);
    }
    else {
        return rb_call_super(1, &str);
    }
}

/*
 *  call-seq:
 *     CGI.unescapeURIComponent(string, encoding=@@accept_charset) -> string
 *
 *  Returns URL-unescaped string following RFC 3986.
 *
 */
static VALUE
cgiesc_unescape_uri_component(int argc, VALUE *argv, VALUE self)
{
    VALUE str = (rb_check_arity(argc, 1, 2), argv[0]);

    StringValue(str);

    if (rb_enc_str_asciicompat_p(str)) {
        VALUE enc = accept_charset(argc-1, argv+1, self);
        return optimized_unescape(str, enc, 0);
    }
    else {
        return rb_call_super(argc, argv);
    }
}

void
Init_escape(void)
{
#ifdef HAVE_RB_EXT_RACTOR_SAFE
    rb_ext_ractor_safe(true);
#endif

    id_accept_charset = rb_intern_const("@@accept_charset");
    InitVM(escape);
}

void
InitVM_escape(void)
{
    rb_cCGI       = rb_define_class("CGI", rb_cObject);
    rb_mEscapeExt = rb_define_module_under(rb_cCGI, "EscapeExt");
    rb_mEscape    = rb_define_module_under(rb_cCGI, "Escape");
    rb_define_method(rb_mEscapeExt, "escapeHTML", cgiesc_escape_html, 1);
    rb_define_method(rb_mEscapeExt, "unescapeHTML", cgiesc_unescape_html, 1);
    rb_define_method(rb_mEscapeExt, "escapeURIComponent", cgiesc_escape_uri_component, 1);
    rb_define_alias(rb_mEscapeExt, "escape_uri_component", "escapeURIComponent");
    rb_define_method(rb_mEscapeExt, "unescapeURIComponent", cgiesc_unescape_uri_component, -1);
    rb_define_alias(rb_mEscapeExt, "unescape_uri_component", "unescapeURIComponent");
    rb_define_method(rb_mEscapeExt, "escape", cgiesc_escape, 1);
    rb_define_method(rb_mEscapeExt, "unescape", cgiesc_unescape, -1);
    rb_prepend_module(rb_mEscape, rb_mEscapeExt);
    rb_extend_object(rb_cCGI, rb_mEscapeExt);
}
