#ifndef INTERNAL_BIGNUM_H                                /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_BIGNUM_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header for Bignums.
 */
#include "ruby/internal/config.h"      /* for HAVE_LIBGMP */
#include "internal/compilers.h"        /* for FLEX_ARY_LEN */
#include <stddef.h>             /* for size_t */

#ifdef HAVE_SYS_TYPES_H
# include <sys/types.h>         /* for ssize_t (note: on Windows ssize_t is */
#endif                          /* `#define`d in ruby/config.h) */

#include "ruby/internal/stdbool.h"     /* for bool */
#include "ruby/ruby.h"          /* for struct RBasic */

/* The width of a general purpose register, in bytes. */
#ifndef SIZEOF_REGISTER
# define SIZEOF_REGISTER SIZEOF_SIZE_T
#endif

#ifndef USE_GMP
# if defined(HAVE_LIBGMP) && defined(HAVE_GMP_H)
#  include <gmp.h>
/* GMP 6 or later is needed for mpz_limbs_read() and mpz_roinit_n(). */
#  if defined(__GNU_MP_VERSION) && __GNU_MP_VERSION >= 6 && \
      defined(GMP_NAIL_BITS) && GMP_NAIL_BITS == 0 && \
      defined(GMP_LIMB_BITS) && \
      (GMP_LIMB_BITS == 32 || \
       (GMP_LIMB_BITS == 64 && defined(HAVE_INT128_T) && defined(HAVE_UINT128_T)))
#   define USE_GMP 1
#  endif
# endif
# ifndef USE_GMP
#  define USE_GMP 0
# endif
#endif

#if USE_GMP

# include <gmp.h>

#ifndef BDIGIT
# define BDIGIT mp_limb_t
# if GMP_LIMB_BITS == 64
#  define SIZEOF_BDIGIT 8
#  define BDIGIT_DBL uint128_t
#  define BDIGIT_DBL_SIGNED int128_t
#  define SIZEOF_BDIGIT_DBL 16
/* No PRI_BDIGIT_DBL_PREFIX for a 128 bit BDIGIT_DBL: printf() cannot print it. */
# else
#  define SIZEOF_BDIGIT 4
#  define BDIGIT_DBL uint64_t
#  define BDIGIT_DBL_SIGNED int64_t
#  define SIZEOF_BDIGIT_DBL 8
#  define PRI_BDIGIT_DBL_PREFIX PRI_LL_PREFIX
# endif
# if GMP_LIMB_BITS == 8 * SIZEOF_LONG
#  define PRI_BDIGIT_PREFIX "l"
# else
#  define PRI_BDIGIT_PREFIX PRI_LL_PREFIX
# endif
#endif

#elif !defined(BDIGIT) && SIZEOF_REGISTER == 8 && SIZEOF_LONG == 8 && \
      defined(HAVE_INT128_T) && defined(HAVE_UINT128_T)

# define BDIGIT uint64_t
# define SIZEOF_BDIGIT SIZEOF_REGISTER
# define BDIGIT_DBL uint128_t
# define BDIGIT_DBL_SIGNED int128_t
# define SIZEOF_BDIGIT_DBL 16
# define PRI_BDIGIT_PREFIX PRI_64_PREFIX
/* No PRI_BDIGIT_DBL_PREFIX: printf() cannot print a 128 bit integer. */

#else /* !USE_GMP, and no 128 bit integer */
#ifndef BDIGIT
# if SIZEOF_INT*2 <= SIZEOF_LONG_LONG
#  define BDIGIT unsigned int
#  define SIZEOF_BDIGIT SIZEOF_INT
#  define BDIGIT_DBL unsigned LONG_LONG
#  define BDIGIT_DBL_SIGNED LONG_LONG
#  define PRI_BDIGIT_PREFIX ""
#  define PRI_BDIGIT_DBL_PREFIX PRI_LL_PREFIX
# elif SIZEOF_INT*2 <= SIZEOF_LONG
#  define BDIGIT unsigned int
#  define SIZEOF_BDIGIT SIZEOF_INT
#  define BDIGIT_DBL unsigned long
#  define BDIGIT_DBL_SIGNED long
#  define PRI_BDIGIT_PREFIX ""
#  define PRI_BDIGIT_DBL_PREFIX "l"
# elif SIZEOF_SHORT*2 <= SIZEOF_LONG
#  define BDIGIT unsigned short
#  define SIZEOF_BDIGIT SIZEOF_SHORT
#  define BDIGIT_DBL unsigned long
#  define BDIGIT_DBL_SIGNED long
#  define PRI_BDIGIT_PREFIX "h"
#  define PRI_BDIGIT_DBL_PREFIX "l"
# else
#  define BDIGIT unsigned short
#  define SIZEOF_BDIGIT (SIZEOF_LONG/2)
#  define SIZEOF_ACTUAL_BDIGIT SIZEOF_LONG
#  define BDIGIT_DBL unsigned long
#  define BDIGIT_DBL_SIGNED long
#  define PRI_BDIGIT_PREFIX "h"
#  define PRI_BDIGIT_DBL_PREFIX "l"
# endif
#endif
#endif /* USE_GMP */

#ifndef SIZEOF_ACTUAL_BDIGIT
# define SIZEOF_ACTUAL_BDIGIT SIZEOF_BDIGIT
#endif

#ifdef PRI_BDIGIT_PREFIX
# define PRIdBDIGIT PRI_BDIGIT_PREFIX"d"
# define PRIiBDIGIT PRI_BDIGIT_PREFIX"i"
# define PRIoBDIGIT PRI_BDIGIT_PREFIX"o"
# define PRIuBDIGIT PRI_BDIGIT_PREFIX"u"
# define PRIxBDIGIT PRI_BDIGIT_PREFIX"x"
# define PRIXBDIGIT PRI_BDIGIT_PREFIX"X"
#endif

#ifdef PRI_BDIGIT_DBL_PREFIX
# define PRIdBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"d"
# define PRIiBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"i"
# define PRIoBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"o"
# define PRIuBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"u"
# define PRIxBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"x"
# define PRIXBDIGIT_DBL PRI_BDIGIT_DBL_PREFIX"X"
#endif

#define RBIGNUM(obj) ((struct RBignum *)(obj))
#define BIGNUM_SIGN_BIT FL_USER1
#define BIGNUM_EMBED_FLAG ((VALUE)FL_USER2)

/* This is likely more bits than we need today and will also need adjustment if
 * we change GC slot sizes.
 */
#define BIGNUM_EMBED_LEN_NUMBITS 9
#define BIGNUM_EMBED_LEN_MASK \
    (RUBY_FL_USER11 | RUBY_FL_USER10 | RUBY_FL_USER9 | RUBY_FL_USER8 | RUBY_FL_USER7 | \
     RUBY_FL_USER6 | RUBY_FL_USER5 | RUBY_FL_USER4 | RUBY_FL_USER3)
#define BIGNUM_EMBED_LEN_SHIFT \
    (FL_USHIFT+3) /* bit offset of BIGNUM_EMBED_LEN_MASK */
#define BIGNUM_EMBED_LEN_MAX (BIGNUM_EMBED_LEN_MASK >> BIGNUM_EMBED_LEN_SHIFT)

struct RBignum {
    struct RBasic basic;
    union {
        struct {
            size_t len;
            BDIGIT *digits;
        } heap;
        /* This is a length 1 array because:
         *   1. GCC has a bug that does not optimize C flexible array members
         *      (https://gcc.gnu.org/bugzilla/show_bug.cgi?id=102452)
         *   2. Zero length arrays are not supported by all compilers
         */
        BDIGIT ary[1];
    } as;
};

/* bignum.c */
extern const char ruby_digitmap[];
extern const char ruby_decimal_digit_pairs[100][2];

#if UINT_MAX < 200
# error Need unsigned int to be wider
#endif
#if SIZEOF_BDIGIT*2 < SIZEOF_RB_LEN_T
# error BDIGIT can be wider, at least the half of rb_len_t
#endif
/* Stores the decimal string for num, backward from dest.  Returns the
 * stored size. */
static inline size_t
ruby_convert_to_decimals(char *dest, size_t num)
{
    /* Emit two digits per iteration from a precomputed table.  The
     * compiler lowers `num % 100` and `num / 100` to a single
     * multiply + shift, so each iteration costs roughly one multiply,
     * one shift, and two stores.  About 2x fewer iterations than the
     * classic per-digit loop for multi-digit inputs. */
    char *b = dest;
    while (num >= 100) {
        const char (*pair)[2] = &ruby_decimal_digit_pairs[num % 100];
        num /= 100;
        *--b = (*pair)[1];
        *--b = (*pair)[0];
    }
    if (num >= 10) {
        const char (*pair)[2] = &ruby_decimal_digit_pairs[num];
        *--b = (*pair)[1];
        *--b = (*pair)[0];
    }
    else {
        *--b = (char)('0' + num);
    }
    return (size_t)(dest - b);
}

/* Stores the string for num using base as the radix, backward from
 * dest.  base must be 2..36.  Returns the stored size. */
static inline size_t
ruby_convert_to_digits(char *dest, size_t num, unsigned int base)
{
    RBIMPL_ASSERT_OR_ASSUME(base >= 2);
    RBIMPL_ASSERT_OR_ASSUME(base <= 36);
    if (base == 10) {
        return ruby_convert_to_decimals(dest, num);
    }
    char *b = dest;
    do {
        unsigned int idx = (unsigned int)(num % base);
        num /= base;
        *--b = ruby_digitmap[idx];
    } while (num);
    return (size_t)(dest - b);
}

double rb_big_fdiv_double(VALUE x, VALUE y);
VALUE rb_big_uminus(VALUE x);
VALUE rb_big_hash(VALUE);
VALUE rb_big_odd_p(VALUE);
VALUE rb_big_even_p(VALUE);
size_t rb_big_size(VALUE);
VALUE rb_integer_float_cmp(VALUE x, VALUE y);
VALUE rb_integer_float_eq(VALUE x, VALUE y);
VALUE rb_str_convert_to_inum(VALUE str, int base, int badcheck, int raise_exception);
VALUE rb_big_comp(VALUE x);
VALUE rb_big_aref(VALUE x, VALUE y);
VALUE rb_big_aref2(VALUE num, VALUE beg, VALUE len);
VALUE rb_big_abs(VALUE x);
VALUE rb_big_size_m(VALUE big);
VALUE rb_big_bit_length(VALUE big);
VALUE rb_big_bit_count(VALUE big);
VALUE rb_big_remainder(VALUE x, VALUE y);
VALUE rb_big_gt(VALUE x, VALUE y);
VALUE rb_big_ge(VALUE x, VALUE y);
VALUE rb_big_lt(VALUE x, VALUE y);
VALUE rb_big_le(VALUE x, VALUE y);
VALUE rb_int_powm(int const argc, VALUE * const argv, VALUE const num);
VALUE rb_big_isqrt(VALUE n);
static inline bool BIGNUM_SIGN(VALUE b);
static inline bool BIGNUM_POSITIVE_P(VALUE b);
static inline bool BIGNUM_NEGATIVE_P(VALUE b);
static inline void BIGNUM_SET_SIGN(VALUE b, bool sign);
static inline void BIGNUM_NEGATE(VALUE b);
static inline size_t BIGNUM_LEN(VALUE b);
static inline BDIGIT *BIGNUM_DIGITS(VALUE b);
static inline int BIGNUM_LENINT(VALUE b);
static inline bool BIGNUM_EMBED_P(VALUE b);

RUBY_SYMBOL_EXPORT_BEGIN
/* bignum.c (export) */
VALUE rb_big_mul_normal(VALUE x, VALUE y);
VALUE rb_big_mul_balance(VALUE x, VALUE y);
VALUE rb_big_mul_karatsuba(VALUE x, VALUE y);
VALUE rb_big_mul_toom3(VALUE x, VALUE y);
VALUE rb_big_sq_fast(VALUE x);
VALUE rb_big_divrem_normal(VALUE x, VALUE y);
VALUE rb_big2str_poweroftwo(VALUE x, int base);
VALUE rb_big_digits(VALUE num, VALUE base);
VALUE rb_big_digits_pow2(VALUE num, VALUE base);
VALUE rb_big_digits_chunks(VALUE num, VALUE base);
VALUE rb_big_digits_simple(VALUE num, VALUE base);
VALUE rb_big_digits_dc(VALUE num, VALUE base);
VALUE rb_big_digits_dcc(VALUE num, VALUE base);
VALUE rb_big2str_generic(VALUE x, int base);
VALUE rb_str2big_poweroftwo(VALUE arg, int base, int badcheck);
VALUE rb_str2big_normal(VALUE arg, int base, int badcheck);
VALUE rb_str2big_karatsuba(VALUE arg, int base, int badcheck);
#if USE_GMP
VALUE rb_big_mul_gmp(VALUE x, VALUE y);
VALUE rb_big_divrem_gmp(VALUE x, VALUE y);
VALUE rb_big2str_gmp(VALUE x, int base);
VALUE rb_big_digits_gmp(VALUE num, VALUE base);
VALUE rb_str2big_gmp(VALUE arg, int base, int badcheck);
#endif
RUBY_SYMBOL_EXPORT_END

#if HAVE_LONG_LONG
VALUE rb_ull2big(unsigned LONG_LONG n);
VALUE rb_ll2big(LONG_LONG n);
#endif

#if defined(HAVE_INT128_T)
VALUE rb_uint128t2big(uint128_t n);
VALUE rb_int128t2big(int128_t n);
#endif

/* sign: positive:1, negative:0 */
static inline bool
BIGNUM_SIGN(VALUE b)
{
    return FL_TEST_RAW(b, BIGNUM_SIGN_BIT);
}

static inline bool
BIGNUM_POSITIVE_P(VALUE b)
{
    return BIGNUM_SIGN(b);
}

static inline bool
BIGNUM_NEGATIVE_P(VALUE b)
{
    return ! BIGNUM_POSITIVE_P(b);
}

static inline void
BIGNUM_SET_SIGN(VALUE b, bool sign)
{
    if (sign) {
        FL_SET_RAW(b, BIGNUM_SIGN_BIT);
    }
    else {
        FL_UNSET_RAW(b, BIGNUM_SIGN_BIT);
    }
}

static inline void
BIGNUM_NEGATE(VALUE b)
{
    FL_REVERSE_RAW(b, BIGNUM_SIGN_BIT);
}

static inline size_t
BIGNUM_LEN(VALUE b)
{
    if (! BIGNUM_EMBED_P(b)) {
        return RBIGNUM(b)->as.heap.len;
    }
    else {
        size_t ret = RBASIC(b)->flags;
        ret &= BIGNUM_EMBED_LEN_MASK;
        ret >>= BIGNUM_EMBED_LEN_SHIFT;
        return ret;
    }
}

static inline int
BIGNUM_LENINT(VALUE b)
{
    return rb_long2int(BIGNUM_LEN(b));
}

/* LSB:BIGNUM_DIGITS(b)[0], MSB:BIGNUM_DIGITS(b)[BIGNUM_LEN(b)-1] */
static inline BDIGIT *
BIGNUM_DIGITS(VALUE b)
{
    if (BIGNUM_EMBED_P(b)) {
        return RBIGNUM(b)->as.ary;
    }
    else {
        return RBIGNUM(b)->as.heap.digits;
    }
}

#define BARY_TRUNC(ds, n) do { \
        while (0 < (n) && (ds)[(n)-1] == 0) \
            (n)--; \
    } while (0)

#if USE_GMP
/* A read-only mpz view of a limb array: nothing is copied, use it as an input operand only. */
static inline mpz_srcptr
bdigits_view(mpz_ptr storage, const BDIGIT *digits, size_t len)
{
    BARY_TRUNC(digits, len);
    return mpz_roinit_n(storage, (mp_srcptr)digits, (mp_size_t)len);
}
#endif

static inline bool
BIGNUM_EMBED_P(VALUE b)
{
    return FL_TEST_RAW(b, BIGNUM_EMBED_FLAG);
}

#endif /* INTERNAL_BIGNUM_H */
