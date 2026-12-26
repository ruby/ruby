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
#include <stdint.h>             /* for SIZE_MAX */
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
 *
 * A merge saves only the shorter run, so the scratch space is at most
 * half the input. It comes from the system allocator, because the
 * records may be invalid as objects and Ruby's allocator may run GC.
 * Short runs fit in a buffer on the stack. If allocation fails, sort
 * again with that buffer alone, which is still O(n log n).
 *
 * Pass a constant width w so the compiler can specialize the moves.
 */
#define NUMSORT_NET_MAX            16
#define NUMSORT_SMALL_MAX          (4 * NUMSORT_NET_MAX)
#define NUMSORT_UNBALANCED_DIV     8   /* a side smaller than n/8 */
#define NUMSORT_SAMPLE_HEIGHT_MAX  24
#define NUMSORT_RUN_PREFIX         5
#define NUMSORT_RUN_STRICT_MIN     8   /* start tolerating outliers */
#define NUMSORT_RUN_OUTLIER_DIV    2   /* at most one outlier per two accepted */
#define NUMSORT_RUN_STALE_MAX      32  /* steps without progress */
#define NUMSORT_RUN_BLOCK          32  /* pairs per test on a plateau */
#define NUMSORT_STRIDE_MIN         8   /* first distance between probes */
#define NUMSORT_SPARSE_BLOCKS      8   /* blocks of four before galloping */
#define NUMSORT_GALLOP_DENSE       128 /* records from one side in a row */
#define NUMSORT_GALLOP_SPARSE      32  /* the same for the short run */
#define NUMSORT_GALLOP_STRIDE      32  /* first distance of a gallop */
#define NUMSORT_DENSE_MIN          64  /* shorter run for interleaved chains */
#define NUMSORT_CHAIN_BATCH_MIN    8   /* fewest steps worth a batch */
#define NUMSORT_RUN_STACK_MAX      66  /* strictly increasing powers, at most 64 */
#define NUMSORT_STACK_VALUES       1024 /* the merge buffer on the stack */

/*
 * Independent chains of a merge.  Four chains take about twenty live
 * registers, which x86 does not have.
 */
#ifndef NUMSORT_MERGE_CHAINS
# if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#  define NUMSORT_MERGE_CHAINS 2
# else
#  define NUMSORT_MERGE_CHAINS 4
# endif
#endif
#if NUMSORT_MERGE_CHAINS != 1 && NUMSORT_MERGE_CHAINS != 2 && \
    NUMSORT_MERGE_CHAINS != 4
# error NUMSORT_MERGE_CHAINS must be 1, 2 or 4
#endif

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

/* Whether a key must not directly follow another in a run. */
static inline bool
numsort_breaks(VALUE key, VALUE before, const bool desc)
{
    return desc ? numsort_lt(before, key) : numsort_lt(key, before);
}

static inline size_t
numsort_min(size_t a, size_t b)
{
    return a < b ? a : b;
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

/* Exchange two records if cond, without branching. */
static inline void
numsort_swap_if(VALUE *a, VALUE *b, bool cond, const int w)
{
    VALUE x[2], y[2];
    numsort_move(x, a, w);
    numsort_move(y, b, w);
    numsort_select(a, cond, y, x, w);
    numsort_select(b, cond, x, y, w);
}

/* Copy non-overlapping records. */
static inline void
numsort_copy(VALUE *dst, const VALUE *src, size_t n, const int w)
{
    if (n > 0) memcpy(dst, src, n * (size_t)w * sizeof(VALUE));
}

/* Move records that may overlap. */
static inline void
numsort_shift(VALUE *dst, const VALUE *src, size_t n, const int w)
{
    if (n > 0) memmove(dst, src, n * (size_t)w * sizeof(VALUE));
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
numsort_network(const VALUE *src, VALUE *dst, size_t n, const int w)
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
 * Merge the sorted halves src[0, h) and src[h, n), where h = n / 2, into
 * dst from both ends. One cursor takes the least remaining record and
 * an independent one the greatest, n / 2 times each. On ties the front
 * takes the left record and the back the right one, so both follow the
 * same total order and meet exactly. The back cursors point one past
 * the next record. The output must not overlap the input.
 */
struct numsort_bimerge {
    const VALUE *l, *r;   /* front cursors */
    const VALUE *le, *re; /* back cursors */
    VALUE *out, *end;
};

static inline void
numsort_bimerge_init(struct numsort_bimerge *m, VALUE *dst, const VALUE *src,
                     size_t h, size_t n, const int w)
{
    m->l = src;
    m->r = m->le = src + h * w;
    m->re = src + n * w;
    m->out = dst;
    m->end = dst + n * w;
}

static inline void
numsort_bimerge_step(struct numsort_bimerge *m, const int w)
{
    const bool right = numsort_lt(m->r[0], m->l[0]);
    const bool left = numsort_lt((m->re - w)[0], (m->le - w)[0]);

    numsort_select(m->out, right, m->r, m->l, w);
    m->out += w;
    m->r += w * right;
    m->l += w * !right;
    m->end -= w;
    numsort_select(m->end, left, m->le - w, m->re - w, w);
    m->le -= w * left;
    m->re -= w * !left;
}

/* The middle record of an odd n is the only one left. */
static inline void
numsort_bimerge_finish(struct numsort_bimerge *m, size_t n, const int w)
{
    if (n & 1) numsort_move(m->out, m->l < m->le ? m->l : m->r, w);
}

/*
 * Sort up to NUMSORT_SMALL_MAX records. Up to NUMSORT_NET_MAX take one
 * network in place. More take a network for each half or quarter into
 * a buffer, and merges from there.
 */
ALWAYS_INLINE(static void)
numsort_small(VALUE *p, size_t n, const int w)
{
    VALUE parts[NUMSORT_SMALL_MAX * 2], halves[NUMSORT_SMALL_MAX * 2];
    size_t cut[5] = {0}, count = 1, k;
    VALUE *dst = parts;
    const VALUE *src = parts;

    if (n <= NUMSORT_NET_MAX) {
        cut[1] = n;
        dst = p;
    }
    else if (n <= 2 * NUMSORT_NET_MAX) {
        count = 2;
        cut[1] = n / 2;
        cut[2] = n;
    }
    else {
        /* A network does as much work on records that are in order
         * already, as those with equal keys are. */
        int inverted = 0;

        for (k = 1; k < n; k++) {
            inverted |= numsort_lt(p[k * w], p[(k - 1) * w]);
        }
        if (!inverted) return;
        count = 4;
        cut[2] = n / 2;
        cut[1] = cut[2] / 2;
        cut[3] = cut[2] + (n - cut[2]) / 2;
        cut[4] = n;
    }

    /* a single call site, as the networks are large */
    for (k = 0; k < count; k++) {
        numsort_network(p + cut[k] * w, dst + cut[k] * w,
                        cut[k + 1] - cut[k], w);
    }
    if (count == 4) {
        /* Merge the quarters pairwise, a step of each pair in turn.
         * The upper half is at most one record longer. */
        const size_t h = cut[2], steps = h / 2;
        struct numsort_bimerge lower, upper;

        numsort_bimerge_init(&lower, halves, parts, cut[1], h, w);
        numsort_bimerge_init(&upper, halves + h * w, parts + h * w,
                             cut[3] - h, n - h, w);
        for (k = 0; k < steps; k++) {
            numsort_bimerge_step(&lower, w);
            numsort_bimerge_step(&upper, w);
        }
        if ((n - h) / 2 > steps) numsort_bimerge_step(&upper, w);
        numsort_bimerge_finish(&lower, h, w);
        numsort_bimerge_finish(&upper, n - h, w);
        src = halves;
    }
    if (count > 1) {
        struct numsort_bimerge m;

        numsort_bimerge_init(&m, p, src, cut[count / 2], n, w);
        for (k = n / 2; k > 0; k--) {
            numsort_bimerge_step(&m, w);
        }
        numsort_bimerge_finish(&m, n, w);
    }
}

ALWAYS_INLINE(static void)
numsort_heap_sift(VALUE *p, size_t root, size_t n, const int w)
{
    VALUE x[2];
    size_t child;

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
numsort_heap(VALUE *p, size_t n, const int w)
{
    size_t i;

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
static inline size_t
numsort_rand_below(uint64_t *state, size_t n)
{
    const uint64_t x = numsort_rand(state);
#ifdef HAVE_UINT128_T
    return (size_t)(((uint128_t)x * (uint64_t)n) >> 64);
#else
    const uint64_t xl = (uint32_t)x, xh = x >> 32;
    const uint64_t nl = (uint32_t)n, nh = (uint64_t)n >> 32;
    const uint64_t m1 = xh * nl + ((xl * nl) >> 32);
    const uint64_t m2 = xl * nh + (uint32_t)m1;
    return (size_t)(xh * nh + (m1 >> 32) + (m2 >> 32));
#endif
}

/* The samples are drawn with replacement, and may be the same record. */
static inline VALUE *
numsort_med3(VALUE *a, VALUE *b, VALUE *c)
{
    bool ab, bc, ac;

    if (a == b || a == c) return a;
    if (b == c) return b;
    ab = numsort_lt(*a, *b);
    bc = numsort_lt(*b, *c);
    ac = numsort_lt(*a, *c);
    return ab == bc ? b : ab == ac ? c : a;
}

/* The median of three random records. Below 2^16 records, one random
 * number has enough bits for three independent indices of 21 bits. */
ALWAYS_INLINE(static VALUE *)
numsort_sample3(VALUE *p, size_t n, uint64_t *rng, const int w)
{
    size_t a, b, c;

    if (n < ((size_t)1 << 16)) {
        const uint64_t x = numsort_rand(rng), mask = ((uint64_t)1 << 21) - 1;
        a = (size_t)(((x >> 43) * n) >> 21);
        b = (size_t)((((x >> 22) & mask) * n) >> 21);
        c = (size_t)((((x >> 1) & mask) * n) >> 21);
    }
    else {
        a = numsort_rand_below(rng, n);
        b = numsort_rand_below(rng, n);
        c = numsort_rand_below(rng, n);
    }
    return numsort_med3(p + a * w, p + b * w, p + c * w);
}

/* A tree of height h takes 3^h samples. Add a level when the expected
 * improvement in balance pays for the extra comparisons. */
static inline int
numsort_sample_height(size_t n)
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
numsort_pivot(VALUE *p, size_t n, uint64_t *rng, const int w)
{
    /* Up to two pending medians per level above the samples. */
    VALUE *med[NUMSORT_SAMPLE_HEIGHT_MAX][2];
    unsigned char cnt[NUMSORT_SAMPLE_HEIGHT_MAX] = {0};
    const int height = numsort_sample_height(n);

    for (;;) {
        VALUE *m = numsort_sample3(p, n, rng, w);
        int h = 1;

        if (height == 1) return m;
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
ALWAYS_INLINE(static size_t)
numsort_partition(VALUE *p, size_t n, const VALUE pivot, const bool le,
                  const int w)
{
#define NUMSORT_FRONT_P(key) (le ? !numsort_lt(pivot, (key)) : numsort_lt((key), pivot))
    VALUE *const end = p + n * w, *front = p, *gap = p, *q, first[2];

    if (n == 0) return 0;
    numsort_move(first, p, w);
    /* two records at a time, the first one leaving the gap at q */
    for (q = p + w; end - q >= 2 * w; q += 2 * w) {
        VALUE x[2], y[2];
        numsort_move(x, q, w);
        numsort_move(gap, front, w);
        numsort_move(front, x, w);
        front += w * NUMSORT_FRONT_P(x[0]);
        numsort_move(y, q + w, w);
        numsort_move(q, front, w);
        numsort_move(front, y, w);
        front += w * NUMSORT_FRONT_P(y[0]);
        gap = q + w;
    }
    if (q < end) {
        VALUE x[2];
        numsort_move(x, q, w);
        numsort_move(gap, front, w);
        numsort_move(front, x, w);
        gap = q;
        front += w * NUMSORT_FRONT_P(x[0]);
    }
    numsort_move(gap, front, w);
    numsort_move(front, first, w);
    return (size_t)(front - p) / w + NUMSORT_FRONT_P(first[0]);
#undef NUMSORT_FRONT_P
}

/* Quicksort needs no merge buffer. */
ALWAYS_INLINE(static void)
numsort_quick_body(VALUE *p, size_t n, const int w)
{
    struct {
        VALUE *p;
        size_t n;
        const VALUE *ancestor;
        int limit;
    } stack[sizeof(size_t) * CHAR_BIT], *sp = stack;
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
            const size_t few = n / NUMSORT_UNBALANCED_DIV;
            const VALUE *rancestor;
            VALUE *right;
            size_t nl, nr, eq;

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
    MAYBE_UNUSED(NOINLINE(static void numsort_quick_##width(VALUE *, size_t))); \
    static void numsort_quick_##width(VALUE *p, size_t n) \
    { \
        numsort_quick_body(p, n, width); \
    }

NUMSORT_QUICK(1)
NUMSORT_QUICK(2)
#undef NUMSORT_QUICK

static inline void
numsort_quick(VALUE *p, size_t n, const int w)
{
    if (w == 1) numsort_quick_1(p, n);
    else numsort_quick_2(p, n);
}

/* Upper bound when le is true, lower bound otherwise. */
static inline size_t
numsort_bound(const VALUE *p, size_t n, VALUE key, const bool le,
              const int w)
{
    size_t lo = 0;

    while (lo < n) {
        const size_t mid = lo + (n - lo) / 2;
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

/*
 * Galloping searches in the sorted p[b, e) probe at doubling distances
 * from one end, then bisect between the last two probes. An answer at
 * distance d costs O(log d) comparisons.
 *
 * The first index whose key is greater than the given one if gt, or not
 * less than it otherwise.
 */
static inline size_t
numsort_gallop(const VALUE *p, size_t b, size_t e, VALUE key, const bool gt,
               size_t stride, const int w)
{
    while (e - b >= stride) {
        const VALUE x = p[(b + stride - 1) * w];
        if (gt ? numsort_lt(key, x) : !numsort_lt(x, key)) break;
        b += stride;
        stride *= 2;
    }
    return b + numsort_bound(p + b * w, numsort_min(stride - 1, e - b),
                             key, gt, w);
}

/* The start of the longest suffix whose keys are all greater than the
 * given one if gt, or all not less than it otherwise. */
static inline size_t
numsort_gallop_back(const VALUE *p, size_t b, size_t e, VALUE key,
                    const bool gt, size_t stride, const int w)
{
    size_t len;

    while (e - b >= stride) {
        const VALUE x = p[(e - stride) * w];
        if (gt ? !numsort_lt(key, x) : numsort_lt(x, key)) break;
        e -= stride;
        stride *= 2;
    }
    len = numsort_min(stride - 1, e - b);
    return e - len + numsort_bound(p + (e - len) * w, len, key, gt, w);
}

/*
 * How many of the first h records of the merge come from the left run,
 * searched in [lo, hi]. On ties the left record goes first.
 */
static inline size_t
numsort_corank(const VALUE *left, const VALUE *right, size_t h, size_t lo,
               size_t hi, const int w)
{
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (!numsort_lt(right[(h - mid - 1) * w], left[mid * w])) {
            lo = mid + 1;
        }
        else {
            hi = mid;
        }
    }
    return lo;
}

/*
 * The merges below save the shorter run in a buffer and write the
 * result over the array. Going forward, the saved run is the left one,
 * and the gap between the output and the right run is as long as what
 * is left in the buffer. Going backward mirrors that from the far end.
 * On ties the left record goes first.
 *
 * A chain is the state of such a merge.
 */
struct numsort_chain {
    size_t l, r;   /* the next record of each run */
    size_t lb, rb; /* where the runs end, or start going backward */
    size_t out;
    size_t streak; /* steps in a row that took from the same run */
};

/* The heads of both runs, which the steps keep in registers. */
struct numsort_head {
    size_t l, r;
    VALUE *out;
    VALUE x[2], y[2];
};

ALWAYS_INLINE(static void)
numsort_head_forward(struct numsort_head *h, VALUE *a, const VALUE *left,
                     const struct numsort_chain *c, const int w)
{
    h->l = c->l;
    h->r = c->r;
    h->out = a + c->out * w;
    numsort_move(h->x, left + c->l * w, w);
    numsort_move(h->y, a + c->r * w, w);
}

ALWAYS_INLINE(static void)
numsort_head_backward(struct numsort_head *h, VALUE *a, const VALUE *right,
                      const struct numsort_chain *c, const int w)
{
    h->l = c->l;
    h->r = c->r;
    h->out = a + c->out * w;
    numsort_move(h->x, a + (c->l - 1) * w, w);
    numsort_move(h->y, right + (c->r - 1) * w, w);
}

/* Load both successors before the comparison selects one. There must
 * be one on each side. */
ALWAYS_INLINE(static void)
numsort_step_forward(VALUE *a, const VALUE *left, struct numsort_head *h,
                     const int w)
{
    VALUE xn[2], yn[2];
    const bool c = numsort_lt(h->y[0], h->x[0]);

    numsort_move(xn, left + (h->l + 1) * w, w);
    numsort_move(yn, a + (h->r + 1) * w, w);
    numsort_select(h->out, c, h->y, h->x, w);
    h->out += w;
    numsort_select(h->x, c, h->x, xn, w);
    numsort_select(h->y, c, yn, h->y, w);
    h->r += c;
    h->l += !c;
}

ALWAYS_INLINE(static void)
numsort_step_backward(VALUE *a, const VALUE *right, struct numsort_head *h,
                      const int w)
{
    VALUE xn[2], yn[2];
    const bool c = numsort_lt(h->y[0], h->x[0]);

    numsort_move(xn, a + (h->l - 2) * w, w);
    numsort_move(yn, right + (h->r - 2) * w, w);
    h->out -= w;
    numsort_select(h->out, c, h->x, h->y, w);
    numsort_select(h->x, c, xn, h->x, w);
    numsort_select(h->y, c, h->y, yn, w);
    h->l -= c;
    h->r -= !c;
}

/* Galloping: move at once all that one run yields before the head of
 * the other. */
static inline void
numsort_emit_left(VALUE *a, const VALUE *left, struct numsort_chain *c,
                  const int w)
{
    const size_t q = numsort_gallop(left, c->l, c->lb, a[c->r * w], true,
                                    NUMSORT_GALLOP_STRIDE, w);
    numsort_copy(a + c->out * w, left + c->l * w, q - c->l, w);
    c->out += q - c->l;
    c->l = q;
}

static inline void
numsort_emit_right(VALUE *a, const VALUE *left, struct numsort_chain *c,
                   const int w)
{
    const size_t q = numsort_gallop(a, c->r, c->rb, left[c->l * w], false,
                                    NUMSORT_GALLOP_STRIDE, w);
    numsort_shift(a + c->out * w, a + c->r * w, q - c->r, w);
    c->out += q - c->r;
    c->r = q;
}

static inline void
numsort_emit_left_back(VALUE *a, const VALUE *right, struct numsort_chain *c,
                       const int w)
{
    const size_t q = numsort_gallop_back(a, c->lb, c->l, right[(c->r - 1) * w],
                                         true, NUMSORT_GALLOP_STRIDE, w);
    c->out -= c->l - q;
    numsort_shift(a + c->out * w, a + q * w, c->l - q, w);
    c->l = q;
}

static inline void
numsort_emit_right_back(VALUE *a, const VALUE *right, struct numsort_chain *c,
                        const int w)
{
    const size_t q = numsort_gallop_back(right, c->rb, c->r, a[(c->l - 1) * w],
                                         false, NUMSORT_GALLOP_STRIDE, w);
    c->out -= c->r - q;
    numsort_copy(a + c->out * w, right + q * w, c->r - q, w);
    c->r = q;
}

/* Put the heads back after some steps. A chain that keeps taking from
 * the same run gallops, which bounds the comparisons by the entropy of
 * the keys. */
ALWAYS_INLINE(static void)
numsort_chain_forward_done(VALUE *a, const VALUE *left, struct numsort_chain *c,
                           const struct numsort_head *h, size_t steps,
                           const int w)
{
    const bool from_left = h->r == c->r, from_right = h->l == c->l;

    c->l = h->l;
    c->r = h->r;
    c->out = (size_t)(h->out - a) / w;
    c->streak = from_left || from_right ? c->streak + steps : 0;
    if (c->streak >= NUMSORT_GALLOP_DENSE) {
        c->streak = 0;
        if (from_left) numsort_emit_left(a, left, c, w);
        else numsort_emit_right(a, left, c, w);
    }
}

ALWAYS_INLINE(static void)
numsort_chain_backward_done(VALUE *a, const VALUE *right, struct numsort_chain *c,
                            const struct numsort_head *h, size_t steps,
                            const int w)
{
    const bool from_left = h->r == c->r, from_right = h->l == c->l;

    c->l = h->l;
    c->r = h->r;
    c->out = (size_t)(h->out - a) / w;
    c->streak = from_left || from_right ? c->streak + steps : 0;
    if (c->streak >= NUMSORT_GALLOP_DENSE) {
        c->streak = 0;
        if (from_left) numsort_emit_left_back(a, right, c, w);
        else numsort_emit_right_back(a, right, c, w);
    }
}

/* Merge what a chain has left: left[l, lb) and a[r, rb) into a[out, rb). */
ALWAYS_INLINE(static void)
numsort_chain_forward(VALUE *a, const VALUE *left, struct numsort_chain *c,
                      const int w)
{
    for (;;) {
        const size_t rest = numsort_min(c->lb - c->l, c->rb - c->r);
        struct numsort_head h;
        size_t steps, t;

        if (rest < 2) break;
        /* every step reads one record ahead on both sides */
        steps = numsort_min(rest - 1, NUMSORT_GALLOP_DENSE);
        numsort_head_forward(&h, a, left, c, w);
        for (t = steps; t > 0; t--) {
            numsort_step_forward(a, left, &h, w);
        }
        numsort_chain_forward_done(a, left, c, &h, steps, w);
    }
    if (c->l != c->lb && c->r != c->rb) {
        /* One run is down to its last record. Search the other run
         * for the place of that record. */
        if (c->lb - c->l == 1) {
            numsort_emit_right(a, left, c, w);
        }
        else {
            const size_t r = c->r;
            numsort_emit_left(a, left, c, w);
            numsort_move(a + c->out * w, a + r * w, w);
            c->out++;
        }
    }
    /* the rest of the saved records fill what is left */
    numsort_copy(a + c->out * w, left + c->l * w, c->lb - c->l, w);
}

/* The same from the far end: a[lb, l) and right[rb, r) into a[lb, out). */
ALWAYS_INLINE(static void)
numsort_chain_backward(VALUE *a, const VALUE *right, struct numsort_chain *c,
                       const int w)
{
    for (;;) {
        const size_t rest = numsort_min(c->l - c->lb, c->r - c->rb);
        struct numsort_head h;
        size_t steps, t;

        if (rest < 2) break;
        steps = numsort_min(rest - 1, NUMSORT_GALLOP_DENSE);
        numsort_head_backward(&h, a, right, c, w);
        for (t = steps; t > 0; t--) {
            numsort_step_backward(a, right, &h, w);
        }
        numsort_chain_backward_done(a, right, c, &h, steps, w);
    }
    if (c->l != c->lb && c->r != c->rb) {
        if (c->r - c->rb == 1) {
            numsort_emit_left_back(a, right, c, w);
        }
        else {
            const size_t l = c->l;
            numsort_emit_right_back(a, right, c, w);
            c->out--;
            numsort_move(a + c->out * w, a + (l - 1) * w, w);
        }
    }
    numsort_copy(a + (c->out - (c->r - c->rb)) * w, right + c->rb * w,
                 c->r - c->rb, w);
}

/*
 * Merges with a shorter run below NUMSORT_DENSE_MIN test the bounds at
 * every step, which is cheaper there than setting up batches. They do
 * not gallop. A run is longer than that after one merge, so this costs
 * O(1) comparisons per record over the whole sort.
 */
ALWAYS_INLINE(static void)
numsort_merge_forward(VALUE *a, size_t nl, size_t nr, const VALUE *left,
                      const int w)
{
    struct numsort_chain c = {0};
    struct numsort_head h;

    c.r = c.lb = nl;
    c.rb = nl + nr;
    numsort_head_forward(&h, a, left, &c, w);
    if (nl > 1 && nr > 1) {
        while (h.l + 1 < c.lb && h.r + 1 < c.rb) {
            numsort_step_forward(a, left, &h, w);
        }
    }
    while (h.l != c.lb && h.r != c.rb) {
        const bool right = numsort_lt(a[h.r * w], left[h.l * w]);
        numsort_select(h.out, right, a + h.r * w, left + h.l * w, w);
        h.out += w;
        h.r += right;
        h.l += !right;
    }
    numsort_copy(h.out, left + h.l * w, c.lb - h.l, w);
}

ALWAYS_INLINE(static void)
numsort_merge_backward(VALUE *a, size_t nl, size_t nr, const VALUE *right,
                       const int w)
{
    struct numsort_chain c = {0};
    struct numsort_head h;

    c.l = nl;
    c.r = nr;
    c.out = nl + nr;
    numsort_head_backward(&h, a, right, &c, w);
    if (nl > 1 && nr > 1) {
        while (h.l > 1 && h.r > 1) {
            numsort_step_backward(a, right, &h, w);
        }
    }
    while (h.l != 0 && h.r != 0) {
        const bool left = numsort_lt(right[(h.r - 1) * w], a[(h.l - 1) * w]);
        h.out -= w;
        numsort_select(h.out, left, a + (h.l - 1) * w,
                       right + (h.r - 1) * w, w);
        h.l -= left;
        h.r -= !left;
    }
    numsort_copy(h.out - h.r * w, right, h.r, w);
}

/* A record of two words takes twice the registers of a chain. */
static inline int
numsort_chains(const int w)
{
    return w == 1 || NUMSORT_MERGE_CHAINS == 1 ? NUMSORT_MERGE_CHAINS :
        NUMSORT_MERGE_CHAINS / 2;
}

/*
 * Cut the merge of left[0, nl) and right[skip, nr) into chains parts of
 * equal length, at the co-ranks ci in the left run and cj in the right.
 * The right records before skip come before all the left ones.
 */
static inline void
numsort_cuts(const VALUE *left, size_t nl, const VALUE *right, size_t skip,
             size_t nr, size_t *ci, size_t *cj, const int chains, const int w)
{
    const size_t part = (nl + nr - skip) / chains;
    int p;

    ci[0] = 0;
    cj[0] = skip;
    ci[chains] = nl;
    cj[chains] = nr;
    for (p = 1; p < chains; p++) {
        const size_t h = skip + part * p;
        const size_t lo = h > nr && h - nr > ci[p - 1] ? h - nr : ci[p - 1];
        ci[p] = numsort_corank(left, right, h, lo,
                               numsort_min(h - cj[p - 1], nl), w);
        cj[p] = h - ci[p];
    }
}

/*
 * Interleave steps of independent chains, up to four. The heads are
 * local, and the chains are spelled out, so that the compiler keeps all
 * of them in registers.
 */
#define NUMSORT_BATCH(dir, a, saved, c, steps, chains, w) do { \
    struct numsort_head h0, h1, h2, h3; \
    struct numsort_chain *const c0 = (c), *const c1 = c0 + ((chains) > 1); \
    struct numsort_chain *const c2 = c0 + ((chains) > 2 ? 2 : 0); \
    struct numsort_chain *const c3 = c0 + ((chains) > 2 ? 3 : 0); \
    size_t t; \
    numsort_head_##dir(&h0, (a), (saved), c0, (w)); \
    numsort_head_##dir(&h1, (a), (saved), c1, (w)); \
    numsort_head_##dir(&h2, (a), (saved), c2, (w)); \
    numsort_head_##dir(&h3, (a), (saved), c3, (w)); \
    for (t = (steps); t > 0; t--) { \
        numsort_step_##dir((a), (saved), &h0, (w)); \
        if ((chains) > 1) numsort_step_##dir((a), (saved), &h1, (w)); \
        if ((chains) > 2) { \
            numsort_step_##dir((a), (saved), &h2, (w)); \
            numsort_step_##dir((a), (saved), &h3, (w)); \
        } \
    } \
    numsort_chain_##dir##_done((a), (saved), c0, &h0, (steps), (w)); \
    if ((chains) > 1) { \
        numsort_chain_##dir##_done((a), (saved), c1, &h1, (steps), (w)); \
    } \
    if ((chains) > 2) { \
        numsort_chain_##dir##_done((a), (saved), c2, &h2, (steps), (w)); \
        numsort_chain_##dir##_done((a), (saved), c3, &h3, (steps), (w)); \
    } \
} while (0)

/*
 * Merge left[0, nl), saved from a[0, nl), and a[nl, nl + nr) by chains.
 * Move each slice of the right run to the far end of its part of the
 * output first. A chain then never writes past what it has yet to read.
 *
 * The right records below all the left ones only move down, and the
 * left records above all the right ones go last. Cut what is between
 * them, so that the chains have records of both runs to merge.
 */
ALWAYS_INLINE(static void)
numsort_chains_forward(VALUE *a, size_t nl, size_t nr, const VALUE *left,
                       const int chains, const int w)
{
    const VALUE *const right = a + nl * w;
    const size_t skip = numsort_gallop(right, 0, nr, left[0], false,
                                       NUMSORT_GALLOP_STRIDE, w);
    const size_t keep = numsort_gallop_back(left, 0, nl, right[(nr - 1) * w],
                                            true, NUMSORT_GALLOP_STRIDE, w);
    size_t ci[NUMSORT_MERGE_CHAINS + 1], cj[NUMSORT_MERGE_CHAINS + 1];
    struct numsort_chain c[NUMSORT_MERGE_CHAINS];
    int p;

    numsort_shift(a, right, skip, w);
    numsort_cuts(left, keep, right, skip, nr, ci, cj, chains, w);
    /* in ascending order, so that no slice lands on one yet to move */
    for (p = 0; p < chains; p++) {
        const size_t len = cj[p + 1] - cj[p], to = ci[p + 1] + cj[p];

        numsort_shift(a + to * w, right + cj[p] * w, len, w);
        c[p].l = ci[p];
        c[p].lb = ci[p + 1];
        c[p].r = to;
        c[p].rb = to + len;
        c[p].out = ci[p] + cj[p];
        c[p].streak = 0;
    }
    numsort_copy(a + (keep + nr) * w, left + keep * w, nl - keep, w);
    for (;;) {
        size_t steps = SIZE_MAX;

        for (p = 0; p < chains; p++) {
            steps = numsort_min(steps, numsort_min(c[p].lb - c[p].l,
                                                   c[p].rb - c[p].r));
        }
        if (steps <= NUMSORT_CHAIN_BATCH_MIN) break;
        steps = numsort_min(steps - 1, NUMSORT_GALLOP_DENSE);
        NUMSORT_BATCH(forward, a, left, c, steps, chains, w);
    }
    for (p = 0; p < chains; p++) {
        numsort_chain_forward(a, left, &c[p], w);
    }
}

/* Merge a[0, nl) and right[0, nr), saved from a[nl, nl + nr). */
ALWAYS_INLINE(static void)
numsort_chains_backward(VALUE *a, size_t nl, size_t nr, const VALUE *right,
                        const int chains, const int w)
{
    const size_t skip = numsort_gallop(right, 0, nr, a[0], false,
                                       NUMSORT_GALLOP_STRIDE, w);
    const size_t keep = numsort_gallop_back(a, 0, nl, right[(nr - 1) * w],
                                            true, NUMSORT_GALLOP_STRIDE, w);
    size_t ci[NUMSORT_MERGE_CHAINS + 1], cj[NUMSORT_MERGE_CHAINS + 1];
    struct numsort_chain c[NUMSORT_MERGE_CHAINS];
    int p;

    numsort_shift(a + (keep + nr) * w, a + keep * w, nl - keep, w);
    numsort_cuts(a, keep, right, skip, nr, ci, cj, chains, w);
    /* in descending order, for the same reason */
    for (p = chains; p-- > 0; ) {
        const size_t len = ci[p + 1] - ci[p], to = ci[p] + cj[p];

        numsort_shift(a + to * w, a + ci[p] * w, len, w);
        c[p].lb = to;
        c[p].l = to + len;
        c[p].rb = cj[p];
        c[p].r = cj[p + 1];
        c[p].out = ci[p + 1] + cj[p + 1];
        c[p].streak = 0;
    }
    numsort_copy(a, right, skip, w);
    for (;;) {
        size_t steps = SIZE_MAX;

        for (p = 0; p < chains; p++) {
            steps = numsort_min(steps, numsort_min(c[p].l - c[p].lb,
                                                   c[p].r - c[p].rb));
        }
        if (steps <= NUMSORT_CHAIN_BATCH_MIN) break;
        steps = numsort_min(steps - 1, NUMSORT_GALLOP_DENSE);
        NUMSORT_BATCH(backward, a, right, c, steps, chains, w);
    }
    for (p = 0; p < chains; p++) {
        numsort_chain_backward(a, right, &c[p], w);
    }
}

#undef NUMSORT_BATCH

/*
 * Sparse merges, for a run much shorter than the other. Move the long
 * run by blocks of four while one comparison shows that a whole block
 * passes the next short record. After NUMSORT_SPARSE_BLOCKS blocks the
 * distance is worth a gallop. While four short records are pending the
 * gap is four wide, so the blocks never reach unread records.
 *
 * The short run left[0, nl) precedes the long run a[nl, nl + nr).
 */
ALWAYS_INLINE(static void)
numsort_sparse_left(VALUE *a, size_t nl, size_t nr, const VALUE *left,
                    const int w)
{
    const VALUE *const right = a + nl * w;
    /* pending left[l, nl) and right[r, nr), with the gap a[l + r, nl + r) */
    size_t l = 0, r = 0, streak = 0;

    while (nl - l > 3 && r != nr) {
        const VALUE key = left[l * w];
        VALUE *const dst = a + l * w; /* right[r] goes to dst[r] */
        const size_t before = r;
        int blocks = 0;

        while (nr - r >= 4 && numsort_lt(right[(r + 3) * w], key)) {
            if (blocks++ == NUMSORT_SPARSE_BLOCKS) {
                const size_t q = numsort_gallop(right, r, nr, key, false,
                                                NUMSORT_GALLOP_STRIDE, w);
                numsort_shift(dst + r * w, right + r * w, q - r, w);
                r = q;
                break;
            }
            numsort_shift(dst + r * w, right + r * w, 4, w);
            r += 4;
        }
        if (blocks <= NUMSORT_SPARSE_BLOCKS && nr - r >= 3) {
            /* No gallop, which leaves blocks above the limit: at most
             * three more records come before the key. Move them all,
             * and count those that do. */
            const size_t n = (size_t)numsort_lt(right[r * w], key) +
                numsort_lt(right[(r + 1) * w], key) +
                numsort_lt(right[(r + 2) * w], key);
            numsort_shift(dst + r * w, right + r * w, 3, w);
            r += n;
        }
        else {
            for (; r != nr && numsort_lt(right[r * w], key); r++) {
                numsort_move(dst + r * w, right + r * w, w);
            }
        }
        numsort_move(a + (l + r) * w, left + l * w, w);
        l++;
        streak = r == before ? streak + 1 : 0;
        if (streak >= NUMSORT_GALLOP_SPARSE && r != nr) {
            /* Short records keep coming with nothing between them. */
            const size_t q = numsort_gallop(left, l, nl, right[r * w], true,
                                            NUMSORT_GALLOP_STRIDE, w);
            streak = 0;
            numsort_copy(a + (l + r) * w, left + l * w, q - l, w);
            l = q;
        }
    }
    for (; l != nl && r != nr; l++) {
        const size_t q = numsort_gallop(right, r, nr, left[l * w], false, 1, w);
        numsort_shift(a + (l + r) * w, right + r * w, q - r, w);
        r = q;
        numsort_move(a + (l + r) * w, left + l * w, w);
    }
    numsort_copy(a + (l + r) * w, left + l * w, nl - l, w);
}

/* The long run a[0, nl) precedes the short run right[0, nr). */
ALWAYS_INLINE(static void)
numsort_sparse_right(VALUE *a, size_t nl, size_t nr, const VALUE *right,
                     const int w)
{
    /* pending a[0, l) and right[0, r), with the gap a[l, l + r) */
    size_t l = nl, r = nr, streak = 0;

    while (r > 3 && l != 0) {
        const VALUE key = right[(r - 1) * w];
        const size_t before = l;
        int blocks = 0;

        while (l >= 4 && numsort_lt(key, a[(l - 4) * w])) {
            if (blocks++ == NUMSORT_SPARSE_BLOCKS) {
                const size_t q = numsort_gallop_back(a, 0, l, key, true,
                                                     NUMSORT_GALLOP_STRIDE, w);
                numsort_shift(a + (q + r) * w, a + q * w, l - q, w);
                l = q;
                break;
            }
            numsort_shift(a + (l - 4 + r) * w, a + (l - 4) * w, 4, w);
            l -= 4;
        }
        if (blocks <= NUMSORT_SPARSE_BLOCKS && l >= 3) {
            const size_t n = (size_t)numsort_lt(key, a[(l - 3) * w]) +
                numsort_lt(key, a[(l - 2) * w]) +
                numsort_lt(key, a[(l - 1) * w]);
            numsort_shift(a + (l - 3 + r) * w, a + (l - 3) * w, 3, w);
            l -= n;
        }
        else {
            for (; l != 0 && numsort_lt(key, a[(l - 1) * w]); l--) {
                numsort_move(a + (l - 1 + r) * w, a + (l - 1) * w, w);
            }
        }
        r--;
        numsort_move(a + (l + r) * w, right + r * w, w);
        streak = l == before ? streak + 1 : 0;
        if (streak >= NUMSORT_GALLOP_SPARSE && l != 0) {
            const size_t q = numsort_gallop_back(right, 0, r, a[(l - 1) * w],
                                                 false, NUMSORT_GALLOP_STRIDE, w);
            streak = 0;
            numsort_copy(a + (l + q) * w, right + q * w, r - q, w);
            r = q;
        }
    }
    while (r != 0 && l != 0) {
        const size_t q = numsort_gallop_back(a, 0, l, right[(r - 1) * w], true,
                                             1, w);
        numsort_shift(a + (q + r) * w, a + q * w, l - q, w);
        l = q;
        r--;
        numsort_move(a + (l + r) * w, right + r * w, w);
    }
    numsort_copy(a + l * w, right, r, w);
}

/*
 * Merge the sorted runs a[0, nl) and a[nl, nl + nr) through buf, which
 * has room for the shorter one.
 */
ALWAYS_INLINE(static void)
numsort_merge_saved(VALUE *a, size_t nl, size_t nr, VALUE *buf, const int w)
{
    /* Skipping by blocks beats the interleaved chains from this ratio
     * of the lengths. Blocks of two-word records cost less to move
     * relative to a comparison, so they pay off sooner. */
    const size_t sparse = w == 1 ? 16 : 8;
    const int chains = numsort_chains(w);

    if (nl <= nr) {
        numsort_copy(buf, a, nl, w);
        if (nl <= nr / sparse) {
            numsort_sparse_left(a, nl, nr, buf, w);
        }
        else if (nl < NUMSORT_DENSE_MIN) {
            numsort_merge_forward(a, nl, nr, buf, w);
        }
        else {
            numsort_chains_forward(a, nl, nr, buf, chains, w);
        }
    }
    else {
        numsort_copy(buf, a + nl * w, nr, w);
        if (nr <= nl / sparse) {
            numsort_sparse_right(a, nl, nr, buf, w);
        }
        else if (nr < NUMSORT_DENSE_MIN) {
            numsort_merge_backward(a, nl, nr, buf, w);
        }
        else {
            numsort_chains_backward(a, nl, nr, buf, chains, w);
        }
    }
}

/* Exchange the adjacent blocks a[0, p) and a[p, p + q), through buf if
 * the shorter one fits in capa records, by three reversals otherwise. */
static inline void
numsort_exchange(VALUE *a, size_t p, size_t q, VALUE *buf, size_t capa,
                 const int w)
{
    if (p == 0 || q == 0) return;
    if (p <= q && p <= capa) {
        numsort_copy(buf, a, p, w);
        numsort_shift(a, a + p * w, q, w);
        numsort_copy(a + q * w, buf, p, w);
    }
    else if (q <= capa) {
        numsort_copy(buf, a + p * w, q, w);
        numsort_shift(a + q * w, a, p, w);
        numsort_copy(a, buf, q, w);
    }
    else {
        numsort_reverse(a, a + p * w, w);
        numsort_reverse(a + p * w, a + (p + q) * w, w);
        numsort_reverse(a, a + (p + q) * w, w);
    }
}

/*
 * Merge the sorted runs a[0, l) and a[l, l + r) with a buffer of capa
 * records, which is 1 or more. If the shorter run does not fit, split
 * the output in half at its co-rank, exchange the two blocks in the
 * middle, and merge each half likewise. A half is shorter than the
 * whole, so the stack of pending halves is no deeper than the bits of
 * the length.
 */
ALWAYS_INLINE(static void)
numsort_merge_bounded(VALUE *a, size_t l, size_t r, VALUE *buf, size_t capa,
                      const int w)
{
    struct {
        VALUE *a;
        size_t l, r;
    } stack[sizeof(size_t) * CHAR_BIT], *sp = stack;

    for (;;) {
        while (l > 0 && r > 0) {
            const size_t h = (l + r) / 2;
            size_t i, j;

            if (numsort_min(l, r) <= capa) {
                numsort_merge_saved(a, l, r, buf, w);
                break;
            }
            i = numsort_corank(a, a + l * w, h, h > r ? h - r : 0,
                               numsort_min(h, l), w);
            j = h - i;
            numsort_exchange(a + i * w, l - i, j, buf, capa, w);
            /* the upper half waits */
            sp->a = a + h * w;
            sp->l = l - i;
            sp->r = r - j;
            sp++;
            l = i;
            r = j;
        }
        if (sp == stack) break;
        --sp;
        a = sp->a;
        l = sp->l;
        r = sp->r;
    }
}

/*
 * The buffer for merges. It is the fixed one on the stack until a merge
 * needs more, and then a larger one from the system allocator.
 */
struct numsort_scratch {
    VALUE *buf;
    size_t capa;  /* in records */
    VALUE *fixed;
    size_t fixed_capa;
    VALUE *heap;  /* to be freed */
    size_t limit; /* never allocates more than this */
};

/*
 * Room for n records, or NULL. Nothing survives between merges, so the
 * old buffer is freed first. On failure the fixed buffer is in place
 * again.
 */
static inline VALUE *
numsort_scratch_get(struct numsort_scratch *sc, size_t n, const int w)
{
    if (n > sc->capa) {
        size_t capa = 2 * sc->capa;
        VALUE *heap = NULL;

        if (n > sc->limit) return NULL;
        if (capa < n) capa = n;
        if (capa > sc->limit) capa = sc->limit;
        free(sc->heap);
        sc->heap = NULL;
        sc->buf = sc->fixed;
        sc->capa = sc->fixed_capa;
        if (capa <= SIZE_MAX / sizeof(VALUE) / (size_t)w) {
            heap = malloc(capa * (size_t)w * sizeof(VALUE));
        }
        if (!heap) return NULL;
        sc->heap = sc->buf = heap;
        sc->capa = capa;
    }
    return sc->buf;
}

/*
 * Merge adjacent nonempty runs. Returns false, leaving them intact, if
 * the scratch space cannot be allocated. With no_heap, merge with the
 * fixed buffer however long the runs are.
 */
ALWAYS_INLINE(static bool)
numsort_merge(VALUE *lo, VALUE *mid, VALUE *hi, struct numsort_scratch *sc,
              const bool no_heap, const int w)
{
    size_t l = (size_t)(mid - lo) / w, r = (size_t)(hi - mid) / w;

    if (!numsort_lt(mid[0], (mid - w)[0])) return true;
    if (numsort_lt((hi - w)[0], lo[0])) {
        /* The right run lies below the left one. Exchange them. */
        (void)numsort_scratch_get(sc, numsort_min(l, r), w);
        numsort_exchange(lo, l, r, sc->buf, sc->capa, w);
        return true;
    }

    /* leave the elements at both ends that are in place already */
    lo += numsort_bound(lo, l, mid[0], true, w) * w;
    r = numsort_bound(mid, r, (mid - w)[0], false, w);
    l = (size_t)(mid - lo) / w;

    /* The shorter run always fits within half the original input. */
    if (!numsort_scratch_get(sc, numsort_min(l, r), w) && !no_heap) {
        return false;
    }
    numsort_merge_bounded(lo, l, r, sc->buf, sc->capa, w);
    return true;
}

/*
 * The end of the weakly monotone run that reaches j. Test eight pairs
 * per branch, then read the block where the run ends pair by pair.
 */
ALWAYS_INLINE(static size_t)
numsort_run_extend(const VALUE *a, size_t n, size_t j, const bool desc,
                   const int w)
{
    while (n - j >= 8) {
        int broken = 0, t;

        for (t = 0; t < 8; t++) {
            broken |= numsort_breaks(a[(j + t) * w], a[(j + t - 1) * w], desc);
        }
        if (broken) break;
        j += 8;
    }
    while (j < n && !numsort_breaks(a[j * w], a[(j - 1) * w], desc)) j++;
    return j;
}

/*
 * The same going up for a run of equal keys so far, which goes on
 * downward if it ends in a descent. Keep the result of every pair of a
 * block, so that none is compared again. Returns the end of the
 * ascending run, and in *descents how many strict descents are known to
 * follow it directly.
 */
ALWAYS_INLINE(static size_t)
numsort_run_plateau(const VALUE *a, size_t n, size_t j, size_t *descents,
                    const int w)
{
    *descents = 0;
    while (n - j >= NUMSORT_RUN_BLOCK) {
        uint32_t broken = 0;
        int t;

        /* a sum of disjoint bits, which compilers vectorize */
        for (t = 0; t < NUMSORT_RUN_BLOCK; t++) {
            const bool lt = numsort_lt(a[(j + t) * w], a[(j + t - 1) * w]);
            broken += (uint32_t)lt << t;
        }
        if (broken) {
            const int first = ntz_int32(broken);
            *descents = (size_t)ntz_int32(~((broken >> first) >> 1));
            return j + (size_t)first;
        }
        j += NUMSORT_RUN_BLOCK;
    }
    while (j < n && !numsort_lt(a[j * w], a[(j - 1) * w])) j++;
    return j;
}

/*
 * Extend the strict run a[first, j), of at least NUMSORT_RUN_STRICT_MIN
 * records, over sparse outliers. Compact the accepted records into
 * a[first, *top) and return the end of the scanned region, leaving the
 * outliers together after the run.
 *
 * A record that does not follow the end of the run but follows the one
 * before replaces the end, which becomes the outlier. From the second
 * reject in a row, each one also drops the end of the run, as a wrong
 * record accepted there would hide all that follow. The scan stops when
 * the outliers exceed half the run, or after NUMSORT_RUN_STALE_MAX
 * steps without the run getting longer or its end going further. It
 * then gives back the last rejects and the records dropped for them.
 * Every record is read once, so the scan is linear.
 *
 * tail and prev are the last two records of the run. Accepting is
 * unrolled by four, and what it means for the counters is found out at
 * the next record that is not accepted, as they are only read there.
 */
ALWAYS_INLINE(static size_t)
numsort_run_chain(VALUE *a, const size_t n, const size_t first, const size_t j,
                  size_t *top, const bool desc, const int w)
{
    size_t t = j, k = j;  /* the run a[first, t) and the outliers a[t, k) */
    size_t longest = j;   /* the longest run so far */
    size_t rejects = 0;   /* in a row */
    size_t stale = 0;     /* steps other than accepts since the last progress */
    size_t seen = j;      /* k after the last such step */
    size_t mark = j;      /* t after the last such step */
    VALUE tail[2], prev[2];

    numsort_move(tail, a + (t - 1) * w, w);
    numsort_move(prev, a + (t - 2) * w, w);
    while (k < n) {
        VALUE *const in = a + k * w, *const out = a + t * w;
        bool evict;

        if (k - t >= 4 && n - k >= 4) {
            /* Exchange four accepted records with the first outliers. */
            const bool b0 = numsort_breaks(in[0], tail[0], desc);
            const bool b1 = numsort_breaks(in[w], in[0], desc);
            const bool b2 = numsort_breaks(in[2 * w], in[w], desc);
            const bool b3 = numsort_breaks(in[3 * w], in[2 * w], desc);
            const bool c0 = !b0, c1 = c0 & !b1, c2 = c1 & !b2;
            const size_t m = (size_t)c0 + c1 + c2;

            if (!(b0 | b1 | b2 | b3)) {
                numsort_swap(out, in, w);
                numsort_swap(out + w, in + w, w);
                numsort_swap(out + 2 * w, in + 2 * w, w);
                numsort_swap(out + 3 * w, in + 3 * w, w);
                numsort_move(prev, out + 2 * w, w);
                numsort_move(tail, out + 3 * w, w);
                t += 4;
                k += 4;
                continue;
            }
            /* accept those before the first break */
            numsort_swap_if(out, in, c0, w);
            numsort_swap_if(out + w, in + w, c1, w);
            numsort_swap_if(out + 2 * w, in + 2 * w, c2, w);
            t += m;
            k += m;
            numsort_move(prev, a + (t - 2) * w, w);
            numsort_move(tail, a + (t - 1) * w, w);
        }
        else if (k > t && n - k >= 4) {
            /* Hold up to three outliers, and move the run below them. */
            const size_t g = k - t, g1 = g > 1;
            VALUE carry[3][2];

            numsort_move(carry[0], a + t * w, w);
            numsort_move(carry[1], a + (t + g1) * w, w);
            numsort_move(carry[2], a + (t + g - 1) * w, w);
            while (n - k >= 4) {
                const VALUE *const x = a + k * w;
                const bool b0 = numsort_breaks(x[0], tail[0], desc);
                const bool b1 = numsort_breaks(x[w], x[0], desc);
                const bool b2 = numsort_breaks(x[2 * w], x[w], desc);
                const bool b3 = numsort_breaks(x[3 * w], x[2 * w], desc);

                if (b0 | b1 | b2 | b3) break;
                numsort_move(prev, x + 2 * w, w);
                numsort_move(tail, x + 3 * w, w);
                numsort_shift(a + t * w, x, 4, w);
                t += 4;
                k += 4;
                numsort_move(a + t * w, carry[0], w);
                numsort_move(a + (t + g1) * w, carry[1], w);
                numsort_move(a + (t + g - 1) * w, carry[2], w);
            }
            while (k < n && !numsort_breaks(a[k * w], tail[0], desc)) {
                numsort_move(prev, tail, w);
                numsort_move(tail, a + k * w, w);
                numsort_swap(a + k * w, a + t * w, w);
                t++;
                k++;
            }
            if (k == n) break;
        }
        else if (!numsort_breaks(in[0], tail[0], desc)) {
            numsort_move(prev, tail, w);
            numsort_move(tail, in, w);
            numsort_swap(in, out, w);
            t++;
            k++;
            continue;
        }

        /* a[k] does not follow the end of the run */
        if (k != seen) {
            /* accepted some since the last time */
            rejects = 0;
            if (t > longest) {
                longest = t;
                stale = 0;
            }
            else if (numsort_breaks(a[(mark - 1) * w], tail[0], desc)) {
                /* the end has gone further than it was */
                stale = 0;
            }
        }
        evict = !numsort_breaks(a[k * w], prev[0], desc);
        if (!evict && rejects != 0) {
            /*
             * Drop the end of the run. There are always records to
             * drop: the run has 8 at the first time, and after d drops
             * there are 2d + 1 outliers or more, which the test below
             * allows only while the run has 4d + 2.
             */
            RUBY_ASSERT(t - first > 2);
            t--;
            numsort_move(tail, prev, w);
            numsort_move(prev, a + (t - 2) * w, w);
            evict = !numsort_breaks(a[k * w], prev[0], desc);
        }
        /* replace the end of the run, or leave the record where it is */
        numsort_swap_if(a + (t - 1) * w, a + k * w, evict, w);
        numsort_move(tail, a + (t - 1) * w, w);
        rejects = evict ? 0 : rejects + 1;
        k++;
        stale++;
        seen = k;
        mark = t;
        if (k - t > (t - first) / NUMSORT_RUN_OUTLIER_DIV ||
            stale == NUMSORT_RUN_STALE_MAX) {
            const size_t undo = rejects > 1 ? rejects - 1 : 0;
            *top = numsort_min(t + undo, k - rejects);
            return k - rejects;
        }
    }
    *top = t;
    return n;
}

/*
 * Probe for a run at p, where NUMSORT_RUN_PREFIX records or more
 * remain. Returns the end of the scanned region. The run is a[p, *top),
 * the outliers follow it, and *descending tells its direction.
 */
ALWAYS_INLINE(static size_t)
numsort_probe(VALUE *a, size_t n, size_t p, size_t *top, bool *descending,
              const int w)
{
    size_t j, end;
    int up = 0, down = 0;
    bool desc;

    /* Reject a non-monotone prefix before scanning the whole run. */
    for (j = p + 1; j < p + NUMSORT_RUN_PREFIX; j++) {
        up += numsort_lt(a[(j - 1) * w], a[j * w]);
        down += numsort_lt(a[j * w], a[(j - 1) * w]);
    }
    *top = p;
    *descending = false;
    if (up && down) return p;

    desc = down != 0;
    if (!desc) {
        size_t descents = 0;

        j = up ? numsort_run_extend(a, n, j, false, w) :
            numsort_run_plateau(a, n, j, &descents, w);
        if (j < n && !numsort_lt(a[p * w], a[(j - 1) * w])) {
            /* all are equal so far, and then a lesser one comes */
            desc = true;
            j += 1 + descents;
        }
    }
    if (desc) j = numsort_run_extend(a, n, j, true, w);

    *top = end = j;
    if (j < n && j - p >= NUMSORT_RUN_STRICT_MIN) {
        end = desc ? numsort_run_chain(a, n, p, j, top, true, w) :
            numsort_run_chain(a, n, p, j, top, false, w);
    }
    *descending = desc;
    return end;
}

/* Cuts the array into sorted runs and unsorted spans, left to right. */
struct numsort_scanner {
    size_t min_run;    /* the shortest run worth merging */
    size_t stride_max;
    size_t stride;     /* how far to skip after a failed probe */
    /* pieces found by the last probe: skipped, run and outliers */
    struct {
        size_t len;
        bool sorted;
    } queue[3];
    int head, count;
};

/*
 * The length of the piece that starts at i, and whether it is a sorted
 * run. A descending run is reversed. After a failed probe, try again
 * at a distance that doubles up to stride_max, so that the input
 * without runs takes O(n^(1/3)) probes.
 */
ALWAYS_INLINE(static size_t)
numsort_scan(struct numsort_scanner *sc, VALUE *a, size_t n, size_t i,
             bool *sorted, const int w)
{
    const size_t rest = n - i;
    size_t skipped = 0;

    if (sc->head == sc->count) {
        sc->head = sc->count = 0;
        while (rest - skipped >= sc->min_run) {
            const size_t p = i + skipped;
            size_t top, end;
            bool desc;

            end = numsort_probe(a, n, p, &top, &desc, w);
            if (top - p >= sc->min_run) {
                if (desc) numsort_reverse(a + p * w, a + top * w, w);
                sc->stride = NUMSORT_STRIDE_MIN;
                if (skipped) {
                    sc->queue[sc->count].len = skipped;
                    sc->queue[sc->count++].sorted = false;
                }
                sc->queue[sc->count].len = top - p;
                sc->queue[sc->count++].sorted = true;
                if (end != top) {
                    sc->queue[sc->count].len = end - top;
                    sc->queue[sc->count++].sorted = false;
                }
                break;
            }
            skipped += end - p > sc->stride ? end - p : sc->stride;
            sc->stride = numsort_min(2 * sc->stride, sc->stride_max);
            if (skipped >= rest) break;
            if (skipped >= sc->stride_max) {
                *sorted = false;
                return skipped;
            }
        }
        if (sc->count == 0) {
            *sorted = false;
            return rest;
        }
    }
    *sorted = sc->queue[sc->head].sorted;
    return sc->queue[sc->head++].len;
}

/* floor(sqrt(n)) by Newton's method from a power of two above it. */
static inline size_t
numsort_isqrt(size_t n)
{
    size_t x, y;

    if (n < 2) return n;
    x = (size_t)1 << (bit_length(n) + 1) / 2;
    while ((y = (x + n / x) / 2) < x) x = y;
    return x;
}

/* floor(cbrt(n)) likewise. */
static inline size_t
numsort_icbrt(size_t n)
{
    size_t x, y;

    if (n < 8) return n != 0;
    x = (size_t)1 << (bit_length(n) + 2) / 3;
    while ((y = (2 * x + n / (x * x)) / 3) < x) x = y;
    return x;
}

/*
 * The shortest run worth merging: about 2 sqrt(n), where a merge by
 * chains pays off, within 32 and 256, or sqrt(n)/4 if that is longer.
 * Without scratch space allow 16 runs at most, so that merging in place
 * moves O(n log n) records.
 */
static inline size_t
numsort_min_run(size_t n, bool no_heap)
{
    const size_t s = numsort_isqrt(n);
    size_t len = no_heap ? n / 16 : numsort_min(2 * s, 256);

    if (!no_heap && len < s / 4) len = s / 4;
    return len < 32 ? 32 : len;
}

/* Probes are at most floor(cbrt(n))^2 apart. */
static inline size_t
numsort_stride_max(size_t n)
{
    const size_t c = numsort_icbrt(n);
    return c * c < 32 ? 32 : c * c;
}

/* Powersort boundary power is the first differing bit of the fractional
 * midpoints x/(2n) and y/(2n), where x < y < 2n and n < 2^62. */
static inline int
numsort_power(uint64_t n, uint64_t x, uint64_t y)
{
    int power = 1;

    if (n < (uint64_t)1 << 31) {
        /* The first 32 bits differ already, as y - x > n/2^31. */
        return (int)nlz_int64(((x << 31) / n) ^ ((y << 31) / n)) - 31;
    }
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
numsort_small_run(VALUE *p, size_t n, const int w)
{
    VALUE *const end = p + n * w, *q;
    int up = 0, down = 0;

    for (q = p + w; q < end; q += w) {
        up |= numsort_lt((q - w)[0], q[0]);
        down |= numsort_lt(q[0], (q - w)[0]);
    }
    if (!down) return true;
    if (up) return false;
    numsort_reverse(p, end, w);
    return true;
}

struct numsort_run {
    size_t start, len;
    int power; /* boundary with the next run */
    bool sorted;
    bool pristine; /* a natural run, never merged */
};

/*
 * Sort more than NUMSORT_SMALL_MAX records. Returns false, leaving them
 * in any order, if the scratch space cannot be allocated. With no_heap,
 * always succeed with the buffer on the stack alone.
 */
ALWAYS_INLINE(static bool)
numsort_runs(VALUE *const base, const size_t len, const bool no_heap,
             const int w)
{
    VALUE fixed[NUMSORT_STACK_VALUES];
    struct numsort_run stack[NUMSORT_RUN_STACK_MAX];
    struct numsort_run prev = {0}, next = {0};
    struct numsort_scanner scanner = {0};
    struct numsort_scratch scratch = {0};
    int sp = 0;

    scratch.buf = scratch.fixed = fixed;
    scratch.capa = scratch.fixed_capa = NUMSORT_STACK_VALUES / w;
    scratch.limit = no_heap ? 0 : len / 2;
    scanner.min_run = numsort_min_run(len, no_heap);
    scanner.stride_max = numsort_stride_max(len);
    scanner.stride = NUMSORT_STRIDE_MIN;

    /* Keep the rightmost run in prev, with earlier runs on the stack
     * in strictly increasing order of boundary power. */
    for (;;) {
        const size_t start = prev.start + prev.len;
        int power = 0; /* flush the stack at the end */

        if (start < len) {
            next.start = start;
            next.power = 0;
            next.len = numsort_scan(&scanner, base, len, start, &next.sorted, w);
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
                               base + start * w, &scratch, no_heap, w)) {
                /* Scratch was freed before the failed allocation. */
                return false;
            }
            prev.sorted = true;
        }
        if (start >= len) break;

        prev.power = power;
        stack[sp++] = prev;
        prev = next;
    }

    if (!prev.sorted) numsort_quick(base, len, w);
    free(scratch.heap);
    return true;
}

/* The input fits in a Ruby array (len * w <= RB_LEN_MAX / sizeof(VALUE)).
 * This also bounds doubled indices and the scratch allocation. */
ALWAYS_INLINE(static void)
rb_numsort(VALUE *const base, const rb_len_t len, const int w)
{
    const size_t n = len < 2 ? 0 : (size_t)len;
    bool no_heap = false;

    if (n < 2) return;
    if (w == 2 && n <= NUMSORT_NET_MAX) {
        /* Small sort_by inputs keep ties in input order, as before. */
        size_t i, j;
        for (i = 1; i < n; i++) {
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
    if (n <= NUMSORT_SMALL_MAX) {
        /* For a single network the prescan costs as much as sorting. */
        if (n <= NUMSORT_NET_MAX || !numsort_small_run(base, n, w)) {
            numsort_quick(base, n, w);
        }
        return;
    }
    /* Without scratch space, sort again with the buffer on the stack.
     * A single call site, as the merges are large. */
    while (!numsort_runs(base, n, no_heap, w)) no_heap = true;
}

#endif /* INTERNAL_SORT_H */
