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
#include <limits.h>             /* for CHAR_BIT */
#include <stdlib.h>             /* for malloc and free */
#include <string.h>             /* for memcpy and memmove */
#include "internal/bits.h"      /* for bit_length */
#include "internal/compilers.h" /* for MAYBE_UNUSED */
#include "ruby/ruby.h"          /* for VALUE and rb_len_t */

/*
 * Laminar Sort orders records of one or two VALUEs by the first VALUE
 * interpreted as a signed integer. Fixnums already have this order.
 * Encoded Floats need not be valid objects. No Ruby calls, GC or
 * interrupt checks are allowed until the caller restores or clears them.
 *
 * Scan for long monotone runs, allowing sparse outliers. Sort the gaps
 * by sampled quicksort and merge adjacent runs in Powersort order
 * (Munro and Wild). Quicksort finishes small partitions with sorting
 * networks and falls back to heapsort after too many poor splits.
 * This bounds worst-case work by O(n log n) regardless of the samples.
 * The sort is unstable. Each quicksort seeds its sampler from its length.
 * Merges use at most half the input in scratch space. If allocation
 * fails, finish the whole array with buffer-free quicksort.
 *
 * Pass a constant width w so the compiler can specialize the moves.
 */
#define NUMSORT_NET_MAX            16
#define NUMSORT_SMALL_MAX          (2 * NUMSORT_NET_MAX)
#define NUMSORT_UNBALANCED_DIV     8  /* a side smaller than n/8 */
#define NUMSORT_SAMPLE_HEIGHT_MAX  24
#define NUMSORT_RUN_PREFIX         5
#define NUMSORT_RUN_STRICT_MIN     8  /* start tolerating outliers */
#define NUMSORT_RUN_REJECT_MAX     8  /* consecutive rejects before backtracking */
#define NUMSORT_RUN_OUTLIER_DIV    4  /* at most one outlier per four accepted */
#define NUMSORT_GALLOP_RATIO       8
#define NUMSORT_MERGE4_MIN         128
#define NUMSORT_RUN_STACK_MAX      66 /* strictly increasing powers, at most 64 */

#if USE_FLONUM
/*
 * A flonum is the bits of the double rotated left by 3, with the tag in
 * the lowest two bits.  Its bit 2 is the sign, and the rest is the
 * magnitude once bit 63 is flipped.  The smallest positive encoding
 * is reserved for +0.0 (key 0).  -0.0 is a heap Float.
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
 * The key for a double other than NaN.  Doubles are in the order of
 * their bits as integers of sign and magnitude.  The key cannot be
 * converted back to an object.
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

static inline bool
numsort_lt(VALUE a, VALUE b)
{
    return (SIGNED_VALUE)a < (SIGNED_VALUE)b;
}

static inline void
numsort_move(VALUE *dst, const VALUE *src, const int w)
{
    dst[0] = src[0];
    if (w > 1) dst[1] = src[1];
}

static inline void
numsort_swap(VALUE *a, VALUE *b, const int w)
{
    VALUE x[2];
    numsort_move(x, a, w);
    numsort_move(a, b, w);
    numsort_move(b, x, w);
}

/* Select a record without branching. Either source may alias dst.
 * Use a mask: GCC turns the equivalent ?: into a branch. */
static inline void
numsort_select(VALUE *dst, bool cond, const VALUE *a, const VALUE *b,
               const int w)
{
    const VALUE mask = (VALUE)0 - (VALUE)cond;
    const VALUE k = b[0] ^ ((a[0] ^ b[0]) & mask);
    if (w > 1) dst[1] = b[1] ^ ((a[1] ^ b[1]) & mask);
    dst[0] = k;
}

/* Copy non-overlapping records. */
static inline void
numsort_copy(VALUE *dst, const VALUE *src, rb_len_t n, const int w)
{
    if (n > 0) memcpy(dst, src, (size_t)n * (size_t)w * sizeof(VALUE));
}

/* Reverses the nonempty range [p, end). */
static inline void
numsort_reverse(VALUE *p, VALUE *end, const int w)
{
    for (end -= w; p < end; p += w, end -= w) {
        numsort_swap(p, end, w);
    }
}

/*
 * Sorting networks from Bert Dobbelaere's list
 * https://bertdobbelaere.github.io/sorting_networks.html
 * NS_CE exchanges out-of-order records. Each schedule is unrolled so
 * the compiler can keep the keys and payloads in registers.
 */
#define NS_CE(a, b) { \
    const bool lt = numsort_lt(tmp[b][0], tmp[a][0]); \
    VALUE low[2]; \
    numsort_select(low, lt, tmp[b], tmp[a], w); \
    numsort_select(tmp[b], lt, tmp[a], tmp[b], w); \
    numsort_move(tmp[a], low, w); \
}

#define NUMSORT_CASE(n, ...) \
  case n: { \
    VALUE tmp[n][2]; \
    for (int i = 0; i < n; i++) numsort_move(tmp[i], src + i * w, w); \
    __VA_ARGS__ \
    for (int i = 0; i < n; i++) numsort_move(dst + i * w, tmp[i], w); \
    break; \
  }

/* Sort up to NUMSORT_NET_MAX records into dst, which may equal src. */
ALWAYS_INLINE(static void)
numsort_network(const VALUE *src, VALUE *dst, rb_len_t n, const int w)
{
    switch (n) {
      case 0: break;
      case 1: numsort_move(dst, src, w); break;
      NUMSORT_CASE(2, NS_CE(0,1))
      NUMSORT_CASE(3, NS_CE(0,2) NS_CE(0,1) NS_CE(1,2))
      NUMSORT_CASE(4, NS_CE(0,2) NS_CE(1,3) NS_CE(0,1) NS_CE(2,3) NS_CE(1,2))
      NUMSORT_CASE(5,
        NS_CE(0,3) NS_CE(1,4) NS_CE(0,2) NS_CE(1,3)
        NS_CE(0,1) NS_CE(2,4) NS_CE(1,2) NS_CE(3,4) NS_CE(2,3))
      NUMSORT_CASE(6,
        NS_CE(0,5) NS_CE(1,3) NS_CE(2,4)
        NS_CE(1,2) NS_CE(3,4)
        NS_CE(0,3) NS_CE(2,5)
        NS_CE(0,1) NS_CE(2,3) NS_CE(4,5)
        NS_CE(1,2) NS_CE(3,4))
      NUMSORT_CASE(7,
        NS_CE(0,6) NS_CE(2,3) NS_CE(4,5)
        NS_CE(0,2) NS_CE(1,4) NS_CE(3,6)
        NS_CE(0,1) NS_CE(2,5) NS_CE(3,4)
        NS_CE(1,2) NS_CE(4,6)
        NS_CE(2,3) NS_CE(4,5)
        NS_CE(1,2) NS_CE(3,4) NS_CE(5,6))
      NUMSORT_CASE(8,
        NS_CE(0,2) NS_CE(1,3) NS_CE(4,6) NS_CE(5,7)
        NS_CE(0,4) NS_CE(1,5) NS_CE(2,6) NS_CE(3,7)
        NS_CE(0,1) NS_CE(2,3) NS_CE(4,5) NS_CE(6,7)
        NS_CE(2,4) NS_CE(3,5)
        NS_CE(1,4) NS_CE(3,6)
        NS_CE(1,2) NS_CE(3,4) NS_CE(5,6))
      NUMSORT_CASE(9,
        NS_CE(0,3) NS_CE(1,7) NS_CE(2,5) NS_CE(4,8)
        NS_CE(0,7) NS_CE(2,4) NS_CE(3,8) NS_CE(5,6)
        NS_CE(0,2) NS_CE(1,3) NS_CE(4,5) NS_CE(7,8)
        NS_CE(1,4) NS_CE(3,6) NS_CE(5,7)
        NS_CE(0,1) NS_CE(2,4) NS_CE(3,5) NS_CE(6,8)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7)
        NS_CE(1,2) NS_CE(3,4) NS_CE(5,6))
      NUMSORT_CASE(10,
        NS_CE(0,8) NS_CE(1,9) NS_CE(2,7) NS_CE(3,5) NS_CE(4,6)
        NS_CE(0,2) NS_CE(1,4) NS_CE(5,8) NS_CE(7,9)
        NS_CE(0,3) NS_CE(2,4) NS_CE(5,7) NS_CE(6,9)
        NS_CE(0,1) NS_CE(3,6) NS_CE(8,9)
        NS_CE(1,5) NS_CE(2,3) NS_CE(4,8) NS_CE(6,7)
        NS_CE(1,2) NS_CE(3,5) NS_CE(4,6) NS_CE(7,8)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7)
        NS_CE(3,4) NS_CE(5,6))
      NUMSORT_CASE(11,
        NS_CE(0,9) NS_CE(1,6) NS_CE(2,4) NS_CE(3,7) NS_CE(5,8)
        NS_CE(0,1) NS_CE(3,5) NS_CE(4,10) NS_CE(6,9) NS_CE(7,8)
        NS_CE(1,3) NS_CE(2,5) NS_CE(4,7) NS_CE(8,10)
        NS_CE(0,4) NS_CE(1,2) NS_CE(3,7) NS_CE(5,9) NS_CE(6,8)
        NS_CE(0,1) NS_CE(2,6) NS_CE(4,5) NS_CE(7,8) NS_CE(9,10)
        NS_CE(2,4) NS_CE(3,6) NS_CE(5,7) NS_CE(8,9)
        NS_CE(1,2) NS_CE(3,4) NS_CE(5,6) NS_CE(7,8)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7))
      NUMSORT_CASE(12,
        NS_CE(0,8) NS_CE(1,7) NS_CE(2,6) NS_CE(3,11) NS_CE(4,10) NS_CE(5,9)
        NS_CE(0,1) NS_CE(2,5) NS_CE(3,4) NS_CE(6,9) NS_CE(7,8) NS_CE(10,11)
        NS_CE(0,2) NS_CE(1,6) NS_CE(5,10) NS_CE(9,11)
        NS_CE(0,3) NS_CE(1,2) NS_CE(4,6) NS_CE(5,7) NS_CE(8,11) NS_CE(9,10)
        NS_CE(1,4) NS_CE(3,5) NS_CE(6,8) NS_CE(7,10)
        NS_CE(1,3) NS_CE(2,5) NS_CE(6,9) NS_CE(8,10)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7) NS_CE(8,9)
        NS_CE(4,6) NS_CE(5,7)
        NS_CE(3,4) NS_CE(5,6) NS_CE(7,8))
      NUMSORT_CASE(13,
        NS_CE(0,12) NS_CE(1,10) NS_CE(2,9) NS_CE(3,7) NS_CE(5,11) NS_CE(6,8)
        NS_CE(1,6) NS_CE(2,3) NS_CE(4,11) NS_CE(7,9) NS_CE(8,10)
        NS_CE(0,4) NS_CE(1,2) NS_CE(3,6) NS_CE(7,8) NS_CE(9,10) NS_CE(11,12)
        NS_CE(4,6) NS_CE(5,9) NS_CE(8,11) NS_CE(10,12)
        NS_CE(0,5) NS_CE(3,8) NS_CE(4,7) NS_CE(6,11) NS_CE(9,10)
        NS_CE(0,1) NS_CE(2,5) NS_CE(6,9) NS_CE(7,8) NS_CE(10,11)
        NS_CE(1,3) NS_CE(2,4) NS_CE(5,6) NS_CE(9,10)
        NS_CE(1,2) NS_CE(3,4) NS_CE(5,7) NS_CE(6,8)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7) NS_CE(8,9)
        NS_CE(3,4) NS_CE(5,6))
      NUMSORT_CASE(14,
        NS_CE(0,1) NS_CE(2,3) NS_CE(4,5) NS_CE(6,7) NS_CE(8,9) NS_CE(10,11) NS_CE(12,13)
        NS_CE(0,2) NS_CE(1,3) NS_CE(4,8) NS_CE(5,9) NS_CE(10,12) NS_CE(11,13)
        NS_CE(0,4) NS_CE(1,2) NS_CE(3,7) NS_CE(5,8) NS_CE(6,10) NS_CE(9,13) NS_CE(11,12)
        NS_CE(0,6) NS_CE(1,5) NS_CE(3,9) NS_CE(4,10) NS_CE(7,13) NS_CE(8,12)
        NS_CE(2,10) NS_CE(3,11) NS_CE(4,6) NS_CE(7,9)
        NS_CE(1,3) NS_CE(2,8) NS_CE(5,11) NS_CE(6,7) NS_CE(10,12)
        NS_CE(1,4) NS_CE(2,6) NS_CE(3,5) NS_CE(7,11) NS_CE(8,10) NS_CE(9,12)
        NS_CE(2,4) NS_CE(3,6) NS_CE(5,8) NS_CE(7,10) NS_CE(9,11)
        NS_CE(3,4) NS_CE(5,6) NS_CE(7,8) NS_CE(9,10)
        NS_CE(6,7))
      NUMSORT_CASE(15,
        NS_CE(1,2) NS_CE(3,10) NS_CE(4,14) NS_CE(5,8) NS_CE(6,13) NS_CE(7,12) NS_CE(9,11)
        NS_CE(0,14) NS_CE(1,5) NS_CE(2,8) NS_CE(3,7) NS_CE(6,9) NS_CE(10,12) NS_CE(11,13)
        NS_CE(0,7) NS_CE(1,6) NS_CE(2,9) NS_CE(4,10) NS_CE(5,11) NS_CE(8,13) NS_CE(12,14)
        NS_CE(0,6) NS_CE(2,4) NS_CE(3,5) NS_CE(7,11) NS_CE(8,10) NS_CE(9,12) NS_CE(13,14)
        NS_CE(0,3) NS_CE(1,2) NS_CE(4,7) NS_CE(5,9) NS_CE(6,8) NS_CE(10,11) NS_CE(12,13)
        NS_CE(0,1) NS_CE(2,3) NS_CE(4,6) NS_CE(7,9) NS_CE(10,12) NS_CE(11,13)
        NS_CE(1,2) NS_CE(3,5) NS_CE(8,10) NS_CE(11,12)
        NS_CE(3,4) NS_CE(5,6) NS_CE(7,8) NS_CE(9,10)
        NS_CE(2,3) NS_CE(4,5) NS_CE(6,7) NS_CE(8,9) NS_CE(10,11)
        NS_CE(5,6) NS_CE(7,8))
      NUMSORT_CASE(16,
        NS_CE(0,13) NS_CE(1,12) NS_CE(2,15) NS_CE(3,14) NS_CE(4,8) NS_CE(5,6) NS_CE(7,11) NS_CE(9,10)
        NS_CE(0,5) NS_CE(1,7) NS_CE(2,9) NS_CE(3,4) NS_CE(6,13) NS_CE(8,14) NS_CE(10,15) NS_CE(11,12)
        NS_CE(0,1) NS_CE(2,3) NS_CE(4,5) NS_CE(6,8) NS_CE(7,9) NS_CE(10,11) NS_CE(12,13) NS_CE(14,15)
        NS_CE(0,2) NS_CE(1,3) NS_CE(4,10) NS_CE(5,11) NS_CE(6,7) NS_CE(8,9) NS_CE(12,14) NS_CE(13,15)
        NS_CE(1,2) NS_CE(3,12) NS_CE(4,6) NS_CE(5,7) NS_CE(8,10) NS_CE(9,11) NS_CE(13,14)
        NS_CE(1,4) NS_CE(2,6) NS_CE(5,8) NS_CE(7,10) NS_CE(9,13) NS_CE(11,14)
        NS_CE(2,4) NS_CE(3,6) NS_CE(9,12) NS_CE(11,13)
        NS_CE(3,5) NS_CE(6,8) NS_CE(7,9) NS_CE(10,12)
        NS_CE(3,4) NS_CE(5,6) NS_CE(7,8) NS_CE(9,10) NS_CE(11,12)
        NS_CE(6,7) NS_CE(8,9))
      default: UNREACHABLE;
    }
}

#undef NUMSORT_CASE
#undef NS_CE

/*
 * Merge from both ends. On ties the front takes x and the back takes y,
 * giving both cursors the same total order even if they meet on equal keys.
 */
static inline void
numsort_take_front(VALUE *out, const VALUE *x, rb_len_t *i,
                   const VALUE *y, rb_len_t *j, const int w)
{
    const VALUE *const xp = x + *i * w, *const yp = y + *j * w;
    const bool right = numsort_lt(yp[0], xp[0]);

    numsort_select(out, right, yp, xp, w);
    *i += !right;
    *j += right;
}

static inline void
numsort_take_back(VALUE *out, const VALUE *x, rb_len_t *i,
                  const VALUE *y, rb_len_t *j, const int w)
{
    const VALUE *const xp = x + (*i - 1) * w, *const yp = y + (*j - 1) * w;
    const bool left = numsort_lt(yp[0], xp[0]);

    numsort_select(out, left, xp, yp, w);
    *i -= left;
    *j -= !left;
}

/*
 * The two cursors can advance independently for min(nx, ny) steps.
 * Neither can go past an input in that many steps. They may inspect
 * records taken at the other end, but always take disjoint ranks.
 * The output must not overlap either input.
 */
ALWAYS_INLINE(static void)
numsort_bimerge(VALUE *out, const VALUE *x, rb_len_t nx,
                const VALUE *y, rb_len_t ny, const int w)
{
    VALUE *back = out + (nx + ny) * w;
    rb_len_t i = 0, j = 0, n;

    for (n = nx < ny ? nx : ny; n > 0; n--) {
        numsort_take_front(out, x, &i, y, &j, w);
        out += w;
        back -= w;
        numsort_take_back(back, x, &nx, y, &ny, w);
    }
    while (i < nx && j < ny) {
        numsort_take_front(out, x, &i, y, &j, w);
        out += w;
    }
    numsort_copy(out, x + i * w, nx - i, w);
    numsort_copy(out + (nx - i) * w, y + j * w, ny - j, w);
}

/*
 * Binary search for the split of the two inputs at output rank h.
 * Merge each half from both ends for four independent cursors.
 */
ALWAYS_INLINE(static void)
numsort_merge4(VALUE *a, rb_len_t l, rb_len_t r, VALUE *buf, const int w)
{
    const VALUE *const x = buf, *const y = buf + l * w;
    const rb_len_t n = l + r, h = n / 2;
    /* the lower half is the first i elements of x and the first j of y */
    rb_len_t i = h > r ? h - r : 0, j = l < h ? l : h;
    rb_len_t i0 = 0, j0 = 0, i1, j1, i2, j2, i3 = l, j3 = r, steps, t;

    while (i < j) {
        const rb_len_t m = i + (j - i) / 2;
        if (!numsort_lt(a[(l + h - m - 1) * w], a[m * w])) {
            i = m + 1;
        }
        else {
            j = m;
        }
    }
    j = h - i;
    i1 = i2 = i;
    j1 = j2 = j;

    numsort_copy(buf, a, n, w);
    steps = i < j ? i : j;
    if (l - i < steps) steps = l - i;
    if (r - j < steps) steps = r - j;
    for (t = 0; t < steps; t++) {
        numsort_take_front(a + t * w, x, &i0, y, &j0, w);
        numsort_take_back(a + (h - 1 - t) * w, x, &i1, y, &j1, w);
        numsort_take_front(a + (h + t) * w, x, &i2, y, &j2, w);
        numsort_take_back(a + (n - 1 - t) * w, x, &i3, y, &j3, w);
    }
    numsort_bimerge(a + steps * w, x + i0 * w, i1 - i0,
                    y + j0 * w, j1 - j0, w);
    numsort_bimerge(a + (h + steps) * w, x + i2 * w, i3 - i2,
                    y + j2 * w, j3 - j2, w);
}

/*
 * Save the shorter run (s records) and merge into the original array.
 * When saving the right run, index both runs backwards. The other run
 * starts at NUMSORT_OUT(s) in either direction.
 */
ALWAYS_INLINE(static void)
numsort_merge_short(VALUE *lo, rb_len_t s, rb_len_t t, VALUE *buf,
                    const bool back, const int w)
{
#define NUMSORT_OUT(k) (lo + (back ? s + t - 1 - (k) : (k)) * w)
#define NUMSORT_SAVED(k) (buf + (back ? s - 1 - (k) : (k)) * w)
#define NUMSORT_BEFORE(a, b) (back ? numsort_lt(b, a) : numsort_lt(a, b))
    rb_len_t i = 0, j = 0; /* elements taken from each */

    numsort_copy(buf, lo + (back ? t : 0) * w, s, w);

    if (s <= t / NUMSORT_GALLOP_RATIO) {
        /* Locate each insertion by exponential search, then bisection. */
        for (; i < s; i++) {
            const VALUE key = NUMSORT_SAVED(i)[0];
            rb_len_t base = j, step = 1, n;

            while (step <= t - base &&
                   NUMSORT_BEFORE(NUMSORT_OUT(s + base + step - 1)[0], key)) {
                base += step;
                step *= 2;
            }
            n = step - 1 < t - base ? step - 1 : t - base;
            while (n > 0) {
                const rb_len_t half = n / 2;
                if (NUMSORT_BEFORE(NUMSORT_OUT(s + base + half)[0], key)) {
                    base += half + 1;
                    n -= half + 1;
                }
                else {
                    n = half;
                }
            }
            if (base > j) {
                VALUE *const from = back ? NUMSORT_OUT(s + base - 1) : NUMSORT_OUT(s + j);
                VALUE *const to = back ? NUMSORT_OUT(i + base - 1) : NUMSORT_OUT(i + j);
                memmove(to, from, (size_t)(base - j) * (size_t)w * sizeof(VALUE));
                j = base;
            }
            numsort_move(NUMSORT_OUT(i + j), NUMSORT_SAVED(i), w);
        }
        return;
    }

    if (s > 1 && t > 1) {
        /* Load both successors before the comparison selects one. */
        VALUE x[2], y[2];

        numsort_move(x, NUMSORT_SAVED(0), w);
        numsort_move(y, NUMSORT_OUT(s), w);
        while (i + 1 < s && j + 1 < t) {
            const VALUE *const xn = NUMSORT_SAVED(i + 1), *const yn = NUMSORT_OUT(s + j + 1);
            VALUE xnext[2], ynext[2];
            const bool c = NUMSORT_BEFORE(y[0], x[0]);

            numsort_move(xnext, xn, w);
            numsort_move(ynext, yn, w);
            numsort_select(NUMSORT_OUT(i + j), c, y, x, w);
            numsort_select(x, c, x, xnext, w);
            numsort_select(y, c, ynext, y, w);
            i += !c;
            j += c;
        }
    }
    while (i < s && j < t) {
        if (NUMSORT_BEFORE(NUMSORT_OUT(s + j)[0], NUMSORT_SAVED(i)[0])) {
            numsort_move(NUMSORT_OUT(i + j), NUMSORT_OUT(s + j), w);
            j++;
        }
        else {
            numsort_move(NUMSORT_OUT(i + j), NUMSORT_SAVED(i), w);
            i++;
        }
    }
    /* the rest of the saved elements fill what is left */
    numsort_copy(lo + (back ? t - j : i + j) * w, buf + (back ? 0 : i) * w,
                 s - i, w);
#undef NUMSORT_OUT
#undef NUMSORT_SAVED
#undef NUMSORT_BEFORE
}

/* The buffer for merges, allocated when it is needed for the first time. */
struct numsort_scratch {
    VALUE *buf;
    rb_len_t capa;  /* in elements */
    rb_len_t limit; /* never allocates more than this */
};

/* Nothing survives between merges. On failure the caller stops merging. */
static inline VALUE *
numsort_scratch_get(struct numsort_scratch *sc, rb_len_t n, const int w)
{
    if (n > sc->capa) {
        rb_len_t capa = 2 * sc->capa;
        if (capa < n) capa = n;
        if (capa > sc->limit) capa = sc->limit;
        free(sc->buf);
        sc->buf = malloc((size_t)capa * (size_t)w * sizeof(VALUE));
        sc->capa = capa;
    }
    return sc->buf;
}

/* Upper bound when le is true, lower bound otherwise. */
ALWAYS_INLINE(static rb_len_t)
numsort_bound(const VALUE *p, rb_len_t n, VALUE key, const bool le,
              const int w)
{
    rb_len_t lo = 0;

    while (lo < n) {
        const rb_len_t mid = lo + (n - lo) / 2;
        const VALUE x = p[mid * w];
        if (le ? !numsort_lt(key, x) : numsort_lt(x, key)) {
            lo = mid + 1;
        }
        else {
            n = mid;
        }
    }
    return lo;
}

/* Merge adjacent nonempty runs. Allocation failure leaves them intact. */
ALWAYS_INLINE(static bool)
numsort_merge(VALUE *lo, VALUE *mid, VALUE *hi, struct numsort_scratch *sc,
              const int w)
{
    rb_len_t l, r;
    VALUE *buf;

    if (!numsort_lt(mid[0], mid[-w])) return true;
    if (numsort_lt(hi[-w], lo[0])) {
        /* Rotate disjoint runs in reverse order. */
        numsort_reverse(lo, mid, w);
        numsort_reverse(mid, hi, w);
        numsort_reverse(lo, hi, w);
        return true;
    }

    /* leave the elements at both ends that are in place already */
    lo += numsort_bound(lo, (rb_len_t)((mid - lo) / w), mid[0], true, w) * w;
    hi = mid + numsort_bound(mid, (rb_len_t)((hi - mid) / w), mid[-w], false, w) * w;
    l = (rb_len_t)((mid - lo) / w);
    r = (rb_len_t)((hi - mid) / w);

    const rb_len_t shorter = l < r ? l : r;
    const bool four = l + r >= NUMSORT_MERGE4_MIN && l + r <= sc->limit &&
        shorter >= (l + r) / 4;
    /* The shorter run always fits within half the original input. */
    buf = numsort_scratch_get(sc, four ? l + r : shorter, w);
    if (!buf) return false;
    if (four) {
        numsort_merge4(lo, l, r, buf, w);
    }
    else if (l <= r) {
        numsort_merge_short(lo, l, r, buf, false, w);
    }
    else {
        numsort_merge_short(lo, r, l, buf, true, w);
    }
    return true;
}

ALWAYS_INLINE(static void)
numsort_small(VALUE *p, rb_len_t n, const int w)
{
    VALUE buf[NUMSORT_SMALL_MAX * 2];
    /* a network in place, or a network for each half and a merge */
    const rb_len_t h = n > NUMSORT_NET_MAX ? n / 2 : 0;
    VALUE *const dst = h ? buf : p;
    rb_len_t i = 0, m = h ? h : n;

    for (;;) {
        numsort_network(p + i * w, dst + i * w, m, w);
        if (i == h) break;
        i = h;
        m = n - h;
    }
    if (h) numsort_bimerge(p, buf, h, buf + h * w, n - h, w);
}

ALWAYS_INLINE(static void)
numsort_heap_sift(VALUE *p, rb_len_t root, rb_len_t n, const int w)
{
    VALUE x[2];
    rb_len_t child;

    numsort_move(x, p + root * w, w);
    while ((child = 2 * root + 1) < n) {
        if (child + 1 < n && numsort_lt(p[child * w], p[(child + 1) * w])) {
            child++;
        }
        if (!numsort_lt(x[0], p[child * w])) break;
        numsort_move(p + root * w, p + child * w, w);
        root = child;
    }
    numsort_move(p + root * w, x, w);
}

ALWAYS_INLINE(static void)
numsort_heap(VALUE *p, rb_len_t n, const int w)
{
    rb_len_t i;

    for (i = n / 2; i-- > 0; ) {
        numsort_heap_sift(p, i, n, w);
    }
    for (i = n; --i > 0; ) {
        numsort_swap(p, p + i * w, w);
        numsort_heap_sift(p, 0, i, w);
    }
}

/* Marsaglia xorshift with nonzero state. */
static inline uint64_t
numsort_rand(uint64_t *state)
{
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return *state = x;
}

/* A random number in [0, n), which is the upper half of the product. */
static inline rb_len_t
numsort_rand_below(uint64_t *state, rb_len_t n)
{
    const uint64_t x = numsort_rand(state);
#ifdef HAVE_UINT128_T
    return (rb_len_t)(((uint128_t)x * (uint64_t)n) >> 64);
#else
    const uint64_t xl = (uint32_t)x, xh = x >> 32;
    const uint64_t nl = (uint32_t)n, nh = (uint64_t)n >> 32;
    const uint64_t m1 = xh * nl + ((xl * nl) >> 32);
    const uint64_t m2 = xl * nh + (uint32_t)m1;
    return (rb_len_t)(xh * nh + (m1 >> 32) + (m2 >> 32));
#endif
}

static inline VALUE *
numsort_med3(VALUE *a, VALUE *b, VALUE *c)
{
    const bool ab = numsort_lt(*a, *b);
    const bool bc = numsort_lt(*b, *c);
    const bool ac = numsort_lt(*a, *c);
    return ab == bc ? b : ab == ac ? c : a;
}

/* A tree of height h takes 3^h samples. Add a level when the expected
 * improvement in balance pays for the extra comparisons. */
static inline int
numsort_sample_height(rb_len_t n)
{
    static const uint32_t max[] = {
        154, 850, 5178, 33294, 219786, 1468736, 9869574,
    };
    const int levels = (int)(sizeof(max) / sizeof(max[0]));
    uint64_t m = max[levels - 1];
    int h;

    for (h = 0; h < levels; h++) {
        if ((uint64_t)n <= max[h]) return h + 1;
    }
    /* Extrapolate later thresholds by a factor of 27/4. */
    for (h++; h < NUMSORT_SAMPLE_HEIGHT_MAX && m <= UINT64_MAX / 27; h++) {
        m = m / 4 * 27;
        if ((uint64_t)n <= m) break;
    }
    return h;
}

/* Chooses the pivot of p[0, n) from random samples. */
ALWAYS_INLINE(static VALUE *)
numsort_pivot(VALUE *p, rb_len_t n, uint64_t *rng, const int w)
{
    /* Up to two pending medians per level. */
    VALUE *med[NUMSORT_SAMPLE_HEIGHT_MAX][2];
    unsigned char cnt[NUMSORT_SAMPLE_HEIGHT_MAX] = {0};
    const int height = numsort_sample_height(n);

    for (;;) {
        VALUE *m = p + numsort_rand_below(rng, n) * w;
        int h = 0;

        while (cnt[h] == 2) {
            m = numsort_med3(med[h][0], med[h][1], m);
            cnt[h] = 0;
            if (++h == height) return m;
        }
        med[h][cnt[h]++] = m;
    }
}

/*
 * Cyclic Lomuto partition (as in ipnsort). Save the first record to
 * open a gap. Move the record at front into the gap, then the current
 * one to front. Advance front for keys < pivot (<= pivot if le).
 * Close the last gap with the saved record and return the left size.
 */
ALWAYS_INLINE(static rb_len_t)
numsort_partition(VALUE *p, rb_len_t n, const VALUE pivot, const bool le,
                  const int w)
{
#define NUMSORT_FRONT_P(key) (le ? !numsort_lt(pivot, (key)) : numsort_lt((key), pivot))
    VALUE *const end = p + n * w, *front = p, *gap = p, *q, first[2];

    if (n == 0) return 0;
    numsort_move(first, p, w);
    for (q = p + w; q < end; q += w) {
        VALUE x[2];
        numsort_move(x, q, w);
        numsort_move(gap, front, w);
        numsort_move(front, x, w);
        gap = q;
        front += w * NUMSORT_FRONT_P(x[0]);
    }
    numsort_move(gap, front, w);
    numsort_move(front, first, w);
    return (front - p) / w + NUMSORT_FRONT_P(first[0]);
#undef NUMSORT_FRONT_P
}

/* Quicksort needs no merge buffer. */
ALWAYS_INLINE(static void)
numsort_quick_body(VALUE *p, rb_len_t n, const int w)
{
    struct {
        VALUE *p;
        rb_len_t n;
        const VALUE *ancestor;
        int limit;
    } stack[sizeof(rb_len_t) * CHAR_BIT], *sp = stack;
    /* An ancestor pivot immediately to the left bounds this partition. */
    const VALUE *ancestor = NULL;
    int limit = (int)bit_length(n);
    /* Fixed per length, independent of the allocation address. */
    uint64_t rng = ((uint64_t)n * UINT64_C(0x9e3779b97f4a7c15)) | 1;

    for (;;) {
        if (n <= NUMSORT_SMALL_MAX) {
            numsort_small(p, n, w);
        }
        else if (limit == 0) {
            numsort_heap(p, n, w);
        }
        else {
            VALUE *const mid = numsort_pivot(p, n, &rng, w);
            /* a copy, as the elements are moved */
            const VALUE pivot = mid[0];
            const rb_len_t few = n / NUMSORT_UNBALANCED_DIV;
            const VALUE *rancestor;
            VALUE *right;
            rb_len_t nl, nr, eq;

            if (ancestor && !numsort_lt(*ancestor, pivot)) {
                /* No smaller keys remain. Skip the entire equal group. */
                eq = numsort_partition(p, n, pivot, true, w);
                limit -= eq < few;
                p += eq * w;
                n -= eq;
                ancestor = NULL;
                continue;
            }

            numsort_swap(p, mid, w);
            nl = numsort_partition(p + w, n - 1, pivot, false, w);
            numsort_swap(p, p + nl * w, w);
            rancestor = p + nl * w;
            right = p + (nl + 1) * w;
            nr = n - 1 - nl;
            if (nl < few) {
                /* A small left side may indicate many equal keys. */
                eq = numsort_partition(right, nr, pivot, true, w);
                right += eq * w;
                nr -= eq;
                rancestor = NULL;
            }
            limit -= (nl > nr ? nl : nr) > n - few;

            /* the smaller part goes first, to bound the stack depth */
            if (nl < nr) {
                sp->p = right;
                sp->n = nr;
                sp->ancestor = rancestor;
                n = nl;
            }
            else {
                sp->p = p;
                sp->n = nl;
                sp->ancestor = ancestor;
                p = right;
                n = nr;
                ancestor = rancestor;
            }
            sp->limit = limit;
            sp++;
            continue;
        }

        if (sp == stack) break;
        --sp;
        p = sp->p;
        n = sp->n;
        ancestor = sp->ancestor;
        limit = sp->limit;
    }
}

/* Share one out-of-line quicksort per width across all call sites. */
#define NUMSORT_QUICK(width) \
    MAYBE_UNUSED(NOINLINE(static void numsort_quick_##width(VALUE *, rb_len_t))); \
    static void numsort_quick_##width(VALUE *p, rb_len_t n) \
    { \
        numsort_quick_body(p, n, width); \
    }

NUMSORT_QUICK(1)
NUMSORT_QUICK(2)
#undef NUMSORT_QUICK

static inline void
numsort_quick(VALUE *p, rb_len_t n, const int w)
{
    if (w == 1) numsort_quick_1(p, n);
    else numsort_quick_2(p, n);
}

static inline bool
numsort_follows(VALUE a, VALUE b, bool desc)
{
    return desc ? !numsort_lt(b, a) : !numsort_lt(a, b);
}

/*
 * After a streak of rejects, check whether the run itself ended in
 * outliers. Keep at least two anchors. Each retry removes at least two
 * accepted records and revisits at most eight, keeping the scan linear.
 */
ALWAYS_INLINE(static rb_len_t)
numsort_run_backtrack(const VALUE *a, rb_len_t first, rb_len_t top,
                      rb_len_t streak, rb_len_t end, bool desc, const int w)
{
    rb_len_t drop_max = top - first - 2;
    rb_len_t anchor, drop, last, follow, q;

    if (drop_max > NUMSORT_RUN_REJECT_MAX) drop_max = NUMSORT_RUN_REJECT_MAX;
    /* Up to two initial rejects may themselves be outliers. */
    for (anchor = streak; anchor < streak + 3; anchor++) {
        const VALUE x = a[anchor * w];

        for (drop = 2; drop <= drop_max; drop++) {
            if (numsort_follows(x, a[(top - 1 - drop) * w], desc)) break;
        }
        if (drop > drop_max) continue;

        /* the streak must go on from there, and not be flat */
        last = anchor;
        follow = 1;
        for (q = anchor + 1; q < end; q++) {
            if (numsort_follows(a[q * w], a[last * w], desc)) {
                last = q;
                follow++;
            }
        }
        if (follow + 2 >= end - anchor && a[last * w] != x) {
            return drop;
        }
    }
    return 0;
}

/* Compact accepted records into [first, *top). Return the end of the
 * scanned region, leaving the outliers together after the run. */
ALWAYS_INLINE(static rb_len_t)
numsort_run_extend(VALUE *a, rb_len_t n, rb_len_t first, rb_len_t *top,
                   bool desc, const int w)
{
    rb_len_t t = *top, k = t;
    rb_len_t streak = t; /* the elements from here are all rejected */
    rb_len_t rejects = 0; /* elements since the last one moved to the end */

    while (k < n) {
        const VALUE x = a[k * w];

        if (numsort_follows(x, a[(t - 1) * w], desc)) {
            if (t != k) numsort_swap(a + t * w, a + k * w, w);
            t++;
            k++;
            streak = k;
            rejects = 0;
            continue;
        }
        if (numsort_follows(x, a[(t - 2) * w], desc)) {
            /* Replace a single misplaced tail record. */
            numsort_swap(a + k * w, a + (t - 1) * w, w);
            streak = k + 1;
        }
        k++;
        rejects++;

        if (k - t > (t - first) / NUMSORT_RUN_OUTLIER_DIV ||
            rejects >= 4 * NUMSORT_RUN_REJECT_MAX) {
            n = streak;
            break;
        }
        if (k - streak >= NUMSORT_RUN_REJECT_MAX) {
            const rb_len_t drop =
                numsort_run_backtrack(a, first, t, streak, k, desc, w);
            if (!drop) {
                n = streak;
                break;
            }
            t -= drop;
            k = streak;
            rejects = 0;
        }
    }
    *top = t;
    return n;
}

/* A successful scan leaves an ascending run of *len and *rest outliers.
 * Otherwise *len is the unsorted span to skip before the next probe. */
ALWAYS_INLINE(static bool)
numsort_run(VALUE *a, rb_len_t n, rb_len_t first, rb_len_t min_run,
            rb_len_t *len, rb_len_t *rest, const int w)
{
    rb_len_t i, top, end;
    int up = 0, down = 0;
    bool desc;

    *rest = 0;
    *len = n - first < min_run ? n - first : min_run;
    if (n - first < min_run) return false;

    /* Reject a non-monotone prefix before scanning the whole run. */
    for (i = first + 1; i < first + NUMSORT_RUN_PREFIX; i++) {
        up += numsort_lt(a[(i - 1) * w], a[i * w]);
        down += numsort_lt(a[i * w], a[(i - 1) * w]);
    }
    if (up && down) return false;

    desc = down != 0;
    if (!desc) {
        while (i < n && !numsort_lt(a[i * w], a[(i - 1) * w])) i++;
        if (i < n && !numsort_lt(a[first * w], a[(i - 1) * w])) {
            /* all are equal so far, and then a lesser one comes */
            desc = true;
            i++;
        }
    }
    if (desc) {
        while (i < n && !numsort_lt(a[(i - 1) * w], a[i * w])) i++;
    }

    top = end = i;
    if (i < n && i - first >= NUMSORT_RUN_STRICT_MIN) {
        end = numsort_run_extend(a, n, first, &top, desc, w);
    }
    if (top - first < min_run) {
        if (*len < end - first) *len = end - first;
        return false;
    }
    if (desc) numsort_reverse(a + first * w, a + top * w, w);
    *len = top - first;
    *rest = end - top;
    return true;
}

/* Require floor(cbrt(n))^2 records to amortize the cost of merging. */
static inline rb_len_t
numsort_min_run(rb_len_t n)
{
    /* the cube root is between these powers of two */
    const unsigned int bits = bit_length(n);
    uint64_t lo = (uint64_t)1 << (bits - 1) / 3, hi = (uint64_t)1 << (bits + 2) / 3;

    while (lo < hi) {
        const uint64_t mid = (lo + hi + 1) / 2;
        if (mid * mid * mid <= (uint64_t)n) {
            lo = mid;
        }
        else {
            hi = mid - 1;
        }
    }
    lo *= lo;
    return lo < NUMSORT_SMALL_MAX ? NUMSORT_SMALL_MAX : (rb_len_t)lo;
}

/* Powersort boundary power is the first differing bit of the fractional
 * midpoints x/(2n) and y/(2n), where x < y < 2n. */
static inline int
numsort_power(uint64_t n, uint64_t x, uint64_t y)
{
    int power = 1;

    /* the bits of x/2n and y/2n, from the highest ones */
    while ((x >= n) == (y >= n)) {
        if (x >= n) {
            x -= n;
            y -= n;
        }
        x <<= 1;
        y <<= 1;
        power++;
    }
    return power;
}

/* Check both directions without an unpredictable early exit. */
ALWAYS_INLINE(static bool)
numsort_small_run(VALUE *p, rb_len_t n, const int w)
{
    VALUE *const end = p + n * w, *q;
    int up = 0, down = 0;

    for (q = p + w; q < end; q += w) {
        up |= numsort_lt(q[-w], q[0]);
        down |= numsort_lt(q[0], q[-w]);
    }
    if (!down) return true;
    if (up) return false;
    numsort_reverse(p, end, w);
    return true;
}

struct numsort_run {
    rb_len_t start, len;
    int power; /* boundary with the next run */
    bool sorted;
    bool pristine; /* a natural run, never merged */
};

/* The input fits in a Ruby array (len * w <= RB_LEN_MAX / sizeof(VALUE)).
 * This also bounds doubled indices and the scratch allocation. */
ALWAYS_INLINE(static void)
rb_numsort(VALUE *const base, const rb_len_t len, const int w)
{
    struct numsort_run stack[NUMSORT_RUN_STACK_MAX];
    struct numsort_run prev = {0}, next;
    struct numsort_scratch scratch = {NULL, 0, len / 2};
    rb_len_t min_run, rest = 0;
    int sp = 0;

    if (len < 2) return;
    if (w == 2 && len <= NUMSORT_NET_MAX) {
        /* Small sort_by inputs keep ties in input order, as before. */
        rb_len_t i, j;
        for (i = 1; i < len; i++) {
            const VALUE k = base[2 * i], v = base[2 * i + 1];
            for (j = i; j > 0 && numsort_lt(k, base[2 * (j - 1)]); j--) {
                base[2 * j] = base[2 * (j - 1)];
                base[2 * j + 1] = base[2 * (j - 1) + 1];
            }
            base[2 * j] = k;
            base[2 * j + 1] = v;
        }
        return;
    }
    if (len <= NUMSORT_SMALL_MAX) {
        /* For a single network the prescan costs as much as sorting. */
        if (len <= NUMSORT_NET_MAX || !numsort_small_run(base, len, w)) {
            numsort_quick(base, len, w);
        }
        return;
    }
    min_run = numsort_min_run(len);

    /* Keep the rightmost run in prev, with earlier runs on the stack
     * in strictly increasing order of boundary power. */
    for (;;) {
        const rb_len_t start = prev.start + prev.len;
        int power = 0; /* flush the stack at the end */

        if (start < len) {
            next.start = start;
            next.power = 0;
            if (rest) {
                next.len = rest;
                next.sorted = false;
                rest = 0;
            }
            else {
                next.sorted = numsort_run(base, len, start, min_run,
                                          &next.len, &rest, w);
            }
            next.pristine = next.sorted;
            power = numsort_power((uint64_t)len,
                                  (uint64_t)prev.start + (uint64_t)start,
                                  2 * (uint64_t)start + (uint64_t)next.len);
        }

        while (sp > 0 && stack[sp - 1].power >= power) {
            const struct numsort_run left = stack[--sp], right = prev;

            if (left.len == 0) continue;
            prev.start = left.start;
            prev.len = left.len + right.len;
            prev.sorted = prev.pristine = false;
            /* Coalesce adjacent unsorted spans without doing any work. */
            if (!left.sorted && !right.sorted) continue;
            if (left.sorted != right.sorted) {
                const struct numsort_run *const run = left.sorted ? &left : &right;
                const struct numsort_run *const unsorted = left.sorted ? &right : &left;
                const uint64_t bits = bit_length(prev.len);
                /* Discard only pristine runs, never previously sorted work. */
                if (run->pristine &&
                    (uint64_t)run->len < (3 * (uint64_t)prev.len + bits - 1) / bits) {
                    continue;
                }
                numsort_quick(base + unsorted->start * w, unsorted->len, w);
            }
            if (!numsort_merge(base + left.start * w, base + right.start * w,
                               base + start * w, &scratch, w)) {
                /* Scratch was freed before the failed allocation. */
                numsort_quick(base, len, w);
                return;
            }
            prev.sorted = true;
        }
        if (start >= len) break;

        prev.power = power;
        stack[sp++] = prev;
        prev = next;
    }

    if (!prev.sorted) numsort_quick(base, len, w);
    free(scratch.buf);
}

#endif /* INTERNAL_SORT_H */
