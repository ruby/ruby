/**********************************************************************

  pack.c -

  $Author$
  created at: Thu Feb 10 15:17:05 JST 1994

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

#include "ruby/internal/config.h"

#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <sys/types.h>

#include "internal.h"
#include "internal/array.h"
#include "internal/bits.h"
#include "internal/gc.h"
#include "internal/numeric.h"
#include "internal/string.h"
#include "internal/symbol.h"
#include "internal/variable.h"
#include "ruby/util.h"

#include "builtin.h"

/*
 * It is intentional that the condition for natstr is HAVE_TRUE_LONG_LONG
 * instead of HAVE_LONG_LONG or LONG_LONG.
 * This means q! and Q! means always the standard long long type and
 * causes ArgumentError for platforms which has no long long type,
 * even if the platform has an implementation specific 64bit type.
 * This behavior is consistent with the document of pack/unpack.
 */
#ifdef HAVE_TRUE_LONG_LONG
static const char natstr[] = "sSiIlLqQjJ";
# define endstr natstr
#else
static const char natstr[] = "sSiIlLjJ";
static const char endstr[] = "sSiIlLqQjJ";
#endif

#ifdef HAVE_TRUE_LONG_LONG
/* It is intentional to use long long instead of LONG_LONG. */
# define NATINT_LEN_Q NATINT_LEN(long long, 8)
#else
# define NATINT_LEN_Q 8
#endif

#if SIZEOF_SHORT != 2 || SIZEOF_LONG != 4 || (defined(HAVE_TRUE_LONG_LONG) && SIZEOF_LONG_LONG != 8)
# define NATINT_PACK
#endif

#ifdef DYNAMIC_ENDIAN
/* for universal binary of MacOS X */
/* useless since autoconf 2.63? */
static int
is_bigendian(void)
{
    static const union {int i; char b[1];} endian_value = {1};
    return !endian_value.b[0];
}
# define BIGENDIAN_P() (is_bigendian())
#elif defined(WORDS_BIGENDIAN)
# define BIGENDIAN_P() 1
#else
# define BIGENDIAN_P() 0
#endif

#ifdef NATINT_PACK
# define NATINT_LEN(type,len) (natint?(int)sizeof(type):(int)(len))
# define NATINT_ALIGN(type,len) (natint?(int)RUBY_ALIGNOF(type):(int)(len))
# define USING_NATINT(expr) expr
#else
# define NATINT_LEN(type,len) ((int)sizeof(type))
# define NATINT_ALIGN(type,len) ((int)RUBY_ALIGNOF(type))
# define USING_NATINT(expr) /* void */
#endif

typedef union {
    float f;
    uint32_t u;
    char buf[4];
} FLOAT_SWAPPER;
typedef union {
    double d;
    uint64_t u;
    char buf[8];
} DOUBLE_SWAPPER;
#define swapf(x) swap32(x)
#define swapd(x) swap64(x)

#define rb_ntohf(x) (BIGENDIAN_P()?(x):swapf(x))
#define rb_ntohd(x) (BIGENDIAN_P()?(x):swapd(x))
#define rb_htonf(x) (BIGENDIAN_P()?(x):swapf(x))
#define rb_htond(x) (BIGENDIAN_P()?(x):swapd(x))
#define rb_htovf(x) (BIGENDIAN_P()?swapf(x):(x))
#define rb_htovd(x) (BIGENDIAN_P()?swapd(x):(x))
#define rb_vtohf(x) (BIGENDIAN_P()?swapf(x):(x))
#define rb_vtohd(x) (BIGENDIAN_P()?swapd(x):(x))

#define FLOAT_CONVWITH(x)	FLOAT_SWAPPER x;
#define HTONF(x)	((x).u = rb_htonf((x).u))
#define HTOVF(x)	((x).u = rb_htovf((x).u))
#define NTOHF(x)	((x).u = rb_ntohf((x).u))
#define VTOHF(x)	((x).u = rb_vtohf((x).u))

#define DOUBLE_CONVWITH(x)	DOUBLE_SWAPPER x;
#define HTOND(x)	((x).u = rb_htond((x).u))
#define HTOVD(x)	((x).u = rb_htovd((x).u))
#define NTOHD(x)	((x).u = rb_ntohd((x).u))
#define VTOHD(x)	((x).u = rb_vtohd((x).u))

#define MAX_INTEGER_PACK_SIZE 8

static const char toofew[] = "too few arguments";
static const char intoitself[] = "cannot pack buffer object into itself";

static void encodes(VALUE,const char*,rb_len_t,int,int);
static void qpencode(VALUE,VALUE,rb_len_t);

static unsigned long utf8_to_uv(const char*,rb_len_t*);

static ID id_associated;

struct pack_associates {
    size_t len;
    size_t capa;
    VALUE *entries;
};

static void
pack_associates_mark(void *ptr)
{
    const struct pack_associates *data = ptr;
    for (size_t i = 0; i < data->len; i++) {
        rb_gc_mark(data->entries[i]);
    }
}

static void
pack_associates_free(void *ptr)
{
    struct pack_associates *data = ptr;
    if (data->entries) {
        SIZED_FREE_N(data->entries, data->capa);
    }
}

static size_t
pack_associates_memsize(const void *ptr)
{
    const struct pack_associates *data = ptr;
    return data->capa * sizeof(VALUE);
}

static const rb_data_type_t pack_associates_type = {
    .wrap_struct_name = "pack/associates",
    .function = {
        .dmark = pack_associates_mark,
        .dfree = pack_associates_free,
        .dsize = pack_associates_memsize,
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_EMBEDDABLE | RUBY_TYPED_FROZEN_SHAREABLE,
};

static VALUE
pack_associates_new(void)
{
    struct pack_associates *data;
    return TypedData_Make_Struct(0, struct pack_associates, &pack_associates_type, data);
}

static void
pack_associates_push(VALUE obj, VALUE str)
{
    struct pack_associates *data;
    TypedData_Get_Struct(obj, struct pack_associates, &pack_associates_type, data);
    if (data->len == data->capa) {
        size_t new_capa = data->capa ? data->capa * 2 : 1;
        if (data->entries) {
            SIZED_REALLOC_N(data->entries, VALUE, new_capa, data->capa);
        }
        else {
            data->entries = ALLOC_N(VALUE, new_capa);
        }
        data->capa = new_capa;
    }
    RB_OBJ_WRITE(obj, &data->entries[data->len++], str);
}

static void
str_associate(VALUE str, VALUE add)
{
    /* assert(NIL_P(rb_attr_get(str, id_associated))); */
    rb_ivar_set(str, id_associated, add);
}

static VALUE
str_associated(VALUE str)
{
    VALUE associates = rb_ivar_lookup(str, id_associated, Qfalse);
    if (!associates)
        rb_raise(rb_eArgError, "no associated pointer");
    return associates;
}

static VALUE
associated_pointer(VALUE associates, const char *t)
{
    const struct pack_associates *data;
    TypedData_Get_Struct(associates, struct pack_associates, &pack_associates_type, data);
    for (size_t i = 0; i < data->len; i++) {
        VALUE tmp = data->entries[i];
        if (RB_TYPE_P(tmp, T_STRING) && RSTRING_PTR(tmp) == t) return tmp;
    }
    rb_raise(rb_eArgError, "non associated pointer");
    UNREACHABLE_RETURN(Qnil);
}

RBIMPL_ATTR_NORETURN()
static void
unknown_directive(const char *mode, char type, VALUE fmt)
{
    char unknown[5];

    if (ISPRINT(type)) {
        unknown[0] = type;
        unknown[1] = '\0';
    }
    else {
        snprintf(unknown, sizeof(unknown), "\\x%.2x", type & 0xff);
    }
    fmt = rb_str_quote_unprintable(fmt);
    rb_raise(rb_eArgError, "unknown %s directive '%s' in '%"PRIsVALUE"'",
            mode, unknown, fmt);
}

static float
VALUE_to_float(VALUE obj)
{
    VALUE v = rb_to_float(obj);
    double d = RFLOAT_VALUE(v);

    if (isnan(d)) {
        return NAN;
    }
    else if (d < -FLT_MAX) {
        return -INFINITY;
    }
    else if (d <= FLT_MAX) {
        return d;
    }
    else {
        return INFINITY;
    }
}

static void
str_expand_fill(VALUE res, int c, rb_len_t len)
{
    rb_len_t olen = RSTRING_LEN(res);
    memset(RSTRING_PTR(res) + olen, c, len);
    rb_str_set_len(res, olen + len);
}

static char *
skip_to_eol(const char *p, const char *pend)
{
    p = memchr(p, '\n', pend - p);
    return (char *)(p ? p + 1 : pend);
}

#define skip_blank(p, type) \
    (ISSPACE(type) || (type == '#' && (p = skip_to_eol(p, pend), 1)))

#ifndef NATINT_PACK
# define pack_modifiers(p, pe, t, n, e) pack_modifiers(p, pe, t, e)
#endif
static const char *
pack_modifiers(const char *p, const char *pend, char type, int *natint, int *explicit_endian)
{
    while (p < pend) {
        switch (*p) {
          case '_':
          case '!':
            if (strchr(natstr, type)) {
                USING_NATINT(*natint = 1);
                p++;
            }
            else {
                rb_raise(rb_eArgError, "'%c' allowed only after types %s", *p, natstr);
            }
            break;

          case '<':
          case '>':
            if (!strchr(endstr, type)) {
                rb_raise(rb_eArgError, "'%c' allowed only after types %s", *p, endstr);
            }
            if (*explicit_endian) {
                rb_raise(rb_eRangeError, "Can't use both '<' and '>'");
            }
            *explicit_endian = *p++;
            break;
          default:
            return (char *)p;
        }
    }
    return p;
}

#ifndef NATINT_PACK
# define pack_alignof(t, n) pack_alignof(t)
#endif
static size_t
pack_alignof(char type, int natint)
{
    switch (type) {
      case 'c': case 'C':
        return RUBY_ALIGNOF(char);
      case 's': case 'S':
        return NATINT_ALIGN(short, 2);
      case 'i': case 'I':
        return RUBY_ALIGNOF(int);
      case 'l': case 'L':
        return NATINT_ALIGN(long, 4);
      case 'q': case 'Q':
        return RUBY_ALIGNOF(int64_t);
      case 'j':
        return RUBY_ALIGNOF(intptr_t);
      case 'J':
        return RUBY_ALIGNOF(uintptr_t);
      case 'n': case 'v':
        return RUBY_ALIGNOF(uint16_t);
      case 'N': case 'V':
        return RUBY_ALIGNOF(uint32_t);
      case 'f': case 'F': case 'e': case 'g':
        return RUBY_ALIGNOF(float);
      case 'd': case 'D': case 'E': case 'G':
        return RUBY_ALIGNOF(double);
      case 'p': case 'P':
        return RUBY_ALIGNOF(char *);
      default:
        return 0;
    }
}

static rb_len_t
pack_align_pad(rb_len_t pos, rb_len_t base, size_t alignment)
{
    rb_len_t offset, mod;

    if (alignment <= 1) return 0;
    if (alignment > RB_LEN_MAX) rb_raise(rb_eRangeError, "alignment too big");
    offset = pos - base;
    mod = offset % (rb_len_t)alignment;
    if (mod < 0) mod += alignment;
    return mod ? (rb_len_t)alignment - mod : 0;
}

static char *
pack_alignment(const char *p, const char *pend, VALUE fmt, size_t *alignment)
{
    char type;
    int explicit_endian = 0;
    USING_NATINT(int natint = 0);

    if (p >= pend) {
        rb_raise(rb_eArgError, "missing alignment");
    }
    type = *p++;
    p = pack_modifiers(p, pend, type, &natint, &explicit_endian);
    if (explicit_endian) {
        rb_raise(rb_eArgError, "endian modifier is not allowed for alignment");
    }
    *alignment = pack_alignof(type, natint);
    if (!*alignment) {
        unknown_directive("alignment", type, fmt);
    }
    return (char *)p;
}

static char *
pack_alignment_size(const char *p, const char *pend, VALUE fmt, size_t *alignment)
{
    if (p < pend && ISDIGIT(*p)) {
        errno = 0;
        *alignment = STRTOUL(p, (char**)&p, 10);
        if (*alignment <= 0 || errno) {
            rb_raise(rb_eRangeError, "invalid alignment");
        }
        return (char *)p;
    }
    return pack_alignment(p, pend, fmt, alignment);
}

static VALUE
pack_pack(rb_execution_context_t *ec, VALUE ary, VALUE fmt, VALUE buffer)
{
    const char *p, *pend;
    VALUE res, from, associates = 0;
    rb_len_t len, idx, plen;
    const char *ptr;
    int enc_info = 1;		/* 0 - BINARY, 1 - US-ASCII, 2 - UTF-8 */
    int integer_size, bigendian_p;
    rb_len_t align_base;

    StringValue(fmt);
    rb_must_asciicompat(fmt);
    p = RSTRING_PTR(fmt);
    pend = p + RSTRING_LEN(fmt);

    if (NIL_P(buffer)) {
        res = rb_str_buf_new(0);
    }
    else {
        if (!RB_TYPE_P(buffer, T_STRING))
            rb_raise(rb_eTypeError, "buffer must be String, not %s", rb_obj_classname(buffer));
        rb_str_modify(buffer);
        res = buffer;
    }

    idx = 0;
    align_base = RSTRING_LEN(res);

#define TOO_FEW (rb_raise(rb_eArgError, toofew), 0)
#define MORE_ITEM (idx < RARRAY_LEN(ary))
#define THISFROM (MORE_ITEM ? RARRAY_AREF(ary, idx) : TOO_FEW)
#define NEXTFROM (MORE_ITEM ? RARRAY_AREF(ary, idx++) : TOO_FEW)
#define NOT_BUFFER(val) (((val) == res) ? rb_raise(rb_eArgError, intoitself) : (void)0)
#define STR_FROM(val) NOT_BUFFER(StringValue(val))

    while (p < pend) {
        int explicit_endian = 0;
        size_t align = 0;
        bool star = false;
        if (RSTRING_END(fmt) != pend) {
            rb_raise(rb_eRuntimeError, "format string modified");
        }
        const char type = *p++; /* get data type */
        USING_NATINT(int natint = 0);	/* native integer */

        if (skip_blank(p, type)) continue;

        /* Directives that do not take modifiers. */
        if ((type == 'x' || type == '@') && p < pend && *p == '!') {
            p++;
            p = pack_alignment_size(p, pend, fmt, &align);
            len = pack_align_pad(RSTRING_LEN(res), type == '@' ? 0 : align_base, align);
            rb_str_modify_expand(res, len);
            str_expand_fill(res, '\0', len);
            continue;
        }

        p = pack_modifiers(p, pend, type, &natint, &explicit_endian);

        if (*p == '*') {	/* set data length */
            star = true;
            len = strchr("@Xxu", type) ? 0
                : strchr("PMm", type) ? 1
                : RARRAY_LEN(ary) - idx;
            p++;
        }
        else if (ISDIGIT(*p)) {
            errno = 0;
            len = STRTOUL(p, (char**)&p, 10);
            if (len < 0 || errno) {
                rb_raise(rb_eRangeError, "pack length too big");
            }
        }
        else {
            len = 1;
        }

        switch (type) {
          case 'U':
            /* if encoding is US-ASCII, upgrade to UTF-8 */
            if (enc_info == 1) enc_info = 2;
            break;
          case 'm': case 'M': case 'u':
            /* keep US-ASCII (do nothing) */
            break;
          default:
            /* fall back to BINARY */
            enc_info = 0;
            break;
        }
        switch (type) {
          case 'A': case 'a': case 'Z':
          case 'B': case 'b':
          case 'H': case 'h':
            from = NEXTFROM;
            if (NIL_P(from)) {
                ptr = "";
                plen = 0;
            }
            else {
                STR_FROM(from);
                ptr = RSTRING_PTR(from);
                plen = RSTRING_LEN(from);
            }

            /* The conversion of from with #to_str may have modified fmt,
             * so p may be a dangling pointer; use star instead of p[-1]. */
            if (star)
                len = plen;

            switch (type) {
              case 'a':		/* arbitrary binary string (null padded)  */
              case 'A':         /* arbitrary binary string (ASCII space padded) */
              case 'Z':         /* null terminated string  */
                if (plen >= len) {
                    rb_str_buf_cat(res, ptr, len);
                    if (star && type == 'Z')
                        rb_str_buf_cat(res, "", 1);
                }
                else {
                    rb_str_modify_expand(res, len);
                    rb_str_buf_cat(res, ptr, plen);
                    str_expand_fill(res, (type == 'A' ? ' ' : '\0'), len - plen);
                }
                break;

#define castchar(from) (char)((from) & 0xff)

              case 'b':		/* bit string (ascending) */
                {
                    int byte = 0;
                    rb_len_t i, j = 0;

                    if (len > plen) {
                        j = (len - plen + 1)/2;
                        len = plen;
                    }
                    for (i=0; i++ < len; ptr++) {
                        if (*ptr & 1)
                            byte |= 128;
                        if (i & 7)
                            byte >>= 1;
                        else {
                            char c = castchar(byte);
                            rb_str_buf_cat(res, &c, 1);
                            byte = 0;
                        }
                    }
                    if (len & 7) {
                        char c;
                        byte >>= 7 - (len & 7);
                        c = castchar(byte);
                        rb_str_buf_cat(res, &c, 1);
                    }
                    len = j;
                    goto grow;
                }
                break;

              case 'B':		/* bit string (descending) */
                {
                    int byte = 0;
                    rb_len_t i, j = 0;

                    if (len > plen) {
                        j = (len - plen + 1)/2;
                        len = plen;
                    }
                    for (i=0; i++ < len; ptr++) {
                        byte |= *ptr & 1;
                        if (i & 7)
                            byte <<= 1;
                        else {
                            char c = castchar(byte);
                            rb_str_buf_cat(res, &c, 1);
                            byte = 0;
                        }
                    }
                    if (len & 7) {
                        char c;
                        byte <<= 7 - (len & 7);
                        c = castchar(byte);
                        rb_str_buf_cat(res, &c, 1);
                    }
                    len = j;
                    goto grow;
                }
                break;

              case 'h':		/* hex string (low nibble first) */
                {
                    int byte = 0;
                    rb_len_t i, j = 0;

                    if (len > plen) {
                        j = (len + 1) / 2 - (plen + 1) / 2;
                        len = plen;
                    }
                    for (i=0; i++ < len; ptr++) {
                        if (ISALPHA(*ptr))
                            byte |= (((*ptr & 15) + 9) & 15) << 4;
                        else
                            byte |= (*ptr & 15) << 4;
                        if (i & 1)
                            byte >>= 4;
                        else {
                            char c = castchar(byte);
                            rb_str_buf_cat(res, &c, 1);
                            byte = 0;
                        }
                    }
                    if (len & 1) {
                        char c = castchar(byte);
                        rb_str_buf_cat(res, &c, 1);
                    }
                    len = j;
                    goto grow;
                }
                break;

              case 'H':		/* hex string (high nibble first) */
                {
                    int byte = 0;
                    rb_len_t i, j = 0;

                    if (len > plen) {
                        j = (len + 1) / 2 - (plen + 1) / 2;
                        len = plen;
                    }
                    for (i=0; i++ < len; ptr++) {
                        if (ISALPHA(*ptr))
                            byte |= ((*ptr & 15) + 9) & 15;
                        else
                            byte |= *ptr & 15;
                        if (i & 1)
                            byte <<= 4;
                        else {
                            char c = castchar(byte);
                            rb_str_buf_cat(res, &c, 1);
                            byte = 0;
                        }
                    }
                    if (len & 1) {
                        char c = castchar(byte);
                        rb_str_buf_cat(res, &c, 1);
                    }
                    len = j;
                    goto grow;
                }
                break;
            }
            RB_GC_GUARD(from);
            break;

          case 'c':		/* signed char */
          case 'C':		/* unsigned char */
            integer_size = 1;
            bigendian_p = BIGENDIAN_P(); /* not effective */
            goto pack_integer;

          case 's':		/* s for int16_t, s! for signed short */
          case 'S':		/* S for uint16_t, S! for unsigned short */
            integer_size = NATINT_LEN(short, 2);
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'i':		/* i and i! for signed int */
          case 'I':		/* I and I! for unsigned int */
            integer_size = (int)sizeof(int);
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'l':		/* l for int32_t, l! for signed long */
          case 'L':		/* L for uint32_t, L! for unsigned long */
            integer_size = NATINT_LEN(long, 4);
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'q':		/* q for int64_t, q! for signed long long */
          case 'Q':		/* Q for uint64_t, Q! for unsigned long long */
            integer_size = NATINT_LEN_Q;
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'j':		/* j for intptr_t */
            integer_size = sizeof(intptr_t);
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'J':		/* J for uintptr_t */
            integer_size = sizeof(uintptr_t);
            bigendian_p = BIGENDIAN_P();
            goto pack_integer;

          case 'n':		/* 16 bit (2 bytes) integer (network byte-order)  */
            integer_size = 2;
            bigendian_p = 1;
            goto pack_integer;

          case 'N':		/* 32 bit (4 bytes) integer (network byte-order) */
            integer_size = 4;
            bigendian_p = 1;
            goto pack_integer;

          case 'v':		/* 16 bit (2 bytes) integer (VAX byte-order) */
            integer_size = 2;
            bigendian_p = 0;
            goto pack_integer;

          case 'V':		/* 32 bit (4 bytes) integer (VAX byte-order) */
            integer_size = 4;
            bigendian_p = 0;
            goto pack_integer;

          pack_integer:
            if (explicit_endian) {
                bigendian_p = explicit_endian == '>';
            }
            if (integer_size > MAX_INTEGER_PACK_SIZE)
                rb_bug("unexpected integer size for pack: %d", integer_size);
            while (len-- > 0) {
                char intbuf[MAX_INTEGER_PACK_SIZE];

                from = NEXTFROM;
                rb_integer_pack(from, intbuf, integer_size, 1, 0,
                    INTEGER_PACK_2COMP |
                    (bigendian_p ? INTEGER_PACK_BIG_ENDIAN : INTEGER_PACK_LITTLE_ENDIAN));
                rb_str_buf_cat(res, intbuf, integer_size);
            }
            break;

          case 'f':		/* single precision float in native format */
          case 'F':		/* ditto */
            while (len-- > 0) {
                float f;

                from = NEXTFROM;
                f = VALUE_to_float(from);
                rb_str_buf_cat(res, (char*)&f, sizeof(float));
            }
            break;

          case 'e':		/* single precision float in VAX byte-order */
            while (len-- > 0) {
                FLOAT_CONVWITH(tmp);

                from = NEXTFROM;
                tmp.f = VALUE_to_float(from);
                HTOVF(tmp);
                rb_str_buf_cat(res, tmp.buf, sizeof(float));
            }
            break;

          case 'E':		/* double precision float in VAX byte-order */
            while (len-- > 0) {
                DOUBLE_CONVWITH(tmp);
                from = NEXTFROM;
                tmp.d = RFLOAT_VALUE(rb_to_float(from));
                HTOVD(tmp);
                rb_str_buf_cat(res, tmp.buf, sizeof(double));
            }
            break;

          case 'd':		/* double precision float in native format */
          case 'D':		/* ditto */
            while (len-- > 0) {
                double d;

                from = NEXTFROM;
                d = RFLOAT_VALUE(rb_to_float(from));
                rb_str_buf_cat(res, (char*)&d, sizeof(double));
            }
            break;

          case 'g':		/* single precision float in network byte-order */
            while (len-- > 0) {
                FLOAT_CONVWITH(tmp);
                from = NEXTFROM;
                tmp.f = VALUE_to_float(from);
                HTONF(tmp);
                rb_str_buf_cat(res, tmp.buf, sizeof(float));
            }
            break;

          case 'G':		/* double precision float in network byte-order */
            while (len-- > 0) {
                DOUBLE_CONVWITH(tmp);

                from = NEXTFROM;
                tmp.d = RFLOAT_VALUE(rb_to_float(from));
                HTOND(tmp);
                rb_str_buf_cat(res, tmp.buf, sizeof(double));
            }
            break;

          case 'x':		/* null byte */
          grow:
            rb_str_modify_expand(res, len);
            str_expand_fill(res, '\0', len);
            break;

          case 'X':		/* back up byte */
          shrink:
            plen = RSTRING_LEN(res);
            if (plen < len)
                rb_raise(rb_eArgError, "X outside of string");
            rb_str_set_len(res, plen - len);
            break;

          case '@':		/* null fill to absolute position */
            len -= RSTRING_LEN(res);
            if (len > 0) goto grow;
            len = -len;
            if (len > 0) goto shrink;
            break;

          case '%':
            rb_raise(rb_eArgError, "%% is not supported");
            break;

          case 'U':		/* Unicode character */
            while (len-- > 0) {
                SIGNED_VALUE l;
                char buf[8];
                int le;

                from = NEXTFROM;
                from = rb_to_int(from);
                l = NUM2LONG(from);
                if (l < 0) {
                    rb_raise(rb_eRangeError, "pack(U): value out of range");
                }
                le = rb_uv_to_utf8(buf, l);
                rb_str_buf_cat(res, (char*)buf, le);
            }
            break;

          case 'r':  /* r for SLEB128 encoding (signed) */
          case 'R': /* R for ULEB128 encoding (unsigned) */
            {
                int pack_flags = INTEGER_PACK_LITTLE_ENDIAN;

                if (type == 'r') {
                    pack_flags |= INTEGER_PACK_2COMP;
                }

                while (len-- > 0) {
                    size_t numbytes, nlz_bits;
                    int sign, extra = 0;
                    char *cp;

                    from = NEXTFROM;
                    from = rb_to_int(from);
                    if (type == 'R' && rb_int_negative_p(from)) {
                        rb_raise(rb_eArgError, "can't encode negative numbers in ULEB128");
                    }

                    numbytes = rb_absint_numwords(from, 7, &nlz_bits);
                    if (numbytes == 0) {
                        numbytes = 1;
                    }
                    else if (nlz_bits == 0 && type == 'r') {
                        /* No leading zero bits, we need an extra byte for sign extension */
                        extra = 1;
                    }
                    rb_str_modify_expand(res, numbytes + extra);

                    rb_len_t start = RSTRING_LEN(res);

                    cp = RSTRING_PTR(res) + start;
                    sign = rb_integer_pack(from, cp, numbytes, 1, 1, pack_flags);

                    if (extra) {
                        /* Need an extra byte */
                        cp[numbytes++] = sign < 0 ? 0x7f : 0x00;
                    }
                    rb_str_set_len(res, start + numbytes);

                    while (1 < numbytes) {
                        *cp |= 0x80;
                        cp++;
                        numbytes--;
                    }
                }
            }
            break;
          case 'u':		/* uuencoded string */
          case 'm':		/* base64 encoded string */
            from = NEXTFROM;
            STR_FROM(from);
            ptr = RSTRING_PTR(from);
            plen = RSTRING_LEN(from);

            if (len == 0 && type == 'm') {
                encodes(res, ptr, plen, type, 0);
                ptr += plen;
                break;
            }
            if (len <= 2)
                len = 45;
            else if (len > 63 && type == 'u')
                len = 63;
            else
                len = len / 3 * 3;
            while (plen > 0) {
                rb_len_t todo;

                if (plen > len)
                    todo = len;
                else
                    todo = plen;
                encodes(res, ptr, todo, type, 1);
                plen -= todo;
                ptr += todo;
            }
            RB_GC_GUARD(from);
            break;

          case 'M':		/* quoted-printable encoded string */
            from = rb_obj_as_string(NEXTFROM);
            NOT_BUFFER(from);
            if (len <= 1)
                len = 72;
            qpencode(res, from, len);
            break;

          case 'P':		/* pointer to packed byte string */
            from = THISFROM;
            if (!NIL_P(from)) {
                STR_FROM(from);
                if (RSTRING_LEN(from) < len) {
                    rb_raise(rb_eArgError, "too short buffer for P(%"PRIdLEN" for %"PRIdLEN")",
                             RSTRING_LEN(from), len);
                }
            }
            len = 1;
            /* FALL THROUGH */
          case 'p':		/* pointer to string */
            while (len-- > 0) {
                const char *t = 0;
                from = NEXTFROM;
                if (!NIL_P(from)) {
                    STR_FROM(from);
                }
                if (!associates) {
                    associates = pack_associates_new();
                }
                if (!NIL_P(from)) {
                    pack_associates_push(associates, from);
                    t = RSTRING_PTR(from);
                }
                rb_str_buf_cat(res, (char*)&t, sizeof(char*));
            }
            break;

          case 'w':		/* BER compressed integer  */
            while (len-- > 0) {
                size_t numbytes;
                int sign;
                char *cp;

                from = NEXTFROM;
                from = rb_to_int(from);
                if (rb_int_negative_p(from))
                    rb_raise(rb_eArgError, "can't compress negative numbers");
                numbytes = rb_absint_numwords(from, 7, NULL);
                if (numbytes == 0)
                    numbytes = 1;
                rb_str_modify_expand(res, numbytes);

                cp = RSTRING_END(res);
                sign = rb_integer_pack(from, cp, numbytes, 1, 1, INTEGER_PACK_BIG_ENDIAN);
                rb_str_set_len(res, RSTRING_LEN(res) + numbytes);

                /* paranoiac checks */
                if (UNLIKELY(sign < 0))
                    rb_bug("rb_integer_pack returned negative for non-negative integer");
                if (UNLIKELY(sign == 2))
                    rb_bug("buffer size problem?");

                while (1 < numbytes) {
                    *cp |= 0x80;
                    cp++;
                    numbytes--;
                }
            }
            break;

          default: {
            unknown_directive("pack", type, fmt);
            break;
          }
        }
    }

    if (NIL_P(buffer)) {
        /* The result was built by doubling its buffer (rb_str_buf_cat), so
         * a length just past a doubling step keeps the whole doubled
         * capacity.  Copy it out at its exact size instead; the copy is
         * cheap next to the packing itself.  A caller-supplied buffer is
         * left alone: it is the caller's string. */
        rb_len_t res_len = RSTRING_LEN(res);
        if (rb_str_capacity(res) - res_len >= 64) {
            res = rb_str_new(RSTRING_PTR(res), res_len);
        }
    }
    if (associates) {
        OBJ_FREEZE(associates);
        str_associate(res, associates);
    }
    switch (enc_info) {
      case 1:
        ENCODING_CODERANGE_SET(res, rb_usascii_encindex(),
                               align_base ? ENC_CODERANGE_UNKNOWN : ENC_CODERANGE_7BIT);
        break;
      case 2:
        rb_enc_set_index(res, rb_utf8_encindex());
        break;
      default:
        /* do nothing, keep ASCII-8BIT */
        break;
    }
    return res;
}

VALUE
rb_ec_pack_ary(rb_execution_context_t *ec, VALUE ary, VALUE fmt, VALUE buffer)
{
    return pack_pack(ec, ary, fmt, buffer);
}

static const char uu_table[] =
"`!\"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_";
static const char b64_table[] =
"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static signed char b64_xtable[256];

static void
encodes(VALUE str, const char *s0, rb_len_t len, int type, int tail_lf)
{
    enum {buff_size = 4096, encoded_unit = 4, input_unit = 3};
    char buff[buff_size + 1];	/* +1 for tail_lf */
    rb_len_t i = 0;
    const char *const trans = type == 'u' ? uu_table : b64_table;
    char padding;
    const unsigned char *s = (const unsigned char *)s0;

    if (type == 'u') {
        buff[i++] = (char)len + ' ';
        padding = '`';
    }
    else {
        padding = '=';
    }
    while (len >= input_unit) {
        while (len >= input_unit && buff_size-i >= encoded_unit) {
            buff[i++] = trans[077 & (*s >> 2)];
            buff[i++] = trans[077 & (((*s << 4) & 060) | ((s[1] >> 4) & 017))];
            buff[i++] = trans[077 & (((s[1] << 2) & 074) | ((s[2] >> 6) & 03))];
            buff[i++] = trans[077 & s[2]];
            s += input_unit;
            len -= input_unit;
        }
        if (buff_size-i < encoded_unit) {
            rb_str_buf_cat(str, buff, i);
            i = 0;
        }
    }

    if (len == 2) {
        buff[i++] = trans[077 & (*s >> 2)];
        buff[i++] = trans[077 & (((*s << 4) & 060) | ((s[1] >> 4) & 017))];
        buff[i++] = trans[077 & (((s[1] << 2) & 074) | (('\0' >> 6) & 03))];
        buff[i++] = padding;
    }
    else if (len == 1) {
        buff[i++] = trans[077 & (*s >> 2)];
        buff[i++] = trans[077 & (((*s << 4) & 060) | (('\0' >> 4) & 017))];
        buff[i++] = padding;
        buff[i++] = padding;
    }
    if (tail_lf) buff[i++] = '\n';
    rb_str_buf_cat(str, buff, i);
    if ((size_t)i > sizeof(buff)) rb_bug("encodes() buffer overrun");
}

static const char hex_table[] = "0123456789ABCDEF";

static void
qpencode(VALUE str, VALUE from, rb_len_t len)
{
    char buff[1024];
    rb_len_t i = 0;
    long n = 0, prev = EOF;
    unsigned char *s = (unsigned char*)RSTRING_PTR(from);
    unsigned char *send = s + RSTRING_LEN(from);

    while (s < send) {
        if ((*s > 126) ||
            (*s < 32 && *s != '\n' && *s != '\t') ||
            (*s == '=')) {
            buff[i++] = '=';
            buff[i++] = hex_table[*s >> 4];
            buff[i++] = hex_table[*s & 0x0f];
            n += 3;
            prev = EOF;
        }
        else if (*s == '\n') {
            if (prev == ' ' || prev == '\t') {
                buff[i++] = '=';
                buff[i++] = *s;
            }
            buff[i++] = *s;
            n = 0;
            prev = *s;
        }
        else {
            buff[i++] = *s;
            n++;
            prev = *s;
        }
        if (n > len) {
            buff[i++] = '=';
            buff[i++] = '\n';
            n = 0;
            prev = '\n';
        }
        if (i > 1024 - 5) {
            rb_str_buf_cat(str, buff, i);
            i = 0;
        }
        s++;
    }
    if (n > 0) {
        buff[i++] = '=';
        buff[i++] = '\n';
    }
    if (i > 0) {
        rb_str_buf_cat(str, buff, i);
    }
    RB_GC_GUARD(from);
}

static inline int
hex2num(char c)
{
    int n;
    n = ruby_digit36_to_number_table[(unsigned char)c];
    if (16 <= n)
        n = -1;
    return n;
}

#define PACK_LENGTH_ADJUST_SIZE(sz) do {	\
    tmp_len = 0;				\
    if (mode == UNPACK_ARRAY) { 		\
        rb_ary_modify_expand(ary, len); 	\
    }						\
    if (len > (rb_len_t)((send-s)/(sz))) {	\
        if (!star) {				\
            tmp_len = len-(send-s)/(sz);	\
        }					\
        len = (send-s)/(sz);			\
    }						\
} while (0)

#define PACK_ITEM_ADJUST() do { \
    if (tmp_len > 0 && mode == UNPACK_ARRAY) \
        rb_ary_resize(ary, RARRAY_LEN(ary)+tmp_len); \
} while (0)

/* Workaround for Oracle Developer Studio (Oracle Solaris Studio)
 * 12.4/12.5/12.6 C compiler optimization bug
 * with "-xO4" optimization option.
 */
#if defined(__SUNPRO_C) && 0x5130 <= __SUNPRO_C && __SUNPRO_C <= 0x5150
# define AVOID_CC_BUG volatile
#else
# define AVOID_CC_BUG
#endif

enum unpack_mode {
    UNPACK_ARRAY,
    UNPACK_BLOCK,
    UNPACK_1
};

static VALUE
pack_unpack_internal(VALUE str, VALUE fmt, VALUE ofs, enum unpack_mode mode)
{
#define hexdigits ruby_hexdigits
    const char *s, *send;
    const char *p, *pend;
    VALUE ary, associates = Qfalse;
    rb_len_t len;
    AVOID_CC_BUG rb_len_t tmp_len;
    int signed_p, integer_size, bigendian_p;
    rb_len_t align_base;
    const char *sptr;
    rb_len_t slen;
    const char *fptr;
    rb_len_t flen;
#define UNPACK_PUSH(item) do {\
        VALUE item_val = (item);\
        if ((mode) == UNPACK_BLOCK) {\
            rb_yield(item_val);\
            /* The block may have modified str and invalidated s */ \
            if (RSTRING_PTR(str) != sptr || RSTRING_LEN(str) != slen) {\
                rb_raise(rb_eRuntimeError, "string modified");\
            }\
            /* The block may have also modified fmt and invalidated p */ \
            if (RSTRING_PTR(fmt) != fptr || RSTRING_LEN(fmt) != flen) {\
                rb_raise(rb_eRuntimeError, "format string modified");\
            }\
        }\
        else if ((mode) == UNPACK_ARRAY) {\
            rb_ary_push(ary, item_val);\
        }\
        else /* if ((mode) == UNPACK_1) { */ {\
            return item_val; \
        }\
    } while (0)

    StringValue(str);
    StringValue(fmt);
    rb_len_t offset = NUM2LEN(ofs);
    rb_must_asciicompat(fmt);

    len = RSTRING_LEN(str);
    if (offset < 0 ? (offset += len) < 0 : offset > len) {
        rb_raise(rb_eArgError, "offset outside of string");
    }

    s = RSTRING_PTR(str);
    send = s + len;
    sptr = s;
    slen = len;
    s += offset;
    align_base = offset;

    p = RSTRING_PTR(fmt);
    pend = p + RSTRING_LEN(fmt);
    fptr = p;
    flen = RSTRING_LEN(fmt);

#define UNPACK_FETCH(var, type) (memcpy((var), s, sizeof(type)), s += sizeof(type))

    ary = mode == UNPACK_ARRAY ? rb_ary_new() : Qnil;
    while (p < pend) {
        int explicit_endian = 0;
        const char type = *p++;
        size_t align = 0;
        int star = 0;
        USING_NATINT(int natint = 0);	/* native integer */

        if (skip_blank(p, type)) continue;

        /* Directives that do not take modifiers. */
        if ((type == 'x' || type == '@') && p < pend && *p == '!') {
            p++;
            p = pack_alignment_size(p, pend, fmt, &align);
            len = pack_align_pad(s - RSTRING_PTR(str), type == '@' ? 0 : align_base, align);
            if (len > send - s) {
                rb_raise(rb_eArgError, type == '@' ? "@ outside of string" : "x outside of string");
            }
            s += len;
            continue;
        }

        p = pack_modifiers(p, pend, type, &natint, &explicit_endian);

        if (p >= pend)
            len = 1;
        else if (*p == '*') {
            star = 1;
            len = send - s;
            p++;
        }
        else if (ISDIGIT(*p)) {
            errno = 0;
            len = STRTOUL(p, (char**)&p, 10);
            if (len < 0 || errno) {
                rb_raise(rb_eRangeError, "pack length too big");
            }
        }
        else {
            len = (type != '@');
        }

        switch (type) {
          case '%':
            rb_raise(rb_eArgError, "%% is not supported");
            break;

          case 'A':
            if (len > send - s) len = send - s;
            {
                rb_len_t end = len;
                const char *t = s + len - 1;

                while (t >= s) {
                    if (*t != ' ' && *t != '\0') break;
                    t--; len--;
                }
                UNPACK_PUSH(rb_str_new(s, len));
                s += end;
            }
            break;

          case 'Z':
            {
                const char *t = s;

                if (len > send-s) len = send-s;
                while (t < s+len && *t) t++;
                UNPACK_PUSH(rb_str_new(s, t-s));
                if (t < send) t++;
                s = star ? t : s+len;
            }
            break;

          case 'a':
            if (len > send - s) len = send - s;
            UNPACK_PUSH(rb_str_new(s, len));
            s += len;
            break;

          case 'b':
            {
                VALUE bitstr;
                char *t;
                int bits;
                rb_len_t i;

                if (p[-1] == '*' || len / 8 >= send - s) {
                    if (send - s > RB_LEN_MAX / 8)
                        rb_raise(rb_eRangeError, "pack length too big");
                    len = (send - s) * 8;
                }
                bits = 0;
                bitstr = rb_usascii_str_new(0, len);
                t = RSTRING_PTR(bitstr);
                for (i=0; i<len; i++) {
                    if (i & 7) bits >>= 1;
                    else bits = (unsigned char)*s++;
                    *t++ = (bits & 1) ? '1' : '0';
                }
                UNPACK_PUSH(bitstr);
            }
            break;

          case 'B':
            {
                VALUE bitstr;
                char *t;
                int bits;
                rb_len_t i;

                if (p[-1] == '*' || len / 8 >= send - s) {
                    if (send - s > RB_LEN_MAX / 8)
                        rb_raise(rb_eRangeError, "pack length too big");
                    len = (send - s) * 8;
                }
                bits = 0;
                bitstr = rb_usascii_str_new(0, len);
                t = RSTRING_PTR(bitstr);
                for (i=0; i<len; i++) {
                    if (i & 7) bits <<= 1;
                    else bits = (unsigned char)*s++;
                    *t++ = (bits & 128) ? '1' : '0';
                }
                UNPACK_PUSH(bitstr);
            }
            break;

          case 'h':
            {
                VALUE bitstr;
                char *t;
                int bits;
                rb_len_t i;

                if (p[-1] == '*' || len / 2 >= send - s) {
                    if (send - s > RB_LEN_MAX / 2)
                        rb_raise(rb_eRangeError, "pack length too big");
                    len = (send - s) * 2;
                }
                bits = 0;
                bitstr = rb_usascii_str_new(0, len);
                t = RSTRING_PTR(bitstr);
                for (i=0; i<len; i++) {
                    if (i & 1)
                        bits >>= 4;
                    else
                        bits = (unsigned char)*s++;
                    *t++ = hexdigits[bits & 15];
                }
                UNPACK_PUSH(bitstr);
            }
            break;

          case 'H':
            {
                VALUE bitstr;
                char *t;
                int bits;
                rb_len_t i;

                if (p[-1] == '*' || len / 2 >= send - s) {
                    if (send - s > RB_LEN_MAX / 2)
                        rb_raise(rb_eRangeError, "pack length too big");
                    len = (send - s) * 2;
                }
                bits = 0;
                bitstr = rb_usascii_str_new(0, len);
                t = RSTRING_PTR(bitstr);
                for (i=0; i<len; i++) {
                    if (i & 1)
                        bits <<= 4;
                    else
                        bits = (unsigned char)*s++;
                    *t++ = hexdigits[(bits >> 4) & 15];
                }
                UNPACK_PUSH(bitstr);
            }
            break;

          case 'c':
            signed_p = 1;
            integer_size = 1;
            bigendian_p = BIGENDIAN_P(); /* not effective */
            goto unpack_integer;

          case 'C':
            signed_p = 0;
            integer_size = 1;
            bigendian_p = BIGENDIAN_P(); /* not effective */
            goto unpack_integer;

          case 's':
            signed_p = 1;
            integer_size = NATINT_LEN(short, 2);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'S':
            signed_p = 0;
            integer_size = NATINT_LEN(short, 2);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'i':
            signed_p = 1;
            integer_size = (int)sizeof(int);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'I':
            signed_p = 0;
            integer_size = (int)sizeof(int);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'l':
            signed_p = 1;
            integer_size = NATINT_LEN(long, 4);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'L':
            signed_p = 0;
            integer_size = NATINT_LEN(long, 4);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'q':
            signed_p = 1;
            integer_size = NATINT_LEN_Q;
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'Q':
            signed_p = 0;
            integer_size = NATINT_LEN_Q;
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'j':
            signed_p = 1;
            integer_size = sizeof(intptr_t);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'J':
            signed_p = 0;
            integer_size = sizeof(uintptr_t);
            bigendian_p = BIGENDIAN_P();
            goto unpack_integer;

          case 'n':
            signed_p = 0;
            integer_size = 2;
            bigendian_p = 1;
            goto unpack_integer;

          case 'N':
            signed_p = 0;
            integer_size = 4;
            bigendian_p = 1;
            goto unpack_integer;

          case 'v':
            signed_p = 0;
            integer_size = 2;
            bigendian_p = 0;
            goto unpack_integer;

          case 'V':
            signed_p = 0;
            integer_size = 4;
            bigendian_p = 0;
            goto unpack_integer;

          unpack_integer:
            if (explicit_endian) {
                bigendian_p = explicit_endian == '>';
            }
            PACK_LENGTH_ADJUST_SIZE(integer_size);
            while (len-- > 0) {
                int flags = bigendian_p ? INTEGER_PACK_BIG_ENDIAN : INTEGER_PACK_LITTLE_ENDIAN;
                VALUE val;
                if (signed_p)
                    flags |= INTEGER_PACK_2COMP;
                val = rb_integer_unpack(s, integer_size, 1, 0, flags);
                UNPACK_PUSH(val);
                s += integer_size;
            }
            PACK_ITEM_ADJUST();
            break;

          case 'f':
          case 'F':
            PACK_LENGTH_ADJUST_SIZE(sizeof(float));
            while (len-- > 0) {
                float tmp;
                UNPACK_FETCH(&tmp, float);
                UNPACK_PUSH(DBL2NUM((double)tmp));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'e':
            PACK_LENGTH_ADJUST_SIZE(sizeof(float));
            while (len-- > 0) {
                FLOAT_CONVWITH(tmp);
                UNPACK_FETCH(tmp.buf, float);
                VTOHF(tmp);
                UNPACK_PUSH(DBL2NUM(tmp.f));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'E':
            PACK_LENGTH_ADJUST_SIZE(sizeof(double));
            while (len-- > 0) {
                DOUBLE_CONVWITH(tmp);
                UNPACK_FETCH(tmp.buf, double);
                VTOHD(tmp);
                UNPACK_PUSH(DBL2NUM(tmp.d));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'D':
          case 'd':
            PACK_LENGTH_ADJUST_SIZE(sizeof(double));
            while (len-- > 0) {
                double tmp;
                UNPACK_FETCH(&tmp, double);
                UNPACK_PUSH(DBL2NUM(tmp));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'g':
            PACK_LENGTH_ADJUST_SIZE(sizeof(float));
            while (len-- > 0) {
                FLOAT_CONVWITH(tmp);
                UNPACK_FETCH(tmp.buf, float);
                NTOHF(tmp);
                UNPACK_PUSH(DBL2NUM(tmp.f));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'G':
            PACK_LENGTH_ADJUST_SIZE(sizeof(double));
            while (len-- > 0) {
                DOUBLE_CONVWITH(tmp);
                UNPACK_FETCH(tmp.buf, double);
                NTOHD(tmp);
                UNPACK_PUSH(DBL2NUM(tmp.d));
            }
            PACK_ITEM_ADJUST();
            break;

          case 'U':
            if (len > send - s) len = send - s;
            while (len > 0 && s < send) {
                rb_len_t alen = send - s;
                unsigned long l;

                l = utf8_to_uv(s, &alen);
                s += alen; len--;
                UNPACK_PUSH(ULONG2NUM(l));
            }
            break;

          case 'u':
            {
                /* (send - s) * 3 / 4, computed without overflow */
                VALUE buf = rb_str_new(0, (send - s) / 4 * 3 + (send - s) % 4 * 3 / 4);
                char *ptr = RSTRING_PTR(buf);
                rb_len_t total = 0;

                while (s < send && (unsigned char)*s > ' ' && (unsigned char)*s < 'a') {
                    long a,b,c,d;
                    char hunk[3];

                    len = ((unsigned char)*s++ - ' ') & 077;

                    total += len;
                    if (total > RSTRING_LEN(buf)) {
                        len -= total - RSTRING_LEN(buf);
                        total = RSTRING_LEN(buf);
                    }

                    while (len > 0) {
                        rb_len_t mlen = len > 3 ? 3 : len;

                        if (s < send && (unsigned char)*s >= ' ' && (unsigned char)*s < 'a')
                            a = ((unsigned char)*s++ - ' ') & 077;
                        else
                            a = 0;
                        if (s < send && (unsigned char)*s >= ' ' && (unsigned char)*s < 'a')
                            b = ((unsigned char)*s++ - ' ') & 077;
                        else
                            b = 0;
                        if (s < send && (unsigned char)*s >= ' ' && (unsigned char)*s < 'a')
                            c = ((unsigned char)*s++ - ' ') & 077;
                        else
                            c = 0;
                        if (s < send && (unsigned char)*s >= ' ' && (unsigned char)*s < 'a')
                            d = ((unsigned char)*s++ - ' ') & 077;
                        else
                            d = 0;
                        hunk[0] = (char)(a << 2 | b >> 4);
                        hunk[1] = (char)(b << 4 | c >> 2);
                        hunk[2] = (char)(c << 6 | d);
                        memcpy(ptr, hunk, mlen);
                        ptr += mlen;
                        len -= mlen;
                    }
                    if (s < send && (unsigned char)*s != '\r' && *s != '\n')
                        s++;	/* possible checksum byte */
                    if (s < send && *s == '\r') s++;
                    if (s < send && *s == '\n') s++;
                }

                rb_str_set_len(buf, total);
                UNPACK_PUSH(buf);
            }
            break;

          case 'm':
            {
                VALUE buf = rb_str_new(0, (send - s + 3) / 4 * 3); /* +3 is for skipping paddings */
                char *ptr = RSTRING_PTR(buf);
                int a = -1,b = -1,c = 0,d = 0;
                if (len == 0) {
                    while (s < send) {
                        a = b = c = d = -1;
                        a = b64_xtable[(unsigned char)*s++];
                        if (s >= send || a == -1) rb_raise(rb_eArgError, "invalid base64");
                        b = b64_xtable[(unsigned char)*s++];
                        if (s >= send || b == -1) rb_raise(rb_eArgError, "invalid base64");
                        if (*s == '=') {
                            if (s + 2 == send && *(s + 1) == '=') break;
                            rb_raise(rb_eArgError, "invalid base64");
                        }
                        c = b64_xtable[(unsigned char)*s++];
                        if (s >= send || c == -1) rb_raise(rb_eArgError, "invalid base64");
                        if (s + 1 == send && *s == '=') break;
                        d = b64_xtable[(unsigned char)*s++];
                        if (d == -1) rb_raise(rb_eArgError, "invalid base64");
                        *ptr++ = castchar(a << 2 | b >> 4);
                        *ptr++ = castchar(b << 4 | c >> 2);
                        *ptr++ = castchar(c << 6 | d);
                    }
                    if (c == -1) {
                        *ptr++ = castchar(a << 2 | b >> 4);
                        if (b & 0xf) rb_raise(rb_eArgError, "invalid base64");
                    }
                    else if (d == -1) {
                        *ptr++ = castchar(a << 2 | b >> 4);
                        *ptr++ = castchar(b << 4 | c >> 2);
                        if (c & 0x3) rb_raise(rb_eArgError, "invalid base64");
                    }
                }
                else {
                    while (s < send) {
                        a = b = c = d = -1;
                        while ((a = b64_xtable[(unsigned char)*s]) == -1 && s < send) {s++;}
                        if (s >= send) break;
                        s++;
                        while ((b = b64_xtable[(unsigned char)*s]) == -1 && s < send) {s++;}
                        if (s >= send) break;
                        s++;
                        while ((c = b64_xtable[(unsigned char)*s]) == -1 && s < send) {if (*s == '=') break; s++;}
                        if (*s == '=' || s >= send) break;
                        s++;
                        while ((d = b64_xtable[(unsigned char)*s]) == -1 && s < send) {if (*s == '=') break; s++;}
                        if (*s == '=' || s >= send) break;
                        s++;
                        *ptr++ = castchar(a << 2 | b >> 4);
                        *ptr++ = castchar(b << 4 | c >> 2);
                        *ptr++ = castchar(c << 6 | d);
                        a = -1;
                    }
                    if (a != -1 && b != -1) {
                        if (c == -1)
                            *ptr++ = castchar(a << 2 | b >> 4);
                        else {
                            *ptr++ = castchar(a << 2 | b >> 4);
                            *ptr++ = castchar(b << 4 | c >> 2);
                        }
                    }
                }
                rb_str_set_len(buf, ptr - RSTRING_PTR(buf));
                UNPACK_PUSH(buf);
            }
            break;

          case 'M':
            {
                VALUE buf = rb_str_new(0, send - s);
                char *ptr = RSTRING_PTR(buf);
                const char *ss = s;
                int csum = 0;
                int c1, c2;

                while (s < send) {
                    if (*s == '=') {
                        if (++s == send) break;
                        if (s+1 < send && *s == '\r' && *(s+1) == '\n')
                            s++;
                        if (*s != '\n') {
                            if ((c1 = hex2num(*s)) == -1) break;
                            if (++s == send) break;
                            if ((c2 = hex2num(*s)) == -1) break;
                            csum |= *ptr++ = castchar(c1 << 4 | c2);
                        }
                    }
                    else {
                        csum |= *ptr++ = *s;
                    }
                    s++;
                    ss = s;
                }
                rb_str_set_len(buf, ptr - RSTRING_PTR(buf));
                rb_str_buf_cat(buf, ss, send-ss);
                csum = ISASCII(csum) ? ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID;
                /* the raw tail after an invalid escape was not checked */
                if (ss < send) csum = ENC_CODERANGE_UNKNOWN;
                ENCODING_CODERANGE_SET(buf, rb_ascii8bit_encindex(), csum);
                UNPACK_PUSH(buf);
            }
            break;

          case '@':
            if (len > RSTRING_LEN(str))
                rb_raise(rb_eArgError, "@ outside of string");
            s = RSTRING_PTR(str) + len;
            break;

          case 'X':
            if (len > s - RSTRING_PTR(str))
                rb_raise(rb_eArgError, "X outside of string");
            s -= len;
            break;

          case 'x':
            if (len > send - s)
                rb_raise(rb_eArgError, "x outside of string");
            s += len;
            break;

          case '^':
            UNPACK_PUSH(SSIZET2NUM(s - RSTRING_PTR(str)));
            break;

          case 'P':
            if (sizeof(char *) <= (size_t)(send - s)) {
                VALUE tmp = Qnil;
                const char *t;

                UNPACK_FETCH(&t, char *);
                if (t) {
                    if (!associates) associates = str_associated(str);
                    tmp = associated_pointer(associates, t);
                    if (len < RSTRING_LEN(tmp)) {
                        tmp = rb_str_new(t, len);
                        str_associate(tmp, associates);
                    }
                }
                UNPACK_PUSH(tmp);
            }
            break;

          case 'p':
            if (len > (rb_len_t)((send - s) / sizeof(char *)))
                len = (send - s) / sizeof(char *);
            while (len-- > 0) {
                if ((size_t)(send - s) < sizeof(char *))
                    break;
                else {
                    VALUE tmp = Qnil;
                    const char *t;

                    UNPACK_FETCH(&t, char *);
                    if (t) {
                        if (!associates) associates = str_associated(str);
                        tmp = associated_pointer(associates, t);
                    }
                    UNPACK_PUSH(tmp);
                }
            }
            break;

          case 'r':
          case 'R':
            {
                int pack_flags = INTEGER_PACK_LITTLE_ENDIAN;

                if (type == 'r') {
                    pack_flags |= INTEGER_PACK_2COMP;
                }
                const char *s0 = s;
                while (len > 0 && s < send) {
                    if (*s & 0x80) {
                        s++;
                    }
                    else {
                        s++;
                        UNPACK_PUSH(rb_integer_unpack(s0, s-s0, 1, 1, pack_flags));
                        len--;
                        s0 = s;
                    }
                }
                /* Handle incomplete value and remaining expected values with nil (only if not using *) */
                if (!star) {
                    if (s0 != s && len > 0) {
                        UNPACK_PUSH(Qnil);
                        len--;
                    }
                    while (len-- > 0) {
                        UNPACK_PUSH(Qnil);
                    }
                }
            }
            break;

          case 'w':
            {
                const char *s0 = s;
                while (len > 0 && s < send) {
                    if (*s & 0x80) {
                        s++;
                    }
                    else {
                        s++;
                        UNPACK_PUSH(rb_integer_unpack(s0, s-s0, 1, 1, INTEGER_PACK_BIG_ENDIAN));
                        len--;
                        s0 = s;
                    }
                }
            }
            break;

          default:
            unknown_directive("unpack", type, fmt);
            break;
        }
    }

    return ary;
}

static VALUE
pack_unpack(rb_execution_context_t *ec, VALUE str, VALUE fmt, VALUE offset)
{
    enum unpack_mode mode = rb_block_given_p() ? UNPACK_BLOCK : UNPACK_ARRAY;
    return pack_unpack_internal(str, fmt, offset, mode);
}

static VALUE
pack_unpack1(rb_execution_context_t *ec, VALUE str, VALUE fmt, VALUE offset)
{
    return pack_unpack_internal(str, fmt, offset, UNPACK_1);
}

int
rb_uv_to_utf8(char buf[6], unsigned long uv)
{
    if (uv <= 0x7f) {
        buf[0] = (char)uv;
        return 1;
    }
    if (uv <= 0x7ff) {
        buf[0] = castchar(((uv>>6)&0xff)|0xc0);
        buf[1] = castchar((uv&0x3f)|0x80);
        return 2;
    }
    if (uv <= 0xffff) {
        buf[0] = castchar(((uv>>12)&0xff)|0xe0);
        buf[1] = castchar(((uv>>6)&0x3f)|0x80);
        buf[2] = castchar((uv&0x3f)|0x80);
        return 3;
    }
    if (uv <= 0x1fffff) {
        buf[0] = castchar(((uv>>18)&0xff)|0xf0);
        buf[1] = castchar(((uv>>12)&0x3f)|0x80);
        buf[2] = castchar(((uv>>6)&0x3f)|0x80);
        buf[3] = castchar((uv&0x3f)|0x80);
        return 4;
    }
    if (uv <= 0x3ffffff) {
        buf[0] = castchar(((uv>>24)&0xff)|0xf8);
        buf[1] = castchar(((uv>>18)&0x3f)|0x80);
        buf[2] = castchar(((uv>>12)&0x3f)|0x80);
        buf[3] = castchar(((uv>>6)&0x3f)|0x80);
        buf[4] = castchar((uv&0x3f)|0x80);
        return 5;
    }
    if (uv <= 0x7fffffff) {
        buf[0] = castchar(((uv>>30)&0xff)|0xfc);
        buf[1] = castchar(((uv>>24)&0x3f)|0x80);
        buf[2] = castchar(((uv>>18)&0x3f)|0x80);
        buf[3] = castchar(((uv>>12)&0x3f)|0x80);
        buf[4] = castchar(((uv>>6)&0x3f)|0x80);
        buf[5] = castchar((uv&0x3f)|0x80);
        return 6;
    }
    rb_raise(rb_eRangeError, "pack(U): value out of range");

    UNREACHABLE_RETURN(Qnil);
}

static const unsigned long utf8_limits[] = {
    0x0,			/* 1 */
    0x80,			/* 2 */
    0x800,			/* 3 */
    0x10000,			/* 4 */
    0x200000,			/* 5 */
    0x4000000,			/* 6 */
    0x80000000,			/* 7 */
};

static unsigned long
utf8_to_uv(const char *p, rb_len_t *lenp)
{
    int c = *p++ & 0xff;
    unsigned long uv = c;
    rb_len_t n;

    if (!(uv & 0x80)) {
        *lenp = 1;
        return uv;
    }
    if (!(uv & 0x40)) {
        *lenp = 1;
        rb_raise(rb_eArgError, "malformed UTF-8 character");
    }

    if      (!(uv & 0x20)) { n = 2; uv &= 0x1f; }
    else if (!(uv & 0x10)) { n = 3; uv &= 0x0f; }
    else if (!(uv & 0x08)) { n = 4; uv &= 0x07; }
    else if (!(uv & 0x04)) { n = 5; uv &= 0x03; }
    else if (!(uv & 0x02)) { n = 6; uv &= 0x01; }
    else {
        *lenp = 1;
        rb_raise(rb_eArgError, "malformed UTF-8 character");
    }
    if (n > *lenp) {
        rb_raise(rb_eArgError, "malformed UTF-8 character (expected %"PRIdLEN" bytes, given %"PRIdLEN" bytes)",
                 n, *lenp);
    }
    *lenp = n--;
    if (n != 0) {
        while (n--) {
            c = *p++ & 0xff;
            if ((c & 0xc0) != 0x80) {
                *lenp -= n + 1;
                rb_raise(rb_eArgError, "malformed UTF-8 character");
            }
            else {
                c &= 0x3f;
                uv = uv << 6 | c;
            }
        }
    }
    n = *lenp - 1;
    if (uv < utf8_limits[n]) {
        rb_raise(rb_eArgError, "redundant UTF-8 sequence");
    }
    return uv;
}

#include "pack.rbinc"

void
Init_pack(void)
{
    for (int i = 0; i < 256; i++) {
        b64_xtable[i] = -1;
    }
    for (int i = 0; i < 64; i++) {
        b64_xtable[(unsigned char)b64_table[i]] = (char)i;
    }

    id_associated = rb_make_internal_id();
}
