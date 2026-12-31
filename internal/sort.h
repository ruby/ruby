#ifndef INTERNAL_SORT_H                                  /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_SORT_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header for sorting by numeric keys.
 */
#include "ruby/internal/config.h"
#include <float.h>              /* for DBL_MANT_DIG */
#include <stdint.h>             /* for uint64_t */
#include <string.h>             /* for memcpy */
#include "internal/static_assert.h"
#include "ruby/ruby.h"          /* for VALUE and rb_len_t */

/*
 * Unstable numeric key sorters implemented in numsort.c.
 *
 * Records of 1 VALUE (rb_numsort1) or 2 VALUEs (rb_numsort2) are ordered by
 * their first VALUE interpreted as a SIGNED_VALUE. Fixnums already have this
 * order. Encoded Floats need not be valid Ruby objects, so neither function
 * triggers GC, Ruby calls, or interrupt checks.
 */
void rb_numsort1(VALUE *base, rb_len_t len);
void rb_numsort2(VALUE *base, rb_len_t len);

#if USE_FLONUM
STATIC_ASSERT(sizeof_value_flonum, SIZEOF_VALUE == 8);

/*
 * A flonum is the bits of the double rotated left by 3, with the tag in
 * the lowest two bits. Its bit 2 is the sign, and the rest is the
 * magnitude once bit 63 is flipped. The smallest positive encoding is
 * reserved for +0.0 (key 0). -0.0 is a heap Float.
 */
static inline VALUE
rb_numsort_flonum_key(VALUE v)
{
    const VALUE negative = (VALUE)0 - ((v >> 2) & 1);
    return ((v ^ ((VALUE)1 << 63)) >> 3) ^ negative;
}

/* Invert rb_numsort_flonum_key without rounding. */
static inline VALUE
rb_numsort_flonum_from_key(VALUE key)
{
    const VALUE negative = (VALUE)0 - (key >> 63);
    return (((key ^ negative) << 3) ^ ((VALUE)1 << 63)) |
        (negative & 4) | RUBY_FLONUM_FLAG;
}
#endif

#if SIZEOF_VALUE == 8 && SIZEOF_DOUBLE == 8 && FLT_RADIX == 2 && \
    DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && DBL_MIN_EXP == -1021
# define RB_NUMSORT_DOUBLE_KEY 1
/*
 * The key for a double other than NaN. Doubles are in the order of their
 * bits as signed integers once negative magnitudes are inverted. The key
 * cannot be converted back to a Ruby object.
 */
static inline VALUE
rb_numsort_double_key(double d)
{
    uint64_t bits;
    memcpy(&bits, &d, sizeof(bits));
    if (bits == (uint64_t)1 << 63) bits = 0; /* -0.0 compares equal to +0.0 */
    return (VALUE)(bits ^ (((uint64_t)0 - (bits >> 63)) >> 1));
}

/* Require binary64 with the same word order as uint64_t. */
static inline bool
rb_numsort_double_layout_p(void)
{
    return rb_numsort_double_key(1.0) == UINT64_C(0x3ff0000000000000);
}

/* All integers in this interval have an exact binary64 representation. */
static inline bool
rb_numsort_double_exact_p(SIGNED_VALUE n)
{
    const SIGNED_VALUE max = (SIGNED_VALUE)((VALUE)1 << DBL_MANT_DIG);
    return -max <= n && n <= max;
}
#else
# define RB_NUMSORT_DOUBLE_KEY 0
#endif

#endif /* INTERNAL_SORT_H */
