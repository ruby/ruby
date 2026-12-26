#ifndef INTERNAL_MEMSEARCH_H                             /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_MEMSEARCH_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      IA-TW, the byte-wise substring search behind rb_memsearch().
 * @see        M. Crochemore and D. Perrin, "Two-Way String-Matching",
 *             Journal of the ACM 38(3), 1991.
 *
 * rb_memsearch_iatw(x, m, y, n) returns the least s with y[s, s+m) == x[0, m),
 * or IATW_NPOS.  After memchr() has found the first byte, a search has three
 * layers:
 *
 *   1. Filter.  Two (sometimes three) "anchor" bytes of the pattern are tested
 *      at 16 alignments per vector compare.  Only the alignments where every
 *      anchor matches are verified.  The first 256 alignments are filtered by
 *      the first and last bytes (penultimate on some ties). Most searches end
 *      there.  Then anchors are selected, and tested 64 alignments at a time.
 *   2. Adapt.  Every failed verification is charged to a budget.  When they
 *      come too often, the anchors are selected again from the last 64 bytes
 *      of the haystack.
 *   3. Fall back.  When the budget is spent, the rest of the haystack goes to
 *      Crochemore-Perrin Two-Way, which is linear on every input.
 *
 * Counting logical byte lanes (one three-way test per suffix step and
 * memchr through its first hit), a search does at most 4n + 23m comparisons,
 * at most 2n + 17m of them outside the filter.  Full pattern scans during
 * re-selection also amortize to O(n + m): rate-triggered updates are spaced
 * at least 8m alignments apart, and pressure rescues consume at least 2m + 65
 * verification lanes since the previous rescue.  It needs O(1) extra space
 * (fixed tables and stack) and never reads outside x[0, m) or y[0, n).
 *
 * This header only depends on the C99 library, so that it can be tested on
 * its own: IATW_FORCE_SCALAR selects the portable backend, IATW_FORCE_BYTEWISE
 * its endian-neutral loads, and IATW_COUNT(phase, kind, k) tallies comparisons.
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define IATW_NPOS ((size_t)-1)
#define IATW_MORE (IATW_NPOS - 1)         /* iatw_lean(): not found yet */

#ifndef IATW_COUNT
# define IATW_COUNT(phase, kind, k) ((void)0)
#endif

#if defined(__GNUC__) || defined(__clang__)
# define IATW_INLINE static inline __attribute__((always_inline))
# define IATW_NOINLINE static __attribute__((noinline))
# define IATW_UNLIKELY(x) __builtin_expect(!!(x), 0)
#elif defined(_MSC_VER)
# define IATW_INLINE static __forceinline
# define IATW_NOINLINE static __declspec(noinline)
# define IATW_UNLIKELY(x) (x)
#else
# define IATW_INLINE static inline
# define IATW_NOINLINE static
# define IATW_UNLIKELY(x) (x)
#endif

enum {
    IATW_S_WIN = 64,            /* haystack bytes sampled by a re-anchor */
    IATW_REANCHOR_MAX = 4 * (IATW_S_WIN + 1) + 32, /* most lanes one can cost */
    IATW_D_MIN_K2 = 192,        /* least distance between re-anchors, k = 2 */
    IATW_D_MIN_K3 = 512,        /* same while three anchors are in use */
    IATW_F_MIN = 8,             /* false positives before the rate is judged */
    IATW_R_INV = 32,            /* re-anchor above 1 false positive / 32 bytes */
    IATW_F_LOW = 32,            /* false positives for the slow trigger */
    IATW_R_LOW_MAX = 256,       /* slow trigger: above 1 / 256 at first */
    IATW_EPOCH_WIN = 1024,      /* a quiet epoch may restart after this */
    IATW_SOFT_GRACE = 64,       /* soft budget: bytes / 2 + 2m + this */
    IATW_PRESSURE_COOL = 128,   /* a rescue that lasts less than this failed */
    IATW_PRESSURE_FORGET = 4096, /* rescues older than this are forgotten */
    IATW_PRESSURE_MAX = 2,      /* rescues allowed within PRESSURE_FORGET */
    IATW_LEAN = 256,            /* alignments filtered before any setup */
    IATW_SELECT_RATIO = 512,    /* haystack bytes per anchor candidate */
    IATW_TW_RUN = 16            /* Two-Way: byte matches before vectors */
};

/* Prior surprisal of each byte value (higher is rarer; 32 units per bit). */
static const unsigned char iatw_rank[256] = {
      7, 169, 169, 169, 169, 169, 169, 169, 169, 107,  66, 169, 169, 139, 169, 169,
    230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230,
      0, 176,  97, 168, 230, 230, 168, 129, 126, 126, 168, 168,  94, 126, 101, 114,
    134, 143, 154, 162, 165, 165, 168, 168, 168, 168, 114, 126, 114, 114, 114, 230,
    230, 168, 195, 175, 189, 175, 195, 195, 184, 168, 219, 209, 189, 184, 184, 184,
    184, 223, 184, 168, 161, 202, 209, 195, 223, 209, 225, 143, 168, 143, 230, 126,
    230,  52, 135,  92,  79,  35, 118, 123,  75,  58, 202, 161,  81, 114,  59,  57,
    107, 209,  67,  62,  49, 108, 151, 116, 202, 123, 213, 126, 176, 126, 230, 230,
    193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193,
    193, 193, 193, 193, 193, 193, 193, 193, 166, 166, 166, 166, 166, 166, 166, 109,
    193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193,
    193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193,
    230, 230, 132, 132, 159, 159, 159, 159, 159, 159, 159, 159, 159, 159, 132, 132,
    132, 132, 159, 159, 159, 159, 159, 159, 132, 132, 159, 159, 159, 159, 159, 159,
    148, 148, 148, 137, 137, 137, 137, 137, 137, 137, 137, 137, 137, 137, 148, 148,
    113, 148, 148, 148, 148, 230, 230, 230, 230, 230, 230, 230, 230, 230, 230,  57
};

/* ---- bits and loads ------------------------------------------------------ */

#if !defined(IATW_FORCE_SCALAR) && (defined(__GNUC__) || defined(__clang__))
# define iatw_popcount64(x) ((unsigned)__builtin_popcountll(x))
# define iatw_ctz64(x) ((unsigned)__builtin_ctzll(x))
#else
IATW_INLINE unsigned
iatw_popcount64(uint64_t x)
{
    x -= (x >> 1) & UINT64_C(0x5555555555555555);
    x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
    x = (x + (x >> 4)) & UINT64_C(0x0F0F0F0F0F0F0F0F);
    return (unsigned)((x * UINT64_C(0x0101010101010101)) >> 56);
}
# if !defined(IATW_FORCE_SCALAR) && defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
#  include <intrin.h>
IATW_INLINE unsigned
iatw_ctz64(uint64_t x)
{
    unsigned long i;
    _BitScanForward64(&i, x);
    return (unsigned)i;
}
# else
#  define iatw_ctz64(x) iatw_popcount64(~(uint64_t)(x) & ((uint64_t)(x) - 1))
# endif
#endif

/* Unaligned loads.  Only compared for equality, so byte order is irrelevant. */
IATW_INLINE uint32_t
iatw_load32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

IATW_INLINE uint64_t
iatw_load64(const unsigned char *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* ---- 16-byte vectors ------------------------------------------------------
 * iatw_eq() compares lane-wise; iatw_any() tells if any lane of its result is
 * set; iatw_mask() turns it into an integer with exactly one bit per set lane,
 * at bit (lane << IATW_LANE_SHIFT), lane 0 being the lowest address.
 */
#if !defined(IATW_FORCE_SCALAR) && \
    ((defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)) || \
     (defined(_M_ARM64) && !defined(__clang__)))
# if defined(_MSC_VER) && !defined(__clang__)
#  include <arm64_neon.h>
# else
#  include <arm_neon.h>
# endif
# define IATW_LANE_SHIFT 2
# define IATW_ALL_LANES UINT64_C(0x1111111111111111)
typedef uint8x16_t iatw_vec;
# define iatw_load(p) vld1q_u8(p)
# define iatw_splat(b) vdupq_n_u8(b)
# define iatw_eq(a, b) vceqq_u8(a, b)
# define iatw_and(a, b) vandq_u8(a, b)
# define iatw_or(a, b) vorrq_u8(a, b)
# define iatw_any(v) (vmaxvq_u32(vreinterpretq_u32_u8(v)) != 0)
/* SHRN #4 packs byte i (0x00 or 0xFF) into nibble i */
# define iatw_mask(v) \
    (vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(v), 4)), 0) & IATW_ALL_LANES)

#elif !defined(IATW_FORCE_SCALAR) && !defined(_M_ARM64EC) && \
    (defined(__SSE2__) || \
     (!defined(__clang__) && \
      (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))))
# include <emmintrin.h>
# define IATW_LANE_SHIFT 0
# define IATW_ALL_LANES UINT64_C(0xFFFF)
typedef __m128i iatw_vec;
IATW_INLINE iatw_vec
iatw_load(const unsigned char *p)
{
    iatw_vec v;
    memcpy(&v, p, sizeof(v));
    return v;
}
# define iatw_splat(b) _mm_set1_epi8((char)(b))
# define iatw_eq(a, b) _mm_cmpeq_epi8(a, b)
# define iatw_and(a, b) _mm_and_si128(a, b)
# define iatw_or(a, b) _mm_or_si128(a, b)
# define iatw_any(v) (_mm_movemask_epi8(v) != 0)
# define iatw_mask(v) ((uint64_t)(unsigned)_mm_movemask_epi8(v))

#else /* portable: two 64-bit words, flag = top bit of each byte */
# define IATW_LANE_SHIFT 0
# define IATW_ALL_LANES UINT64_C(0xFFFF)
typedef struct { uint64_t lo, hi; } iatw_vec;

/* Byte i of the word is p[i] on every host, to make lane 0 the lowest address. */
IATW_INLINE uint64_t
iatw_load64le(const unsigned char *p)
{
# if !defined(IATW_FORCE_BYTEWISE) && !defined(WORDS_BIGENDIAN) && \
    ((defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_WIN32))
    return iatw_load64(p);
# else
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
# endif
}

IATW_INLINE iatw_vec
iatw_load(const unsigned char *p)
{
    iatw_vec v;
    v.lo = iatw_load64le(p);
    v.hi = iatw_load64le(p + 8);
    return v;
}

IATW_INLINE iatw_vec
iatw_splat(unsigned char b)
{
    iatw_vec v;
    v.lo = v.hi = b * UINT64_C(0x0101010101010101);
    return v;
}

/* Exact: (x & 0x7f) + 0x7f never carries from one byte into the next. */
IATW_INLINE uint64_t
iatw_eq64(uint64_t a, uint64_t b)
{
    const uint64_t x = a ^ b, low7 = UINT64_C(0x7F7F7F7F7F7F7F7F);
    return ~(((x & low7) + low7) | x) & ~low7;
}

IATW_INLINE iatw_vec
iatw_eq(iatw_vec a, iatw_vec b)
{
    iatw_vec v;
    v.lo = iatw_eq64(a.lo, b.lo);
    v.hi = iatw_eq64(a.hi, b.hi);
    return v;
}

IATW_INLINE iatw_vec
iatw_and(iatw_vec a, iatw_vec b)
{
    a.lo &= b.lo;
    a.hi &= b.hi;
    return a;
}

IATW_INLINE iatw_vec
iatw_or(iatw_vec a, iatw_vec b)
{
    a.lo |= b.lo;
    a.hi |= b.hi;
    return a;
}

IATW_INLINE int
iatw_any(iatw_vec v)
{
    return (v.lo | v.hi) != 0;
}

/* gather the eight flags of a word into its top byte, lane 0 lowest */
# define iatw_pack(w) ((((w) >> 7) * UINT64_C(0x0102040810204080)) >> 56)
IATW_INLINE uint64_t
iatw_mask(iatw_vec v)
{
    return iatw_pack(v.lo) | (iatw_pack(v.hi) << 8);
}
#endif

#define iatw_lane(bits) (iatw_ctz64(bits) >> IATW_LANE_SHIFT) /* bits != 0 */
#define iatw_mismatch(p, q) (iatw_mask(iatw_eq(iatw_load(p), iatw_load(q))) ^ IATW_ALL_LANES)

/*
 * First index where a[0, len) and b[0, len) differ, or len.  Requires
 * len >= 16.  Compares 16-byte chunks, the last one overlapping its
 * predecessor, and sets *lanes to the number of byte lanes compared.
 */
IATW_NOINLINE size_t
iatw_diff_wide(const unsigned char *a, const unsigned char *b, size_t len, size_t *lanes)
{
    size_t i, t;
    uint64_t d;

    for (i = 0, *lanes = 0; i < len; i += 16) {
        t = (len - i >= 16) ? i : len - 16;
        *lanes += 16;
        if ((d = iatw_mismatch(a + t, b + t)) != 0) return t + iatw_lane(d);
    }
    return len;
}

/* ---- Two-Way ------------------------------------------------------------- */

/* Start and period of the maximal suffix of P for the byte order or its reverse. */
static void
iatw_maximal_suffix(const unsigned char *P, size_t m, int reverse, size_t *start, size_t *period)
{
    size_t ms = IATW_NPOS; /* "-1": the unsigned wrap-around below is intended */
    size_t j = 0, k = 1, p = 1;

    while (j + k < m) {
        const unsigned char a = P[j + k], b = P[ms + k];
        IATW_COUNT(factorize, scalar, 1);
        if (reverse ? (a > b) : (a < b)) {
            j += k;
            k = 1;
            p = j - ms;
        }
        else if (a != b) {
            ms = j++;
            k = p = 1;
        }
        else if (k != p) {
            k++;
        }
        else {
            j += p;
            k = 1;
        }
    }
    *start = ms + 1;
    *period = p;
}

/* First i' >= i with h[i'] != p[i'], or m: 16-byte chunks, then single bytes. */
IATW_NOINLINE size_t
iatw_match_wide(const unsigned char *h, const unsigned char *p, size_t i, size_t m)
{
    uint64_t d;

    for (; m - i >= 16; i += 16) {
        IATW_COUNT(two_way, simd, 16);
        if ((d = iatw_mismatch(h + i, p + i)) != 0) return i + iatw_lane(d);
    }
    for (; i < m; i++) {
        IATW_COUNT(two_way, scalar, 1);
        if (p[i] != h[i]) break;
    }
    return i;
}

/*
 * The leftmost occurrence at or after `start`, given that none begins before
 * it.  P = u v is cut at a critical position ell = |u|; v is matched forwards
 * and then u backwards.  A mismatch in v at i allows a shift of i - ell + 1; a
 * mismatch in u allows a shift of the period p (keeping m - p matched bytes in
 * `mem`) if P has period p, and of max(ell, m - ell) + 1 otherwise.
 */
IATW_INLINE size_t
iatw_two_way_scan(const unsigned char *H, size_t limit, const unsigned char *P, size_t m,
                  size_t s, size_t ell, size_t shift, size_t retain, const int wide)
{
    size_t mem = 0, i, j;

    while (s <= limit) {
        const size_t from = (wide && mem > ell) ? mem : ell;
        const size_t stop = (wide && m - from > IATW_TW_RUN) ? from + IATW_TW_RUN : m;

        for (i = from; i < stop; i++) {
            IATW_COUNT(two_way, scalar, 1);
            if (P[i] != H[s + i]) break;
        }
        if (wide && IATW_UNLIKELY(i == stop && stop != m)) i = iatw_match_wide(H + s, P, i, m);
        if (i < m) {
            s += i - ell + 1;
            mem = 0;
            continue;
        }
        for (j = ell; j > mem; j--) {
            IATW_COUNT(two_way, scalar, 1);
            if (P[j - 1] != H[s + j - 1]) break;
        }
        if (j <= mem) return s;
        s += shift;
        mem = wide ? retain : 0;
    }
    return IATW_NPOS;
}

IATW_NOINLINE size_t
iatw_two_way(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t start)
{
    size_t l1, p1, l2, p2, ell, p, limit, shift;
    int periodic = 0;

    if (start > n || n - start < m) return IATW_NPOS;
    limit = n - m;
    iatw_maximal_suffix(P, m, 0, &l1, &p1);
    iatw_maximal_suffix(P, m, 1, &l2, &p2);
    ell = (l1 >= l2) ? l1 : l2;
    p = (l1 >= l2) ? p1 : p2;
    if (ell < m - ell) {
        IATW_COUNT(factorize, scalar, ell);
        periodic = memcmp(P, P + p, ell) == 0;
    }
    shift = periodic ? p : ((ell >= m - ell) ? ell : m - ell) + 1;

    if (periodic || (m - ell >= 32 && p <= (m - ell) / 2)) {
        /* v can match for long: after IATW_TW_RUN bytes continue by vectors */
        return iatw_two_way_scan(H, limit, P, m, start, ell, shift, periodic ? m - p : 0, 1);
    }
    return iatw_two_way_scan(H, limit, P, m, start, ell, shift, 0, 0);
}

/* ---- adaptive-anchor filter ---------------------------------------------- */

typedef struct {
    const unsigned char *H, *P;
    size_t m;
    unsigned k;                 /* anchors in use: 2 or 3 */
    size_t a[3];                /* their offsets in P */
    iatw_vec va[3];             /* their bytes, splatted */
    /*
     * Hard budget.  With F the filter lanes spent on alignments below pos,
     *   F + verification lanes + re-anchor lanes <= 4 pos + 2m
     * is kept as  debt <= (4 - k) pos + 2m.  It is never reset; exceeding it
     * hands the search off to Two-Way.
     */
    ptrdiff_t debt;
    /* Soft budget: verification lanes since soft_pos, allowed 1/2 per byte. */
    size_t soft_work, soft_pos, last_pressure;
    unsigned pressure_n;
    /* False positive rate since epoch_start. */
    size_t fp_epoch, epoch_start, r_low, last_reanchor;
    size_t wit;                 /* first mismatch of the last verification, m > 16 */
    size_t result;
    int changed;                /* the anchors changed in this group */
} iatw_ctx;

enum { IATW_CONTINUE, IATW_FOUND, IATW_HANDOFF };

IATW_INLINE void
iatw_set_anchor(iatw_ctx *c, unsigned r, size_t off)
{
    c->a[r] = off;
    c->va[r] = iatw_splat(c->P[off]);
}

/* Would `extra` more lanes at alignment `pos` exceed the hard budget? */
IATW_INLINE int
iatw_over(const iatw_ctx *c, size_t pos, size_t extra)
{
    return c->debt + (ptrdiff_t)extra > (ptrdiff_t)((4 - c->k) * pos + 2 * c->m);
}

/* What a re-anchor may cost, including the old lanes left after a demotion. */
#define iatw_reserve(c) ((size_t)IATW_REANCHOR_MAX + ((c)->k == 3 ? 64 : 0))

/*
 * Complete test of h[0, m) == P[0, m), independent of the anchors: a 4-byte
 * probe, then the rest in as few overlapping words or vectors as possible.
 * *charge is the number of byte lanes compared (not set when m == 2).
 */
IATW_INLINE int
iatw_verify(const unsigned char *P, size_t m, const unsigned char *h, size_t *charge, size_t *wit)
{
    if (m < 4) {
        if (m == 2) return 1;   /* the anchors are the whole pattern */
        IATW_COUNT(verify, scalar, 3);
        *charge = 3;
        return ((h[0] ^ P[0]) | (h[1] ^ P[1]) | (h[2] ^ P[2])) == 0;
    }
    IATW_COUNT(verify, scalar, 4);
    *charge = 4;
    if (iatw_load32(h) != iatw_load32(P)) return 0;
    if (m <= 8) {
        if (m == 4) return 1;
        IATW_COUNT(verify, scalar, 4);
        *charge = 8;
        return iatw_load32(h + m - 4) == iatw_load32(P + m - 4);
    }
    if (m <= 16) {
        IATW_COUNT(verify, scalar, 16);
        *charge = 20;
        return ((iatw_load64(h) ^ iatw_load64(P)) | (iatw_load64(h + m - 8) ^ iatw_load64(P + m - 8))) == 0;
    }
    *wit = iatw_diff_wide(h, P, m, charge);     /* kept for iatw_reanchor() */
    IATW_COUNT(verify, simd, *charge);
    *charge += 4;
    return *wit == m;
}

/* Alignments (of 64) at which all of the given anchor candidates match. */
IATW_INLINE int
iatw_joint(const uint64_t *x, const uint64_t *y, const uint64_t *z)
{
    return (int)(iatw_popcount64(x[0] & y[0] & z[0]) + iatw_popcount64(x[1] & y[1] & z[1]) +
                 iatw_popcount64(x[2] & y[2] & z[2]) + iatw_popcount64(x[3] & y[3] & z[3]));
}

/*
 * Select the anchors again after alignment `pos` failed verification.
 * Requires 64 <= pos <= n - m and that iatw_reserve() is within the budget.
 * (iatw_adaptive() starts at IATW_LEAN, so its positions are never below 64.)
 *
 * The candidates are the (up to three) pattern bytes rarest in the last 64
 * bytes of the haystack plus the offset of the mismatch just found.  Chosen
 * is the pair that matches at the fewest of the alignments pos-64 .. pos, all
 * of which are known not to be occurrences; or a triple, if the best pair
 * still matches often and the triple at most half as often.  No load goes
 * beyond H[pos + m - 1].
 */
IATW_NOINLINE void
iatw_reanchor(iatw_ctx *c, size_t pos)
{
    const unsigned char *const P = c->P, *const win = c->H + pos - IATW_S_WIN;
    const size_t m = c->m;
    const unsigned k_old = c->k;
    unsigned char cnt[256];
    uint64_t hit[4][4];
    size_t pool[4], pair[2] = {0, 1}, triple[3] = {0, 1, 2}, j, wit = 0, lanes = 0;
    unsigned here = 0, key, best_key;
    int np = 0, r, s, t, q, h, best2 = IATW_S_WIN + 2, best3 = IATW_S_WIN + 2;

    /* where pos failed: remembered by a wide verification, else found again */
    if (m > 16 && iatw_load32(win + IATW_S_WIN) == iatw_load32(P)) {
        wit = c->wit;
        lanes = 4;
    }
    else {
        while (win[IATW_S_WIN + wit] == P[wit]) wit++;
        lanes = wit + 1 + (m > 16 ? 4 : 0);
    }
    IATW_COUNT(reanchor, scalar, lanes);
    memset(cnt, 0, sizeof(cnt));
    for (j = 0; j < IATW_S_WIN; j++) cnt[win[j]]++;
    /* rarest first, ties by rank; a count of 0xFF marks a value as taken */
    for (r = 0; r < 3; r++) {
        size_t best_j = IATW_NPOS;
        for (j = 0, best_key = UINT_MAX; j < m; j++) {
            if (cnt[P[j]] == 0xFF) continue;
            key = ((unsigned)cnt[P[j]] << 8) | (255u - iatw_rank[P[j]]);
            if (key < best_key) {
                best_key = key;
                best_j = j;
            }
        }
        if (best_j == IATW_NPOS) break;
        pool[np++] = best_j;
        cnt[P[best_j]] = 0xFF;
    }
    for (r = 0; r < np && pool[r] != wit; r++) ;
    if (r == np) pool[np++] = wit;
    if (np < 2) pool[np++] = (pool[0] == 0) ? m - 1 : 0;

    for (r = 0; r < np; r++) {
        const iatw_vec vp = iatw_splat(P[pool[r]]);
        for (q = 0; q < 4; q++) {
            hit[r][q] = iatw_mask(iatw_eq(iatw_load(win + pool[r] + 16 * q), vp));
        }
        here |= (unsigned)(P[pool[r]] == c->H[pos + pool[r]]) << r;
    }
    IATW_COUNT(reanchor, simd, (size_t)np * IATW_S_WIN);
    IATW_COUNT(reanchor, scalar, (size_t)np);
    lanes += (size_t)np * (IATW_S_WIN + 1);

    for (r = 0; r < np; r++) {
        for (s = r + 1; s < np; s++) {
            h = iatw_joint(hit[r], hit[s], hit[s]) + (int)((here >> r) & (here >> s) & 1);
            if (h < best2) {
                best2 = h;
                pair[0] = pool[r];
                pair[1] = pool[s];
            }
            for (t = s + 1; t < np; t++) {
                h = iatw_joint(hit[r], hit[s], hit[t]) + (int)((here >> r) & (here >> s) & (here >> t) & 1);
                if (h < best3) {
                    best3 = h;
                    triple[0] = pool[r];
                    triple[1] = pool[s];
                    triple[2] = pool[t];
                }
            }
        }
    }
    /* hysteresis: three anchors are kept unless the pair is almost silent */
    if (np >= 3 && best2 >= (k_old == 3 ? 2 : 3) && best3 * 2 <= best2) {
        c->k = 3;
        for (r = 0; r < 3; r++) iatw_set_anchor(c, (unsigned)r, triple[r]);
        IATW_COUNT(escalations, events, 1);
    }
    else {
        c->k = 2;
        for (r = 0; r < 2; r++) iatw_set_anchor(c, (unsigned)r, pair[r]);
    }

    /*
     * The masks of the current group stay in use up to its end: a promotion
     * is charged the larger k at once, a demotion prepays the old lanes.
     */
    c->debt += (ptrdiff_t)lanes;
    if (c->k > k_old) c->debt -= (ptrdiff_t)pos;
    if (c->k < k_old) c->debt += (ptrdiff_t)pos + 64;
    c->last_reanchor = c->epoch_start = pos;
    c->fp_epoch = 0;
    c->changed = 1;
    IATW_COUNT(reanchors, events, 1);
}

/* A budget is exhausted at the false positive `pos`: rescue or hand off. */
IATW_NOINLINE int
iatw_pressure(iatw_ctx *c, size_t pos)
{
    if (iatw_over(c, pos, 0)) goto handoff;
    /* Only the soft budget: these anchors verify over 1/2 lane per byte. */
    if (pos - c->last_pressure >= IATW_PRESSURE_FORGET) c->pressure_n = 0;
    /* last_reanchor != 0 once there was one: here pos >= IATW_LEAN */
    if ((c->last_reanchor != 0 && pos - c->last_reanchor < IATW_PRESSURE_COOL) ||
        c->pressure_n >= IATW_PRESSURE_MAX) {
        goto handoff;
    }
    if (!iatw_over(c, pos, iatw_reserve(c))) {
        iatw_reanchor(c, pos);
        c->soft_work = 0;
        c->soft_pos = c->last_pressure = pos;
        c->pressure_n++;
        return IATW_CONTINUE;
    }
    /* Wait for hard credit unless verification already costs over 1 lane/byte. */
    if (c->soft_work <= (pos - c->soft_pos) + 2 * c->m + IATW_SOFT_GRACE) return IATW_CONTINUE;

  handoff:
    IATW_COUNT(handoffs, events, 1);
    c->result = pos + 1;
    return IATW_HANDOFF;
}

/* The epoch has IATW_F_MIN or more false positives: is their rate too high? */
static void
iatw_judge_rate(iatw_ctx *c, size_t pos)
{
    const size_t dist = pos - c->epoch_start;
    const int hot = c->fp_epoch * IATW_R_INV > dist;

    if (hot || (c->fp_epoch >= IATW_F_LOW && c->fp_epoch * c->r_low > dist)) {
        const size_t d_min = (c->k == 2) ? IATW_D_MIN_K2 : IATW_D_MIN_K3;
        const size_t cool = (d_min > 8 * c->m) ? d_min : 8 * c->m;

        if (pos - c->last_reanchor >= cool && !iatw_over(c, pos, iatw_reserve(c))) {
            iatw_reanchor(c, pos);
            /* each slow trigger makes the next one harder to fire */
            if (!hot) c->r_low = (c->r_low / 4 > IATW_R_INV) ? c->r_low / 4 : IATW_R_INV;
        }
    }
    else if (dist >= IATW_EPOCH_WIN && c->fp_epoch * c->r_low <= dist) {
        if (c->fp_epoch * IATW_R_LOW_MAX <= dist) c->r_low = IATW_R_LOW_MAX;
        c->epoch_start = pos;
        c->fp_epoch = 0;
    }
}

/*
 * Verify the candidates of one 16-lane mask in ascending order.  All of the
 * bookkeeping lives here, that is, strictly on the hit path.
 */
IATW_NOINLINE int
iatw_process(iatw_ctx *c, size_t block, uint64_t bits)
{
    do {
        const size_t pos = block + iatw_lane(bits);
        size_t charge = 0;

        bits &= bits - 1;
        if (iatw_verify(c->P, c->m, c->H + pos, &charge, &c->wit)) {
            c->result = pos;
            return IATW_FOUND;
        }
        IATW_COUNT(false_positives, events, 1);
        c->debt += (ptrdiff_t)charge;
        c->soft_work += charge;
        if (IATW_UNLIKELY(c->soft_work > ((pos - c->soft_pos) >> 1) + 2 * c->m + IATW_SOFT_GRACE ||
                          iatw_over(c, pos, 0))) {
            if (iatw_pressure(c, pos) == IATW_HANDOFF) return IATW_HANDOFF;
        }
        else if (++c->fp_epoch >= IATW_F_MIN) {
            iatw_judge_rate(c, pos);
        }
    } while (bits != 0);
    return IATW_CONTINUE;
}

/* Alignments p .. p+15 at which all anchors match (reads the live anchors). */
IATW_INLINE iatw_vec
iatw_filter16(const iatw_ctx *c, const unsigned char *p)
{
    iatw_vec r = iatw_and(iatw_eq(iatw_load(p + c->a[0]), c->va[0]),
                          iatw_eq(iatw_load(p + c->a[1]), c->va[1]));
    if (c->k == 3) r = iatw_and(r, iatw_eq(iatw_load(p + c->a[2]), c->va[2]));
    return r;
}

/*
 * The main loop: 64 alignments per iteration, with nothing but the compares
 * on the path without hits.  Returns when fewer than 64 alignments are left,
 * the search is decided, or the anchors changed (the masks already computed
 * remain valid filters, so the current group is always finished first).
 * `three` must be a constant, to get one specialized copy for each k.
 */
IATW_INLINE int
iatw_filter64(iatw_ctx *c, size_t *start, size_t limit, const int three)
{
    const unsigned char *const h0 = c->H + c->a[0], *const h1 = c->H + c->a[1];
    const unsigned char *const h2 = c->H + c->a[three ? 2 : 0];
    const iatw_vec v0 = c->va[0], v1 = c->va[1], v2 = c->va[three ? 2 : 0];
    size_t s = *start;
    int r = IATW_CONTINUE, q;

    for (; s + 63 <= limit; s += 64) {
        iatw_vec g[4];

        for (q = 0; q < 4; q++) {
            const size_t t = s + 16 * (size_t)q;
            g[q] = iatw_and(iatw_eq(iatw_load(h0 + t), v0), iatw_eq(iatw_load(h1 + t), v1));
            if (three) g[q] = iatw_and(g[q], iatw_eq(iatw_load(h2 + t), v2));
        }
        IATW_COUNT(filter, simd, three ? 192 : 128);
        if (IATW_UNLIKELY(iatw_any(iatw_or(iatw_or(g[0], g[1]), iatw_or(g[2], g[3]))))) {
            for (q = 0; q < 4 && r == IATW_CONTINUE; q++) {
                const uint64_t bits = iatw_mask(g[q]);
                if (bits != 0) r = iatw_process(c, s + 16 * (size_t)q, bits);
            }
            if (r != IATW_CONTINUE || c->changed) {
                s += 64;
                break;
            }
        }
    }
    *start = s;
    return r;
}

/*
 * The search from alignment IATW_LEAN on, given that no occurrence begins
 * before it and that the failed verifications so far cost `work` lanes.
 * Requires m >= 2, n - m >= IATW_LEAN and distinct anchor offsets a0, a1 < m.
 */
static size_t
iatw_adaptive(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t a0, size_t a1, size_t work)
{
    /* No load passes H[n-1]: a block starts at s with s + 15 <= limit. */
    const size_t limit = n - m;
    size_t s = IATW_LEAN;
    uint64_t bits;
    int r;
    iatw_ctx c;

    memset(&c, 0, sizeof(c));
    c.H = H;
    c.P = P;
    c.m = m;
    c.k = 2;
    c.r_low = IATW_R_LOW_MAX;
    c.debt = (ptrdiff_t)work;
    c.soft_work = work;
    iatw_set_anchor(&c, 0, a0);
    iatw_set_anchor(&c, 1, a1);

    do {
        c.changed = 0;
        r = (c.k == 2) ? iatw_filter64(&c, &s, limit, 0) : iatw_filter64(&c, &s, limit, 1);
    } while (r == IATW_CONTINUE && c.changed);
    while (r == IATW_CONTINUE && s <= limit) {
        /* Adaptive entry guarantees limit >= IATW_LEAN >= 15; clamp final block. */
        const size_t block = (s + 15 <= limit) ? s : limit - 15;
        bits = iatw_mask(iatw_filter16(&c, H + block)) & (~(uint64_t)0 << ((s - block) << IATW_LANE_SHIFT));
        IATW_COUNT(filter, simd, 16 * c.k);
        if (bits != 0) r = iatw_process(&c, block, bits);
        s += 16;
    }
    if (r == IATW_HANDOFF) return iatw_two_way(H, n, P, m, c.result);
    return (r == IATW_FOUND) ? c.result : IATW_NPOS;
}

/*
 * n < 16.  A pattern of up to 8 bytes is compared as an integer with a window
 * of H that takes in one byte per step; a longer one has at most 7 alignments,
 * tested by the first and the last byte and then the middle.  Either way at
 * most m comparisons at each of at most 16 - m alignments: no budget is needed.
 */
IATW_INLINE size_t
iatw_tiny(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t start)
{
    const size_t limit = n - m;
    size_t s, i;

    if (m <= 8) {
        const uint64_t mask = ~(uint64_t)0 >> (64 - 8 * m);
        uint64_t x = 0, w = 0;

        for (i = 0; i < m; i++) {
            x = (x << 8) | P[i];
            w = (w << 8) | H[start + i];
        }
        for (s = start; ; s++) {
            IATW_COUNT(verify, scalar, m);
            if (((w ^ x) & mask) == 0) return s;
            if (s == limit) return IATW_NPOS;
            w = (w << 8) | H[s + m];
        }
    }
    for (s = start; s <= limit; s++) {
        IATW_COUNT(verify, scalar, 2);
        if ((H[s] ^ P[0]) | (H[s + m - 1] ^ P[m - 1])) continue;        /* one branch */
        for (i = 1; i < m - 1 && H[s + i] == P[i]; i++) ;
        IATW_COUNT(verify, scalar, i - (i == m - 1));
        if (i == m - 1) return s;
    }
    return IATW_NPOS;
}

/*
 * The alignments from `start` to `end`, the last one of the haystack or the
 * IATW_LEAN-th, whichever is less.  They are filtered by the first byte of P
 * and the last (the one before it if both are equal), which costs no setup:
 * every nanosecond shows in a search of a short string, and in the short hops
 * of split and gsub.  Failed verifications are charged to *work, allowed two
 * lanes per alignment plus 2m (the hard budget of iatw_ctx, which takes *work
 * over as its debt); beyond that Two-Way takes over.  Requires
 * m >= 2, n >= 16, start <= n - m and H[start] == P[0].  Returns the
 * occurrence, IATW_NPOS, or IATW_MORE if `end` is not the last alignment.
 */
static size_t
iatw_lean(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t start, size_t *work)
{
    const size_t limit = n - m, end = (limit - start < IATW_LEAN) ? limit : start + IATW_LEAN - 1;
    /*
     * The last block is moved back to end at `end`, and what was done is
     * dropped.  With fewer than 16 alignments in all (limit < 15) it starts
     * at H; then the load for the last byte would pass the end of H, and is
     * moved back by `back` lanes instead.
     */
    const size_t tail = (end >= 15) ? end - 15 : 0, back = (limit >= 15) ? 0 : 15 - limit;
    const size_t a1 = m - 1 - (back == 0 && m > 2 && P[0] == P[m - 1]);
    const iatw_vec v0 = iatw_splat(P[0]), v1 = iatw_splat(P[a1]);
    size_t s, lo = start, block, pos, charge = 0, wit;
    uint64_t bits;

    /* where a search succeeds, it mostly does at the first P[0] in H */
    *work = 0;
    IATW_COUNT(select, scalar, back == 0 && m > 2); /* P[0] == P[m-1] */
    IATW_COUNT(verify, scalar, 1);
    if (H[start + m - 1] == P[m - 1]) {
        if (iatw_verify(P, m, H + start, work, &wit)) return start;
        IATW_COUNT(false_positives, events, 1);
        if (start == limit) return IATW_NPOS;
        /* Even with overlap, this probe costs at most 2m + 2, within
         * the budget at the next possible candidate. */
        lo = start + 1;
    }
    /* lo: the least alignment not decided yet */
    for (s = start; s <= end; s += 16, lo = s) {
        block = (s < tail) ? s : tail;
        bits = iatw_mask(iatw_eq(iatw_load(H + block), v0)) &
               (iatw_mask(iatw_eq(iatw_load(H + block + a1 - back), v1)) >> (back << IATW_LANE_SHIFT)) &
               (~(uint64_t)0 << ((lo - block) << IATW_LANE_SHIFT));
        IATW_COUNT(filter, simd, 32);
        for (; bits != 0; bits &= bits - 1) {
            pos = block + iatw_lane(bits);
            if (iatw_verify(P, m, H + pos, &charge, &wit)) return pos;
            IATW_COUNT(false_positives, events, 1);
            *work += charge;
            if (*work > 2 * (pos - start) + 2 * m) {
                IATW_COUNT(handoffs, events, 1);
                return iatw_two_way(H, n, P, m, pos + 1);
            }
        }
    }
    return (end == limit) ? IATW_NPOS : IATW_MORE;
}

/*
 * Static anchors for m >= 3, chosen among `count` evenly spaced offsets of P
 * (3 <= count <= m): the byte with the highest prior surprisal and its best
 * partner, by rank less a penalty for an equal byte and for lags that
 * correlate the two tests (adjacent bytes) or reach into another cache line.
 * Written to compile to conditional moves: P is arbitrary data, so branches
 * on it would be mispredicted.
 */
static void
iatw_select_anchors(const unsigned char *P, size_t m, size_t count, size_t *a0, size_t *a1)
{
    const size_t step = (m - 1) / (count - 1);
    size_t t, x, lag, i = 0, j = 0;
    int score, best = -1;

    for (t = 0, x = 0; t < count; t++, x += step) {
        score = iatw_rank[P[x]];
        i = (score > best) ? x : i;
        best = (score > best) ? score : best;
    }
    for (t = 0, x = 0, best = INT_MIN; t < count; t++, x += step) {
        lag = (x > i) ? x - i : i - x;
        score = iatw_rank[P[x]] - (P[x] == P[i] ? 96 : 0);
        score -= (lag == 1) ? 48 : (lag <= 4) ? 16 : (lag > 64) ? 32 : 0;
        score = (lag == 0) ? INT_MIN : score;
        j = (score > best) ? x : j;
        best = (score > best) ? score : best;
    }
    IATW_COUNT(select, scalar, count);
    *a0 = i;
    *a1 = j;
}

/*
 * The leftmost s in [0, n - m] with memcmp(ys + s, xs, m) == 0, or IATW_NPOS.
 * Lengths fit in ptrdiff_t as in rb_memsearch. No reads for m == 0 or m > n.
 */
static inline size_t
rb_memsearch_iatw(const unsigned char *xs, size_t m, const unsigned char *ys, size_t n)
{
    const unsigned char *y;
    size_t a0 = 0, a1 = 1, skip, pos, work;

    if (m == 0) return 0;
    if (m > n) return IATW_NPOS;
    /*
     * Start where the first byte first occurs.  memchr() is the fastest
     * filter there is while that byte is absent, which is the usual way for
     * a search in a short string to fail.
     */
    y = memchr(ys, xs[0], n - m + 1);
    IATW_COUNT(filter, scalar, y ? (size_t)(y - ys) + 1 : n - m + 1);
    if (!y) return IATW_NPOS;
    skip = (size_t)(y - ys);
    if (m == 1) return skip;
    if (n < 16) return iatw_tiny(ys, n, xs, m, skip);
    /* Bound the lean verification sum as well as adaptive rate products
     * and signed debt. On ILP32 this applies above 16 MiB - 1. */
    if (IATW_UNLIKELY(n - skip > IATW_NPOS / IATW_R_LOW_MAX)) {
        return iatw_two_way(ys, n, xs, m, skip);
    }
    pos = iatw_lean(ys, n, xs, m, skip, &work);
    if (pos != IATW_MORE) return pos;

    /* IATW_LEAN alignments without an occurrence: now setup is worth its cost */
    ys += skip;
    n -= skip;
    if (m > 2) {
        /* Look at one more offset of xs for every 512 bytes to scan. */
        size_t count = (n - m) / IATW_SELECT_RATIO;
        if (count < 5) count = 5;
        iatw_select_anchors(xs, m, count < m ? count : m, &a0, &a1);
    }
    pos = iatw_adaptive(ys, n, xs, m, a0, a1, work);
    return (pos == IATW_NPOS) ? IATW_NPOS : pos + skip;
}

#endif /* INTERNAL_MEMSEARCH_H */
