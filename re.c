/**********************************************************************

  re.c -

  $Author$
  created at: Mon Aug  9 18:24:49 JST 1993

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

#include "ruby/internal/config.h"

#include <ctype.h>

#include "encindex.h"
#include "eval_intern.h"
#include "hrtime.h"
#include "internal.h"
#include "internal/bignum.h"
#include "internal/encoding.h"
#include "internal/error.h"
#include "internal/gc.h"
#include "internal/hash.h"
#include "internal/imemo.h"
#include "internal/re.h"
#include "internal/string.h"
#include "internal/object.h"
#include "internal/ractor.h"
#include "internal/variable.h"
#include "regint.h"
#include "ruby/atomic.h"
#include "ruby/encoding.h"
#include "ruby/re.h"
#include "ruby/util.h"
#include "ractor_core.h"

/* The size of the regex_t for a Regexp that is going to be compiled. */
static size_t
reg_alloc_size(void)
{
#if USE_ONIGAWARA
    /* as rb_reg_onigawara_compile_hook chooses */
    if (rb_reg_onigawara_engine_p() && OnigDefaultSyntax == ONIG_SYNTAX_RUBY) return offsetof(regex_t, p);
#endif
    return sizeof(regex_t);
}

/* Flags of RRegexp
 *
 * 4:     KCODE_FIXED
 *            The regexp has "fixed encoding", meaning it can't be match against any ASCII-compatible string.
 * 5:     RREGEXP_INITIALIZED
 *            The regexp has been fully initialized and can be used.
 * 6:     REG_ENCODING_NONE
 *            The regexp has no encoding. Means the `n` modifier was used.
 * 7:     HAS_TRAILING_COMMENT
 *            The source ends with an unterminated extended comment.
 * 10-16: ENCODING
 *            Stores the encoding of the regexp.
 */

#define KCODE_FIXED FL_USER4
#define REG_ENCODING_NONE FL_USER6
#define HAS_TRAILING_COMMENT FL_USER7

/* Flags of RMatch
 *
 * 0:     MATCH_BUSY
 *            The match is currently in use or may have escaped and can no longer be recycled.
 * 1:     RMATCH_ONIG
 *            TBD.
 */

#define MATCH_BUSY FL_USER0

VALUE rb_eRegexpError, rb_eRegexpTimeoutError;

typedef char onig_errmsg_buffer[ONIG_MAX_ERROR_MESSAGE_LEN];
#define errcpy(err, msg) strlcpy((err), (msg), ONIG_MAX_ERROR_MESSAGE_LEN)

#if 'a' == 97   /* it's ascii */
static const char casetable[] = {
        '\000', '\001', '\002', '\003', '\004', '\005', '\006', '\007',
        '\010', '\011', '\012', '\013', '\014', '\015', '\016', '\017',
        '\020', '\021', '\022', '\023', '\024', '\025', '\026', '\027',
        '\030', '\031', '\032', '\033', '\034', '\035', '\036', '\037',
        /* ' '     '!'     '"'     '#'     '$'     '%'     '&'     ''' */
        '\040', '\041', '\042', '\043', '\044', '\045', '\046', '\047',
        /* '('     ')'     '*'     '+'     ','     '-'     '.'     '/' */
        '\050', '\051', '\052', '\053', '\054', '\055', '\056', '\057',
        /* '0'     '1'     '2'     '3'     '4'     '5'     '6'     '7' */
        '\060', '\061', '\062', '\063', '\064', '\065', '\066', '\067',
        /* '8'     '9'     ':'     ';'     '<'     '='     '>'     '?' */
        '\070', '\071', '\072', '\073', '\074', '\075', '\076', '\077',
        /* '@'     'A'     'B'     'C'     'D'     'E'     'F'     'G' */
        '\100', '\141', '\142', '\143', '\144', '\145', '\146', '\147',
        /* 'H'     'I'     'J'     'K'     'L'     'M'     'N'     'O' */
        '\150', '\151', '\152', '\153', '\154', '\155', '\156', '\157',
        /* 'P'     'Q'     'R'     'S'     'T'     'U'     'V'     'W' */
        '\160', '\161', '\162', '\163', '\164', '\165', '\166', '\167',
        /* 'X'     'Y'     'Z'     '['     '\'     ']'     '^'     '_' */
        '\170', '\171', '\172', '\133', '\134', '\135', '\136', '\137',
        /* '`'     'a'     'b'     'c'     'd'     'e'     'f'     'g' */
        '\140', '\141', '\142', '\143', '\144', '\145', '\146', '\147',
        /* 'h'     'i'     'j'     'k'     'l'     'm'     'n'     'o' */
        '\150', '\151', '\152', '\153', '\154', '\155', '\156', '\157',
        /* 'p'     'q'     'r'     's'     't'     'u'     'v'     'w' */
        '\160', '\161', '\162', '\163', '\164', '\165', '\166', '\167',
        /* 'x'     'y'     'z'     '{'     '|'     '}'     '~' */
        '\170', '\171', '\172', '\173', '\174', '\175', '\176', '\177',
        '\200', '\201', '\202', '\203', '\204', '\205', '\206', '\207',
        '\210', '\211', '\212', '\213', '\214', '\215', '\216', '\217',
        '\220', '\221', '\222', '\223', '\224', '\225', '\226', '\227',
        '\230', '\231', '\232', '\233', '\234', '\235', '\236', '\237',
        '\240', '\241', '\242', '\243', '\244', '\245', '\246', '\247',
        '\250', '\251', '\252', '\253', '\254', '\255', '\256', '\257',
        '\260', '\261', '\262', '\263', '\264', '\265', '\266', '\267',
        '\270', '\271', '\272', '\273', '\274', '\275', '\276', '\277',
        '\300', '\301', '\302', '\303', '\304', '\305', '\306', '\307',
        '\310', '\311', '\312', '\313', '\314', '\315', '\316', '\317',
        '\320', '\321', '\322', '\323', '\324', '\325', '\326', '\327',
        '\330', '\331', '\332', '\333', '\334', '\335', '\336', '\337',
        '\340', '\341', '\342', '\343', '\344', '\345', '\346', '\347',
        '\350', '\351', '\352', '\353', '\354', '\355', '\356', '\357',
        '\360', '\361', '\362', '\363', '\364', '\365', '\366', '\367',
        '\370', '\371', '\372', '\373', '\374', '\375', '\376', '\377',
};
#else
# error >>> "You lose. You will need a translation table for your character set." <<<
#endif

// The process-global timeout for regexp matching
rb_hrtime_t rb_reg_match_time_limit = 0;

int
rb_memcicmp(const void *x, const void *y, rb_len_t len)
{
    const unsigned char *p1 = x, *p2 = y;
    int tmp;

    while (len--) {
        if ((tmp = casetable[(unsigned)*p1++] - casetable[(unsigned)*p2++]))
            return tmp;
    }
    return 0;
}

#if defined(HAVE_MEMMEM) && !defined(__APPLE__)
static inline rb_len_t
rb_memsearch_ss(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    const unsigned char *y;

    if ((y = memmem(ys, n, xs, m)) != NULL)
        return y - ys;
    else
        return -1;
}
#else
static inline rb_len_t
rb_memsearch_ss(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    const unsigned char *x = xs, *xe = xs + m;
    const unsigned char *y = ys, *ye = ys + n;
#define VALUE_MAX ((VALUE)~(VALUE)0)
    VALUE hx, hy, mask = VALUE_MAX >> ((SIZEOF_VALUE - m) * CHAR_BIT);

    if (m > SIZEOF_VALUE)
        rb_bug("!!too long pattern string!!");

    if (!(y = memchr(y, *x, n - m + 1)))
        return -1;

    /* Prepare hash value */
    for (hx = *x++, hy = *y++; x < xe; ++x, ++y) {
        hx <<= CHAR_BIT;
        hy <<= CHAR_BIT;
        hx |= *x;
        hy |= *y;
    }
    /* Searching */
    while (hx != hy) {
        if (y == ye)
            return -1;
        hy <<= CHAR_BIT;
        hy |= *y;
        hy &= mask;
        y++;
    }
    return y - ys - m;
}
#endif

static inline rb_len_t
rb_memsearch_qs(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    const unsigned char *x = xs, *xe = xs + m;
    const unsigned char *y = ys;
    VALUE i, qstable[256];

    /* Preprocessing */
    for (i = 0; i < 256; ++i)
        qstable[i] = m + 1;
    for (; x < xe; ++x)
        qstable[*x] = xe - x;
    /* Searching */
    for (; y - ys < n - m; y += *(qstable + y[m])) {
        if (*xs == *y && memcmp(xs, y, m) == 0)
            return y - ys;
    }
    if (y - ys != n - m) return -1;
    if (!!memcmp(xs, y, m)) return -1;
    return y - ys;
}

/* The longest UTF-8 sequence */
#define UTF8_MAX_CHAR_LEN 4

/* Whether c is the first byte of a multibyte UTF-8 sequence */
static inline int
utf8_lead_byte_p(unsigned int c)
{
    return 0xC0 <= c && c < 0xF5;
}

/* The length of the sequence that the lead byte c starts */
static inline int
utf8_char_len(unsigned int c)
{
    return c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
}

/* The shift table of rb_memsearch_qs_utf8 has the 256 keys for the hashes
 * of multibyte characters, followed by the 256 keys for single bytes. */
#define QS_UTF8_CHAR_KEYS 256
#define QS_UTF8_BYTE_KEY(c) (QS_UTF8_CHAR_KEYS + (c))
#define QS_UTF8_TABLE_SIZE (QS_UTF8_CHAR_KEYS + 256)

static inline unsigned int
rb_memsearch_qs_utf8_hash(const unsigned char *x, const unsigned char *e)
{
    register const unsigned int mix = 8353;
    register unsigned int h = *x;
    if (!utf8_lead_byte_p(h) || e - x < utf8_char_len(h)) {
        return QS_UTF8_BYTE_KEY(h);
    }
    else if (utf8_char_len(h) == 2) {
        h *= mix;
        h += x[1];
    }
    else if (utf8_char_len(h) == 3) {
        h *= mix;
        h += x[1];
        h *= mix;
        h += x[2];
    }
    else {
        h *= mix;
        h += x[1];
        h *= mix;
        h += x[2];
        h *= mix;
        h += x[3];
    }
    return h % QS_UTF8_CHAR_KEYS;
}

static inline rb_len_t
rb_memsearch_qs_utf8(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    const unsigned char *x = xs, *xe = xs + m;
    const unsigned char *y = ys;
    VALUE i, qstable[QS_UTF8_TABLE_SIZE];

    /* Preprocessing */
    for (i = 0; i < QS_UTF8_TABLE_SIZE; ++i) {
        qstable[i] = m + 1;
    }
    for (; x < xe; ++x) {
        qstable[rb_memsearch_qs_utf8_hash(x, xe)] = xe - x;
    }
    /* A character cut off by the end of the pattern is hashed as a single
     * byte, but the text may have the whole character there, which hashes
     * to one of the keys for multibyte characters.  Shift no further than
     * the cut-off character with them.  Such a character starts within the
     * last UTF8_MAX_CHAR_LEN - 1 bytes. */
    for (x = xe; x > xs && xe - x < UTF8_MAX_CHAR_LEN - 1;) {
        unsigned int c = *--x;
        if (utf8_lead_byte_p(c) && xe - x < utf8_char_len(c)) {
            for (i = 0; i < QS_UTF8_CHAR_KEYS; ++i) {
                if (qstable[i] > (VALUE)(xe - x)) qstable[i] = xe - x;
            }
            break;
        }
    }
    /* Searching */
    for (; y - ys < n - m; y += qstable[rb_memsearch_qs_utf8_hash(y+m, ys+n)]) {
        if (*xs == *y && memcmp(xs, y, m) == 0)
            return y - ys;
    }
    if (y - ys != n - m) return -1;
    if (!!memcmp(xs, y, m)) return -1;
    return y - ys;
}

static inline rb_len_t
rb_memsearch_with_char_size(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n, int char_size)
{
    const unsigned char *x = xs, x0 = *xs, *y = ys;

    for (n -= m; n >= 0; n -= char_size, y += char_size) {
        if (x0 == *y && memcmp(x+1, y+1, m-1) == 0)
            return y - ys;
    }
    return -1;
}

static inline rb_len_t
rb_memsearch_wchar(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    return rb_memsearch_with_char_size(xs, m, ys, n, 2);
}

static inline rb_len_t
rb_memsearch_qchar(const unsigned char *xs, rb_len_t m, const unsigned char *ys, rb_len_t n)
{
    return rb_memsearch_with_char_size(xs, m, ys, n, 4);
}

rb_len_t
rb_memsearch(const void *x0, rb_len_t m, const void *y0, rb_len_t n, rb_encoding *enc)
{
    const unsigned char *x = x0, *y = y0;

    if (m > n) return -1;
    else if (m == n) {
        return memcmp(x0, y0, m) == 0 ? 0 : -1;
    }
    else if (m < 1) {
        return 0;
    }
    else if (m == 1) {
        const unsigned char *ys = memchr(y, *x, n);

        if (ys)
            return ys - y;
        else
            return -1;
    }
    else if (LIKELY(rb_enc_mbminlen(enc) == 1)) {
        if (m <= SIZEOF_VALUE) {
            return rb_memsearch_ss(x0, m, y0, n);
        }
        else if (enc == rb_utf8_encoding()){
            return rb_memsearch_qs_utf8(x0, m, y0, n);
        }
    }
    else if (LIKELY(rb_enc_mbminlen(enc) == 2)) {
        return rb_memsearch_wchar(x0, m, y0, n);
    }
    else if (LIKELY(rb_enc_mbminlen(enc) == 4)) {
        return rb_memsearch_qchar(x0, m, y0, n);
    }
    return rb_memsearch_qs(x0, m, y0, n);
}

static int
char_to_option(int c)
{
    int val;

    switch (c) {
      case 'i':
        val = ONIG_OPTION_IGNORECASE;
        break;
      case 'x':
        val = ONIG_OPTION_EXTEND;
        break;
      case 'm':
        val = ONIG_OPTION_MULTILINE;
        break;
      default:
        val = 0;
        break;
    }
    return val;
}

static inline bool
char_type_option_p(int c)
{
    switch (c) {
      case 'a': case 'd': case 'u': return true;
    }
    return false;
}

static inline bool
embeddable_option_p(int c, int inverse)
{
    if (char_to_option(c)) return true;
    if (inverse) return false;
    return char_type_option_p(c);
}

enum { OPTBUF_SIZE = 4 };

static char *
option_to_str(char str[OPTBUF_SIZE], int options)
{
    char *p = str;
    if (options & ONIG_OPTION_MULTILINE) *p++ = 'm';
    if (options & ONIG_OPTION_IGNORECASE) *p++ = 'i';
    if (options & ONIG_OPTION_EXTEND) *p++ = 'x';
    *p = 0;
    return str;
}

extern int
rb_char_to_option_kcode(int c, int *option, int *kcode)
{
    *option = 0;

    switch (c) {
      case 'n':
        *kcode = rb_ascii8bit_encindex();
        return (*option = ARG_ENCODING_NONE);
      case 'e':
        *kcode = ENCINDEX_EUC_JP;
        break;
      case 's':
        *kcode = ENCINDEX_Windows_31J;
        break;
      case 'u':
        *kcode = rb_utf8_encindex();
        break;
      default:
        *kcode = -1;
        return (*option = char_to_option(c));
    }
    *option = ARG_ENCODING_FIXED;
    return 1;
}

static bool
reg_initialized_p(VALUE re)
{
    return FL_TEST_RAW(re, RREGEXP_INITIALIZED) && RREGEXP_SRC(re) && RREGEXP_SRC_PTR(re);
}

static void
rb_reg_check(VALUE re)
{
    if (!reg_initialized_p(re)) {
        rb_raise(rb_eTypeError, "uninitialized Regexp");
    }
}

static void
rb_reg_expr_str(VALUE str, const char *s, rb_len_t len,
                rb_encoding *enc, rb_encoding *resenc, int term)
{
    const char *p, *pend;
    int cr = ENC_CODERANGE_UNKNOWN;
    int need_escape = 0;
    int c, clen;

    p = s; pend = p + len;
    rb_str_coderange_scan_restartable(p, pend, enc, &cr);
    if (rb_enc_asciicompat(enc) && ENC_CODERANGE_CLEAN_P(cr)) {
        while (p < pend) {
            c = rb_enc_ascget(p, pend, &clen, enc);
            if (c == -1) {
                if (enc == resenc) {
                    p += mbclen(p, pend, enc);
                }
                else {
                    need_escape = 1;
                    break;
                }
            }
            else if (c != term && rb_enc_isprint(c, enc)) {
                p += clen;
            }
            else {
                need_escape = 1;
                break;
            }
        }
    }
    else {
        need_escape = 1;
    }

    if (!need_escape) {
        rb_str_buf_cat(str, s, len);
    }
    else {
        int unicode_p = rb_enc_unicode_p(enc);
        p = s;
        while (p<pend) {
            c = rb_enc_ascget(p, pend, &clen, enc);
            if (c == '\\' && p+clen < pend) {
                int n = clen + mbclen(p+clen, pend, enc);
                rb_str_buf_cat(str, p, n);
                p += n;
                continue;
            }
            else if (c == -1) {
                clen = rb_enc_precise_mbclen(p, pend, enc);
                if (!MBCLEN_CHARFOUND_P(clen)) {
                    c = (unsigned char)*p;
                    clen = 1;
                    goto hex;
                }
                if (resenc) {
                    unsigned int c = rb_enc_mbc_to_codepoint(p, pend, enc);
                    rb_str_buf_cat_escaped_char(str, c, unicode_p);
                }
                else {
                    clen = MBCLEN_CHARFOUND_LEN(clen);
                    rb_str_buf_cat(str, p, clen);
                }
            }
            else if (c == term) {
                char c = '\\';
                rb_str_buf_cat(str, &c, 1);
                rb_str_buf_cat(str, p, clen);
            }
            else if (rb_enc_isprint(c, enc)) {
                rb_str_buf_cat(str, p, clen);
            }
            else if (!rb_enc_isspace(c, enc)) {
                char b[8];

              hex:
                snprintf(b, sizeof(b), "\\x%02X", c);
                rb_str_buf_cat(str, b, 4);
            }
            else {
                rb_str_buf_cat(str, p, clen);
            }
            p += clen;
        }
    }
}

static VALUE
rb_reg_desc(VALUE re)
{
    rb_encoding *enc = rb_enc_get(re);
    VALUE str = rb_str_buf_new2("/");
    rb_encoding *resenc = rb_default_internal_encoding();
    if (resenc == NULL) resenc = rb_default_external_encoding();

    if (re && rb_enc_asciicompat(enc)) {
        rb_enc_copy(str, re);
    }
    else {
        rb_enc_associate(str, rb_usascii_encoding());
    }

    VALUE src_str = RREGEXP_SRC(re);
    rb_reg_expr_str(str, RSTRING_PTR(src_str), RSTRING_LEN(src_str), enc, resenc, '/');
    RB_GC_GUARD(src_str);

    rb_str_buf_cat2(str, "/");
    if (re) {
        char opts[OPTBUF_SIZE];
        rb_reg_check(re);
        if (*option_to_str(opts, RREGEXP_PTR(re)->options))
            rb_str_buf_cat2(str, opts);
        if (RBASIC(re)->flags & REG_ENCODING_NONE)
            rb_str_buf_cat2(str, "n");
    }
    return str;
}


/*
 *  call-seq:
 *    source -> string
 *
 *  Returns the original string of +self+:
 *
 *    /ab+c/ix.source # => "ab+c"
 *
 *  Regexp escape sequences are retained:
 *
 *    /\x20\+/.source  # => "\\x20\\+"
 *
 *  Lexer escape characters are not retained:
 *
 *    /\//.source  # => "/"
 *
 */

static VALUE
rb_reg_source(VALUE re)
{
    VALUE str;

    rb_reg_check(re);
    str = rb_str_dup(RREGEXP_SRC(re));
    return str;
}

/*
 *  call-seq:
 *    inspect -> string
 *
 *  Returns a nicely-formatted string representation of +self+:
 *
 *    /ab+c/ix.inspect # => "/ab+c/ix"
 *
 *  Related: Regexp#to_s.
 */

static VALUE
rb_reg_inspect(VALUE re)
{
    if (!reg_initialized_p(re)) {
        return rb_any_to_s(re);
    }
    return rb_reg_desc(re);
}

static VALUE rb_reg_str_with_term(VALUE re, int term);

/*
 *  call-seq:
 *    to_s -> string
 *
 *  Returns a string showing the options and string of +self+:
 *
 *    r0 = /ab+c/ix
 *    s0 = r0.to_s # => "(?ix-m:ab+c)"
 *
 *  The returned string may be used as an argument to Regexp.new,
 *  or as interpolated text for a
 *  {Regexp interpolation}[rdoc-ref:Regexp@Interpolation+Mode]:
 *
 *    r1 = Regexp.new(s0) # => /(?ix-m:ab+c)/
 *    r2 = /#{s0}/        # => /(?ix-m:ab+c)/
 *
 *  Note that +r1+ and +r2+ are not equal to +r0+
 *  because their original strings are different:
 *
 *    r0 == r1  # => false
 *    r0.source # => "ab+c"
 *    r1.source # => "(?ix-m:ab+c)"
 *
 *  Related: Regexp#inspect.
 *
 */

static VALUE
rb_reg_to_s(VALUE re)
{
    return rb_reg_str_with_term(re, '/');
}

/*
 * Onigmo must not be left by a non-local exit (an exception, a throw or
 * Thread#kill): that leaks what it has allocated (the parse tree, the match
 * stack, the match cache). What the interrupts raise in the matcher is
 * caught, and Onigmo raises it again after it has freed what it holds. The
 * warnings of the parser (Warning.warn may raise) are kept in an Array of the
 * caller of the compilation, which emits them after it.
 */
static VALUE
reg_check_ints_i(VALUE _)
{
    rb_thread_check_ints();
    return Qnil;
}

/* Called periodically by the matcher (CHECK_INTERRUPT_IN_MATCH_AT). Returns
 * the tag state of what an interrupt raised, or 0. */
int
rb_reg_check_ints(void)
{
    int state;

    if (!RUBY_VM_INTERRUPTED_ANY(GET_EC())) return 0;
    rb_protect(reg_check_ints_i, Qnil, &state);
    return state;
}

static void
reg_warn_now(const char *sourcefile, int sourceline, const char *msg)
{
    if (sourcefile == NULL)
        rb_warn("%s", msg);
    else
        rb_compile_warn(sourcefile, sourceline, "%s", msg);
}

struct reg_warn_keep_args {
    VALUE *kept;
    const char *msg;
};

static VALUE
reg_warn_keep_i(VALUE ptr)
{
    struct reg_warn_keep_args *args = (struct reg_warn_keep_args *)ptr;

    if (!*args->kept) *args->kept = rb_ary_hidden_new(1);
    rb_ary_push(*args->kept, rb_str_new_cstr(args->msg));
    return Qnil;
}

/* Called by the parser for each warning. Without an Array to keep it in (the
 * other users of Onigmo), it is emitted from the parser. A warning that
 * cannot be kept (NoMemoryError) is dropped so that no exception leaves the
 * parser. */
void
rb_reg_warn(VALUE *kept, const char *sourcefile, int sourceline, const char *msg)
{
    struct reg_warn_keep_args args = { kept, msg };
    int state;

    if (!kept) {
        reg_warn_now(sourcefile, sourceline, msg);
        return;
    }
    if (NIL_P(ruby_verbose)) return;
    rb_execution_context_t *ec = GET_EC();
    VALUE errinfo = ec->errinfo;
    rb_protect(reg_warn_keep_i, (VALUE)&args, &state);
    if (state) {
        ec->errinfo = errinfo;
        rb_ec_raised_reset(ec, RAISED_NOMEMORY);
    }
}

/* Emits the warnings kept while compiling. */
static void
reg_warn_kept(VALUE kept, const char *sourcefile, int sourceline)
{
    if (!kept) return;
    for (long i = 0; i < RARRAY_LEN(kept); i++) {
        reg_warn_now(sourcefile, sourceline, RSTRING_PTR(RARRAY_AREF(kept, i)));
    }
    RB_GC_GUARD(kept);
}

static VALUE
reg_warn_kept_i(VALUE kept)
{
    reg_warn_kept(kept, NULL, 0);
    return Qnil;
}

static VALUE
rb_reg_preprocess(const char *p, const char *end, rb_encoding *enc,
        rb_encoding **fixed_enc, onig_errmsg_buffer err, int options,
        int *has_trailing_comment);

static VALUE
rb_reg_str_with_term(VALUE re, int term)
{
    int options, opt;
    const int embeddable = ONIG_OPTION_MULTILINE|ONIG_OPTION_IGNORECASE|ONIG_OPTION_EXTEND;
    VALUE str = rb_str_buf_new2("(?");
    char optbuf[OPTBUF_SIZE + 2]; /* for '-' and 'a/d/u' */
    char char_type = 0;
    rb_encoding *enc = rb_enc_get(re);

    rb_reg_check(re);

    rb_enc_copy(str, re);
    options = RREGEXP_PTR(re)->options;
    VALUE src_str = RREGEXP_SRC(re);
    const UChar *ptr = (UChar *)RSTRING_PTR(src_str);
    rb_len_t len = RSTRING_LEN(src_str);
  again:
    if (len >= 4 && ptr[0] == '(' && ptr[1] == '?' && rb_enc_asciicompat(enc)) {
        int err = 1;
        ptr += 2;
        if ((len -= 2) > 0) {
            do {
                opt = char_to_option((int )*ptr);
                if (opt != 0) {
                    options |= opt;
                }
                else if (char_type_option_p(*ptr)) {
                    char_type = *ptr; /* char_type is exclusive */
                }
                else {
                    break;
                }
                ++ptr;
            } while (--len > 0);
        }
        if (len > 1 && *ptr == '-') {
            ++ptr;
            --len;
            do {
                opt = char_to_option((int )*ptr);
                if (opt != 0) {
                    options &= ~opt;
                }
                else {
                    break;
                }
                ++ptr;
            } while (--len > 0);
        }
        if (*ptr == ')') {
            --len;
            ++ptr;
            goto again;
        }
        if (*ptr == ':' && ptr[len-1] == ')') {
            Regexp *rp;
            VALUE verbose = ruby_verbose;
            rb_encoding *fixed_enc = 0;
            onig_errmsg_buffer errmsg = "";
            VALUE unescaped;

            ++ptr;
            len -= 2;
            unescaped = rb_reg_preprocess((const char *)ptr, (const char *)ptr + len,
                                          enc, &fixed_enc, errmsg, options, NULL);
            if (!NIL_P(unescaped) && (!fixed_enc || fixed_enc == enc)) {
                ruby_verbose = Qnil;
                err = onig_new(&rp, (UChar *)RSTRING_PTR(unescaped),
                               (UChar *)RSTRING_END(unescaped), options,
                               enc, OnigDefaultSyntax, NULL);
                onig_free(rp);
                ruby_verbose = verbose;
                RB_GC_GUARD(unescaped);
            }
        }
        if (err) {
            options = RREGEXP_PTR(re)->options;
            ptr = (UChar*)RREGEXP_SRC_PTR(re);
            len = RREGEXP_SRC_LEN(re);
            char_type = 0;
        }
    }

    if (*option_to_str(optbuf, options)) rb_str_buf_cat2(str, optbuf);
    if (char_type) rb_str_buf_cat(str, &char_type, 1);

    if ((options & embeddable) != embeddable) {
        optbuf[0] = '-';
        option_to_str(optbuf + 1, ~options);
        rb_str_buf_cat2(str, optbuf);
    }

    rb_str_buf_cat2(str, ":");
    if (rb_enc_asciicompat(enc)) {
        rb_reg_expr_str(str, (char*)ptr, len, enc, NULL, term);
        if (FL_TEST_RAW(re, HAS_TRAILING_COMMENT)) {
            rb_str_cat_cstr(str, "\n");
        }
        rb_str_buf_cat2(str, ")");
    }
    else {
        const char *s, *e;
        char *paren;
        ptrdiff_t n;
        rb_str_buf_cat2(str, ")");
        rb_enc_associate(str, rb_usascii_encoding());
        str = rb_str_encode(str, rb_enc_from_encoding(enc), 0, Qnil);

        /* backup encoded ")" to paren */
        s = RSTRING_PTR(str);
        e = RSTRING_END(str);
        s = rb_enc_left_char_head(s, e-1, e, enc);
        n = e - s;
        paren = ALLOCA_N(char, n);
        memcpy(paren, s, n);
        rb_str_resize(str, RSTRING_LEN(str) - n);

        rb_reg_expr_str(str, (char*)ptr, len, enc, NULL, term);
        if (FL_TEST_RAW(re, HAS_TRAILING_COMMENT)) {
            rb_str_cat_conv_enc_opts(str, RSTRING_LEN(str),
                                     "\n", 1, rb_usascii_encoding(), 0, Qnil);
        }
        rb_str_buf_cat(str, paren, n);
    }
    rb_enc_copy(str, re);

    RB_GC_GUARD(src_str);

    return str;
}

NORETURN(static void rb_reg_raise(const char *err, VALUE re));

static void
rb_reg_raise(const char *err, VALUE re)
{
    VALUE desc = rb_reg_desc(re);

    rb_raise(rb_eRegexpError, "%s: %"PRIsVALUE, err, desc);
}

static VALUE
rb_enc_reg_error_desc(const char *s, rb_len_t len, rb_encoding *enc, int options, const char *err)
{
    char opts[OPTBUF_SIZE + 1];	/* for '/' */
    VALUE desc = rb_str_buf_new2(err);
    rb_encoding *resenc = rb_default_internal_encoding();
    if (resenc == NULL) resenc = rb_default_external_encoding();

    rb_enc_associate(desc, enc);
    rb_str_buf_cat2(desc, ": /");
    rb_reg_expr_str(desc, s, len, enc, resenc, '/');
    opts[0] = '/';
    option_to_str(opts + 1, options);
    rb_str_buf_cat2(desc, opts);
    return rb_exc_new3(rb_eRegexpError, desc);
}

NORETURN(static void rb_enc_reg_raise(const char *s, rb_len_t len, rb_encoding *enc, int options, const char *err));

static void
rb_enc_reg_raise(const char *s, rb_len_t len, rb_encoding *enc, int options, const char *err)
{
    rb_exc_raise(rb_enc_reg_error_desc(s, len, enc, options, err));
}

static VALUE
rb_reg_error_desc(VALUE str, int options, const char *err)
{
    return rb_enc_reg_error_desc(RSTRING_PTR(str), RSTRING_LEN(str),
                                 rb_enc_get(str), options, err);
}

NORETURN(static void rb_reg_raise_str(VALUE str, int options, const char *err));

static void
rb_reg_raise_str(VALUE str, int options, const char *err)
{
    rb_exc_raise(rb_reg_error_desc(str, options, err));
}


/*
 *  call-seq:
 *    casefold?-> true or false
 *
 *  Returns +true+ if the case-insensitivity flag in +self+ is set,
 *  +false+ otherwise:
 *
 *    /a/.casefold?           # => false
 *    /a/i.casefold?          # => true
 *    /(?i:a)/.casefold?      # => false
 *
 */

static VALUE
rb_reg_casefold_p(VALUE re)
{
    rb_reg_check(re);
    return RBOOL(RREGEXP_PTR(re)->options & ONIG_OPTION_IGNORECASE);
}


/*
 *  call-seq:
 *    options -> integer
 *
 *  Returns an integer whose bits show the options set in +self+.
 *
 *  The option bits are:
 *
 *    Regexp::IGNORECASE # => 1
 *    Regexp::EXTENDED   # => 2
 *    Regexp::MULTILINE  # => 4
 *
 *  Examples:
 *
 *    /foo/.options    # => 0
 *    /foo/i.options   # => 1
 *    /foo/x.options   # => 2
 *    /foo/m.options   # => 4
 *    /foo/mix.options # => 7
 *
 *  Note that additional bits may be set in the returned integer;
 *  these are maintained internally in +self+, are ignored if passed
 *  to Regexp.new, and may be ignored by the caller:
 *
 *  Returns the set of bits corresponding to the options used when
 *  creating this regexp (see Regexp::new for details). Note that
 *  additional bits may be set in the returned options: these are used
 *  internally by the regular expression code. These extra bits are
 *  ignored if the options are passed to Regexp::new:
 *
 *    r = /\xa1\xa2/e                 # => /\xa1\xa2/
 *    r.source                        # => "\\xa1\\xa2"
 *    r.options                       # => 16
 *    Regexp.new(r.source, r.options) # => /\xa1\xa2/
 *
 */

static VALUE
rb_reg_options_m(VALUE re)
{
    int options = rb_reg_options(re);
    return INT2NUM(options);
}

static int
reg_names_iter(const OnigUChar *name, const OnigUChar *name_end,
          int back_num, int *back_refs, OnigRegex regex, void *arg)
{
    VALUE ary = (VALUE)arg;
    rb_ary_push(ary, rb_enc_str_new((const char *)name, name_end-name, regex->enc));
    return 0;
}

/*
 *  call-seq:
 *   names -> array_of_names
 *
 *  Returns an array of names of captures
 *  (see {Named Captures}[rdoc-ref:Regexp@Named+Captures]):
 *
 *    /(?<foo>.)(?<bar>.)(?<baz>.)/.names # => ["foo", "bar", "baz"]
 *    /(?<foo>.)(?<foo>.)/.names          # => ["foo"]
 *    /(.)(.)/.names                      # => []
 *
 */

static VALUE
rb_reg_names(VALUE re)
{
    VALUE ary;
    rb_reg_check(re);
    ary = rb_ary_new_capa(onig_number_of_names(RREGEXP_PTR(re)));
    onig_foreach_name(RREGEXP_PTR(re), reg_names_iter, (void*)ary);
    return ary;
}

static int
reg_named_captures_iter(const OnigUChar *name, const OnigUChar *name_end,
          int back_num, int *back_refs, OnigRegex regex, void *arg)
{
    VALUE hash = (VALUE)arg;
    VALUE ary = rb_ary_new2(back_num);
    int i;

    for (i = 0; i < back_num; i++)
        rb_ary_store(ary, i, INT2NUM(back_refs[i]));

    rb_hash_aset(hash, rb_str_new((const char*)name, name_end-name),ary);

    return 0;
}

/*
 *  call-seq:
 *    named_captures  -> hash
 *
 *  Returns a hash representing named captures of +self+
 *  (see {Named Captures}[rdoc-ref:Regexp@Named+Captures]):
 *
 *  - Each key is the name of a named capture.
 *  - Each value is an array of integer indexes for that named capture.
 *
 *  Examples:
 *
 *    /(?<foo>.)(?<bar>.)/.named_captures # => {"foo"=>[1], "bar"=>[2]}
 *    /(?<foo>.)(?<foo>.)/.named_captures # => {"foo"=>[1, 2]}
 *    /(.)(.)/.named_captures             # => {}
 *
 */

static VALUE
rb_reg_named_captures(VALUE re)
{
    regex_t *reg = (rb_reg_check(re), RREGEXP_PTR(re));
    VALUE hash = rb_hash_new_capa(onig_number_of_names(reg));
    onig_foreach_name(reg, reg_named_captures_iter, (void*)hash);
    return hash;
}

static int
onig_new_with_source(regex_t* reg, const UChar* pattern, const UChar* pattern_end,
                     OnigOptionType option, OnigEncoding enc, const OnigSyntaxType* syntax,
                     OnigErrorInfo* einfo, const char *sourcefile, int sourceline,
                     VALUE *warnings, int *has_trailing_comment)
{
    int r;

    if (IS_NULL(reg)) return ONIGERR_MEMORY;

    r = onig_reg_init(reg, option, ONIGENC_CASE_FOLD_DEFAULT, enc, syntax);
    if (r) goto err;

    r = onig_compile_ruby(reg, pattern, pattern_end, einfo, sourcefile, sourceline,
                          warnings, has_trailing_comment);
    if (r) {
      err:
        onig_free_body(reg);
    }
    return r;
}

static bool
make_regexp(Regexp *rp, const char *s, rb_len_t len, rb_encoding *enc, int flags, onig_errmsg_buffer err,
            const char *sourcefile, int sourceline, VALUE *warnings,
            int *has_trailing_comment)
{
    int r;
    OnigErrorInfo einfo;

    /* Handle escaped characters first. */

    /* Build a copy of the string (in dest) with the
       escaped characters translated,  and generate the regex
       from that.
    */

    r = onig_new_with_source(rp, (UChar*)s, (UChar*)(s + len), flags,
                 enc, OnigDefaultSyntax, &einfo, sourcefile, sourceline, warnings,
                 has_trailing_comment);
    if (r) {
        onig_error_code_to_str((UChar*)err, r, &einfo);
        return false;
    }
    return true;
}


/*
 * Document-class: MatchData
 *
 * :markup: markdown
 *
 * Ruby [matcher methods][matcher methods] create \MatchData objects.
 *
 * A \MatchData object contains the detailed result of a match, including:
 *
 * - The target string used for the match.
 * - The Regexp used for the match.
 * - The matched substring.
 * - The substring preceding the matched substring.
 * - The substring following the matched substring.
 * - Captured substrings.
 *
 * ## In Brief
 *
 * ```ruby
 * # Basics.
 * s = 'https://docs.ruby-lang.org/en/2.5.0/MatchData.html'
 * m = s.match(/(\d\.?)+/) # => #<MatchData "2.5.0" 1:"0">
 * m.string                # => "https://docs.ruby-lang.org/en/2.5.0/MatchData.html"
 * m.regexp                # => /(\d\.?)+/
 * m[0]                    # => "2.5.0"  # Matched substring.
 * m.pre_match             # => "https://docs.ruby-lang.org/en/"
 * m.post_match            # => "/MatchData.html"
 *
 * # Unnamed (numbered) captures.
 * m = "2025-12-25".match(/(\d{4})-(\d{2})-(\d{2})/)
 * # => #<MatchData "2025-12-25" 1:"2025" 2:"12" 3:"25">
 * m[0] # => "2025-12-25"  # Entire matched substring.
 * m[1] # => "2025"        # First captured substring.
 * m[2] # => "12"          # Second captured substring.
 * m[3] # => "25"          # Third captured substring.
 * m[4] # => nil           # No more captured substrings.
 *
 * # Named captures.
 * m = "2025-12-25".match(/(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/)
 * m[:year]   # "2025"
 * m[:month]  # "12"
 * m[:day]    # "25"
 * # Also available by numbers.
 * m[0]       # => "2025-12-25"
 * m[1]       # => "2025"
 * m[:nosuch] # Raises IndexError: undefined group name reference: nosuch.
 * ```
 *
 * ## Matcher Methods
 *
 * Each of these methods creates a \MatchData object,
 * updates the [matcher global variables][matcher global variables],
 * and returns the \MatchData object:
 *
 * - Regexp#match.
 * - String#match.
 * - Symbol#match.
 *
 * Each of these methods creates a \MatchData object,
 * updates the [matcher global variables][matcher global variables],
 * but _does not_ return the \MatchData object;
 * the \MatchData object is available in global variable `$~`:
 *
 * - Regexp#=~
 * - String#=~
 * - String#gsub
 * - String#gsub!
 * - String#scan
 * - String#sub
 * - String#sub!
 * - Symbol#=~
 *
 * Each of these methods, when called with a Regexp argument,
 * creates a \MatchData object,
 * updates the [matcher global variables][matcher global variables],
 * but _does not_ return the \MatchData object;
 * the \MatchData object is available in global variable `$~`:
 *
 * - String#index
 * - String#partition
 * - String#rindex
 * - String#rpartition
 * - String#slice
 * - String#slice!
 * - String#split
 *
 * ## Match-Related Methods
 *
 * Each of these predicate methods performs a "fast match,"
 * returning whether a match was found,
 * but _not_ creating a \MatchData object,
 * and _not_ setting [matcher global variables][matcher global variables]:
 *
 * - Regexp#match?
 * - String#match?
 * - Symbol#match?
 *
 * This method return the \MatchData object resulting from the most recent match:
 *
 * - Regexp::last_match.
 *
 * [matcher methods]:          rdoc-ref:MatchData@Matcher+Methods
 * [matcher global variables]: rdoc-ref:Regexp@Global+Variables
 *
 *
 * ## What's Here
 *
 * First, what's elsewhere. Class \MatchData:
 *
 * - Inherits from {class Object}[rdoc-ref:Object@Whats-Here].
 *
 * Here, class \MatchData provides methods that are useful for:
 *
 * ### General Methods
 *
 * - #== (aliased as #eql?): returns whether `self` and another object are equal.
 * - #hash: returns the integer hash value for `self`.
 * - #inspect: returns a string representation of `self`.
 * - #post_match: returns the substring that follows the matched string.
 * - #pre_match: returns the substring that precedes the matched string.
 * - #regexp: returns the Regexp used to produce `self`.
 * - #size (aliased as #length): returns the size of the array of matched substrings.
 * - #string: returns the string used to produce `self`.
 * - #to_a: returns the array of matched substrings.
 * - #to_s: returns a string representation of `self`.
 *
 * ### Capture Methods
 *
 * Each of these methods returns information about all captures:
 *
 * - #captures (aliased as #deconstruct): returns an array of the captured substrings.
 * - #named_captures: returns a hash of the named captures.
 * - #names: returns an array of the capture names.
 *
 * Each of these methods returns information about one capture,
 * which may be specified by its integer index or by its name (if it is a named capture):
 *
 * - #[]: returns a matched substring or an array of matched substrings
 *   for the given arguments.
 * - #begin: returns the character offset of the beginning of the capture.
 * - #bytebegin: returns the byte offset of the beginning of the capture.
 * - #byteend: returns the byte offset of the end of the capture.
 * - #byteoffset: returns the byte offsets of the beginning and end of the capture.
 * - #deconstruct_keys: returns a hash of the names and values for the given names.
 * - #end: returns the character offset of the end of the capture.
 * - #integer_at: returns the value of the capture, converted to an integer.
 * - #match: returns the matched substring for the capture.
 * - #match_length: returns the length (in characters) of the matched substring for the capture.
 * - #offset: returns the begin and end offsets for the capture.
 * - #values_at: returns a matched substring or an array of matched substrings
 *   for the given arguments.
 *
 */

VALUE rb_cMatch;

static VALUE
match_alloc_flags(VALUE klass, int num_regs, VALUE flags)
{
    int capa = num_regs * 2;
    size_t alloc_size = offsetof(struct RMatch, as) + sizeof(OnigPosition) * capa;
    if (alloc_size < sizeof(struct RMatch)) {
        alloc_size = sizeof(struct RMatch);
    }

    if (!rb_gc_size_allocatable_p(alloc_size)) {
        alloc_size = sizeof(struct RMatch);
        flags |= RMATCH_ONIG;
        capa = 0;
    }

    NEWOBJ_OF(match, struct RMatch, klass, flags, alloc_size);
    memset(((char *)match) + sizeof(struct RBasic), 0, alloc_size - sizeof(struct RBasic));
    match->capa = capa;
    return (VALUE)match;
}

static VALUE
match_alloc_n(VALUE klass, int num_regs)
{
    return match_alloc_flags(klass, num_regs, T_MATCH);
}

static VALUE
match_alloc(VALUE klass)
{
    return match_alloc_n(klass, 0);
}

int
rb_reg_region_copy(struct re_registers *to, const struct re_registers *from)
{
    onig_region_copy(to, (OnigRegion *)from);
    if (to->allocated) return 0;
    rb_gc();
    onig_region_copy(to, (OnigRegion *)from);
    if (to->allocated) return 0;
    return ONIGERR_MEMORY;
}

static void
match_to_onig(VALUE match, int num_regs, const OnigPosition *src_beg, const OnigPosition *src_end)
{
    struct RMatch *rm = RMATCH(match);
    struct re_registers tmp = {0};
    if (onig_region_resize(&tmp, num_regs)) {
        rb_memerror();
    }
    memcpy(tmp.beg, src_beg, num_regs * sizeof(OnigPosition));
    memcpy(tmp.end, src_end, num_regs * sizeof(OnigPosition));
    rm->as.onig = tmp;
    FL_SET_RAW(match, RMATCH_ONIG);
}

void
rb_match_ensure_onig(VALUE match)
{
    if (FL_TEST_RAW(match, RMATCH_ONIG)) return;
    struct RMatch *rm = RMATCH(match);
    int n = rm->num_regs;
    match_to_onig(match, n, &rm->as.embed[0], &rm->as.embed[n]);
}

/* Replace `match`'s registers with a copy of (num_regs, beg, end). If the
 * data does not fit in the embed form, the match is evicted to onig form.
 * Raises on OOM. */
static void
match_set_regs(VALUE match, int num_regs, const OnigPosition *beg, const OnigPosition *end)
{
    struct RMatch *rm = RMATCH(match);

    if (FL_TEST_RAW(match, RMATCH_ONIG)) {
        if (onig_region_resize(&rm->as.onig, num_regs)) {
            rb_memerror();
        }
        memcpy(rm->as.onig.beg, beg, num_regs * sizeof(OnigPosition));
        memcpy(rm->as.onig.end, end, num_regs * sizeof(OnigPosition));
    }
    else if (num_regs * 2 <= rm->capa) {
        memcpy(&rm->as.embed[0], beg, num_regs * sizeof(OnigPosition));
        memcpy(&rm->as.embed[num_regs], end, num_regs * sizeof(OnigPosition));
    }
    else {
        match_to_onig(match, num_regs, beg, end);
    }
    rm->num_regs = num_regs;
}

static void
match_reuse(VALUE match)
{
    struct RMatch *rm = RMATCH(match);
    if (FL_TEST_RAW(match, RMATCH_ONIG)) {
        onig_region_free(&rm->as.onig, 0);
        memset(&rm->as.onig, 0, sizeof(rm->as.onig));
        FL_UNSET_RAW(match, RMATCH_ONIG);
    }
    if (rm->char_offset) {
        ruby_xfree(rm->char_offset);
        rm->char_offset = NULL;
        rm->char_offset_num_allocated = 0;
    }
}
/* Helpers for carrying a MatchData to another objspace via Ractor#send(move:).  The match's
 * registers are written out to an onig-independent blob so the original malloc'd area can be
 * freed, leaving an empty shell behind, and rebuilt from the blob on the receiving side. */
void *
rb_match_blob_dump(VALUE match, VALUE *regexp_out, VALUE *str_out, int *num_regs_out, bool release_source)
{
    struct RMatch *rm = RMATCH(match);
    int n = rm->num_regs;
    *regexp_out = rm->regexp;
    *str_out = rm->str;
    *num_regs_out = n;

    OnigPosition *blob = ALLOC_N(OnigPosition, n ? 2 * n : 1);
    const OnigPosition *beg = RMATCH_BEG_PTR(match);
    const OnigPosition *end = RMATCH_END_PTR(match);
    for (int i = 0; i < n; i++) {
        blob[2 * i] = beg[i];
        blob[2 * i + 1] = end[i];
    }

    /* A copy leaves the source usable; only a move takes its internals apart. */
    if (release_source) {
        match_reuse(match);
    }
    return blob;
}

VALUE
rb_match_blob_alloc(VALUE klass, int num_regs)
{
    return match_alloc_n(klass, num_regs);
}

void
rb_match_blob_load(VALUE match, VALUE regexp, VALUE str, int num_regs, const void *blob_)
{
    const OnigPosition *blob = blob_;
    struct RMatch *rm = RMATCH(match);
    RB_OBJ_WRITE(match, &rm->str, str);
    RB_OBJ_WRITE(match, &rm->regexp, regexp);

    OnigPosition *beg = ALLOC_N(OnigPosition, num_regs ? num_regs : 1);
    OnigPosition *end = ALLOC_N(OnigPosition, num_regs ? num_regs : 1);
    for (int i = 0; i < num_regs; i++) {
        beg[i] = blob[2 * i];
        end[i] = blob[2 * i + 1];
    }
    match_set_regs(match, num_regs, beg, end);
    ruby_xfree(beg);
    ruby_xfree(end);
}

void
rb_match_blob_free(void *blob)
{
    ruby_xfree(blob);
}

typedef struct {
    rb_len_t byte_pos;
    rb_len_t char_pos;
} pair_t;

static int
pair_byte_cmp(const void *pair1, const void *pair2)
{
    rb_len_t diff = ((pair_t*)pair1)->byte_pos - ((pair_t*)pair2)->byte_pos;
#if SIZEOF_RB_LEN_T > SIZEOF_INT
    return diff ? diff > 0 ? 1 : -1 : 0;
#else
    return (int)diff;
#endif
}

/* A shareable MatchData is read by several Ractors at once, so the offsets are
 * built privately and published with a CAS; char_offset is NULL until then. */
static const struct rmatch_offset *
match_char_offsets(VALUE match)
{
    struct RMatch *rm = RMATCH(match);
    struct rmatch_offset *offsets = RUBY_ATOMIC_PTR_LOAD(rm->char_offset);
    struct rmatch_offset *published;
    int i, num_regs, num_pos;
    rb_len_t c;
    char *s, *p, *q;
    rb_encoding *enc;
    pair_t *pairs;
    VALUE pairs_obj = Qnil;

    if (offsets) return offsets;

    num_regs = RMATCH_NREGS(match);
    enc = rb_enc_get(RMATCH(match)->str);

    if (rb_enc_mbmaxlen(enc) == 1) {
        offsets = ALLOC_N(struct rmatch_offset, num_regs);
        for (i = 0; i < num_regs; i++) {
            offsets[i].beg = RMATCH_BEG(match, i);
            offsets[i].end = RMATCH_END(match, i);
        }
        goto publish;
    }

    pairs = RB_ALLOCV_N(pair_t, pairs_obj, num_regs * 2);
    num_pos = 0;
    for (i = 0; i < num_regs; i++) {
        if (RMATCH_BEG(match, i) < 0)
            continue;
        pairs[num_pos++].byte_pos = RMATCH_BEG(match, i);
        pairs[num_pos++].byte_pos = RMATCH_END(match, i);
    }
    qsort(pairs, num_pos, sizeof(pair_t), pair_byte_cmp);

    s = p = RSTRING_PTR(RMATCH(match)->str);
    c = 0;
    for (i = 0; i < num_pos; i++) {
        q = s + pairs[i].byte_pos;
        c += rb_enc_strlen(p, q, enc);
        pairs[i].char_pos = c;
        p = q;
    }

    offsets = ALLOC_N(struct rmatch_offset, num_regs);
    for (i = 0; i < num_regs; i++) {
        pair_t key, *found;
        if (RMATCH_BEG(match, i) < 0) {
            offsets[i].beg = -1;
            offsets[i].end = -1;
            continue;
        }

        key.byte_pos = RMATCH_BEG(match, i);
        found = bsearch(&key, pairs, num_pos, sizeof(pair_t), pair_byte_cmp);
        offsets[i].beg = found->char_pos;

        key.byte_pos = RMATCH_END(match, i);
        found = bsearch(&key, pairs, num_pos, sizeof(pair_t), pair_byte_cmp);
        offsets[i].end = found->char_pos;
    }

    RB_ALLOCV_END(pairs_obj);

  publish:
    published = RUBY_ATOMIC_PTR_CAS(rm->char_offset, NULL, offsets);
    if (published) {
        SIZED_FREE_N(offsets, num_regs);
        return published;
    }
    rm->char_offset_num_allocated = num_regs;
    return offsets;
}

static VALUE
match_check(VALUE match)
{
    if (!RMATCH(match)->regexp) {
        rb_raise(rb_eTypeError, "uninitialized MatchData");
    }
    return match;
}

/* :nodoc: */
VALUE
rb_match_init_copy(VALUE obj, VALUE orig)
{
    struct RMatch *rm = RMATCH(obj);

    if (!OBJ_INIT_COPY(obj, orig)) return obj;

    RB_OBJ_WRITE(obj, &rm->str, RMATCH(orig)->str);
    RB_OBJ_WRITE(obj, &rm->regexp, RMATCH(orig)->regexp);

    match_set_regs(obj, RMATCH_NREGS(orig), RMATCH_BEG_PTR(orig), RMATCH_END_PTR(orig));

    const struct rmatch_offset *orig_offsets = RUBY_ATOMIC_PTR_LOAD(RMATCH(orig)->char_offset);
    if (orig_offsets) {
        if (rm->char_offset_num_allocated < rm->num_regs) {
            SIZED_REALLOC_N(rm->char_offset, struct rmatch_offset, rm->num_regs, rm->char_offset_num_allocated);
            rm->char_offset_num_allocated = rm->num_regs;
        }
        MEMCPY(rm->char_offset, orig_offsets, struct rmatch_offset, rm->num_regs);
        RB_GC_GUARD(orig);
    }

    return obj;
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    regexp -> regexp
 *
 *  Returns the Regexp that produced the match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.regexp
 *  # => /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  ```
 *
 */

static VALUE
match_regexp(VALUE match)
{
    VALUE regexp;
    match_check(match);
    regexp = RMATCH(match)->regexp;
    if (NIL_P(regexp)) {
        VALUE str = rb_reg_nth_match(0, match);
        regexp = rb_reg_regcomp(rb_reg_quote(str));
        if (RB_OBJ_SHAREABLE_P(match)) {
            return regexp;
        }
        RB_OBJ_WRITE(match, &RMATCH(match)->regexp, regexp);
    }
    return regexp;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *   names -> array_of_strings
 *
 *  Returns an array containing the capture names:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.names # => ["year", "month", "day"]
 *  ```
 *
 */

static VALUE
match_names(VALUE match)
{
    match_check(match);
    if (NIL_P(RMATCH(match)->regexp))
        return rb_ary_new_capa(0);
    return rb_reg_names(RMATCH(match)->regexp);
}

/*
 *  :markup: markdown

 *  call-seq:
 *    size -> integer
 *
 *  Returns size of the match array:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.size # => 4
 *  ```
 *
 */

static VALUE
match_size(VALUE match)
{
    match_check(match);
    return INT2FIX(RMATCH_NREGS(match));
}

static int match_name_to_backref_number(VALUE match, VALUE name);
NORETURN(static void name_to_backref_error(VALUE name));

static void
name_to_backref_error(VALUE name)
{
    rb_raise(rb_eIndexError, "undefined group name reference: % "PRIsVALUE,
             name);
}

static void
backref_number_check(VALUE match, int i)
{
    if (i < 0 || RMATCH_NREGS(match) <= i)
        rb_raise(rb_eIndexError, "index %d out of matches", i);
}

static int
match_backref_number(VALUE match, VALUE backref)
{
    int num;

    match_check(match);
    if (SYMBOL_P(backref)) {
        backref = rb_sym2str(backref);
    }
    else if (!RB_TYPE_P(backref, T_STRING)) {
        return NUM2INT(backref);
    }

    num = match_name_to_backref_number(match, backref);

    if (num < 1) {
        name_to_backref_error(backref);
    }

    return num;
}

int
rb_reg_backref_number(VALUE match, VALUE backref)
{
    return match_backref_number(match, backref);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    offset(n) -> [begin_offset, end_offset]
 *    offset(name) -> [begin_offset, end_offset]
 *
 *  Returns the offsets (in characters) of the beginning (#begin value)
 *  and end (#end value) of the specified match.
 *
 *  With non-negative integer argument `n` given,
 *  returns the character offsets for the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0]        # => "2026-12-25"
 *  match.offset(0) # => [0, 10]
 *  match[2]        # => "12"
 *  match.offset(2) # => [5, 7]
 *  match.offset(4) # Raises IndexError: index 4 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[0]        # => "んにち"
 *  match.offset(0) # => [1, 4]
 *  match[2]        # => "に"
 *  match.offset(2) # => [2, 3]
 *  match.offset(4) # Raises IndexError: index 4 out of matches.
 *  ```
 *
 *  With string or symbol argument `name` given,
 *  returns the offsets for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:year]          # => "2026"
 *  match.offset(:year)   # => [0, 4]
 *  match['day']          # => "25"
 *  match.offset('day')   # => [8, 10]
 *  match.offset(:nosuch) # Raises IndexError: undefined group name reference: nosuch.
 *  ```
 *
 */

static VALUE
match_offset(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return rb_assoc_new(Qnil, Qnil);

    const struct rmatch_offset *ofs = &match_char_offsets(match)[i];
    return rb_assoc_new(LEN2NUM(ofs->beg), LEN2NUM(ofs->end));
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *     byteoffset(object) -> [bytebegin, byteend]
 *
 *  Returns the offsets (in bytes) of the beginning and end of the specified match.
 *
 *  With argument `object` given as a non-negative integer argument `n` given,
 *  returns the offsets of the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[1]             # => "2026"
 *  match.byteoffset(1)  # => [0, 4]
 *  match[3]             # => "25"
 *  match.byteoffset(3)  # => [8, 10]
 *  match.byteoffset(10) # Raises IndexError: index 10 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[1]            # => "ん"
 *  match.byteoffset(1) # => [3, 6] # Byte offsets.
 *  match.offset(1)     # => [1, 2] # Character offsets.
 *  ```
 *
 *  With argument `object` given as a string or symbol argument `name`,
 *  returns the offsets of the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:year]            # => "2026"
 *  match.byteoffset(:year) # => [0, 4]
 *  match.byteoffset('day') # => [8, 10]
 *  ```
 *
 *
 *  Related: MatchData#offset.
 *
 */

static VALUE
match_byteoffset(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return rb_assoc_new(Qnil, Qnil);
    return rb_assoc_new(LEN2NUM(RMATCH_BEG(match, i)), LEN2NUM(RMATCH_END(match, i)));
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    bytebegin(n) -> integer
 *    bytebegin(name) -> integer
 *
 *  Returns the offset (in bytes) of the beginning of the specified match.
 *
 *  With non-negative integer argument `n` given,
 *  returns the offset of the beginning of the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0]            # => "2026-12-25"
 *  match.bytebegin(0)  # => 0
 *  match[2]            # => "12"
 *  match.bytebegin(2)  # => 5
 *  match.bytebegin(20) # Raises IndexError: index 20 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[2]           # => "に"
 *  match.bytebegin(2) # => 6  # Byte offset.
 *  match.begin(2)     # => 2  # Character offset.
 *  ```
 *
 *  With string or symbol argument `name` given,
 *  returns the offset of the beginning for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:month]           # => "12"
 *  match.bytebegin(:month) # => 5
 *  match.bytebegin('day')  # => 8
 *  ```
 *
 *  Related: MatchData#begin.
 *
 */

static VALUE
match_bytebegin(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return Qnil;
    return LEN2NUM(RMATCH_BEG(match, i));
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    byteend(n) -> integer
 *    byteend(name) -> integer
 *
 *  Returns the offset (in bytes) of the end of the specified match.
 *
 *  When non-negative integer argument `n` is given,
 *  returns the offset of the end of the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[1]         # => "2026"
 *  match.byteend(1) # => 4
 *  match[3]         # => "25"
 *  match.byteend(3) # => 10
 *  match.byteend(4) # Raises IndexError: index 4 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[1]         # => "ん"
 *  match.byteend(1) # => 6  # Byte offset.
 *  match.end(1)     # => 2  # Character offset.
 *  ```
 *
 *  When string or symbol argument `name` is given,
 *  returns the offset of the end for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:year]         # => "2026"
 *  match.byteend(:year) # => 4
 *  match['day']         # => "25"
 *  match.byteend('day') # => 10
 *  ```
 *
 *  Related: MatchData#bytebegin.
 *
 */

static VALUE
match_byteend(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return Qnil;
    return LEN2NUM(RMATCH_END(match, i));
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    begin(n) -> integer
 *    begin(name) -> integer
 *
 *  Returns the offset (in characters) of the beginning of the specified match.
 *
 *  With non-negative integer argument `n` given,
 *  returns the character offset of the beginning of the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0]         # => "2026-12-25"
 *  match.begin(0)   # => 0
 *  match[3]         # => "25"
 *  match.begin(3)   # => 8
 *  match.begin(10)  # Raises IndexError: index 10 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[2]           # => "に"
 *  match.begin(2)     # => 2  # Character offset.
 *  match.bytebegin(2) # => 6  # Byte offset.
 *  ```
 *
 *  With string or symbol argument `name` given,
 *  returns the offset of the beginning for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:year]         # => "2026"
 *  match.begin(:year)   # => 0
 *  match.begin('month') # => 5
 *  ```
 *
 *  Related: MatchData#bytebegin.
 *
 */

static VALUE
match_begin(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return Qnil;

    return LEN2NUM(match_char_offsets(match)[i].beg);
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    end(n) -> integer
 *    end(name) -> integer
 *
 *  Returns the offset (in characters) of the end of the specified match.
 *
 *  With non-negative integer argument `n` given,
 *  returns the character offset of the end of the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0]       # => "2026-12-25"
 *  match.end(0)   # => 10
 *  match[3]       # => "25"
 *  match.end(3)   # => 10
 *  match.end(10)  # Raises IndexError: index 10 out of matches.
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  # => #<MatchData "んにち" 1:"ん" 2:"に" 3:"ち">
 *  match[2]         # => "に"
 *  match.end(2)     # => 3  # Character offset.
 *  match.byteend(2) # => 9  # Byte offset.
 *  ```
 *
 *  With string or symbol argument `name` given, returns the offset of the end for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[:year]       # => "2026"
 *  match.end(:year)   # => 4
 *  match.end('month') # => 7
 *  ```
 *
 *  Related: MatchData#byteend.
 *
 */

static VALUE
match_end(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return Qnil;

    return LEN2NUM(match_char_offsets(match)[i].end);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    match(n) -> string or nil
 *    match(name) -> string or nil
 *
 *  Returns the matched substring corresponding to the given argument.
 *
 *  With non-negative integer argument `n` given,
 *  returns the matched substring for the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match.match(0) # => "2026-12-25"
 *  match.match(1) # => "2026"
 *  match.match(2) # => "12"
 *  match.match(3) # => "25"
 *  match.match(4) # Raises IndexError: index 4 out of matches.
 *  ```
 *
 *  Except for `n == 0`, these same values are available
 *  in [Regexp global variables][regexp global variables]:
 *
 *  ```ruby
 *  $0 # Returns the name of the current program.
 *  $1 # => "2026"
 *  $2 # => "12"
 *  $3 # => "25"
 *  $4 # => nil
 *  ```
 *
 *  Returns `nil` for an optional capture that had no match:
 *
 *  ```ruby
 *  match = /(\d+)(?:-(\d+))?/.match('123')
 *  # => #<MatchData "123" 1:"123" 2:nil>
 *  match.match(0) # => "123"
 *  match.match(1) # => "123"
 *  match.match(2) # => nil
 *  ```
 *
 *  With string or symbol argument `name` given,
 *  returns the matched substring for the given name:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.match(:year)   # => "2026"
 *  match.match('day')   # => "25"
 *  match.match(:nosuch) # Raises IndexError: undefined group name reference: nosuch.
 *  ```
 *
 *  Returns `nil` for a named capture that had no match:
 *
 *  ```ruby
 *  match = /(?<year>\d{4})(?:-(?<month>\d{2}))?/.match('2026')
 *  # => #<MatchData "2026" year:"2026" month:nil>
 *  match.match(:year)  # => "2026"
 *  match.match(:month) # => nil
 *  ```
 *
 *  [regexp global variables]: rdoc-ref:Regexp@Global+Variables
 */

static VALUE
match_nth(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    backref_number_check(match, i);

    rb_len_t start = RMATCH_BEG(match, i), end = RMATCH_END(match, i);
    if (start < 0)
        return Qnil;

    return rb_str_subseq(RMATCH(match)->str, start, end - start);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    match_length(n) -> integer
 *    match_length(name) -> integer
 *
 *  Returns the length (in characters) of the matched substring
 *  corresponding to the given argument.
 *
 *  With non-negative integer argument `n` given,
 *  returns the length of the matched substring
 *  for the `n`th match:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match.match_length(0) # => 10
 *  match.match_length(3) # => 2
 *  match.match_length(4) # Raises IndexError: index 4 out of matches.
 *
 *  s = 'こんにちは'        # Four 3-byte characters.
 *  match = /(こん)(に)(ち)/.match(s)
 *  # => #<MatchData "こんにち" 1:"こん" 2:"に" 3:"ち">
 *  match.match_length(0) # => 4
 *  match.match_length(1) # => 2
 *  match.match_length(3) # => 1
 *  match.match_length(4) # Raises IndexError: index 4 out of matches.
 *  ```
 *
 *
 *  With string or symbol argument `name` given,
 *  returns the length of the matched substring
 *  for the named match:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.match_length(:year)   # => 4
 *  match.match_length('day')   # => 2
 *  match.match_length(:nosuch) # Raises IndexError: undefined group name reference: nosuch.
 *  ```
 *
 */

static VALUE
match_nth_length(VALUE match, VALUE n)
{
    int i = match_backref_number(match, n);

    match_check(match);
    backref_number_check(match, i);

    if (RMATCH_BEG(match, i) < 0)
        return Qnil;

    const struct rmatch_offset *const ofs = &match_char_offsets(match)[i];
    return LEN2NUM(ofs->end - ofs->beg);
}

void
rb_match_busy(VALUE match)
{
    if (RB_FL_ABLE(match)) {
        rb_obj_flags_update_atomic(match, MATCH_BUSY, 0);
    }
}

void
rb_match_unbusy(VALUE match)
{
    FL_UNSET(match, MATCH_BUSY);
}

int
rb_match_count(VALUE match)
{
    if (NIL_P(match)) return -1;
    return RMATCH_NREGS(match);
}

static VALUE
match_alloc_or_reuse(VALUE existing, int num_regs)
{
    /* $~ can hold a Ractor::MovedObject: Ractor#send(move: true) hollows the
     * MatchData out in place and the husk keeps the old RMatch body, so its capa
     * still reads as reusable.  Reusing it would write RMatch fields into a frozen
     * T_OBJECT, so check the type before trusting the body. */
    if (!NIL_P(existing) &&
        RB_TYPE_P(existing, T_MATCH) &&
        !FL_TEST(existing, MATCH_BUSY) &&
        RMATCH(existing)->capa >= num_regs * 2) {
        match_reuse(existing);
        return existing;
    }
    return match_alloc_n(rb_cMatch, num_regs);
}

static void
match_set_string(VALUE m, VALUE string, rb_len_t pos, rb_len_t len)
{
    struct RMatch *match = (struct RMatch *)m;

    RB_OBJ_WRITE(match, &match->str, string);
    RB_OBJ_WRITE(match, &match->regexp, Qnil);
    OnigPosition beg = pos, end = pos + len;
    match_set_regs(m, 1, &beg, &end);
}

VALUE
rb_backref_set_string(VALUE string, rb_len_t pos, rb_len_t len)
{
    VALUE match = match_alloc_or_reuse(rb_backref_get(), 1);
    match_set_string(match, string, pos, len);
    rb_backref_set(match);
    return match;
}

/*
 *  call-seq:
 *    fixed_encoding?   -> true or false
 *
 *  Returns +false+ if +self+ is applicable to
 *  a string with any ASCII-compatible encoding;
 *  otherwise returns +true+:
 *
 *    r = /a/                                          # => /a/
 *    r.fixed_encoding?                               # => false
 *    r.match?("\u{6666} a")                          # => true
 *    r.match?("\xa1\xa2 a".force_encoding("euc-jp")) # => true
 *    r.match?("abc".force_encoding("euc-jp"))        # => true
 *
 *    r = /a/u                                        # => /a/
 *    r.fixed_encoding?                               # => true
 *    r.match?("\u{6666} a")                          # => true
 *    r.match?("\xa1\xa2".force_encoding("euc-jp"))   # Raises exception.
 *    r.match?("abc".force_encoding("euc-jp"))        # => true
 *
 *    r = /\u{6666}/                                  # => /\u{6666}/
 *    r.fixed_encoding?                               # => true
 *    r.encoding                                      # => #<Encoding:UTF-8>
 *    r.match?("\u{6666} a")                          # => true
 *    r.match?("\xa1\xa2".force_encoding("euc-jp"))   # Raises exception.
 *    r.match?("abc".force_encoding("euc-jp"))        # => false
 *
 */

static VALUE
rb_reg_fixed_encoding_p(VALUE re)
{
    return RBOOL(FL_TEST(re, KCODE_FIXED));
}

NORETURN(static void reg_enc_error(VALUE re, VALUE str));

static void
reg_enc_error(VALUE re, VALUE str)
{
    rb_raise(rb_eEncCompatError,
             "incompatible encoding regexp match (%s regexp with %s string)",
             rb_enc_inspect_name(rb_enc_get(re)),
             rb_enc_inspect_name(rb_enc_get(str)));
}

static rb_encoding*
rb_reg_prepare_enc(VALUE re, VALUE str, int warn)
{
    rb_encoding *enc = 0;
    int cr = rb_enc_str_coderange(str);

    if (cr == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eArgError,
            "invalid byte sequence in %s",
            rb_enc_name(rb_enc_get(str)));
    }

    rb_reg_check(re);
    enc = rb_enc_get(str);
    if (RREGEXP_PTR(re)->enc == enc) {
    }
    else if (cr == ENC_CODERANGE_7BIT &&
            RREGEXP_PTR(re)->enc == rb_usascii_encoding()) {
        enc = RREGEXP_PTR(re)->enc;
    }
    else if (!rb_enc_asciicompat(enc)) {
        reg_enc_error(re, str);
    }
    else if (rb_reg_fixed_encoding_p(re)) {
        if ((!rb_enc_asciicompat(RREGEXP_PTR(re)->enc) ||
             cr != ENC_CODERANGE_7BIT)) {
            reg_enc_error(re, str);
        }
        enc = RREGEXP_PTR(re)->enc;
    }
    else if (warn && (RBASIC(re)->flags & REG_ENCODING_NONE) &&
        enc != rb_ascii8bit_encoding() &&
        cr != ENC_CODERANGE_7BIT) {
        rb_warn("historical binary regexp match /.../n against %s string",
                rb_enc_name(enc));
    }
    return enc;
}

static regex_t *
reg_find_encoding(struct rb_regexp_variant *variant, rb_encoding *enc)
{
    for (; variant; variant = variant->next) {
        if (variant->reg.enc == enc) return &variant->reg;
    }
    return NULL;
}

/* What of +re+ is for +str+ if reg_prepare_re has no more to do than to choose
 * it and it is compiled by Onigawara, or NULL. */
static inline regex_t *
reg_at_hand(VALUE re, VALUE str)
{
    if (!FL_TEST_RAW(re, RREGEXP_INITIALIZED)) return NULL;
    regex_t *reg = RREGEXP_PTR(re);
    if (!RB_REG_ONIGAWARA_P(reg)) return NULL;
    const int enc = reg->enc->ruby_encoding_index;
    int cr = ENC_CODERANGE(str);
    if (cr == ENC_CODERANGE_UNKNOWN) cr = rb_enc_str_coderange(str);
    if (cr == ENC_CODERANGE_BROKEN) return NULL;
    const int str_enc = ENCODING_GET(str);
    if (enc == str_enc) return reg;
    if (cr == ENC_CODERANGE_7BIT) {
        return enc == rb_usascii_encindex() || (rb_reg_fixed_encoding_p(re) && rb_enc_asciicompat(reg->enc)) ? reg : NULL;
    }
    if ((RBASIC(re)->flags & REG_ENCODING_NONE) && str_enc != rb_ascii8bit_encindex()) return NULL;
    return reg_find_encoding(RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants), rb_enc_from_index(str_enc));
}

static regex_t *
reg_prepare_re(VALUE re, VALUE str, bool caller_owned)
{
    int r;
    OnigErrorInfo einfo;
    VALUE unescaped;
    rb_encoding *fixed_enc = 0;
    rb_encoding *enc = rb_reg_prepare_enc(re, str, 1);

    regex_t *reg = RREGEXP_PTR(re);
    if (reg->enc == enc) return reg;

    struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
    regex_t *cached = reg_find_encoding(head, enc);
    if (cached && !caller_owned) return cached;

    VALUE src_str = RREGEXP_SRC(re);
    const char *pattern = RSTRING_PTR(src_str);

    onig_errmsg_buffer err = "";
    unescaped = rb_reg_preprocess(
        pattern, pattern + RSTRING_LEN(src_str), enc,
        &fixed_enc, err, reg->options, NULL);

    if (NIL_P(unescaped)) {
        rb_raise(rb_eArgError, "regexp preprocess failed: %s", err);
    }

    // inherit the timeout settings
    rb_hrtime_t timelimit = reg->timelimit;

    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(unescaped, ptr, len);

    VALUE warnings = 0;
    regex_t compiled;
    const size_t size = offsetof(struct rb_regexp_variant, reg) + reg_alloc_size();
    struct rb_regexp_variant *variant = xmalloc(size);
    /* frees what it has compiled if it fails */
    r = onig_new_with_source(&compiled, (UChar *)ptr, (UChar *)(ptr + len),
                             reg->options, enc, OnigDefaultSyntax, &einfo, NULL, 0,
                             &warnings, NULL);

    if (r) {
        ruby_xfree_sized(variant, size);
        reg_warn_kept(warnings, NULL, 0);
        onig_error_code_to_str((UChar*)err, r, &einfo);
        rb_reg_raise(err, re);
    }

    RUBY_ASSERT(size == offsetof(struct rb_regexp_variant, reg) + RB_REG_SIZE(&compiled));
    compiled.timelimit = timelimit;
    reg = &variant->reg;
    memcpy(reg, &compiled, RB_REG_SIZE(&compiled));
    if (reg->num_mem != RREGEXP_PTR(re)->num_mem) {
        rb_bug("group count mismatch in the recompiled regexp: %d != %d", reg->num_mem, RREGEXP_PTR(re)->num_mem);
    }

    if (warnings) {
        /* the new pattern is only ours: free it if a warning raises */
        int state;
        rb_protect(reg_warn_kept_i, warnings, &state);
        if (state) {
            onig_free_body(&variant->reg);
            ruby_xfree_sized(variant, size);
            rb_jump_tag(state);
        }
    }

    if (caller_owned) {
        /* onig_free() releases with libc free(), so don't use ALLOC here. */
        reg = malloc(sizeof(regex_t));
        if (!reg) {
            onig_free_body(&variant->reg);
            ruby_xfree_sized(variant, size);
            rb_memerror();
        }
        *reg = compiled;
        ruby_xfree_sized(variant, size);
        RB_GC_GUARD(unescaped);
        return reg;
    }

    /* Published variants are immutable and stay alive with re. Only the head
     * changes; a failed CAS may mean another Ractor compiled this encoding. */
    for (;;) {
        variant->next = head;
        struct rb_regexp_variant *previous = RUBY_ATOMIC_PTR_CAS(RREGEXP(re)->variants, head, variant);
        if (previous == head) break;

        head = previous;
        cached = reg_find_encoding(head, enc);
        if (cached) {
            /* Discard our reg and use the cached version */
            onig_free_body(&variant->reg);
            ruby_xfree_sized(variant, size);
            reg = cached;
            break;
        }
    }

    RB_GC_GUARD(unescaped);
    RB_GC_GUARD(src_str);
    RB_GC_GUARD(re);
    return reg;
}

/* Callers of this public API free the result with onig_free() if it is not
 * RREGEXP_PTR(re), so return a copy and keep variants private. */
regex_t *
rb_reg_prepare_re(VALUE re, VALUE str)
{
    return reg_prepare_re(re, str, true);
}

struct reg_onig_match_call {
    OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args);
    regex_t *reg;
    VALUE str, lock;
    struct re_registers *regs;
    void *args;
    OnigPosition result;
};

static VALUE
reg_onig_match_call(VALUE ptr)
{
    struct reg_onig_match_call *call = (struct reg_onig_match_call *)ptr;
    call->result = call->match(call->reg, call->str, call->regs, call->args);
    return Qnil;
}

static VALUE
reg_onig_match_unlock(VALUE ptr)
{
    struct reg_onig_match_call *call = (struct reg_onig_match_call *)ptr;
    rb_str_try_unlocktmp(call->str, call->lock);
    return Qnil;
}

/* Raises for an error of a match. */
NORETURN(static void reg_onig_match_raise(VALUE re, OnigPosition result));

static void
reg_onig_match_raise(VALUE re, OnigPosition result)
{
    switch (result) {
      case ONIGERR_MEMORY:
        /* e.g. for the match stack or the match cache table */
        rb_memerror();
      case ONIGERR_TIMEOUT:
        rb_raise(rb_eRegexpTimeoutError, "regexp match timeout");
      default: {
        onig_errmsg_buffer err = "";
        onig_error_code_to_str((UChar*)err, (int)result);
        rb_reg_raise(err, re);
      }
    }
}

NOINLINE(static OnigPosition
reg_onig_match_slow(VALUE re, VALUE str,
                    OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                    void *args, struct re_registers *regs));

OnigPosition
rb_reg_onig_match(VALUE re, VALUE str,
                  OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                  void *args, struct re_registers *regs)
{
    regex_t *reg = reg_at_hand(re, str);
    if (!reg || FL_TEST_RAW(str, STR_TMPLOCK)) return reg_onig_match_slow(re, str, match, args, regs);

    const char *const ptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    struct rb_reg_subject subject;
    subject.str = str;
    /* RB_REG_SIZE, but known to the compiler */
    RUBY_ASSERT(RB_REG_ONIGAWARA_P(reg));
    memcpy(&subject.reg, reg, offsetof(regex_t, p));
    subject.reg.options |= RB_REG_SUBJECT_OPTION;
    OnigPosition result = match(&subject.reg, str, regs, args);
    RB_GC_GUARD(re);
    RB_GC_GUARD(str);
    if (RSTRING_PTR(str) != ptr || RSTRING_LEN(str) != len) rb_raise(rb_eRuntimeError, "string modified");
    if (result < ONIG_MISMATCH) reg_onig_match_raise(re, result);
    return result;
}

static OnigPosition
reg_onig_match_slow(VALUE re, VALUE str,
                    OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                    void *args, struct re_registers *regs)
{
    regex_t *reg = reg_prepare_re(re, str, false);

    /* Interrupt checks in the match may run other threads: don't let them
     * modify str.  They may also raise out of the match. */
    const char *const ptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    VALUE lock = 0;
    OnigPosition result;
    if (RB_REG_ONIGAWARA_P(reg) && !FL_TEST_RAW(str, STR_TMPLOCK)) {
        struct rb_reg_subject subject;
        subject.str = str;
        memcpy(&subject.reg, reg, RB_REG_SIZE(reg));
        subject.reg.options |= RB_REG_SUBJECT_OPTION;
        result = match(&subject.reg, str, regs, args);
    }
    else if ((lock = rb_str_try_locktmp(str)) != 0) {
        struct reg_onig_match_call call = {match, reg, str, lock, regs, args, 0};
        rb_ensure(reg_onig_match_call, (VALUE)&call, reg_onig_match_unlock, (VALUE)&call);
        result = call.result;
    }
    else {
        result = match(reg, str, regs, args);
    }

    RB_GC_GUARD(re);
    RB_GC_GUARD(str);
    RB_GC_GUARD(lock);

    /* not locked by this: the owner of the lock may have modified str */
    if (lock != Qtrue && (RSTRING_PTR(str) != ptr || RSTRING_LEN(str) != len)) {
        rb_raise(rb_eRuntimeError, "string modified");
    }
    if (result < ONIG_MISMATCH) reg_onig_match_raise(re, result);
    return result;
}

rb_len_t
rb_reg_adjust_startpos(VALUE re, VALUE str, rb_len_t pos, int reverse)
{
    rb_len_t range;
    rb_encoding *enc;
    UChar *p, *string;

    enc = rb_reg_prepare_enc(re, str, 0);

    if (reverse) {
        range = -pos;
    }
    else {
        range = RSTRING_LEN(str) - pos;
    }

    if (pos > 0 && ONIGENC_MBC_MAXLEN(enc) != 1 && pos < RSTRING_LEN(str)) {
         string = (UChar*)RSTRING_PTR(str);

         if (range > 0) {
              p = onigenc_get_right_adjust_char_head(enc, string, string + pos, string + RSTRING_LEN(str));
         }
         else {
              p = ONIGENC_LEFT_ADJUST_CHAR_HEAD(enc, string, string + pos, string + RSTRING_LEN(str));
         }
         return p - string;
    }

    return pos;
}

struct reg_onig_search_args {
    struct rb_reg_search_cache *cache;
    rb_len_t pos;
    rb_len_t range;
    /* Where rb_reg_onigawara_try stopped, or pos. */
    rb_len_t from;
};

static OnigPosition
reg_onig_search(regex_t *reg, VALUE str, struct re_registers *regs, void *args_ptr)
{
    struct reg_onig_search_args *args = (struct reg_onig_search_args *)args_ptr;
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(str, ptr, len);

#if USE_ONIGAWARA
    struct rb_reg_search_cache *cache = args->cache;
    if ((cache || args->from != args->pos || !regs) && RB_REG_ONIGAWARA_P(reg)) {
        /* A frozen copy keeps the original buffer alive across Ruby callbacks. */
        if (cache && cache->bits && (cache->reg != reg->reserved1 || RSTRING_LEN(cache->subject) != len ||
                            (RSTRING_PTR(cache->subject) != ptr &&
                             (len > 128 || memcmp(RSTRING_PTR(cache->subject), ptr, len) != 0)))) {
            MEMZERO(cache, struct rb_reg_search_cache, 1);
        }
        if (cache) cache->reg = reg->reserved1;
        const UChar *base = (const UChar *)ptr;
        return rb_reg_onigawara_search(reg, base, base + len, base + args->pos, base + args->from, base + args->range,
                                  regs, regs ? ONIG_OPTION_NONE : RB_REG_ANY_PLACE_OPTION, cache);
    }
#endif
    return onig_search(
        reg,
        (UChar *)ptr,
        (UChar *)(ptr + len),
        (UChar *)(ptr + args->pos),
        (UChar *)(ptr + args->range),
        regs,
        ONIG_OPTION_NONE);
}

#if USE_ONIGAWARA
/* The regexp for rb_reg_onigawara_try, or NULL if it cannot be used. */
static inline regex_t *
reg_to_try(VALUE re, VALUE str)
{
    /* It does not check for interrupts, nor for the time, and can take some
     * milliseconds. */
    if (RSTRING_LEN(str) > (1 << 20)) return NULL;
    regex_t *reg = reg_at_hand(re, str);
    if (!reg) return NULL;
    const rb_hrtime_t limit = reg->timelimit ? reg->timelimit : rb_reg_match_time_limit;
    return limit && limit < 20 * RB_HRTIME_PER_MSEC ? NULL : reg;
}

/* Goes on to the next match in +str+, which is from +start+ on. Returns 1 if
 * there is one, 0 if not, or -1 if it is to be searched for otherwise, after
 * $~ is set, as that can raise. It is an empty one only if +empty+ is set. */
int
rb_reg_batch_next(VALUE re, VALUE str, rb_len_t start, struct rb_reg_batch *batch, bool empty)
{
    if (batch->count < 0) return -1;
    if (batch->at + 1 < batch->count) {
        batch->at++;
        return 1;
    }
    if (batch->last) return 0;
    if (batch->wait > 0) {
        batch->wait--;
        return -1;
    }

    regex_t *reg = reg_to_try(re, str);
    const int n = reg ? reg->num_mem + 1 : 0;
    int count = -1;
    if (reg && n <= (int)numberof(batch->beg)) {
        count = rb_reg_onigawara_batch(reg, str, start, batch->beg, batch->end, numberof(batch->beg), empty);
    }
    batch->at = 0;
    batch->nregs = n;
    batch->last = count >= 0 && (count >> 16);
    batch->count = count < 0 ? -1 : count & 0xffff;
    if (batch->count > 0) return 1;
    if (batch->last) return 0;
    /* What takes too long for this once can do so for each match. */
    batch->wait = batch->next_wait;
    batch->next_wait = 2 * batch->next_wait + 1;
    return -1;
}

/* Sets $~ to the current match of +batch+ in the frozen string +subject+. */
VALUE
rb_reg_batch_match(VALUE re, VALUE subject, const struct rb_reg_batch *batch)
{
    const int n = batch->nregs;
    VALUE existing = rb_backref_get();
    VALUE match = match_alloc_or_reuse(existing, n);
    match_set_regs(match, n, &batch->beg[batch->at * n], &batch->end[batch->at * n]);
    if (RMATCH(match)->str != subject) RB_OBJ_WRITE(match, &RMATCH(match)->str, subject);
    if (!RBASIC_CLASS(match)) rb_obj_reveal(match, rb_cMatch);
    if (RMATCH(match)->regexp != re) RB_OBJ_WRITE(match, &RMATCH(match)->regexp, re);
    if (match != existing) rb_backref_set(match);
    return match;
}
#endif

/* returns byte offset. +from+ is where rb_reg_onigawara_try stopped, or -1. */
static rb_len_t
rb_reg_search_set_match(VALUE re, VALUE str, rb_len_t pos, int reverse, int set_backref_str, VALUE *set_match,
                        struct rb_reg_search_cache *cache, rb_len_t from)
{
    rb_len_t len = RSTRING_LEN(str);
    if (pos > len || pos < 0) {
        rb_backref_set(Qnil);
        return -1;
    }

    struct reg_onig_search_args args = {
        .pos = pos,
        .range = reverse ? 0 : len,
        .cache = cache,
        .from = from < 0 ? pos : from,
    };

    rb_reg_check(re);

    /* Stack-backed regs sized to max(num_mem+1, ONIG_NREGION) so
     * onig_region_resize_clear takes its no-op branch. */
    int n = RREGEXP_PTR(re)->num_mem + 1;
    int cap = n < ONIG_NREGION ? ONIG_NREGION : n;
    VALUE regs_buf;
    OnigPosition *buf = ALLOCV_N(OnigPosition, regs_buf, (size_t)cap * 2);
    struct re_registers regs = {
        .allocated = cap,
        .num_regs  = 0,
        .beg = buf,
        .end = buf + cap,
    };

    OnigPosition result = ONIGERR_INVALID_ARGUMENT;
#if USE_ONIGAWARA
    regex_t *reg = from >= 0 || reverse || (cache && cache->bits) ? NULL : reg_to_try(re, str);
    if (reg) {
        regs.num_regs = n;
        /* onig_region_clear, with a constant size for most regexps. */
        if (cap == ONIG_NREGION) memset(buf, 0xff, sizeof(OnigPosition) * 2 * ONIG_NREGION);
        else memset(buf, 0xff, sizeof(OnigPosition) * 2 * cap);
        result = rb_reg_onigawara_try(reg, str, &args.from, &regs);
    }
#endif
    if (result == ONIGERR_INVALID_ARGUMENT) {
        result = rb_reg_onig_match(re, str, reg_onig_search, &args, &regs);
    }

    if (result == ONIG_MISMATCH) {
        ALLOCV_END(regs_buf);
        rb_backref_set(Qnil);
        return ONIG_MISMATCH;
    }

    VALUE existing = (set_match && !NIL_P(*set_match)) ? *set_match : rb_backref_get();
    VALUE match = match_alloc_or_reuse(existing, regs.num_regs);

    match_set_regs(match, regs.num_regs, regs.beg, regs.end);
    ALLOCV_END(regs_buf);

    if (set_backref_str) {
        RB_OBJ_WRITE(match, &RMATCH(match)->str, rb_str_new4(str));
        if (!RBASIC_CLASS(match)) rb_obj_reveal(match, rb_cMatch);
    }
    else if (!RMATCH(match)->str) {
        /* Note that a MatchData object with RMATCH(match)->str == 0 is incomplete!
         * We need to hide the object from ObjectSpace.each_object.
         * https://bugs.ruby-lang.org/issues/19159
         */
        rb_obj_hide(match);
    }

    if (RMATCH(match)->regexp != re) RB_OBJ_WRITE(match, &RMATCH(match)->regexp, re);
    rb_backref_set(match);
    if (set_match) *set_match = match;

#if USE_ONIGAWARA
    if (cache && cache->size && !cache->bits) {
        cache->subject = set_backref_str ? RMATCH(match)->str : rb_str_new_frozen(str);
        cache->bits = rb_str_tmp_new((rb_len_t)cache->size);
        memset(RSTRING_PTR(cache->bits), 0, cache->size);
    }
#endif
    return result;
}

rb_len_t
rb_reg_search0(VALUE re, VALUE str, rb_len_t pos, int reverse, int set_backref_str, VALUE *match,
               struct rb_reg_search_cache *cache)
{
    return rb_reg_search_set_match(re, str, pos, reverse, set_backref_str, match, cache, -1);
}

rb_len_t
rb_reg_search(VALUE re, VALUE str, rb_len_t pos, int reverse)
{
    return rb_reg_search_set_match(re, str, pos, reverse, 1, NULL, NULL, -1);
}

static OnigPosition
reg_onig_match(regex_t *reg, VALUE str, struct re_registers *regs, void *_)
{
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(str, ptr, len);

    return onig_match(
        reg,
        (UChar *)ptr,
        (UChar *)(ptr + len),
        (UChar *)ptr,
        regs,
        ONIG_OPTION_NONE);
}

bool
rb_reg_start_with_p(VALUE re, VALUE str)
{
    rb_reg_check(re);

    int n = RREGEXP_PTR(re)->num_mem + 1;
    int cap = n < ONIG_NREGION ? ONIG_NREGION : n;
    VALUE regs_buf;
    OnigPosition *buf = ALLOCV_N(OnigPosition, regs_buf, (size_t)cap * 2);
    struct re_registers regs = {
        .allocated = cap,
        .num_regs  = 0,
        .beg = buf,
        .end = buf + cap,
    };

    if (rb_reg_onig_match(re, str, reg_onig_match, NULL, &regs) == ONIG_MISMATCH) {
        ALLOCV_END(regs_buf);
        rb_backref_set(Qnil);
        return false;
    }

    VALUE match = match_alloc_or_reuse(rb_backref_get(), regs.num_regs);
    match_set_regs(match, regs.num_regs, regs.beg, regs.end);
    ALLOCV_END(regs_buf);

    RB_OBJ_WRITE(match, &RMATCH(match)->str, rb_str_new4(str));
    rb_obj_reveal(match, rb_cMatch);
    RB_OBJ_WRITE(match, &RMATCH(match)->regexp, re);
    rb_backref_set(match);

    return true;
}

VALUE
rb_reg_nth_defined(int nth, VALUE match)
{
    if (NIL_P(match)) return Qnil;
    match_check(match);
    int num_regs = RMATCH_NREGS(match);
    if (nth >= num_regs) {
        return Qnil;
    }
    if (nth < 0) {
        nth += num_regs;
        if (nth <= 0) return Qnil;
    }
    return RBOOL(RMATCH_BEG(match, nth) != -1);
}

VALUE
rb_reg_nth_match(int nth, VALUE match)
{
    VALUE str;
    rb_len_t start, end, len;

    if (NIL_P(match)) return Qnil;
    match_check(match);
    int num_regs = RMATCH_NREGS(match);
    if (nth >= num_regs) {
        return Qnil;
    }
    if (nth < 0) {
        nth += num_regs;
        if (nth <= 0) return Qnil;
    }
    start = RMATCH_BEG(match, nth);
    if (start == -1) return Qnil;
    end = RMATCH_END(match, nth);
    len = end - start;
    str = rb_str_subseq(RMATCH(match)->str, start, len);
    return str;
}

VALUE
rb_reg_last_match(VALUE match)
{
    return rb_reg_nth_match(0, match);
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    pre_match -> string
 *
 *  Returns the substring of the target string that precedes the matched substring;
 *  equivalent to [Regexp global variable][regexp global variable] <tt>$`</tt>:
 *
 *  ```ruby
 *  match = /\d+/.match('foo 123 bar 456')
 *  # => #<MatchData "123">
 *  match.match(0)  # => "123"
 *  match.pre_match # => "foo "
 *  ```
 *
 *  [regexp global variable]: rdoc-ref:Regexp@Global+Variables
 */

VALUE
rb_reg_match_pre(VALUE match)
{
    VALUE str;

    if (NIL_P(match)) return Qnil;
    match_check(match);
    if (RMATCH_BEG(match, 0) == -1) return Qnil;
    str = rb_str_subseq(RMATCH(match)->str, 0, RMATCH_BEG(match, 0));
    return str;
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    post_match -> string
 *
 *  Returns the substring of the target string that follows the matched substring;
 *  equivalent to [Regexp global variable][regexp global variable] `$'`:
 *
 *  ```ruby
 *  match = /\d+/.match('foo 123 bar 456')
 *  # => #<MatchData "123">
 *  match.match(0)   # => "123"
 *  match.post_match # => " bar 456"
 *  ```
 *
 *  [regexp global variable]: rdoc-ref:Regexp@Global+Variables
 */

VALUE
rb_reg_match_post(VALUE match)
{
    VALUE str;
    rb_len_t pos;

    if (NIL_P(match)) return Qnil;
    match_check(match);
    if (RMATCH_BEG(match, 0) == -1) return Qnil;
    str = RMATCH(match)->str;
    pos = RMATCH_END(match, 0);
    str = rb_str_subseq(str, pos, RSTRING_LEN(str) - pos);
    return str;
}

static int
match_last_index(VALUE match)
{
    int i;

    if (NIL_P(match)) return -1;
    match_check(match);
    if (RMATCH_BEG(match, 0) == -1) return -1;

    for (i = RMATCH_NREGS(match) - 1; RMATCH_BEG(match, i) == -1 && i > 0; i--)
        ;
    return i;
}

VALUE
rb_reg_match_last(VALUE match)
{
    int i = match_last_index(match);
    if (i <= 0) return Qnil;
    rb_len_t start = RMATCH_BEG(match, i);
    return rb_str_subseq(RMATCH(match)->str, start, RMATCH_END(match, i) - start);
}

VALUE
rb_reg_last_defined(VALUE match)
{
    int i = match_last_index(match);
    if (i < 0) return Qnil;
    return RBOOL(i);
}

static VALUE
last_match_getter(ID _x, VALUE *_y)
{
    return rb_reg_last_match(rb_backref_get());
}

static VALUE
prematch_getter(ID _x, VALUE *_y)
{
    return rb_reg_match_pre(rb_backref_get());
}

static VALUE
postmatch_getter(ID _x, VALUE *_y)
{
    return rb_reg_match_post(rb_backref_get());
}

static VALUE
last_paren_match_getter(ID _x, VALUE *_y)
{
    return rb_reg_match_last(rb_backref_get());
}

static VALUE
match_array(VALUE match, int start)
{
    VALUE ary;
    VALUE target;
    int i;

    match_check(match);
    int num_regs = RMATCH_NREGS(match);
    ary = rb_ary_new2(num_regs);
    target = RMATCH(match)->str;

    for (i = start; i < num_regs; i++) {
        rb_len_t beg = RMATCH_BEG(match, i);
        if (beg == -1) {
            rb_ary_push(ary, Qnil);
        }
        else {
            VALUE str = rb_str_subseq(target, beg, RMATCH_END(match, i) - beg);
            rb_ary_push(ary, str);
        }
    }
    return ary;
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    to_a -> array
 *
 *  Returns the array of matched substrings:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.to_a # => ["2026-12-25", "2026", "12", "25"]
 *  ```
 *
 */

static VALUE
match_to_a(VALUE match)
{
    return match_array(match, 0);
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    captures -> array
 *
 *  Returns an array of the captured substrings,
 *  including all except the entire matched substring:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.captures # => ["2026", "12", "25"]
 *  match[1..]     # => ["2026", "12", "25"]  # Included in array.
 *  match[0]       # => "2026-12-25"          # Not included in array.
 *  ```
 *
 *  Related: MatchData.to_a.
 *
 */
static VALUE
match_captures(VALUE match)
{
    return match_array(match, 1);
}

static int
name_to_backref_number(const struct re_registers *regs, VALUE regexp, const char* name, const char* name_end)
{
    if (NIL_P(regexp)) return -1;
    return onig_name_to_backref_number(RREGEXP_PTR(regexp),
        (const unsigned char *)name, (const unsigned char *)name_end, regs);
}

#define NAME_TO_NUMBER(regs, re, name, name_ptr, name_end)	\
    (NIL_P(re) ? 0 : \
     !rb_enc_compatible(RREGEXP_SRC(re), (name)) ? 0 : \
     name_to_backref_number((regs), (re), (name_ptr), (name_end)))

static int
match_name_to_backref_number(VALUE match, VALUE name)
{
    VALUE regexp = RMATCH(match)->regexp;
    if (NIL_P(regexp)) return -1;

    int *nums;
    int n = onig_name_to_group_numbers(RREGEXP_PTR(regexp),
        (const unsigned char *)RSTRING_PTR(name),
        (const unsigned char *)RSTRING_END(name), &nums);
    if (n < 0) return n;
    if (n == 0) return ONIGERR_PARSER_BUG;
    if (n == 1) return nums[0];
    for (int i = n - 1; i >= 0; i--) {
        if (RMATCH_BEG(match, nums[i]) != ONIG_REGION_NOTPOS)
            return nums[i];
    }
    return nums[n - 1];
}

static int
namev_to_backref_number(VALUE match, VALUE name)
{
    int num;

    if (SYMBOL_P(name)) {
        name = rb_sym2str(name);
    }
    else if (!RB_TYPE_P(name, T_STRING)) {
        return -1;
    }

    VALUE re = RMATCH(match)->regexp;
    if (NIL_P(re) || !rb_enc_compatible(RREGEXP_SRC(re), name)) {
        num = 0;
    }
    else {
        num = match_name_to_backref_number(match, name);
    }
    if (num < 1) {
        name_to_backref_error(name);
    }
    return num;
}

static VALUE
match_ary_subseq(VALUE match, rb_len_t beg, rb_len_t len, VALUE result)
{
    rb_len_t olen = RMATCH_NREGS(match);
    rb_len_t j, end = olen < beg+len ? olen : beg+len;
    if (NIL_P(result)) result = rb_ary_new_capa(len);
    if (len == 0) return result;

    for (j = beg; j < end; j++) {
        rb_ary_push(result, rb_reg_nth_match((int)j, match));
    }
    if (beg + len > j) {
        /* values_at passes a result that already has elements, so
         * adding the padding to its length can overflow. */
        const rb_len_t rest = beg + len - j;
        if (rest > RB_LEN_MAX - RARRAY_LEN(result)) {
            rb_raise(rb_eIndexError, "index %"PRIdLEN" too big",
                     beg + len - 1);
        }
        rb_ary_resize(result, RARRAY_LEN(result) + rest);
    }
    return result;
}

static VALUE
match_ary_aref(VALUE match, VALUE idx, VALUE result)
{
    rb_len_t beg, len;
    int num_regs = RMATCH_NREGS(match);

    /* check if idx is Range */
    switch (rb_range_beg_len(idx, &beg, &len, (rb_len_t)num_regs, !NIL_P(result))) {
      case Qfalse:
        if (NIL_P(result)) return rb_reg_nth_match(NUM2INT(idx), match);
        rb_ary_push(result, rb_reg_nth_match(NUM2INT(idx), match));
        return result;
      case Qnil:
        return Qnil;
      default:
        return match_ary_subseq(match, beg, len, result);
    }
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    self[n] -> string or nil
 *    self[n, size] -> string or array
 *    self[name] -> string or nil
 *    self[range] -> array or nil
 *
 *  With only integer argument `n` given,
 *  returns the matched substring at offset `n`:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0]  # => "2026-12-25"  # Entire matched string.
 *  match[1]  # => "2026"        # First matched substring.
 *  match[2]  # => "12"          # Second matched substring.
 *  match[3]  # => "25"          # Third matched substring.
 *  match[4]  # => nil           # No more matches.
 *  match[-1] # => "25"          # For negative offset, counts backwards.
 *  ```
 *
 *  With integer arguments `n` and `size` given,
 *  returns `size` matched substrings beginning at offset `n`:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0, 1]  # => ["2026-12-25"]
 *  match[0, 4]  # => ["2026-12-25", "2026", "12", "25"]
 *  match[0, 10] # => ["2026-12-25", "2026", "12", "25"]
 *  match[-3, 2] # => ["2026", "12"]
 *  match[0, 0]  # => []
 *  ```
 *
 *  With string or symbol argument `name` given,
 *  returns the named matched substring:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = regexp.match('2026-10-27')
 *  # => #<MatchData "2026-10-27" year:"2026" month:"10" day:"27">
 *  match[:year]    # => "2026"
 *  match['day']    # => "27"
 *  match[:nosuch]  # Raises IndexError : undefined group name reference: nosuch.
 *  ```
 *
 *  If multiple captures have the same name, returns matched substring for the last one.
 *
 *  With [bounded range][bounded range] argument `range` given,
 *  returns an array of matched substrings:
 *
 *  ```
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match[0..2]  # => ["2026-12-25", "2026", "12"]
 *  match[0..10] # => ["2026-12-25", "2026", "12", "25"]
 *  match[0..-3] # => ["2026-12-25", "2026"]
 *  match[-3..2] # => ["2026", "12"]
 *  ```
 *
 *  With [beginless range][beginless range] argument `range` given,
 *  returns an array of matched substrings:
 *
 *  ```ruby
 *  match[..0]  # => ["2026-12-25"]
 *  match[..1]  # => ["2026-12-25", "2026"]
 *  match[..10] # => ["2026-12-25", "2026", "12", "25"]
 *  ```
 *
 *  With [endless range][endless range] argument `range` given,
 *  returns an array of matched substrings:
 *
 *  ```ruby
 *  match[0..]  # => ["2026-12-25", "2026", "12", "25"]
 *  match[2..]  # => ["12", "25"]
 *  match[10..] # => nil
 *  ```
 *
 *  With [unbounded range][unbounded range] argument `range` given,
 *  returns an array of all matched substrings:
 *
 *  ```ruby
 *  match[nil..nil] # => ["2026-12-25", "2026", "12", "25"]
 *  ```
 *
 *  [bounded range]: rdoc-ref:Range@Bounded+Ranges
 *  [beginless range]: rdoc-ref:Range@Beginless+Ranges
 *  [endless range]: rdoc-ref:Range@Endless+Ranges
 *  [unbounded range]: rdoc-ref:Range@Unbounded+Ranges
 *
 */

static VALUE
match_aref(int argc, VALUE *argv, VALUE match)
{
    VALUE idx, length;

    match_check(match);
    rb_scan_args(argc, argv, "11", &idx, &length);

    if (NIL_P(length)) {
        if (FIXNUM_P(idx)) {
            return rb_reg_nth_match(FIX2INT(idx), match);
        }
        else {
            int num = namev_to_backref_number(match, idx);
            if (num >= 0) {
                return rb_reg_nth_match(num, match);
            }
            else {
                return match_ary_aref(match, idx, Qnil);
            }
        }
    }
    else {
        rb_len_t beg = NUM2LEN(idx);
        rb_len_t len = NUM2LEN(length);
        rb_len_t num_regs = RMATCH_NREGS(match);
        if (len < 0) {
            return Qnil;
        }
        if (beg < 0) {
            beg += num_regs;
            if (beg < 0) return Qnil;
        }
        else if (beg > num_regs) {
            return Qnil;
        }
        if (len > num_regs - beg) {
            len = num_regs - beg;
        }
        return match_ary_subseq(match, beg, len, Qnil);
    }
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    values_at(*indexes) -> array
 *
 *  Returns an array of matched substrings as specified by the given `indexes`,
 *  which may be any mixture of integers, names, and ranges.
 *
 *  For each integer index `n`,
 *  includes the `n`th matched substring:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.values_at(3, 1, 2, 0) # => ["25", "2026", "12", "2026-12-25"]
 *  ```
 *
 *  For negative `n`, counts backwards in the array of matched substrings:
 *
 *  ```ruby
 *  match.values_at(3, -1) # => ["25", "25"]
 *  ```
 *
 *  For `n` out of range, returns `nil`:
 *
 *  ```ruby
 *  match.values_at(4, -4) # => [nil, nil]
 *  ```
 *
 *  For each string or symbol index `name`,
 *  includes the matched substring for that `name`:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.values_at(:day, 'year') # => ["25", "2026"]
 *  match.values_at(:nosuch)      # Raises IndexError: undefined group name reference: nosuch.
 *  ```
 *
 *  For a Range index `range`,
 *  returns the matched substrings for the indexes covered by that `range`:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.values_at(1..2)  # => ["2026", "12"]
 *  match.values_at(1...3) # => ["2026", "12"]
 *  ```
 *
 *  For positive range value out-of-range, fills with `nil`:
 *
 *  ```ruby
 *  match.values_at(1..5) # => ["2026", "12", "25", nil, nil]
 *  ```
 *
 *  For negative range value, counts backwards in the array of matched substrings:
 *
 *  ```ruby
 *  match.values_at(-3..-1) # => ["2026", "12", "25"]
 *  match.values_at(-5..-1) # Raises RangeError: -5..-1 out of range.
 *  ```
 *
 *  Mixed-type indexes:
 *
 *  ```ruby
 *  match.values_at(:year, 1, :month, 2, :day, 3, 0..3)
 *  # => ["2026", "2026", "12", "12", "25", "25", "2026-12-25", "2026", "12", "25"]
 *  ```
 *
 */

static VALUE
match_values_at(int argc, VALUE *argv, VALUE match)
{
    VALUE result;
    int i;

    match_check(match);
    result = rb_ary_new2(argc);

    for (i=0; i<argc; i++) {
        if (FIXNUM_P(argv[i])) {
            rb_ary_push(result, rb_reg_nth_match(FIX2INT(argv[i]), match));
        }
        else {
            int num = namev_to_backref_number(match, argv[i]);
            if (num >= 0) {
                rb_ary_push(result, rb_reg_nth_match(num, match));
            }
            else {
                match_ary_aref(match, argv[i], result);
            }
        }
    }
    return result;
}


/*
 *  :markup: markdown
 *
 *  call-seq:
 *    to_s -> string
 *
 *  Returns the matched substring;
 *  equivalent to #match(0):
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.to_s # => "2026-12-25"
 *  ```
 *
 */

static VALUE
match_to_s(VALUE match)
{
    VALUE str = rb_reg_last_match(match_check(match));

    if (NIL_P(str)) str = rb_str_new(0,0);
    return str;
}

struct named_captures_data {
    VALUE hash;
    VALUE match;
    int symbolize;
};

static int
match_named_captures_iter(const OnigUChar *name, const OnigUChar *name_end,
        int back_num, int *back_refs, OnigRegex regex, void *arg)
{
    struct named_captures_data *data = arg;
    VALUE hash = data->hash;
    VALUE match = data->match;

    VALUE key = rb_enc_str_new((const char *)name, name_end-name, regex->enc);

    if (data->symbolize) {
        key = rb_str_intern(key);
    }

    VALUE value;

    int i;
    int found = 0;

    for (i = 0; i < back_num; i++) {
        value = rb_reg_nth_match(back_refs[i], match);
        if (RTEST(value)) {
            rb_hash_aset(hash, key, value);
            found = 1;
        }
    }

    if (found == 0) {
        rb_hash_aset(hash, key, Qnil);
    }

    return 0;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    named_captures(symbolize_names: false) -> hash
 *
 *  Returns a hash of capture names and values:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.named_captures # => {"year" => "2026", "month" => "12", "day" => "25"}
 *  ```
 *
 *  With keyword argument `symbolize_names` given as `true`,
 *  returns hash keys as symbols:
 *
 *  ```ruby
 *  match.named_captures(symbolize_names: true)
 *  # => {year: "2026", month: "12", day: "25"}
 *  ```
 *
 *  Returns a `nil` hash value for a name that captured nothing:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})?/
 *  # => /(?<year>\d{4})-(?<month>\d{2})?/
 *  match = '2026-'.match(regexp)
 *  # => #<MatchData "2026-" year:"2026" month:nil>
 *  match.named_captures # => {"year" => "2026", "month" => nil}
 *  ```
 *
 */

static VALUE
match_named_captures(int argc, VALUE *argv, VALUE match)
{
    VALUE hash;

    match_check(match);
    if (NIL_P(RMATCH(match)->regexp))
        return rb_hash_new();

    VALUE opt;
    int symbolize_names = 0;

    rb_scan_args(argc, argv, "0:", &opt);

    if (!NIL_P(opt)) {
        static ID keyword_ids[1];

        VALUE symbolize_names_val;

        if (!keyword_ids[0]) {
            keyword_ids[0] = rb_intern_const("symbolize_names");
        }
        rb_get_kwargs(opt, keyword_ids, 0, 1, &symbolize_names_val);
        if (!UNDEF_P(symbolize_names_val) && RTEST(symbolize_names_val)) {
            symbolize_names = 1;
        }
    }

    hash = rb_hash_new();
    struct named_captures_data data = { hash, match, symbolize_names };

    onig_foreach_name(RREGEXP_PTR(RMATCH(match)->regexp), match_named_captures_iter, &data);

    return hash;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    deconstruct_keys(object) -> hash
 *
 *  With an array of symbol capture names given,
 *  returns a hash of the names and values for the given names:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.deconstruct_keys([:day, :month]) # => {day: "25", month: "12"}
 *  match.deconstruct_keys(['foo'])        # Raises TypeError: wrong argument type String (expected Symbol).
 *  ```
 *
 *  Ignores symbols that are not capture names:
 *
 *  ```ruby
 *  match.deconstruct_keys([:foo]) # => {}
 *  ```
 *
 *  With `nil` given,
 *  returns a hash of all capture names and values:
 *
 *  ```ruby
 *  match.deconstruct_keys(nil) # => {year: "2026", month: "12", day: "25"}
 *  ```
 *
 *  Returns an empty hash if no named captures were defined:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" 1:"2026" 2:"12" 3:"25">
 *  match.deconstruct_keys(nil) # => {}
 *  ```
 *
 */
static VALUE
match_deconstruct_keys(VALUE match, VALUE keys)
{
    VALUE h;
    rb_len_t i;

    match_check(match);

    if (NIL_P(RMATCH(match)->regexp)) {
        return rb_hash_new();
    }

    if (NIL_P(keys)) {
        h = rb_hash_new_capa(onig_number_of_names(RREGEXP_PTR(RMATCH(match)->regexp)));

        struct named_captures_data data = { h, match, 1 };

        onig_foreach_name(RREGEXP_PTR(RMATCH(match)->regexp), match_named_captures_iter, &data);

        return h;
    }

    Check_Type(keys, T_ARRAY);

    if (onig_number_of_names(RREGEXP_PTR(RMATCH(match)->regexp)) < RARRAY_LEN(keys)) {
        return rb_hash_new();
    }

    h = rb_hash_new_capa(RARRAY_LEN(keys));

    for (i=0; i<RARRAY_LEN(keys); i++) {
        VALUE key = RARRAY_AREF(keys, i);
        VALUE name;

        Check_Type(key, T_SYMBOL);

        name = rb_sym2str(key);

        int num = match_name_to_backref_number(match, name);

        if (num >= 0) {
            rb_hash_aset(h, key, rb_reg_nth_match(num, match));
        }
        else {
            return h;
        }
    }

    return h;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    string -> string
 *
 *  Returns the target string if it was frozen;
 *  otherwise, returns a frozen copy of the target string:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.string # => "2026-12-25"
 *  ```
 *
 */

static VALUE
match_string(VALUE match)
{
    match_check(match);
    return RMATCH(match)->str;	/* str is frozen */
}

struct backref_name_tag {
    const UChar *name;
    rb_len_t len;
};

static int
match_inspect_name_iter(const OnigUChar *name, const OnigUChar *name_end,
          int back_num, int *back_refs, OnigRegex regex, void *arg0)
{
    struct backref_name_tag *arg = (struct backref_name_tag *)arg0;
    int i;

    for (i = 0; i < back_num; i++) {
        arg[back_refs[i]].name = name;
        arg[back_refs[i]].len = name_end - name;
    }
    return 0;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    inspect -> string
 *
 *  Returns a string representation of `self`:
 *
 *  ```ruby
 *  regexp = /(\d{4})-(\d{2})-(\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  match.inspect # => "#<MatchData \"2026-12-25\" 1:\"2026\" 2:\"12\" 3:\"25\">"
 *
 *  match = /(ん)(に)(ち)/.match('こんにちは')
 *  match.inspect # => "#<MatchData \"んにち\" 1:\"ん\" 2:\"に\" 3:\"ち\">"
 *
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  match.inspect # => "#<MatchData \"2026-12-25\" year:\"2026\" month:\"12\" day:\"25\">"
 *  ```
 *
 *  Related: MatchData#to_s.
 */

static VALUE
match_inspect(VALUE match)
{
    VALUE cname = rb_class_path(rb_obj_class(match));
    VALUE str;
    int i;
    int num_regs = RMATCH_NREGS(match);
    struct backref_name_tag *names;
    VALUE names_obj = Qnil;
    VALUE regexp = RMATCH(match)->regexp;

    if (regexp == 0) {
        return rb_sprintf("#<%"PRIsVALUE":%p>", cname, (void*)match);
    }
    else if (NIL_P(regexp)) {
        return rb_sprintf("#<%"PRIsVALUE": %"PRIsVALUE">",
                          cname, rb_reg_nth_match(0, match));
    }

    names = RB_ALLOCV_N(struct backref_name_tag, names_obj, num_regs);
    MEMZERO(names, struct backref_name_tag, num_regs);

    onig_foreach_name(RREGEXP_PTR(regexp),
            match_inspect_name_iter, names);

    str = rb_str_buf_new2("#<");
    rb_str_append(str, cname);

    for (i = 0; i < num_regs; i++) {
        VALUE v;
        rb_str_buf_cat2(str, " ");
        if (0 < i) {
            if (names[i].name)
                rb_str_buf_cat(str, (const char *)names[i].name, names[i].len);
            else {
                rb_str_catf(str, "%d", i);
            }
            rb_str_buf_cat2(str, ":");
        }
        v = rb_reg_nth_match(i, match);
        if (NIL_P(v))
            rb_str_buf_cat2(str, "nil");
        else
            rb_str_buf_append(str, rb_str_inspect(v));
    }
    rb_str_buf_cat2(str, ">");

    RB_ALLOCV_END(names_obj);
    return str;
}

VALUE rb_cRegexp;

static int
read_escaped_byte(const char **pp, const char *end, onig_errmsg_buffer err)
{
    const char *p = *pp;
    int code;
    int meta_prefix = 0, ctrl_prefix = 0;
    size_t len;

    if (p == end || *p++ != '\\') {
        errcpy(err, "too short escaped multibyte character");
        return -1;
    }

again:
    if (p == end) {
        errcpy(err, "too short escape sequence");
        return -1;
    }
    switch (*p++) {
      case '\\': code = '\\'; break;
      case 'n': code = '\n'; break;
      case 't': code = '\t'; break;
      case 'r': code = '\r'; break;
      case 'f': code = '\f'; break;
      case 'v': code = '\013'; break;
      case 'a': code = '\007'; break;
      case 'e': code = '\033'; break;

      /* \OOO */
      case '0': case '1': case '2': case '3':
      case '4': case '5': case '6': case '7':
        p--;
        code = scan_oct(p, end < p+3 ? end-p : 3, &len);
        p += len;
        break;

      case 'x': /* \xHH */
        code = scan_hex(p, end < p+2 ? end-p : 2, &len);
        if (len < 1) {
            errcpy(err, "invalid hex escape");
            return -1;
        }
        p += len;
        break;

      case 'M': /* \M-X, \M-\C-X, \M-\cX */
        if (meta_prefix) {
            errcpy(err, "duplicate meta escape");
            return -1;
        }
        meta_prefix = 1;
        if (p+1 < end && *p++ == '-' && (*p & 0x80) == 0) {
            if (*p == '\\') {
                p++;
                goto again;
            }
            else {
                code = *p++;
                break;
            }
        }
        errcpy(err, "too short meta escape");
        return -1;

      case 'C': /* \C-X, \C-\M-X */
        if (p == end || *p++ != '-') {
            errcpy(err, "too short control escape");
            return -1;
        }
      case 'c': /* \cX, \c\M-X */
        if (ctrl_prefix) {
            errcpy(err, "duplicate control escape");
            return -1;
        }
        ctrl_prefix = 1;
        if (p < end && (*p & 0x80) == 0) {
            if (*p == '\\') {
                p++;
                goto again;
            }
            else {
                code = *p++;
                break;
            }
        }
        errcpy(err, "too short control escape");
        return -1;

      default:
        errcpy(err, "unexpected escape sequence");
        return -1;
    }
    if (code < 0 || 0xff < code) {
        errcpy(err, "invalid escape code");
        return -1;
    }

    if (ctrl_prefix)
        code &= 0x1f;
    if (meta_prefix)
        code |= 0x80;

    *pp = p;
    return code;
}

static int
unescape_escaped_nonascii(const char **pp, const char *end, rb_encoding *enc,
        VALUE buf, rb_encoding **encp, onig_errmsg_buffer err)
{
    const char *p = *pp;
    int chmaxlen = rb_enc_mbmaxlen(enc);
    unsigned char *area = ALLOCA_N(unsigned char, chmaxlen);
    char *chbuf = (char *)area;
    int chlen = 0;
    int byte;
    int l;

    memset(chbuf, 0, chmaxlen);

    byte = read_escaped_byte(&p, end, err);
    if (byte == -1) {
        return -1;
    }

    area[chlen++] = byte;
    while (chlen < chmaxlen &&
           MBCLEN_NEEDMORE_P(rb_enc_precise_mbclen(chbuf, chbuf+chlen, enc))) {
        byte = read_escaped_byte(&p, end, err);
        if (byte == -1) {
            return -1;
        }
        area[chlen++] = byte;
    }

    l = rb_enc_precise_mbclen(chbuf, chbuf+chlen, enc);
    if (MBCLEN_INVALID_P(l)) {
        errcpy(err, "invalid multibyte escape");
        return -1;
    }
    if (1 < chlen || (area[0] & 0x80)) {
        rb_str_buf_cat(buf, chbuf, chlen);

        if (*encp == 0)
            *encp = enc;
        else if (*encp != enc) {
            errcpy(err, "escaped non ASCII character in UTF-8 regexp");
            return -1;
        }
    }
    else {
        char escbuf[5];
        snprintf(escbuf, sizeof(escbuf), "\\x%02X", area[0]&0xff);
        rb_str_buf_cat(buf, escbuf, 4);
    }
    *pp = p;
    return 0;
}

static int
check_unicode_range(unsigned long code, onig_errmsg_buffer err)
{
    if ((0xd800 <= code && code <= 0xdfff) || /* Surrogates */
        0x10ffff < code) {
        errcpy(err, "invalid Unicode range");
        return -1;
    }
    return 0;
}

static int
append_utf8(unsigned long uv,
        VALUE buf, rb_encoding **encp, onig_errmsg_buffer err)
{
    if (check_unicode_range(uv, err) != 0)
        return -1;
    if (uv < 0x80) {
        char escbuf[5];
        snprintf(escbuf, sizeof(escbuf), "\\x%02X", (int)uv);
        rb_str_buf_cat(buf, escbuf, 4);
    }
    else {
        int len;
        char utf8buf[6];
        len = rb_uv_to_utf8(utf8buf, uv);
        rb_str_buf_cat(buf, utf8buf, len);

        if (*encp == 0)
            *encp = rb_utf8_encoding();
        else if (*encp != rb_utf8_encoding()) {
            errcpy(err, "UTF-8 character in non UTF-8 regexp");
            return -1;
        }
    }
    return 0;
}

static int
unescape_unicode_list(const char **pp, const char *end,
        VALUE buf, rb_encoding **encp, onig_errmsg_buffer err)
{
    const char *p = *pp;
    int has_unicode = 0;
    unsigned long code;
    size_t len;

    while (p < end && ISSPACE(*p)) p++;

    while (1) {
        code = ruby_scan_hex(p, end-p, &len);
        if (len == 0)
            break;
        if (6 < len) { /* max 10FFFF */
            errcpy(err, "invalid Unicode range");
            return -1;
        }
        p += len;
        if (append_utf8(code, buf, encp, err) != 0)
            return -1;
        has_unicode = 1;

        while (p < end && ISSPACE(*p)) p++;
    }

    if (has_unicode == 0) {
        errcpy(err, "invalid Unicode list");
        return -1;
    }

    *pp = p;

    return 0;
}

static int
unescape_unicode_bmp(const char **pp, const char *end,
        VALUE buf, rb_encoding **encp, onig_errmsg_buffer err)
{
    const char *p = *pp;
    size_t len;
    unsigned long code;

    if (end < p+4) {
        errcpy(err, "invalid Unicode escape");
        return -1;
    }
    code = ruby_scan_hex(p, 4, &len);
    if (len != 4) {
        errcpy(err, "invalid Unicode escape");
        return -1;
    }
    if (append_utf8(code, buf, encp, err) != 0)
        return -1;
    *pp = p + 4;
    return 0;
}

static int
fix_comment_encoding(rb_encoding *enc, rb_encoding **encp, onig_errmsg_buffer err)
{
    if (*encp == 0)
        *encp = enc;
    else if (*encp != enc) {
        errcpy(err, "non ASCII character in UTF-8 regexp");
        return -1;
    }
    return 0;
}

/* The length of the ASCII text at +p+ that unescape_nonascii0 only copies. */
static size_t
plain_span(const char *p, const char *end, int *in_char_class, int extended_mode, int recurse)
{
    const char *s;
    for (s = p; s < end && ISASCII(*s); s++) {
        switch (*s) {
          case '[':
            ++*in_char_class;
            break;
          case ']':
            if (*in_char_class) --*in_char_class;
            break;
          case '#':
            if (extended_mode && !*in_char_class) return s - p;
            break;
          case '(':
            if (!*in_char_class && (recurse || (end - s > 1 && s[1] == '?'))) return s - p;
            break;
          case ')':
            if (!*in_char_class && recurse) return s - p;
            break;
          case '\\':
            if (end - s < 2 || !ISASCII(s[1])) return s - p;
            switch (s[1]) {
              case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7':
              case 'x': case 'c': case 'C': case 'M': case 'u': case 'p': case 'P':
                return s - p;
            }
            s++;
            break;
        }
    }
    return s - p;
}

static int
unescape_nonascii0(const char **pp, const char *end, rb_encoding *enc,
        VALUE buf, rb_encoding **encp, int *has_property,
        onig_errmsg_buffer err, int options, int recurse,
        int *has_trailing_comment)
{
    const char *p = *pp;
    unsigned char c;
    char smallbuf[2];
    int in_char_class = 0;
    int parens = 1; /* ignored unless recurse is true */
    int extended_mode = options & ONIG_OPTION_EXTEND;

begin_scan:
    while (p < end) {
        size_t plain = rb_enc_asciicompat(enc) ? plain_span(p, end, &in_char_class, extended_mode, recurse) : 0;
        if (plain) {
            rb_str_buf_cat(buf, p, plain);
            p += plain;
            continue;
        }
        int chlen = rb_enc_precise_mbclen(p, end, enc);
        if (!MBCLEN_CHARFOUND_P(chlen)) {
          invalid_multibyte:
            errcpy(err, "invalid multibyte character");
            return -1;
        }
        chlen = MBCLEN_CHARFOUND_LEN(chlen);
        if (1 < chlen || (*p & 0x80)) {
          multibyte:
            rb_str_buf_cat(buf, p, chlen);
            p += chlen;
            if (*encp == 0)
                *encp = enc;
            else if (*encp != enc) {
                errcpy(err, "non ASCII character in UTF-8 regexp");
                return -1;
            }
            continue;
        }

        switch (c = *p++) {
          case '\\':
            if (p == end) {
                errcpy(err, "too short escape sequence");
                return -1;
            }
            chlen = rb_enc_precise_mbclen(p, end, enc);
            if (!MBCLEN_CHARFOUND_P(chlen)) {
                goto invalid_multibyte;
            }
            if ((chlen = MBCLEN_CHARFOUND_LEN(chlen)) > 1 || (*p & 0x80)) {
                /* include the previous backslash */
                --p;
                ++chlen;
                goto multibyte;
            }
            switch (c = *p++) {
              case '1': case '2': case '3':
              case '4': case '5': case '6': case '7': /* \O, \OO, \OOO or backref */
                {
                    size_t len = end-(p-1), octlen;
                    if (ruby_scan_oct(p-1, len < 3 ? len : 3, &octlen) <= 0177) {
                        /* backref or 7bit octal.
                           no need to unescape anyway.
                           re-escaping may break backref */
                        goto escape_asis;
                    }
                }
                /* xxx: How about more than 199 subexpressions? */

              case '0': /* \0, \0O, \0OO */

              case 'x': /* \xHH */
              case 'c': /* \cX, \c\M-X */
              case 'C': /* \C-X, \C-\M-X */
              case 'M': /* \M-X, \M-\C-X, \M-\cX */
                p = p-2;
                if (rb_is_usascii_enc(enc)) {
                    const char *pbeg = p;
                    int byte = read_escaped_byte(&p, end, err);
                    if (byte == -1) return -1;
                    c = byte;
                    rb_str_buf_cat(buf, pbeg, p-pbeg);
                }
                else {
                    if (unescape_escaped_nonascii(&p, end, enc, buf, encp, err) != 0)
                        return -1;
                }
                break;

              case 'u':
                if (p == end) {
                    errcpy(err, "too short escape sequence");
                    return -1;
                }
                if (*p == '{') {
                    /* \u{H HH HHH HHHH HHHHH HHHHHH ...} */
                    p++;
                    if (unescape_unicode_list(&p, end, buf, encp, err) != 0)
                        return -1;
                    if (p == end || *p++ != '}') {
                        errcpy(err, "invalid Unicode list");
                        return -1;
                    }
                    break;
                }
                else {
                    /* \uHHHH */
                    if (unescape_unicode_bmp(&p, end, buf, encp, err) != 0)
                        return -1;
                    break;
                }

              case 'p': /* \p{Hiragana} */
              case 'P':
                if (!*encp) {
                    *has_property = 1;
                }
                goto escape_asis;

              default: /* \n, \\, \d, \9, etc. */
escape_asis:
                smallbuf[0] = '\\';
                smallbuf[1] = c;
                rb_str_buf_cat(buf, smallbuf, 2);
                break;
            }
            break;

          case '#':
            if (extended_mode && !in_char_class) {
                /* consume and ignore comment in extended regexp */
                int terminated = 0;
                while (p < end) {
                    c = *p++;
                    if (c == '\n') {
                        terminated = 1;
                        break;
                    }
                    if ((c & 0x80) && fix_comment_encoding(enc, encp, err) != 0) {
                        return -1;
                    }
                }
                if (terminated) {
                    rb_str_buf_cat(buf, "(?#)\n", 5);
                }
                else {
                    rb_str_buf_cat(buf, "(?#)", 4);
                    if (has_trailing_comment) *has_trailing_comment = 1;
                }
                break;
            }
            rb_str_buf_cat(buf, (char *)&c, 1);
            break;
          case '[':
            in_char_class++;
            rb_str_buf_cat(buf, (char *)&c, 1);
            break;
          case ']':
            if (in_char_class) {
                in_char_class--;
            }
            rb_str_buf_cat(buf, (char *)&c, 1);
            break;
          case ')':
            rb_str_buf_cat(buf, (char *)&c, 1);
            if (!in_char_class && recurse) {
                if (--parens == 0) {
                    *pp = p;
                    return 0;
                }
            }
            break;
          case '(':
            if (!in_char_class && p + 1 < end && *p == '?') {
                if (*(p+1) == '#') {
                    /* (?# is comment inside any regexp, and content inside should be ignored */
                    const char *orig_p = p;
                    int cont = 1;

                    while (cont && (p < end)) {
                        switch (c = *p++) {
                          default:
                            if (!(c & 0x80)) break;
                            --p;
                            /* fallthrough */
                          case '\\':
                            chlen = rb_enc_precise_mbclen(p, end, enc);
                            if (!MBCLEN_CHARFOUND_P(chlen)) {
                                goto invalid_multibyte;
                            }
                            if ((*p & 0x80) && fix_comment_encoding(enc, encp, err) != 0) {
                                return -1;
                            }
                            p += MBCLEN_CHARFOUND_LEN(chlen);
                            break;
                          case ')':
                            cont = 0;
                            break;
                        }
                    }

                    if (cont) {
                        /* unterminated (?#, rewind so it is syntax error */
                        p = orig_p;
                        c = '(';
                        rb_str_buf_cat(buf, (char *)&c, 1);
                    }
                    else {
                        rb_str_buf_cat(buf, "(?#)", 4);
                    }
                    break;
                }
                else {
                    /* potential change of extended option */
                    int invert = 0;
                    int local_extend = 0;
                    const char *s;

                    if (recurse) {
                        parens++;
                    }

                    for (s = p+1; s < end; s++) {
                        switch(*s) {
                          case 'x':
                            local_extend = invert ? -1 : 1;
                            break;
                          case '-':
                            invert = 1;
                            break;
                          case ':':
                          case ')':
                            if (local_extend == 0 ||
                                (local_extend == -1 && !extended_mode) ||
                                (local_extend == 1 && extended_mode)) {
                                /* no changes to extended flag */
                                goto fallthrough;
                            }

                            if (*s == ':') {
                                /* change extended flag until ')' */
                                int local_options = options;
                                if (local_extend == 1) {
                                    local_options |= ONIG_OPTION_EXTEND;
                                }
                                else {
                                    local_options &= ~ONIG_OPTION_EXTEND;
                                }

                                rb_str_buf_cat(buf, (char *)&c, 1);
                                int ret = unescape_nonascii0(&p, end, enc, buf, encp,
                                                             has_property, err,
                                                             local_options, 1,
                                                             has_trailing_comment);
                                if (ret < 0) return ret;
                                /* The recursive call consumed this group's ')';
                                 * undo the increment above. */
                                if (recurse) parens--;
                                goto begin_scan;
                            }
                            else {
                                /* change extended flag for rest of expression */
                                extended_mode = local_extend == 1;
                                goto fallthrough;
                            }
                            break;
                          default:
                            /* other option flags, ignored during scanning */
                            if (embeddable_option_p(*s, invert)) break;
                            /* other character, no extended flag change*/
                            goto fallthrough;
                        }
                    }
                }
            }
            else if (!in_char_class && recurse) {
                parens++;
            }
            /* FALLTHROUGH */
          default:
fallthrough:
            rb_str_buf_cat(buf, (char *)&c, 1);
            break;
        }
    }

    if (recurse) {
        *pp = p;
    }
    return 0;
}

static int
unescape_nonascii(const char *p, const char *end, rb_encoding *enc,
        VALUE buf, rb_encoding **encp, int *has_property,
        onig_errmsg_buffer err, int options, int *has_trailing_comment)
{
    return unescape_nonascii0(&p, end, enc, buf, encp, has_property,
                              err, options, 0, has_trailing_comment);
}

static VALUE
rb_reg_preprocess(const char *p, const char *end, rb_encoding *enc,
        rb_encoding **fixed_enc, onig_errmsg_buffer err, int options,
        int *has_trailing_comment)
{
    VALUE buf;
    int has_property = 0;

    if (has_trailing_comment) *has_trailing_comment = 0;

    /* A plain ASCII span needs neither escape handling nor comment removal. */
    if (end - p >= 32 && rb_enc_asciicompat(enc) &&
        !memchr(p, '\\', end - p) && !memchr(p, '#', end - p)) {
        int cr = ENC_CODERANGE_UNKNOWN;
        rb_str_coderange_scan_restartable(p, end, enc, &cr);
        if (cr == ENC_CODERANGE_7BIT) {
            *fixed_enc = NULL;
            return rb_str_new(p, end - p);
        }
    }

    buf = rb_str_buf_new(end - p);

    if (rb_enc_asciicompat(enc))
        *fixed_enc = 0;
    else {
        *fixed_enc = enc;
        rb_enc_associate(buf, enc);
    }

    if (unescape_nonascii(p, end, enc, buf, fixed_enc, &has_property, err,
                          options, has_trailing_comment) != 0)
        return Qnil;

    if (has_property && !*fixed_enc) {
        *fixed_enc = enc;
    }

    if (*fixed_enc) {
        rb_enc_associate(buf, *fixed_enc);
    }

    return buf;
}

VALUE
rb_reg_check_preprocess(VALUE str)
{
    rb_encoding *fixed_enc = 0;
    onig_errmsg_buffer err = "";
    VALUE buf;
    char *p, *end;
    rb_encoding *enc;

    StringValue(str);
    p = RSTRING_PTR(str);
    end = p + RSTRING_LEN(str);
    enc = rb_enc_get(str);

    buf = rb_reg_preprocess(p, end, enc, &fixed_enc, err, 0, NULL);
    RB_GC_GUARD(str);

    if (NIL_P(buf)) {
        return rb_reg_error_desc(str, 0, err);
    }
    return Qnil;
}

static VALUE
rb_reg_preprocess_dregexp(VALUE ary, int options)
{
    rb_encoding *fixed_enc = 0;
    rb_encoding *regexp_enc = 0;
    onig_errmsg_buffer err = "";
    int i;
    VALUE result = 0;
    rb_encoding *ascii8bit = rb_ascii8bit_encoding();

    if (RARRAY_LEN(ary) == 0) {
        rb_raise(rb_eArgError, "no arguments given");
    }

    for (i = 0; i < RARRAY_LEN(ary); i++) {
        VALUE str = RARRAY_AREF(ary, i);
        VALUE buf;
        char *p, *end;
        rb_encoding *src_enc;

        src_enc = rb_enc_get(str);
        if (options & ARG_ENCODING_NONE &&
                src_enc != ascii8bit) {
            if (rb_enc_str_coderange(str) != ENC_CODERANGE_7BIT)
                rb_raise(rb_eRegexpError, "/.../n has a non escaped non ASCII character in non ASCII-8BIT script");
            else
                src_enc = ascii8bit;
        }

        StringValue(str);
        p = RSTRING_PTR(str);
        end = p + RSTRING_LEN(str);

        buf = rb_reg_preprocess(p, end, src_enc, &fixed_enc, err, options, NULL);

        if (NIL_P(buf))
            rb_raise(rb_eArgError, "%s", err);

        if (fixed_enc != 0) {
            if (regexp_enc != 0 && regexp_enc != fixed_enc) {
                rb_raise(rb_eRegexpError, "encoding mismatch in dynamic regexp : %s and %s",
                         rb_enc_name(regexp_enc), rb_enc_name(fixed_enc));
            }
            regexp_enc = fixed_enc;
        }

        if (!result)
            result = rb_str_new3(str);
        else
            rb_str_buf_append(result, str);
    }
    if (regexp_enc) {
        rb_enc_associate(result, regexp_enc);
    }

    return result;
}

static void
rb_reg_initialize_check(VALUE obj)
{
    rb_check_frozen(obj);
    if (FL_TEST_RAW(obj, RREGEXP_INITIALIZED)) {
        rb_raise(rb_eTypeError, "already initialized regexp");
    }
}

static bool
reg_fits_p(VALUE obj, const regex_t *reg)
{
    return sizeof(struct RRegexp) + RB_REG_SIZE(reg) <= rb_gc_obj_slot_size(obj);
}

static int
rb_reg_initialize(VALUE obj, const char *s, rb_len_t len, rb_encoding *enc,
                  int options, onig_errmsg_buffer err,
                  const char *sourcefile, int sourceline)
{
    struct RRegexp *re = RREGEXP(obj);
    VALUE unescaped;
    rb_encoding *fixed_enc = 0;
    rb_encoding *a_enc = rb_ascii8bit_encoding();
    int compiled_has_trailing_comment = 0;
    int preprocessed_has_trailing_comment = 0;

    rb_reg_initialize_check(obj);

    if (rb_enc_dummy_p(enc)) {
        errcpy(err, "can't make regexp with dummy encoding");
        return -1;
    }

    unescaped = rb_reg_preprocess(s, s+len, enc, &fixed_enc, err, options,
                                  &preprocessed_has_trailing_comment);
    if (NIL_P(unescaped))
        return -1;

    if (fixed_enc) {
        if ((fixed_enc != enc && (options & ARG_ENCODING_FIXED)) ||
            (fixed_enc != a_enc && (options & ARG_ENCODING_NONE))) {
            errcpy(err, "incompatible character encoding");
            return -1;
        }
        if (fixed_enc != a_enc) {
            options |= ARG_ENCODING_FIXED;
            enc = fixed_enc;
        }
    }
    else if (!(options & ARG_ENCODING_FIXED)) {
       enc = rb_usascii_encoding();
    }

    regex_t reg;
    VALUE warnings = 0;
    bool success = make_regexp(&reg, RSTRING_PTR(unescaped), RSTRING_LEN(unescaped), enc,
                          options & ARG_REG_OPTION_MASK, err,
                          sourcefile, sourceline, &warnings,
                          &compiled_has_trailing_comment);
    if (!success) {
        reg_warn_kept(warnings, sourcefile, sourceline);
        return -1;
    }
    if (OBJ_FROZEN(obj) || FL_TEST_RAW(obj, RREGEXP_INITIALIZED)) {
        onig_free_body(&reg);
        reg_warn_kept(warnings, sourcefile, sourceline);
        rb_reg_initialize_check(obj);
    }
    if (!reg_fits_p(obj, &reg)) {
        onig_free_body(&reg);
        errcpy(err, "regexp syntax changed after allocation");
        reg_warn_kept(warnings, sourcefile, sourceline);
        return -1;
    }
    memcpy(RREGEXP_PTR(obj), &reg, RB_REG_SIZE(&reg));
    if (compiled_has_trailing_comment || preprocessed_has_trailing_comment) {
        FL_SET_RAW(obj, HAS_TRAILING_COMMENT);
    }

    rb_enc_associate((VALUE)re, enc);
    if ((options & ARG_ENCODING_FIXED) || fixed_enc) {
        re->basic.flags |= KCODE_FIXED;
    }
    if (options & ARG_ENCODING_NONE) {
        re->basic.flags |= REG_ENCODING_NONE;
    }
    FL_SET_RAW(obj, RREGEXP_INITIALIZED);
    /* after the flag, so that GC frees the pattern if a warning raises */
    reg_warn_kept(warnings, sourcefile, sourceline);

    if (RBASIC_CLASS(obj) == rb_cRegexp) {
        OBJ_FREEZE(obj);
    }
    RB_GC_GUARD(unescaped);
    return 0;
}

static void
reg_set_source(VALUE reg, VALUE str)
{
    VALUE src = rb_enc_interned_str(RSTRING_PTR(str), RSTRING_LEN(str), rb_enc_get(reg));
    RB_GC_GUARD(str);
    RB_OBJ_WRITE(reg, &RREGEXP(reg)->src, src);
}

static int
rb_reg_initialize_str(VALUE obj, VALUE str, int options, onig_errmsg_buffer err,
        const char *sourcefile, int sourceline)
{
    int ret;
    rb_encoding *enc = rb_enc_get(str);
    if (options & ARG_ENCODING_NONE) {
        rb_encoding *ascii8bit = rb_ascii8bit_encoding();
        if (enc != ascii8bit) {
            if (rb_enc_str_coderange(str) != ENC_CODERANGE_7BIT) {
                errcpy(err, "/.../n has a non escaped non ASCII character in non ASCII-8BIT script");
                return -1;
            }
            enc = ascii8bit;
        }
    }
    ret = rb_reg_initialize(obj, RSTRING_PTR(str), RSTRING_LEN(str), enc,
                            options, err, sourcefile, sourceline);
    if (ret == 0) reg_set_source(obj, str);
    return ret;
}

VALUE
rb_reg_s_alloc(VALUE klass)
{
    const size_t size = reg_alloc_size();
    NEWOBJ_OF(re, struct RRegexp, klass, T_REGEXP, sizeof(struct RRegexp) + size);

    memset(RREGEXP_PTR((VALUE)re), 0, size);
    RB_OBJ_WRITE((VALUE)re, &re->src, 0);
    re->variants = NULL;

    return (VALUE)re;
}

VALUE
rb_reg_alloc(void)
{
    return rb_reg_s_alloc(rb_cRegexp);
}

VALUE
rb_reg_new_str(VALUE s, int options)
{
    return rb_reg_init_str(rb_reg_alloc(), s, options);
}

VALUE
rb_reg_init_str(VALUE re, VALUE s, int options)
{
    onig_errmsg_buffer err = "";

    if (rb_reg_initialize_str(re, s, options, err, NULL, 0) != 0) {
        rb_reg_raise_str(s, options, err);
    }

    return re;
}

VALUE
rb_reg_new_from_values(rb_len_t cnt, const VALUE *elements, int opt)
{
    const VALUE ary = rb_ary_tmp_new_from_values(0, cnt, elements);
    VALUE val = rb_reg_new_str(rb_reg_preprocess_dregexp(ary, opt), opt);
    rb_ary_clear(ary);
    return val;
}

VALUE
rb_enc_reg_new(const char *s, rb_len_t len, rb_encoding *enc, int options)
{
    VALUE re = rb_reg_alloc();
    onig_errmsg_buffer err = "";

    if (rb_reg_initialize(re, s, len, enc, options, err, NULL, 0) != 0) {
        rb_enc_reg_raise(s, len, enc, options, err);
    }
    RB_OBJ_WRITE(re, &RREGEXP(re)->src, rb_fstring(rb_enc_str_new(s, len, enc)));

    return re;
}

VALUE
rb_reg_new(const char *s, rb_len_t len, int options)
{
    return rb_enc_reg_new(s, len, rb_ascii8bit_encoding(), options);
}

VALUE
rb_reg_compile(VALUE str, int options, const char *sourcefile, int sourceline)
{
    VALUE re = rb_reg_alloc();
    onig_errmsg_buffer err = "";

    if (!str) str = rb_str_new(0,0);
    if (rb_reg_initialize_str(re, str, options, err, sourcefile, sourceline) != 0) {
        rb_set_errinfo(rb_reg_error_desc(str, options, err));
        return Qnil;
    }
    return re;
}

static VALUE reg_cache;

VALUE
rb_reg_regcomp(VALUE str)
{
    if (rb_ractor_main_p()) {
        if (reg_cache && RREGEXP_SRC_LEN(reg_cache) == RSTRING_LEN(str)
            && ENCODING_GET(reg_cache) == ENCODING_GET(str)
            && memcmp(RREGEXP_SRC_PTR(reg_cache), RSTRING_PTR(str), RSTRING_LEN(str)) == 0)
            return reg_cache;

        return reg_cache = rb_reg_new_str(str, 0);
    }
    else {
        return rb_reg_new_str(str, 0);
    }
}

static st_index_t reg_hash(VALUE re);
/*
 *  call-seq:
 *    hash -> integer
 *
 *  Returns the integer hash value for +self+.
 *
 *  Related: Object#hash.
 *
 */

VALUE
rb_reg_hash(VALUE re)
{
    st_index_t hashval = reg_hash(re);
    return ST2FIX(hashval);
}

static st_index_t
reg_hash(VALUE re)
{
    st_index_t hashval;

    rb_reg_check(re);
    hashval = RREGEXP_PTR(re)->options;
    hashval = rb_hash_uint(hashval, rb_memhash(RREGEXP_SRC_PTR(re), RREGEXP_SRC_LEN(re)));
    return rb_hash_end(hashval);
}


/*
 *  call-seq:
 *    self == other -> true or false
 *
 *  Returns whether +other+ is another \Regexp whose pattern,
 *  flags, and encoding are the same as +self+:
 *
 *    /foo/ == Regexp.new('foo')                          # => true
 *    /foo/ == /foo/i                                     # => false
 *    /foo/ == Regexp.new('food')                         # => false
 *    /foo/ == Regexp.new("abc".force_encoding("euc-jp")) # => false
 *
 */

VALUE
rb_reg_equal(VALUE re1, VALUE re2)
{
    if (re1 == re2) return Qtrue;
    if (!RB_TYPE_P(re2, T_REGEXP)) return Qfalse;
    rb_reg_check(re1); rb_reg_check(re2);

    // src is a fstring, so a pointer comparison is enough
    RUBY_ASSERT(FL_TEST_RAW(RREGEXP_SRC(re1), RSTRING_FSTR));
    RUBY_ASSERT(FL_TEST_RAW(RREGEXP_SRC(re2), RSTRING_FSTR));

    if (FL_TEST(re1, KCODE_FIXED) != FL_TEST(re2, KCODE_FIXED)) return Qfalse;
    if (RREGEXP_PTR(re1)->options != RREGEXP_PTR(re2)->options) return Qfalse;
    if (RREGEXP_SRC_LEN(re1) != RREGEXP_SRC_LEN(re2)) return Qfalse;
    if (ENCODING_GET(re1) != ENCODING_GET(re2)) return Qfalse;

    if (RREGEXP_SRC(re1) == RREGEXP_SRC(re2)) return Qtrue;
    if (RREGEXP_SRC_PTR(re1) == RREGEXP_SRC_PTR(re2)) return Qtrue;
    return RBOOL(memcmp(RREGEXP_SRC_PTR(re1), RREGEXP_SRC_PTR(re2), RREGEXP_SRC_LEN(re1)) == 0);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    hash -> integer
 *
 *  Returns the integer hash value for `self`,
 *  based on its target string, regexp, match, and captures.
 *
 *  See also Object#hash.
 *
 */

static VALUE
match_hash(VALUE match)
{
    st_index_t hashval;

    match_check(match);
    hashval = rb_hash_start(rb_str_hash(RMATCH(match)->str));
    hashval = rb_hash_uint(hashval, reg_hash(match_regexp(match)));
    int num_regs = RMATCH_NREGS(match);
    hashval = rb_hash_uint(hashval, num_regs);
    hashval = rb_hash_uint(hashval, rb_memhash(RMATCH_BEG_PTR(match), num_regs * sizeof(OnigPosition)));
    hashval = rb_hash_uint(hashval, rb_memhash(RMATCH_END_PTR(match), num_regs * sizeof(OnigPosition)));
    hashval = rb_hash_end(hashval);
    return ST2FIX(hashval);
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    self == object -> true or false
 *
 *  Returns whether `object` is a \MatchData object
 *  whose #string, #regexp, and #begin values are the same as those of `self`:
 *
 *  ```ruby
 *  regexp = /a/
 *  s = 'aba'
 *  match0 = regexp.match(s)
 *  match1 = regexp.match(s, 2)
 *  match0[0]        # => "a"
 *  match1[0]        # => "a"
 *  match0.begin(0)  # => 0
 *  match1.begin(0)  # => 2
 *  match0 == match0 # => true
 *  match0 == match1 # => false
 *  ```
 *
 */

static VALUE
match_equal(VALUE match1, VALUE match2)
{
    if (match1 == match2) return Qtrue;
    if (!RB_TYPE_P(match2, T_MATCH)) return Qfalse;
    if (!RMATCH(match1)->regexp || !RMATCH(match2)->regexp) return Qfalse;
    if (!rb_str_equal(RMATCH(match1)->str, RMATCH(match2)->str)) return Qfalse;
    if (!rb_reg_equal(match_regexp(match1), match_regexp(match2))) return Qfalse;
    int num_regs = RMATCH_NREGS(match1);
    if (num_regs != RMATCH_NREGS(match2)) return Qfalse;
    if (memcmp(RMATCH_BEG_PTR(match1), RMATCH_BEG_PTR(match2), num_regs * sizeof(OnigPosition))) return Qfalse;
    if (memcmp(RMATCH_END_PTR(match1), RMATCH_END_PTR(match2), num_regs * sizeof(OnigPosition))) return Qfalse;
    return Qtrue;
}

/*
 *  :markup: markdown
 *
 *  call-seq:
 *    integer_at(n, radix = 10) -> integer or nil
 *    integer_at(name, radix = 10) -> integer or nil
 *
 *  Returns a captured substring converted to an integer;
 *  the substring is interpreted as a numeric string in the given `radix`.
 *
 *  With integer index `n` given,
 *  returns the `n`th capture converted to an integer:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match[0]             # => "2026-12-25"
 *  match.integer_at(0)  # => 2026  # Stops interpreting at the hyphen.
 *  match.integer_at(1)  # => 2026
 *  match.integer_at(2)  # => 12
 *  match.integer_at(3)  # => 25
 *  match.integer_at(-1) # => 25    # For negative n, counts backwards in the captures.
 *  match.integer_at(4) # => nil
 *  ```
 *
 *  With string or symbol `name` given,
 *  returns the named capture converted to an integer:
 *
 *  ```ruby
 *  regexp = /(?<year>\d{4})-(?<month>\d{2})-(?<day>\d{2})/
 *  match = '2026-12-25'.match(regexp)
 *  # => #<MatchData "2026-12-25" year:"2026" month:"12" day:"25">
 *  match.integer_at(:year)   # => 2026
 *  match.integer_at('month') # => 12
 *  match.integer_at(:nosuch) # Raises IndexError: undefined group name reference: nosuch.
 *  ```
 *
 *  Returns `nil` if there were no captures.
 *  Like String#to_i, returns `0` if the capture has no leading digits:
 *
 *  ```ruby
 *  /(\w+)/.match('foo').integer_at(1) # => 0
 *  /(\d*)/.match('foo').integer_at(1) # => 0
 *  ```
 *
 *  For both forms above, the string is converted in the given `radix`:
 *
 *  ```ruby
 *  match = /\d+/.match('11')
 *  # => #<MatchData "11">
 *  match.integer_at(0)     # => 11
 *  match.integer_at(0, 2)  # => 3
 *  match.integer_at(0, 8)  # => 9
 *  match.integer_at(0, 16) # => 17
 *  match.integer_at(0, 1)  # Raises ArgumentError: invalid radix 1.
 *  ```
 *
 *  Related: MatchData#[], String#to_i.
 */
static VALUE
match_integer_at(int argc, VALUE *argv, VALUE match)
{
    match_check(match);

    int base = 10;
    VALUE idx;
    int nth;

    argc = rb_check_arity(argc, 1, 2);
    if (FIXNUM_P(idx = argv[0])) {
        nth = NUM2INT(idx);
    }
    else if ((nth = namev_to_backref_number(match, idx)) < 0) {
        name_to_backref_error(idx);
    }

    if (argc > 1 && (base = NUM2INT(argv[1])) < 0) {
        rb_raise(rb_eArgError, "invalid radix %d", base);
    }

    if (nth >= RMATCH_NREGS(match)) return Qnil;
    if (nth < 0 && (nth += RMATCH_NREGS(match)) <= 0) return Qnil;

    rb_len_t start = RMATCH_BEG(match, nth), end = RMATCH_END(match, nth);
    if (start < 0) return Qnil;
    RUBY_ASSERT(start <= end, "%"PRIdLEN" > %"PRIdLEN, start, end);

    VALUE str = RMATCH(match)->str;
    RUBY_ASSERT(end <= RSTRING_LEN(str), "%"PRIdLEN" > %"PRIdLEN, end, RSTRING_LEN(str));

    char *endp;
    VALUE num = rb_int_parse_cstr(RSTRING_PTR(str) + start, end - start, &endp, NULL,
                                  base, RB_INT_PARSE_DEFAULT);
    /* A matched capture without digits is 0, as with String#to_i. */
    if (NIL_P(num)) num = INT2FIX(0);
    return num;
}

static VALUE
reg_operand(VALUE s, int check)
{
    if (SYMBOL_P(s)) {
        return rb_sym2str(s);
    }
    else if (RB_TYPE_P(s, T_STRING)) {
        return s;
    }
    else {
        return check ? rb_str_to_str(s) : rb_check_string_type(s);
    }
}

static rb_len_t
reg_match_pos(VALUE re, VALUE *strp, rb_len_t pos, VALUE* set_match)
{
    VALUE str = *strp;

    if (NIL_P(str)) {
        rb_backref_set(Qnil);
        return -1;
    }
    *strp = str = reg_operand(str, TRUE);
    if (pos != 0) {
        if (pos < 0) {
            VALUE l = rb_str_length(str);
            pos += NUM2INT(l);
            if (pos < 0) {
                rb_backref_set(Qnil);
                return pos;
            }
        }
        pos = rb_str_offset(str, pos);
    }
    rb_len_t from = -1;
#if USE_ONIGAWARA
    regex_t *reg = pos == 0 && RREGEXP_PTR(re)->num_mem < ONIG_NREGION ? reg_to_try(re, str) : NULL;
    if (reg) {
        const int n = RREGEXP_PTR(re)->num_mem + 1;
        OnigPosition offsets[2 * ONIG_NREGION];
        memset(offsets, -1, sizeof(offsets));
        OnigRegion regs = { .allocated = n, .num_regs = n, .beg = offsets, .end = offsets + n };
        from = 0;
        OnigPosition result = rb_reg_onigawara_try(reg, str, &from, &regs);
        if (result == ONIG_MISMATCH) {
            rb_backref_set(Qnil);
            return result;
        }
        if (result >= 0) {
            VALUE frozen = rb_str_new4(str);
            VALUE existing = set_match ? Qnil : rb_backref_get();
            VALUE match = set_match ? match_alloc_flags(rb_cMatch, n, T_MATCH | MATCH_BUSY)
                                    : match_alloc_or_reuse(existing, n);
            match_set_regs(match, n, regs.beg, regs.end);
            RB_OBJ_WRITE(match, &RMATCH(match)->str, frozen);
            if (RMATCH(match)->regexp != re) RB_OBJ_WRITE(match, &RMATCH(match)->regexp, re);
            if (!RBASIC_CLASS(match)) rb_obj_reveal(match, rb_cMatch);
            if (match != existing) rb_backref_set(match);
            if (set_match) *set_match = match;
            return result;
        }
    }
#endif
    rb_len_t result = rb_reg_search_set_match(re, str, pos, 0, 1, set_match, NULL, from);
    if (result >= 0 && set_match) rb_match_busy(*set_match);
    return result;
}

VALUE
rb_reg_match_data(VALUE re, VALUE str)
{
    VALUE match = Qnil;
    reg_match_pos(re, &str, 0, &match);
    return match;
}

/*
 *  call-seq:
 *    self =~ other -> integer or nil
 *
 *  Returns the integer index (in characters) of the first match
 *  for +self+ and +other+, or +nil+ if none;
 *  updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables].
 *
 *    /at/ =~ 'input data' # => 7
 *    $~                   # => #<MatchData "at">
 *    /ax/ =~ 'input data' # => nil
 *    $~                   # => nil
 *
 *  Assigns named captures to local variables of the same names
 *  if and only if +self+:
 *
 *  - Is a regexp literal;
 *    see {Regexp Literals}[rdoc-ref:syntax/literals.rdoc@Regexp+Literals].
 *  - Does not contain interpolations;
 *    see {Regexp interpolation}[rdoc-ref:Regexp@Interpolation+Mode].
 *  - Is at the left of the expression.
 *
 *  Example:
 *
 *    /(?<lhs>\w+)\s*=\s*(?<rhs>\w+)/ =~ '  x = y  '
 *    p lhs # => "x"
 *    p rhs # => "y"
 *
 *  Assigns +nil+ if not matched:
 *
 *    /(?<lhs>\w+)\s*=\s*(?<rhs>\w+)/ =~ '  x = '
 *    p lhs # => nil
 *    p rhs # => nil
 *
 *  Does not make local variable assignments if +self+ is not a regexp literal:
 *
 *    r = /(?<foo>\w+)\s*=\s*(?<foo>\w+)/
 *    r =~ '  x = y  '
 *    p foo # Undefined local variable
 *    p bar # Undefined local variable
 *
 *  The assignment does not occur if the regexp is not at the left:
 *
 *    '  x = y  ' =~ /(?<foo>\w+)\s*=\s*(?<foo>\w+)/
 *    p foo, foo # Undefined local variables
 *
 *  A regexp interpolation, <tt>#{}</tt>, also disables
 *  the assignment:
 *
 *    r = /(?<foo>\w+)/
 *    /(?<foo>\w+)\s*=\s*#{r}/ =~ 'x = y'
 *    p foo # Undefined local variable
 *
 */

VALUE
rb_reg_match(VALUE re, VALUE str)
{
    rb_len_t pos = reg_match_pos(re, &str, 0, NULL);
    if (pos < 0) return Qnil;
    if (pos != 0) pos = rb_str_sublen(str, pos);
    return LEN2NUM(pos);
}

/*
 *  call-seq:
 *    self === other -> true or false
 *
 *  Returns whether +self+ finds a match in +other+:
 *
 *    /^[a-z]*$/ === 'HELLO' # => false
 *    /^[A-Z]*$/ === 'HELLO' # => true
 *
 *  This method is called in case statements:
 *
 *    s = 'HELLO'
 *    case s
 *    when /\A[a-z]*\z/; print "Lower case\n"
 *    when /\A[A-Z]*\z/; print "Upper case\n"
 *    else               print "Mixed case\n"
 *    end # => "Upper case"
 *
 */

static VALUE
rb_reg_eqq(VALUE re, VALUE str)
{
    rb_len_t start;

    str = reg_operand(str, FALSE);
    if (NIL_P(str)) {
        rb_backref_set(Qnil);
        return Qfalse;
    }
    start = rb_reg_search(re, str, 0, 0);
    return RBOOL(start >= 0);
}


/*
 *  call-seq:
 *    ~ rxp -> integer or nil
 *
 *  Equivalent to <tt><i>rxp</i> =~ $_</tt>:
 *
 *    $_ = "input data"
 *    ~ /at/ # => 7
 *
 */

VALUE
rb_reg_match2(VALUE re)
{
    rb_len_t start;
    VALUE line = rb_lastline_get();

    if (!RB_TYPE_P(line, T_STRING)) {
        rb_backref_set(Qnil);
        return Qnil;
    }

    start = rb_reg_search(re, line, 0, 0);
    if (start < 0) {
        return Qnil;
    }
    start = rb_str_sublen(line, start);
    return LEN2NUM(start);
}


/*
 *  call-seq:
 *    match(string, offset = 0) -> matchdata or nil
 *    match(string, offset = 0) {|matchdata| ... } -> object
 *
 *  With no block given, returns the MatchData object
 *  that describes the match, if any, or +nil+ if none;
 *  the search begins at the given character +offset+ in +string+:
 *
 *    /abra/.match('abracadabra')      # => #<MatchData "abra">
 *    /abra/.match('abracadabra', 4)   # => #<MatchData "abra">
 *    /abra/.match('abracadabra', 8)   # => nil
 *    /abra/.match('abracadabra', 800) # => nil
 *
 *    string = "\u{5d0 5d1 5e8 5d0}cadabra"
 *    /abra/.match(string, 7)          #=> #<MatchData "abra">
 *    /abra/.match(string, 8)          #=> nil
 *    /abra/.match(string.b, 8)        #=> #<MatchData "abra">
 *
 *  With a block given, calls the block if and only if a match is found;
 *  returns the block's value:
 *
 *    /abra/.match('abracadabra') {|matchdata| p matchdata }
 *    # => #<MatchData "abra">
 *    /abra/.match('abracadabra', 4) {|matchdata| p matchdata }
 *    # => #<MatchData "abra">
 *    /abra/.match('abracadabra', 8) {|matchdata| p matchdata }
 *    # => nil
 *    /abra/.match('abracadabra', 8) {|marchdata| fail 'Cannot happen' }
 *    # => nil
 *
 *  Output (from the first two blocks above):
 *
 *    #<MatchData "abra">
 *    #<MatchData "abra">
 *
 *     /(.)(.)(.)/.match("abc")[2] # => "b"
 *     /(.)(.)/.match("abc", 1)[2] # => "c"
 *
 */

static VALUE
rb_reg_match_m(int argc, VALUE *argv, VALUE re)
{
    VALUE result = Qnil, str, initpos;
    rb_len_t pos;

    if (rb_scan_args(argc, argv, "11", &str, &initpos) == 2) {
        pos = NUM2LEN(initpos);
    }
    else {
        pos = 0;
    }

    pos = reg_match_pos(re, &str, pos, &result);
    if (pos < 0) {
        return Qnil;
    }
    if (!NIL_P(result) && rb_block_given_p()) {
        return rb_yield(result);
    }
    return result;
}

/*
 *  call-seq:
 *    match?(string) -> true or false
 *    match?(string, offset = 0) -> true or false
 *
 *  Returns <code>true</code> or <code>false</code> to indicate whether the
 *  regexp is matched or not without updating $~ and other related variables.
 *  If the second parameter is present, it specifies the position in the string
 *  to begin the search.
 *
 *     /R.../.match?("Ruby")    # => true
 *     /R.../.match?("Ruby", 1) # => false
 *     /P.../.match?("Ruby")    # => false
 *     $&                       # => nil
 */

static VALUE
rb_reg_match_m_p(int argc, VALUE *argv, VALUE re)
{
    rb_len_t pos = rb_check_arity(argc, 1, 2) > 1 ? NUM2LEN(argv[1]) : 0;
    return rb_reg_match_p(re, argv[0], pos);
}

VALUE
rb_reg_match_p(VALUE re, VALUE str, rb_len_t pos)
{
    if (NIL_P(str)) return Qfalse;
    str = SYMBOL_P(str) ? rb_sym2str(str) : StringValue(str);
    if (pos) {
        if (pos < 0) {
            pos += NUM2LEN(rb_str_length(str));
            if (pos < 0) return Qfalse;
        }
        if (pos > 0) {
            rb_len_t len = 1;
            const char *beg = rb_str_subpos(str, pos, &len);
            if (!beg) return Qfalse;
            pos = beg - RSTRING_PTR(str);
        }
    }

    struct reg_onig_search_args args = {
        .pos = pos,
        .range = RSTRING_LEN(str),
        .from = pos,
    };

#if USE_ONIGAWARA
    regex_t *reg = reg_to_try(re, str);
    if (reg) {
        OnigPosition result = rb_reg_onigawara_try(reg, str, &args.from, NULL);
        if (result != ONIGERR_INVALID_ARGUMENT) return RBOOL(result != ONIG_MISMATCH);
    }
#endif
    return rb_reg_onig_match(re, str, reg_onig_search, &args, NULL) == ONIG_MISMATCH ? Qfalse : Qtrue;
}

/*
 * Document-method: compile
 *
 * Alias for Regexp.new
 */

static int
str_to_option(VALUE str)
{
    int flag = 0;
    const char *ptr;
    rb_len_t len;
    str = rb_check_string_type(str);
    if (NIL_P(str)) return -1;
    RSTRING_GETMEM(str, ptr, len);
    for (rb_len_t i = 0; i < len; ++i) {
        int f = char_to_option(ptr[i]);
        if (!f) {
            rb_raise(rb_eArgError, "unknown regexp option: %"PRIsVALUE, str);
        }
        flag |= f;
    }
    return flag;
}

static void
set_timeout(rb_hrtime_t *hrt, VALUE timeout)
{
    double timeout_d = NIL_P(timeout) ? 0.0 : NUM2DBL(timeout);
    if (!NIL_P(timeout) && !(timeout_d > 0)) {
        rb_raise(rb_eArgError, "invalid timeout: %"PRIsVALUE, timeout);
    }
    double2hrtime(hrt, timeout_d);
}

static VALUE
reg_copy(VALUE copy, VALUE orig)
{
    int r;
    rb_reg_initialize_check(copy);
    if (!reg_fits_p(copy, RREGEXP_PTR(orig))) {
        /* orig was compiled by Onigmo before Onigawara was chosen */
        rb_reg_init_str(copy, RREGEXP_SRC(orig), rb_reg_options(orig));
        RREGEXP_PTR(copy)->timelimit = RREGEXP_PTR(orig)->timelimit;
        return copy;
    }
    if ((r = onig_reg_copy_body(RREGEXP_PTR(copy), RREGEXP_PTR(orig))) != 0) {
        /* ONIGERR_MEMORY only */
        rb_raise(rb_eRegexpError, "%s", onig_error_code_to_format(r));
    }
    FL_SET_RAW(copy, RREGEXP_INITIALIZED);

    RB_OBJ_WRITE(copy, &RREGEXP(copy)->src, RREGEXP(orig)->src);
    RREGEXP_PTR(copy)->timelimit = RREGEXP_PTR(orig)->timelimit;
    rb_enc_copy(copy, orig);
    FL_SET_RAW(copy, FL_TEST_RAW(orig, KCODE_FIXED|REG_ENCODING_NONE|HAS_TRAILING_COMMENT));
    if (RBASIC_CLASS(copy) == rb_cRegexp) {
        OBJ_FREEZE(copy);
    }

    return copy;
}

struct reg_init_args {
    VALUE str;
    VALUE timeout;
    int flags;
};

static VALUE reg_extract_args(int argc, VALUE *argv, struct reg_init_args *args);

/*
 *  call-seq:
 *    Regexp.new(string, options = 0, timeout: nil) -> regexp
 *    Regexp.new(regexp, timeout: nil) -> regexp
 *
 *  With argument +string+ given, returns a new regexp with the given string
 *  and options:
 *
 *    r = Regexp.new('foo') # => /foo/
 *    r.source              # => "foo"
 *    r.options             # => 0
 *
 *  Passing untrusted input as +string+ is generally not recommended;
 *  see {Untrusted Patterns}[rdoc-ref:Regexp@Untrusted+Patterns].
 *
 *  Optional argument +options+ is one of the following:
 *
 *  - A String of options:
 *
 *      Regexp.new('foo', 'i')  # => /foo/i
 *      Regexp.new('foo', 'im') # => /foo/im
 *
 *  - The bit-wise OR of one or more of the constants
 *    Regexp::EXTENDED, Regexp::IGNORECASE, Regexp::MULTILINE, and
 *    Regexp::NOENCODING:
 *
 *      Regexp.new('foo', Regexp::IGNORECASE) # => /foo/i
 *      Regexp.new('foo', Regexp::EXTENDED)   # => /foo/x
 *      Regexp.new('foo', Regexp::MULTILINE)  # => /foo/m
 *      Regexp.new('foo', Regexp::NOENCODING)  # => /foo/n
 *      flags = Regexp::IGNORECASE | Regexp::EXTENDED |  Regexp::MULTILINE
 *      Regexp.new('foo', flags)              # => /foo/mix
 *
 *  - +nil+ or +false+, which is ignored.
 *  - Any other truthy value, in which case the regexp will be
 *    case-insensitive.
 *
 *  If optional keyword argument +timeout+ is given,
 *  its float value overrides the timeout interval for the class,
 *  Regexp.timeout.
 *  If +nil+ is passed as +timeout, it uses the timeout interval
 *  for the class, Regexp.timeout.
 *
 *  With argument +regexp+ given, returns a new regexp. The source
 *  and options are the same as +regexp+. +options+ and +n_flag+
 *  arguments are ineffective. The timeout is not copied but can
 *  be set by +timeout+ keyword.
 *
 *      options = Regexp::MULTILINE
 *      r = Regexp.new('foo', options, timeout: 1.1) # => /foo/m
 *      r2 = Regexp.new(r)                           # => /foo/m
 *      r2.timeout                                   # => nil
 *      r3 = Regexp.new(r, timeout: 3.14)            # => /foo/m
 *      r3.timeout                                   # => 3.14
 *
 */

static VALUE
rb_reg_initialize_m(int argc, VALUE *argv, VALUE self)
{
    struct reg_init_args args;
    VALUE re = reg_extract_args(argc, argv, &args);

    if (NIL_P(re)) {
        rb_reg_init_str(self, args.str, args.flags);
    }
    else {
        reg_copy(self, re);
    }

    set_timeout(&RREGEXP_PTR(self)->timelimit, args.timeout);
    if (RBASIC_CLASS(self) == rb_cRegexp) {
        OBJ_FREEZE(self);
    }

    return self;
}

static VALUE
reg_extract_args(int argc, VALUE *argv, struct reg_init_args *args)
{
    int flags = 0;
    VALUE str, src, opts = Qundef, kwargs;
    VALUE re = Qnil;

    rb_scan_args(argc, argv, "11:", &src, &opts, &kwargs);

    args->timeout = Qnil;
    if (!NIL_P(kwargs)) {
        static ID keywords[1];
        if (!keywords[0]) {
            keywords[0] = rb_intern_const("timeout");
        }
        rb_get_kwargs(kwargs, keywords, 0, 1, &args->timeout);
    }

    if (RB_TYPE_P(src, T_REGEXP)) {
        re = src;

        if (!NIL_P(opts)) {
            rb_warn("flags ignored");
        }
        rb_reg_check(re);
        flags = rb_reg_options(re);
        str = RREGEXP_SRC(re);
    }
    else {
        if (!NIL_P(opts)) {
            int f;
            if (FIXNUM_P(opts)) flags = FIX2INT(opts);
            else if ((f = str_to_option(opts)) >= 0) flags = f;
            else if (rb_bool_expected(opts, "ignorecase", FALSE))
                flags = ONIG_OPTION_IGNORECASE;
        }
        str = StringValue(src);
    }
    args->str = str;
    args->flags = flags;
    return re;
}

VALUE
rb_reg_quote(VALUE str)
{
    rb_encoding *enc = rb_enc_get(str);
    char *s, *send, *t;
    VALUE tmp;
    int c, clen;
    int ascii_only = rb_enc_str_asciionly_p(str);

# define NEXT_LEN(clen, p, pend, enc) ( \
    MBCLEN_CHARFOUND_P(clen = rb_enc_precise_mbclen(p, pend, enc)) ? \
    MBCLEN_CHARFOUND_LEN(clen) : \
    (rb_raise(rb_eRegexpError, "invalid multibyte character"), 0))

    s = RSTRING_PTR(str);
    send = s + RSTRING_LEN(str);
    while (s < send) {
        c = rb_enc_ascget(s, send, &clen, enc);
        if (c == -1) {
            s += NEXT_LEN(clen, s, send, enc);
            continue;
        }
        switch (c) {
          case '[': case ']': case '{': case '}':
          case '(': case ')': case '|': case '-':
          case '*': case '.': case '\\':
          case '?': case '+': case '^': case '$':
          case ' ': case '#':
          case '\t': case '\f': case '\v': case '\n': case '\r':
            goto meta_found;
        }
        s += clen;
    }
    tmp = rb_str_new3(str);
    if (ascii_only) {
        rb_enc_associate(tmp, rb_usascii_encoding());
    }
    return tmp;

  meta_found:
    tmp = rb_str_new(0, RSTRING_LEN(str)*2);
    if (ascii_only) {
        rb_enc_associate(tmp, rb_usascii_encoding());
    }
    else {
        rb_enc_copy(tmp, str);
    }
    t = RSTRING_PTR(tmp);
    /* copy upto metacharacter */
    const char *p = RSTRING_PTR(str);
    memcpy(t, p, s - p);
    t += s - p;

    while (s < send) {
        c = rb_enc_ascget(s, send, &clen, enc);
        if (c == -1) {
            int n = NEXT_LEN(clen, s, send, enc);

            while (n--)
                *t++ = *s++;
            continue;
        }
        s += clen;
        switch (c) {
          case '[': case ']': case '{': case '}':
          case '(': case ')': case '|': case '-':
          case '*': case '.': case '\\':
          case '?': case '+': case '^': case '$':
          case '#':
            t += rb_enc_mbcput('\\', t, enc);
            break;
          case ' ':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput(' ', t, enc);
            continue;
          case '\t':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput('t', t, enc);
            continue;
          case '\n':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput('n', t, enc);
            continue;
          case '\r':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput('r', t, enc);
            continue;
          case '\f':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput('f', t, enc);
            continue;
          case '\v':
            t += rb_enc_mbcput('\\', t, enc);
            t += rb_enc_mbcput('v', t, enc);
            continue;
        }
        t += rb_enc_mbcput(c, t, enc);
    }
    rb_str_resize(tmp, t - RSTRING_PTR(tmp));
    return tmp;
}


/*
 *  call-seq:
 *    Regexp.escape(string) -> new_string
 *
 *  Returns a new string that escapes any characters
 *  that have special meaning in a regular expression:
 *
 *    s = Regexp.escape('\*?{}.')      # => "\\\\\\*\\?\\{\\}\\."
 *
 *  For any string +s+, this call returns a MatchData object:
 *
 *    r = Regexp.new(Regexp.escape(s)) # => /\\\\\\\*\\\?\\\{\\\}\\\./
 *    r.match(s)                       # => #<MatchData "\\\\\\*\\?\\{\\}\\.">
 *
 */

static VALUE
rb_reg_s_quote(VALUE c, VALUE str)
{
    return rb_reg_quote(reg_operand(str, TRUE));
}

int
rb_reg_options(VALUE re)
{
    int options;

    rb_reg_check(re);
    options = RREGEXP_PTR(re)->options & ARG_REG_OPTION_MASK;
    if (RBASIC(re)->flags & KCODE_FIXED) options |= ARG_ENCODING_FIXED;
    if (RBASIC(re)->flags & REG_ENCODING_NONE) options |= ARG_ENCODING_NONE;
    return options;
}

static VALUE
rb_check_regexp_type(VALUE re)
{
    return rb_check_convert_type(re, T_REGEXP, "Regexp", "to_regexp");
}

/*
 *  call-seq:
 *    Regexp.try_convert(object) -> regexp or nil
 *
 *  Returns +object+ if it is a regexp:
 *
 *    Regexp.try_convert(/re/) # => /re/
 *
 *  Otherwise if +object+ responds to <tt>:to_regexp</tt>,
 *  calls <tt>object.to_regexp</tt> and returns the result.
 *
 *  Returns +nil+ if +object+ does not respond to <tt>:to_regexp</tt>.
 *
 *    Regexp.try_convert('re') # => nil
 *
 *  Raises an exception unless <tt>object.to_regexp</tt> returns a regexp.
 *
 */
static VALUE
rb_reg_s_try_convert(VALUE dummy, VALUE re)
{
    return rb_check_regexp_type(re);
}

static VALUE
rb_reg_s_union(VALUE self, VALUE args0)
{
    rb_len_t argc = RARRAY_LEN(args0);

    if (argc == 0) {
        VALUE args[1];
        args[0] = rb_str_new2("(?!)");
        return rb_class_new_instance(1, args, rb_cRegexp);
    }
    else if (argc == 1) {
        VALUE arg = rb_ary_entry(args0, 0);
        VALUE re = rb_check_regexp_type(arg);
        if (!NIL_P(re))
            return re;
        else {
            VALUE quoted;
            quoted = rb_reg_s_quote(Qnil, arg);
            return rb_reg_new_str(quoted, 0);
        }
    }
    else {
        int i;
        VALUE source = rb_str_buf_new(0);
        rb_encoding *result_enc;

        int has_asciionly = 0;
        rb_encoding *has_ascii_compat_fixed = 0;
        rb_encoding *has_ascii_incompat = 0;

        for (i = 0; i < argc; i++) {
            volatile VALUE v;
            VALUE e = rb_ary_entry(args0, i);

            if (0 < i)
                rb_str_buf_cat_ascii(source, "|");

            v = rb_check_regexp_type(e);
            if (!NIL_P(v)) {
                rb_encoding *enc = rb_enc_get(v);
                if (!rb_enc_asciicompat(enc)) {
                    if (!has_ascii_incompat)
                        has_ascii_incompat = enc;
                    else if (has_ascii_incompat != enc)
                        rb_raise(rb_eArgError, "incompatible encodings: %s and %s",
                            rb_enc_name(has_ascii_incompat), rb_enc_name(enc));
                }
                else if (rb_reg_fixed_encoding_p(v)) {
                    if (!has_ascii_compat_fixed)
                        has_ascii_compat_fixed = enc;
                    else if (has_ascii_compat_fixed != enc)
                        rb_raise(rb_eArgError, "incompatible encodings: %s and %s",
                            rb_enc_name(has_ascii_compat_fixed), rb_enc_name(enc));
                }
                else {
                    has_asciionly = 1;
                }
                v = rb_reg_str_with_term(v, -1);
            }
            else {
                rb_encoding *enc;
                StringValue(e);
                enc = rb_enc_get(e);
                if (!rb_enc_asciicompat(enc)) {
                    if (!has_ascii_incompat)
                        has_ascii_incompat = enc;
                    else if (has_ascii_incompat != enc)
                        rb_raise(rb_eArgError, "incompatible encodings: %s and %s",
                            rb_enc_name(has_ascii_incompat), rb_enc_name(enc));
                }
                else if (rb_enc_str_asciionly_p(e)) {
                    has_asciionly = 1;
                }
                else {
                    if (!has_ascii_compat_fixed)
                        has_ascii_compat_fixed = enc;
                    else if (has_ascii_compat_fixed != enc)
                        rb_raise(rb_eArgError, "incompatible encodings: %s and %s",
                            rb_enc_name(has_ascii_compat_fixed), rb_enc_name(enc));
                }
                v = rb_reg_s_quote(Qnil, e);
            }
            if (has_ascii_incompat) {
                if (has_asciionly) {
                    rb_raise(rb_eArgError, "ASCII incompatible encoding: %s",
                        rb_enc_name(has_ascii_incompat));
                }
                if (has_ascii_compat_fixed) {
                    rb_raise(rb_eArgError, "incompatible encodings: %s and %s",
                        rb_enc_name(has_ascii_incompat), rb_enc_name(has_ascii_compat_fixed));
                }
            }

            if (i == 0) {
                rb_enc_copy(source, v);
            }
            rb_str_append(source, v);
        }

        if (has_ascii_incompat) {
            result_enc = has_ascii_incompat;
        }
        else if (has_ascii_compat_fixed) {
            result_enc = has_ascii_compat_fixed;
        }
        else {
            result_enc = rb_ascii8bit_encoding();
        }

        rb_enc_associate(source, result_enc);
        return rb_class_new_instance(1, &source, rb_cRegexp);
    }
}

/*
 *  call-seq:
 *    Regexp.union(*patterns) -> regexp
 *    Regexp.union(array_of_patterns) -> regexp
 *
 *  Returns a regexp that is the union of the given patterns:
 *
 *    r = Regexp.union(%w[cat dog])      # => /cat|dog/
 *    r.match('cat')      # => #<MatchData "cat">
 *    r.match('dog')      # => #<MatchData "dog">
 *    r.match('cog')      # => nil
 *
 *  Each string pattern is escaped so that it is matched literally:
 *
 *    Regexp.union('penzance')             # => /penzance/
 *    Regexp.union('a+b*c')                # => /a\+b\*c/
 *    Regexp.union('skiing', 'sledding')   # => /skiing|sledding/
 *    Regexp.union(['skiing', 'sledding']) # => /skiing|sledding/
 *
 *  For each pattern that is a regexp, it is used as is,
 *  including its flags:
 *
 *    Regexp.union(/foo/i, /bar/m, /baz/x)
 *    # => /(?i-mx:foo)|(?m-ix:bar)|(?x-mi:baz)/
 *    Regexp.union([/foo/i, /bar/m, /baz/x])
 *    # => /(?i-mx:foo)|(?m-ix:bar)|(?x-mi:baz)/
 *
 *  With no arguments, returns <tt>/(?!)/</tt>:
 *
 *    Regexp.union # => /(?!)/
 *
 *  If any regexp pattern contains captures, the behavior is unspecified.
 *
 */
static VALUE
rb_reg_s_union_m(VALUE self, VALUE args)
{
    VALUE v;
    if (RARRAY_LEN(args) == 1 &&
        !NIL_P(v = rb_check_array_type(rb_ary_entry(args, 0)))) {
        return rb_reg_s_union(self, v);
    }
    return rb_reg_s_union(self, args);
}

/*
 *  call-seq:
 *    Regexp.linear_time?(re)
 *    Regexp.linear_time?(string, options = 0)
 *
 *  Returns +true+ if matching against <tt>re</tt> can be
 *  done in linear time to the input string.
 *
 *    Regexp.linear_time?(/re/) # => true
 *
 *  Note that this is a property of the ruby interpreter, not of the argument
 *  regular expression.  Identical regexp can or cannot run in linear time
 *  depending on your ruby binary.  Neither forward nor backward compatibility
 *  is guaranteed about the return value of this method.  Our current algorithm
 *  is (*1) but this is subject to change in the future.  Alternative
 *  implementations can also behave differently.  They might always return
 *  false for everything.
 *
 *  (*1): https://doi.org/10.1109/SP40001.2021.00032
 *
 */
static VALUE
rb_reg_s_linear_time_p(int argc, VALUE *argv, VALUE self)
{
    struct reg_init_args args;
    VALUE re = reg_extract_args(argc, argv, &args);

    if (NIL_P(re)) {
        re = rb_reg_new_str(args.str, args.flags);
    }

    return RBOOL(onig_check_linear_time(RREGEXP_PTR(re)));
}

/* :nodoc: */
VALUE
rb_reg_init_copy(VALUE copy, VALUE re)
{
    if (!OBJ_INIT_COPY(copy, re)) return copy;
    rb_reg_check(re);
    return reg_copy(copy, re);
}

static VALUE
do_regsub(VALUE str, VALUE src, VALUE regexp, int num_regs, const OnigPosition *beg, const OnigPosition *end)
{
    VALUE val = 0;
    char *p, *s, *e;
    int no, clen;
    rb_encoding *str_enc = rb_enc_get(str);
    rb_encoding *src_enc = rb_enc_get(src);
    int acompat = rb_enc_asciicompat(str_enc);
    rb_len_t n;
#define ASCGET(s,e,cl) (acompat ? (*(cl)=1,ISASCII((s)[0])?(s)[0]:-1) : rb_enc_ascget((s), (e), (cl), str_enc))

    RSTRING_GETMEM(str, s, n);
    p = s;
    e = s + n;

    while (s < e) {
        int c = ASCGET(s, e, &clen);
        char *ss;

        if (c == -1) {
            s += mbclen(s, e, str_enc);
            continue;
        }
        ss = s;
        s += clen;

        if (c != '\\' || s == e) continue;

        if (!val) {
            val = rb_str_buf_new(ss-p);
        }
        rb_enc_str_buf_cat(val, p, ss-p, str_enc);

        c = ASCGET(s, e, &clen);
        if (c == -1) {
            s += mbclen(s, e, str_enc);
            rb_enc_str_buf_cat(val, ss, s-ss, str_enc);
            p = s;
            continue;
        }
        s += clen;

        p = s;
        switch (c) {
          case '1': case '2': case '3': case '4':
          case '5': case '6': case '7': case '8': case '9':
            if (!NIL_P(regexp) && onig_noname_group_capture_is_active(RREGEXP_PTR(regexp))) {
                no = c - '0';
            }
            else {
                continue;
            }
            break;

          case 'k':
            if (s < e && ASCGET(s, e, &clen) == '<') {
                char *name, *name_end;

                name_end = name = s + clen;
                while (name_end < e) {
                    c = ASCGET(name_end, e, &clen);
                    if (c == '>') break;
                    name_end += c == -1 ? mbclen(name_end, e, str_enc) : clen;
                }
                if (name_end < e) {
                    VALUE n = rb_str_subseq(str, (rb_len_t)(name - RSTRING_PTR(str)),
                                            (rb_len_t)(name_end - name));
                    struct re_registers tmp = {
                        .allocated = num_regs,
                        .num_regs = num_regs,
                        .beg = (OnigPosition *)beg,
                        .end = (OnigPosition *)end,
                    };
                    if ((no = NAME_TO_NUMBER(&tmp, regexp, n, name, name_end)) < 1) {
                        name_to_backref_error(n);
                    }
                    p = s = name_end + clen;
                    break;
                }
                else {
                    rb_raise(rb_eRuntimeError, "invalid group name reference format");
                }
            }

            rb_enc_str_buf_cat(val, ss, s-ss, str_enc);
            continue;

          case '0':
          case '&':
            no = 0;
            break;

          case '`':
            rb_enc_str_buf_cat(val, RSTRING_PTR(src), beg[0], src_enc);
            continue;

          case '\'':
            rb_enc_str_buf_cat(val, RSTRING_PTR(src)+end[0], RSTRING_LEN(src)-end[0], src_enc);
            continue;

          case '+':
            no = num_regs-1;
            while (beg[no] == -1 && no > 0) no--;
            if (no == 0) continue;
            break;

          case '\\':
            rb_enc_str_buf_cat(val, s-clen, clen, str_enc);
            continue;

          default:
            rb_enc_str_buf_cat(val, ss, s-ss, str_enc);
            continue;
        }

        if (no >= 0) {
            if (no >= num_regs) continue;
            if (beg[no] == -1) continue;
            rb_enc_str_buf_cat(val, RSTRING_PTR(src)+beg[no], end[no]-beg[no], src_enc);
        }
    }

    if (!val) return str;
    if (p < e) {
        rb_enc_str_buf_cat(val, p, e-p, str_enc);
    }

    return val;
#undef ASCGET
}

VALUE
rb_reg_regsub(VALUE str, VALUE src, struct re_registers *regs, VALUE regexp)
{
    return do_regsub(str, src, regexp, regs->num_regs, regs->beg, regs->end);
}

VALUE
rb_reg_regsub_match(VALUE str, VALUE src, VALUE match)
{
    return do_regsub(str, src, RMATCH(match)->regexp,
                     RMATCH_NREGS(match), RMATCH_BEG_PTR(match), RMATCH_END_PTR(match));
}

static VALUE
ignorecase_getter(ID _x, VALUE *_y)
{
    rb_category_warn(RB_WARN_CATEGORY_DEPRECATED, "variable $= is no longer effective");
    return Qfalse;
}

static void
ignorecase_setter(VALUE val, ID id, VALUE *_)
{
    rb_category_warn(RB_WARN_CATEGORY_DEPRECATED, "variable $= is no longer effective; ignored");
}

static VALUE
match_getter(void)
{
    VALUE match = rb_backref_get();

    if (NIL_P(match)) return Qnil;
    rb_match_busy(match);
    return match;
}

static VALUE
get_LAST_MATCH_INFO(ID _x, VALUE *_y)
{
    return match_getter();
}

static void
match_setter(VALUE val, ID _x, VALUE *_y)
{
    if (!NIL_P(val)) {
        Check_Type(val, T_MATCH);
        rb_match_busy(val);
    }
    rb_backref_set(val);
}

/*
 *  call-seq:
 *    Regexp.last_match -> matchdata or nil
 *    Regexp.last_match(n) -> string or nil
 *    Regexp.last_match(name) -> string or nil
 *
 *  With no argument, returns the value of <tt>$~</tt>,
 *  which is the result of the most recent pattern match
 *  (see {Regexp global variables}[rdoc-ref:Regexp@Global+Variables]):
 *
 *    /c(.)t/ =~ 'cat'  # => 0
 *    Regexp.last_match # => #<MatchData "cat" 1:"a">
 *    /a/ =~ 'foo'      # => nil
 *    Regexp.last_match # => nil
 *
 *  With non-negative integer argument +n+, returns the _n_th field in the
 *  matchdata, if any, or nil if none:
 *
 *    /c(.)t/ =~ 'cat'     # => 0
 *    Regexp.last_match(0) # => "cat"
 *    Regexp.last_match(1) # => "a"
 *    Regexp.last_match(2) # => nil
 *
 *  With negative integer argument +n+, counts backwards from the last field:
 *
 *    Regexp.last_match(-1)       # => "a"
 *
 *  With string or symbol argument +name+,
 *  returns the string value for the named capture, if any:
 *
 *    /(?<lhs>\w+)\s*=\s*(?<rhs>\w+)/ =~ 'var = val'
 *    Regexp.last_match        # => #<MatchData "var = val" lhs:"var"rhs:"val">
 *    Regexp.last_match(:lhs)  # => "var"
 *    Regexp.last_match('rhs') # => "val"
 *    Regexp.last_match('foo') # Raises IndexError.
 *
 */

static VALUE
rb_reg_s_last_match(int argc, VALUE *argv, VALUE _)
{
    if (rb_check_arity(argc, 0, 1) == 1) {
        VALUE match = rb_backref_get();
        int n;
        if (NIL_P(match)) return Qnil;
        n = match_backref_number(match, argv[0]);
        return rb_reg_nth_match(n, match);
    }
    return match_getter();
}

static void
re_warn(const char *s)
{
    rb_warn("%s", s);
}

// This function is periodically called during regexp matching
bool
rb_reg_timeout_p(regex_t *reg, void *end_time_)
{
    rb_hrtime_t *end_time = (rb_hrtime_t *)end_time_;

    if (*end_time == 0) {
        // This is the first time to check interrupts;
        // just measure the current time and determine the end time
        // if timeout is set.
        rb_hrtime_t timelimit = reg->timelimit;

        if (!timelimit) {
            // no per-object timeout.
            timelimit = rb_reg_match_time_limit;
        }
#if USE_ONIGAWARA
        if (!timelimit && RB_REG_ONIGAWARA_P(reg)) {
            timelimit = rb_sec2hrtime(5);
        }
#endif

        if (timelimit) {
            *end_time = rb_hrtime_add(timelimit, rb_hrtime_now());
        }
        else {
            // no timeout is set
            *end_time = RB_HRTIME_MAX;
        }
    }
    else {
        if (*end_time < rb_hrtime_now()) {
            // Timeout has exceeded
            return true;
        }
    }

    return false;
}

/*
 *  call-seq:
 *     Regexp.timeout  -> float or nil
 *
 *  It returns the current default timeout interval for Regexp matching in second.
 *  +nil+ means no default timeout configuration.
 */

static VALUE
rb_reg_s_timeout_get(VALUE dummy)
{
    double d = hrtime2double(rb_reg_match_time_limit);
    if (d == 0.0) return Qnil;
    return DBL2NUM(d);
}

/*
 *  call-seq:
 *     Regexp.timeout = float or nil
 *
 *  It sets the default timeout interval for Regexp matching in second.
 *  +nil+ means no default timeout configuration.
 *  This configuration is process-global. If you want to set timeout for
 *  each Regexp, use +timeout+ keyword for <code>Regexp.new</code>.
 *
 *     Regexp.timeout = 1
 *     /^a*b?a*$/ =~ "a" * 100000 + "x" #=> regexp match timeout (RuntimeError)
 */

static VALUE
rb_reg_s_timeout_set(VALUE dummy, VALUE timeout)
{
    rb_ractor_ensure_main_ractor("can not access Regexp.timeout from non-main Ractors");

    set_timeout(&rb_reg_match_time_limit, timeout);

    return timeout;
}

/*
 *  call-seq:
 *     rxp.timeout  -> float or nil
 *
 *  It returns the timeout interval for Regexp matching in second.
 *  +nil+ means no default timeout configuration.
 *
 *  This configuration is per-object. The global configuration set by
 *  Regexp.timeout= is ignored if per-object configuration is set.
 *
 *     re = Regexp.new("^a*b?a*$", timeout: 1)
 *     re.timeout               #=> 1.0
 *     re =~ "a" * 100000 + "x" #=> regexp match timeout (RuntimeError)
 */

static VALUE
rb_reg_timeout_get(VALUE re)
{
    rb_reg_check(re);
    double d = hrtime2double(RREGEXP_PTR(re)->timelimit);
    if (d == 0.0) return Qnil;
    return DBL2NUM(d);
}

/*
 *  Document-class: RegexpError
 *
 *  Raised when given an invalid regexp expression.
 *
 *     Regexp.new("?")
 *
 *  <em>raises the exception:</em>
 *
 *     RegexpError: target of repeat operator is not specified: /?/
 */

/*
 *  Document-class: Regexp
 *
 *  :include: doc/_regexp.rdoc
 */

void
Init_Regexp(void)
{
    rb_eRegexpError = rb_define_class("RegexpError", rb_eStandardError);

    onigenc_set_default_encoding(ONIG_ENCODING_ASCII);
    onig_set_warn_func(re_warn);
    onig_set_verb_warn_func(re_warn);
    /* Set up the configured default as --regexp-engine would. */
    rb_reg_default_engine_set(rb_reg_default_engine());

    rb_define_virtual_variable("$~", get_LAST_MATCH_INFO, match_setter);
    rb_define_virtual_variable("$&", last_match_getter, 0);
    rb_define_virtual_variable("$`", prematch_getter, 0);
    rb_define_virtual_variable("$'", postmatch_getter, 0);
    rb_define_virtual_variable("$+", last_paren_match_getter, 0);

    rb_gvar_ractor_local("$~");
    rb_gvar_ractor_local("$&");
    rb_gvar_ractor_local("$`");
    rb_gvar_ractor_local("$'");
    rb_gvar_ractor_local("$+");
    rb_gvar_box_dynamic("$~");
    rb_gvar_box_ready("$&");
    rb_gvar_box_ready("$`");
    rb_gvar_box_ready("$'");
    rb_gvar_box_ready("$+");

    rb_define_virtual_variable("$=", ignorecase_getter, ignorecase_setter);

    rb_cRegexp = rb_define_class("Regexp", rb_cObject);
    rb_define_alloc_func(rb_cRegexp, rb_reg_s_alloc);
    rb_define_singleton_method(rb_cRegexp, "compile", rb_class_new_instance_pass_kw, -1);
    rb_define_singleton_method(rb_cRegexp, "quote", rb_reg_s_quote, 1);
    rb_define_singleton_method(rb_cRegexp, "escape", rb_reg_s_quote, 1);
    rb_define_singleton_method(rb_cRegexp, "union", rb_reg_s_union_m, -2);
    rb_define_singleton_method(rb_cRegexp, "last_match", rb_reg_s_last_match, -1);
    rb_define_singleton_method(rb_cRegexp, "try_convert", rb_reg_s_try_convert, 1);
    rb_define_singleton_method(rb_cRegexp, "linear_time?", rb_reg_s_linear_time_p, -1);

    rb_define_method(rb_cRegexp, "initialize", rb_reg_initialize_m, -1);
    rb_define_method(rb_cRegexp, "initialize_copy", rb_reg_init_copy, 1);
    rb_define_method(rb_cRegexp, "hash", rb_reg_hash, 0);
    rb_define_method(rb_cRegexp, "eql?", rb_reg_equal, 1);
    rb_define_method(rb_cRegexp, "==", rb_reg_equal, 1);
    rb_define_method(rb_cRegexp, "=~", rb_reg_match, 1);
    rb_define_method(rb_cRegexp, "===", rb_reg_eqq, 1);
    rb_define_method(rb_cRegexp, "~", rb_reg_match2, 0);
    rb_define_method(rb_cRegexp, "match", rb_reg_match_m, -1);
    rb_define_method(rb_cRegexp, "match?", rb_reg_match_m_p, -1);
    rb_define_method(rb_cRegexp, "to_s", rb_reg_to_s, 0);
    rb_define_method(rb_cRegexp, "inspect", rb_reg_inspect, 0);
    rb_define_method(rb_cRegexp, "source", rb_reg_source, 0);
    rb_define_method(rb_cRegexp, "casefold?", rb_reg_casefold_p, 0);
    rb_define_method(rb_cRegexp, "options", rb_reg_options_m, 0);
    rb_define_method(rb_cRegexp, "encoding", rb_obj_encoding, 0); /* in encoding.c */
    rb_define_method(rb_cRegexp, "fixed_encoding?", rb_reg_fixed_encoding_p, 0);
    rb_define_method(rb_cRegexp, "names", rb_reg_names, 0);
    rb_define_method(rb_cRegexp, "named_captures", rb_reg_named_captures, 0);
    rb_define_method(rb_cRegexp, "timeout", rb_reg_timeout_get, 0);

    /* Raised when regexp matching timed out. */
    rb_eRegexpTimeoutError = rb_define_class_under(rb_cRegexp, "TimeoutError", rb_eRegexpError);
    rb_define_singleton_method(rb_cRegexp, "timeout", rb_reg_s_timeout_get, 0);
    rb_define_singleton_method(rb_cRegexp, "timeout=", rb_reg_s_timeout_set, 1);

    /* see Regexp.options and Regexp.new */
    rb_define_const(rb_cRegexp, "IGNORECASE", INT2FIX(ONIG_OPTION_IGNORECASE));
    /* see Regexp.options and Regexp.new */
    rb_define_const(rb_cRegexp, "EXTENDED", INT2FIX(ONIG_OPTION_EXTEND));
    /* see Regexp.options and Regexp.new */
    rb_define_const(rb_cRegexp, "MULTILINE", INT2FIX(ONIG_OPTION_MULTILINE));
    /* see Regexp.options and Regexp.new */
    rb_define_const(rb_cRegexp, "FIXEDENCODING", INT2FIX(ARG_ENCODING_FIXED));
    /* see Regexp.options and Regexp.new */
    rb_define_const(rb_cRegexp, "NOENCODING", INT2FIX(ARG_ENCODING_NONE));

    rb_global_variable(&reg_cache);

    rb_cMatch  = rb_define_class("MatchData", rb_cObject);
    rb_define_alloc_func(rb_cMatch, match_alloc);
    rb_undef_method(CLASS_OF(rb_cMatch), "new");
    rb_undef_method(CLASS_OF(rb_cMatch), "allocate");

    rb_define_method(rb_cMatch, "initialize_copy", rb_match_init_copy, 1);
    rb_define_method(rb_cMatch, "regexp", match_regexp, 0);
    rb_define_method(rb_cMatch, "names", match_names, 0);
    rb_define_method(rb_cMatch, "size", match_size, 0);
    rb_define_method(rb_cMatch, "length", match_size, 0);
    rb_define_method(rb_cMatch, "offset", match_offset, 1);
    rb_define_method(rb_cMatch, "byteoffset", match_byteoffset, 1);
    rb_define_method(rb_cMatch, "bytebegin", match_bytebegin, 1);
    rb_define_method(rb_cMatch, "byteend", match_byteend, 1);
    rb_define_method(rb_cMatch, "begin", match_begin, 1);
    rb_define_method(rb_cMatch, "end", match_end, 1);
    rb_define_method(rb_cMatch, "match", match_nth, 1);
    rb_define_method(rb_cMatch, "match_length", match_nth_length, 1);
    rb_define_method(rb_cMatch, "to_a", match_to_a, 0);
    rb_define_method(rb_cMatch, "[]", match_aref, -1);
    rb_define_method(rb_cMatch, "captures", match_captures, 0);
    rb_define_alias(rb_cMatch,  "deconstruct", "captures");
    rb_define_method(rb_cMatch, "named_captures", match_named_captures, -1);
    rb_define_method(rb_cMatch, "deconstruct_keys", match_deconstruct_keys, 1);
    rb_define_method(rb_cMatch, "values_at", match_values_at, -1);
    rb_define_method(rb_cMatch, "pre_match", rb_reg_match_pre, 0);
    rb_define_method(rb_cMatch, "post_match", rb_reg_match_post, 0);
    rb_define_method(rb_cMatch, "to_s", match_to_s, 0);
    rb_define_method(rb_cMatch, "inspect", match_inspect, 0);
    rb_define_method(rb_cMatch, "string", match_string, 0);
    rb_define_method(rb_cMatch, "hash", match_hash, 0);
    rb_define_method(rb_cMatch, "eql?", match_equal, 1);
    rb_define_method(rb_cMatch, "==", match_equal, 1);
    rb_define_method(rb_cMatch, "integer_at", match_integer_at, -1);
}
