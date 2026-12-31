#ifndef INTERNAL_MEMSEARCH_H                             /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_MEMSEARCH_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      SIMD two-anchor filter with Two-Way fallback behind rb_memsearch().
 * @see        M. Crochemore and D. Perrin, "Two-Way String-Matching",
 *             Journal of the ACM 38(3), 1991.
 *
 * rb_memsearch_iatw(x, m, y, n) returns the least s with y[s, s+m) == x[0, m),
 * or IATW_NPOS. After memchr() finds the first byte, a search has three layers:
 *
 *   1. Lean filter: the first 256 alignments are filtered by the first and
 *      last (or penultimate on ties) bytes of x, 16 alignments per vector.
 *   2. Adaptive two-anchor filter: for longer haystacks, two high-surprisal
 *      anchors are selected and scanned 64 alignments per loop. If failed
 *      verifications exceed the soft budget, anchors are re-selected once
 *      from the preceding 64 haystack bytes.
 *   3. Two-Way fallback: if verification work still exceeds the budget, the
 *      remainder is searched by Crochemore-Perrin Two-Way in O(n + m) time
 *      and O(1) extra space.
 */
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "internal/bits.h"
#include "internal/compilers.h"

#define IATW_NPOS ((size_t)-1)
#define IATW_MORE (IATW_NPOS - 1) /* iatw_lean(): not found yet */

enum {
    IATW_S_WIN = 64,            /* haystack bytes sampled on re-anchor */
    IATW_SOFT_GRACE = 64,       /* soft budget: pos / 2 + 2m + grace */
    IATW_LEAN = 256,            /* alignments filtered before setup */
    IATW_SELECT_RATIO = 512,    /* haystack bytes per anchor candidate */
    IATW_REANCHOR_COOL = 4096   /* minimum distance between re-anchors */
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

/* Unaligned loads. Only compared for equality, so byte order is irrelevant. */
static RBIMPL_ATTR_FORCEINLINE() uint32_t
iatw_load32(const unsigned char *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static RBIMPL_ATTR_FORCEINLINE() uint64_t
iatw_load64(const unsigned char *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

/* ---- 16-byte vectors ------------------------------------------------------
 * iatw_eq() compares lane-wise; iatw_any() tells if any lane of its result is
 * set; iatw_mask() turns it into an integer with one bit per set lane at bit
 * (lane << IATW_LANE_SHIFT), lane 0 being the lowest address.
 */
#if (defined(__aarch64__) && defined(__ARM_NEON) && !defined(__AARCH64EB__)) || \
    (defined(_M_ARM64) && !defined(__clang__))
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

#elif !defined(_M_ARM64EC) && \
    (defined(__SSE2__) || \
     (!defined(__clang__) && \
      (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))))
# include <emmintrin.h>
# define IATW_LANE_SHIFT 0
# define IATW_ALL_LANES UINT64_C(0xFFFF)
typedef __m128i iatw_vec;
# define iatw_load(p) _mm_loadu_si128((const __m128i *)(p))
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
static RBIMPL_ATTR_FORCEINLINE() uint64_t
iatw_load64le(const unsigned char *p)
{
# if !defined(WORDS_BIGENDIAN) && \
    ((defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_WIN32))
    return iatw_load64(p);
# else
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
# endif
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_load(const unsigned char *p)
{
    iatw_vec v;
    v.lo = iatw_load64le(p);
    v.hi = iatw_load64le(p + 8);
    return v;
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_splat(unsigned char b)
{
    iatw_vec v;
    v.lo = v.hi = b * UINT64_C(0x0101010101010101);
    return v;
}

/* Exact: (x & 0x7f) + 0x7f never carries from one byte into the next. */
static RBIMPL_ATTR_FORCEINLINE() uint64_t
iatw_eq64(uint64_t a, uint64_t b)
{
    const uint64_t x = a ^ b, low7 = UINT64_C(0x7F7F7F7F7F7F7F7F);
    return ~(((x & low7) + low7) | x) & ~low7;
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_eq(iatw_vec a, iatw_vec b)
{
    iatw_vec v;
    v.lo = iatw_eq64(a.lo, b.lo);
    v.hi = iatw_eq64(a.hi, b.hi);
    return v;
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_and(iatw_vec a, iatw_vec b)
{
    a.lo &= b.lo;
    a.hi &= b.hi;
    return a;
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_or(iatw_vec a, iatw_vec b)
{
    a.lo |= b.lo;
    a.hi |= b.hi;
    return a;
}

static RBIMPL_ATTR_FORCEINLINE() int
iatw_any(iatw_vec v)
{
    return (v.lo | v.hi) != 0;
}

/* Gather the eight flags of a word into its top byte, lane 0 lowest. */
# define iatw_pack(w) ((((w) >> 7) * UINT64_C(0x0102040810204080)) >> 56)
static RBIMPL_ATTR_FORCEINLINE() uint64_t
iatw_mask(iatw_vec v)
{
    return iatw_pack(v.lo) | (iatw_pack(v.hi) << 8);
}
#endif

#define iatw_lane(bits) ((unsigned)ntz_int64(bits) >> IATW_LANE_SHIFT) /* bits != 0 */
#define iatw_mismatch(p, q) (iatw_mask(iatw_eq(iatw_load(p), iatw_load(q))) ^ IATW_ALL_LANES)

/* First index where a[0, len) and b[0, len) differ, or len. Requires len >= 16. */
static RBIMPL_ATTR_NOINLINE() size_t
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

/* ---- Crochemore-Perrin Two-Way fallback ---------------------------------- */

static void
iatw_maximal_suffix(const unsigned char *P, size_t m, int reverse, size_t *start, size_t *period)
{
    size_t ms = IATW_NPOS; /* "-1": unsigned wrap-around below is intended */
    size_t j = 0, k = 1, p = 1;

    while (j + k < m) {
        const unsigned char a = P[j + k], b = P[ms + k];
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

static RBIMPL_ATTR_NOINLINE() size_t
iatw_two_way(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t start)
{
    size_t l1, p1, l2, p2, ell, p, limit, shift, retain = 0, mem = 0, s, i, j;
    int periodic = 0;

    if (start > n || n - start < m) return IATW_NPOS;
    limit = n - m;
    iatw_maximal_suffix(P, m, 0, &l1, &p1);
    iatw_maximal_suffix(P, m, 1, &l2, &p2);
    ell = (l1 >= l2) ? l1 : l2;
    p = (l1 >= l2) ? p1 : p2;
    if (ell < m - ell) {
        periodic = memcmp(P, P + p, ell) == 0;
    }
    if (periodic) {
        shift = p;
        retain = m - p;
    }
    else {
        shift = ((ell >= m - ell) ? ell : m - ell) + 1;
    }

    s = start;
    while (s <= limit) {
        i = (mem > ell) ? mem : ell;
        while (i < m && P[i] == H[s + i]) i++;
        if (i < m) {
            s += i - ell + 1;
            mem = 0;
            continue;
        }
        for (j = ell; j > mem; j--) {
            if (P[j - 1] != H[s + j - 1]) break;
        }
        if (j <= mem) return s;
        s += shift;
        mem = retain;
    }
    return IATW_NPOS;
}

/* ---- Two-anchor SIMD filter ---------------------------------------------- */

typedef struct {
    const unsigned char *H, *P;
    size_t m;
    size_t a[2];                /* anchor offsets in P */
    iatw_vec va[2];             /* splatted anchor bytes */
    size_t work;                /* total verification + re-anchor lanes */
    size_t soft_work, soft_pos; /* verification lanes since last rescue */
    size_t last_reanchor;
    size_t result;
    int changed;                /* anchors changed in the current 64-byte group */
} iatw_ctx;

enum { IATW_CONTINUE, IATW_FOUND, IATW_HANDOFF };

static RBIMPL_ATTR_FORCEINLINE() void
iatw_set_anchor(iatw_ctx *c, unsigned r, size_t off)
{
    c->a[r] = off;
    c->va[r] = iatw_splat(c->P[off]);
}

/* Complete test of h[0, m) == P[0, m), independent of the anchors. */
static RBIMPL_ATTR_FORCEINLINE() int
iatw_verify(const unsigned char *P, size_t m, const unsigned char *h, size_t *charge)
{
    if (m < 4) {
        if (m == 2) return 1;   /* the anchors are the whole pattern */
        *charge = 3;
        return ((h[0] ^ P[0]) | (h[1] ^ P[1]) | (h[2] ^ P[2])) == 0;
    }
    *charge = 4;
    if (iatw_load32(h) != iatw_load32(P)) return 0;
    if (m <= 8) {
        if (m == 4) return 1;
        *charge = 8;
        return iatw_load32(h + m - 4) == iatw_load32(P + m - 4);
    }
    if (m <= 16) {
        *charge = 20;
        return ((iatw_load64(h) ^ iatw_load64(P)) |
                (iatw_load64(h + m - 8) ^ iatw_load64(P + m - 8))) == 0;
    }
    {
        size_t diff = iatw_diff_wide(h, P, m, charge);
        *charge += 4;
        return diff == m;
    }
}

/*
 * Re-select the two anchors from the 64 haystack bytes preceding `pos`
 * (requires 64 <= pos <= n - m). Picks the pair among up to 3 rarest bytes
 * of P plus the mismatch offset at `pos` with the fewest joint hits.
 */
static RBIMPL_ATTR_NOINLINE() void
iatw_reanchor(iatw_ctx *c, size_t pos)
{
    const unsigned char *const P = c->P, *const win = c->H + pos - IATW_S_WIN;
    const size_t m = c->m;
    unsigned char cnt[256];
    uint64_t hit[4][4];
    size_t pool[4], pair[2] = {0, 1}, j, wit = 0;
    unsigned here = 0, key, best_key;
    int np = 0, r, s, q, h, best = IATW_S_WIN + 2;

    while (win[IATW_S_WIN + wit] == P[wit]) wit++;
    memset(cnt, 0, sizeof(cnt));
    for (j = 0; j < IATW_S_WIN; j++) cnt[win[j]]++;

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

    for (r = 0; r < np; r++) {
        for (s = r + 1; s < np; s++) {
            h = (int)(rb_popcount64(hit[r][0] & hit[s][0]) + rb_popcount64(hit[r][1] & hit[s][1]) +
                      rb_popcount64(hit[r][2] & hit[s][2]) + rb_popcount64(hit[r][3] & hit[s][3])) +
                (int)((here >> r) & (here >> s) & 1);
            if (h < best) {
                best = h;
                pair[0] = pool[r];
                pair[1] = pool[s];
            }
        }
    }

    iatw_set_anchor(c, 0, pair[0]);
    iatw_set_anchor(c, 1, pair[1]);
    c->work += wit + 1 + (size_t)np * (IATW_S_WIN + 1);
    c->soft_work = 0;
    c->soft_pos = c->last_reanchor = pos;
    c->changed = 1;
}

/* Verify the candidates of one 16-lane mask in ascending order. */
static RBIMPL_ATTR_NOINLINE() int
iatw_process(iatw_ctx *c, size_t block, uint64_t bits)
{
    do {
        const size_t pos = block + iatw_lane(bits);
        size_t charge = 0;

        bits &= bits - 1;
        if (iatw_verify(c->P, c->m, c->H + pos, &charge)) {
            c->result = pos;
            return IATW_FOUND;
        }
        c->work += charge;
        c->soft_work += charge;
        if (UNLIKELY(c->soft_work > ((pos - c->soft_pos) >> 1) + 2 * c->m + IATW_SOFT_GRACE ||
                     c->work > 2 * pos + 2 * c->m)) {
            const size_t cool = (IATW_REANCHOR_COOL > 8 * c->m) ? IATW_REANCHOR_COOL : 8 * c->m;
            if (c->work <= 2 * pos + 2 * c->m &&
                (c->last_reanchor == 0 || pos - c->last_reanchor >= cool)) {
                iatw_reanchor(c, pos);
                if (c->work <= 2 * pos + 2 * c->m) continue;
            }
            c->result = pos + 1;
            return IATW_HANDOFF;
        }
    } while (bits != 0);
    return IATW_CONTINUE;
}

static RBIMPL_ATTR_FORCEINLINE() iatw_vec
iatw_filter16(const iatw_ctx *c, const unsigned char *p)
{
    return iatw_and(iatw_eq(iatw_load(p + c->a[0]), c->va[0]),
                    iatw_eq(iatw_load(p + c->a[1]), c->va[1]));
}

static RBIMPL_ATTR_FORCEINLINE() int
iatw_filter64(iatw_ctx *c, size_t *start, size_t limit)
{
    const unsigned char *const h0 = c->H + c->a[0], *const h1 = c->H + c->a[1];
    const iatw_vec v0 = c->va[0], v1 = c->va[1];
    size_t s = *start;
    int r = IATW_CONTINUE, q;

    for (; s + 63 <= limit; s += 64) {
        iatw_vec g[4];

        for (q = 0; q < 4; q++) {
            const size_t t = s + 16 * (size_t)q;
            g[q] = iatw_and(iatw_eq(iatw_load(h0 + t), v0), iatw_eq(iatw_load(h1 + t), v1));
        }
        if (UNLIKELY(iatw_any(iatw_or(iatw_or(g[0], g[1]), iatw_or(g[2], g[3]))))) {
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

static size_t
iatw_adaptive(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t a0, size_t a1, size_t work)
{
    const size_t limit = n - m;
    size_t s = IATW_LEAN;
    uint64_t bits;
    int r;
    iatw_ctx c;

    memset(&c, 0, sizeof(c));
    c.H = H;
    c.P = P;
    c.m = m;
    c.work = work;
    c.soft_work = work;
    iatw_set_anchor(&c, 0, a0);
    iatw_set_anchor(&c, 1, a1);

    do {
        c.changed = 0;
        r = iatw_filter64(&c, &s, limit);
    } while (r == IATW_CONTINUE && c.changed);
    while (r == IATW_CONTINUE && s <= limit) {
        const size_t block = (s + 15 <= limit) ? s : limit - 15;
        bits = iatw_mask(iatw_filter16(&c, H + block)) & (~(uint64_t)0 << ((s - block) << IATW_LANE_SHIFT));
        if (bits != 0) r = iatw_process(&c, block, bits);
        s += 16;
    }
    if (r == IATW_HANDOFF) return iatw_two_way(H, n, P, m, c.result);
    return (r == IATW_FOUND) ? c.result : IATW_NPOS;
}

/* n < 16: rolling word comparison for m <= 8, first/last byte filter otherwise. */
static RBIMPL_ATTR_FORCEINLINE() size_t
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
            if (((w ^ x) & mask) == 0) return s;
            if (s == limit) return IATW_NPOS;
            w = (w << 8) | H[s + m];
        }
    }
    for (s = start; s <= limit; s++) {
        if ((H[s] ^ P[0]) | (H[s + m - 1] ^ P[m - 1])) continue;
        for (i = 1; i < m - 1 && H[s + i] == P[i]; i++) ;
        if (i == m - 1) return s;
    }
    return IATW_NPOS;
}

/* Filter up to the first IATW_LEAN alignments with P[0] and P[m-1] (or P[m-2]). */
static size_t
iatw_lean(const unsigned char *H, size_t n, const unsigned char *P, size_t m, size_t start, size_t *work)
{
    const size_t limit = n - m, end = (limit - start < IATW_LEAN) ? limit : start + IATW_LEAN - 1;
    const size_t tail = (end >= 15) ? end - 15 : 0, back = (limit >= 15) ? 0 : 15 - limit;
    const size_t a1 = m - 1 - (back == 0 && m > 2 && P[0] == P[m - 1]);
    const iatw_vec v0 = iatw_splat(P[0]), v1 = iatw_splat(P[a1]);
    size_t s, lo = start, block, pos, charge = 0;
    uint64_t bits;

    *work = 0;
    if (H[start + m - 1] == P[m - 1]) {
        if (iatw_verify(P, m, H + start, work)) return start;
        if (start == limit) return IATW_NPOS;
        lo = start + 1;
    }
    for (s = start; s <= end; s += 16, lo = s) {
        block = (s < tail) ? s : tail;
        bits = iatw_mask(iatw_eq(iatw_load(H + block), v0)) &
               (iatw_mask(iatw_eq(iatw_load(H + block + a1 - back), v1)) >> (back << IATW_LANE_SHIFT)) &
               (~(uint64_t)0 << ((lo - block) << IATW_LANE_SHIFT));
        for (; bits != 0; bits &= bits - 1) {
            pos = block + iatw_lane(bits);
            if (iatw_verify(P, m, H + pos, &charge)) return pos;
            *work += charge;
            if (*work > 2 * (pos - start) + 2 * m) {
                return iatw_two_way(H, n, P, m, pos + 1);
            }
        }
    }
    return (end == limit) ? IATW_NPOS : IATW_MORE;
}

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
    *a0 = i;
    *a1 = j;
}

static inline size_t
rb_memsearch_iatw(const unsigned char *xs, size_t m, const unsigned char *ys, size_t n)
{
    const unsigned char *y;
    size_t a0 = 0, a1 = 1, skip, pos, work;

    if (m == 0) return 0;
    if (m > n) return IATW_NPOS;
    y = memchr(ys, xs[0], n - m + 1);
    if (!y) return IATW_NPOS;
    skip = (size_t)(y - ys);
    if (m == 1) return skip;
    if (n < 16) return iatw_tiny(ys, n, xs, m, skip);
    /* Guard against overflow in budget arithmetic (2 * pos + 2 * m) on ILP32. */
    if (UNLIKELY(n - skip > IATW_NPOS / 8)) {
        return iatw_two_way(ys, n, xs, m, skip);
    }
    pos = iatw_lean(ys, n, xs, m, skip, &work);
    if (pos != IATW_MORE) return pos;

    ys += skip;
    n -= skip;
    if (m > 2) {
        size_t count = (n - m) / IATW_SELECT_RATIO;
        if (count < 5) count = 5;
        iatw_select_anchors(xs, m, count < m ? count : m, &a0, &a1);
    }
    pos = iatw_adaptive(ys, n, xs, m, a0, a1, work);
    return (pos == IATW_NPOS) ? IATW_NPOS : pos + skip;
}

#endif /* INTERNAL_MEMSEARCH_H */
