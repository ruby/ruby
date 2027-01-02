/**********************************************************************

  numsort.c -

  $Author$
  created at: 2026

  Copyright (C) 2026 Ruby developers <ruby-core@ruby-lang.org>

  Hybrid numeric key sorter for Array#sort and Enumerable#sort_by.
  Combines natural-run detection and Powersort merging with an in-place
  pattern-defeating quicksort (ipnsort/pdqsort) and heapsort fallback.

  Records of width 1 or 2 VALUEs are ordered by their first VALUE
  interpreted as a SIGNED_VALUE. Because keys may be encoded Floats
  rather than valid Ruby objects, this file never calls into the Ruby
  VM or Ruby's allocator; temporary merge buffers come from malloc(3)
  with an in-place quicksort fallback on allocation failure.

**********************************************************************/

#include "internal/sort.h"
#include "internal/bits.h"
#include "internal/compilers.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum {
    NUMSORT_SMALL_TIE_MAX = 16, /* preserve tie order on small sort_by inputs */
    NUMSORT_INSERTION_MAX = 24,
    NUMSORT_RUN_MIN = 24,       /* minimum natural run length worth merging */
    NUMSORT_GALLOP_MIN = 7,     /* consecutive wins before galloping */
    NUMSORT_PARTIAL_INSERT_LIMIT = 8,
    NUMSORT_RUN_STACK_MAX = 66, /* strictly increasing powers, at most 64 */
    NUMSORT_STACK_VALUES = 1024
};

static RBIMPL_ATTR_FORCEINLINE() bool
numsort_lt(VALUE a, VALUE b)
{
    return (SIGNED_VALUE)a < (SIGNED_VALUE)b;
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_swap(VALUE *a, VALUE *b, const int w)
{
    VALUE t0 = a[0];
    a[0] = b[0];
    b[0] = t0;
    if (w == 2) {
        VALUE t1 = a[1];
        a[1] = b[1];
        b[1] = t1;
    }
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_assign(VALUE *dst, const VALUE *src, const int w)
{
    dst[0] = src[0];
    if (w == 2) dst[1] = src[1];
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_copy(VALUE *dst, const VALUE *src, size_t n, const int w)
{
    if (n > 0) memcpy(dst, src, n * (size_t)w * sizeof(VALUE));
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_move(VALUE *dst, const VALUE *src, size_t n, const int w)
{
    if (n > 0) memmove(dst, src, n * (size_t)w * sizeof(VALUE));
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_reverse(VALUE *a, size_t n, const int w)
{
    VALUE *lo = a;
    VALUE *hi = a + (n - 1) * (size_t)w;
    while (lo < hi) {
        numsort_swap(lo, hi, w);
        lo += w;
        hi -= w;
    }
}

/* ---- Insertion sort & heapsort fallback ---------------------------------- */

static RBIMPL_ATTR_FORCEINLINE() void
numsort_insertion_sort(VALUE *a, size_t n, const int w)
{
    for (size_t i = 1; i < n; i++) {
        VALUE k = a[i * w];
        VALUE v = (w == 2) ? a[i * w + 1] : 0;
        size_t j = i;
        while (j > 0 && numsort_lt(k, a[(j - 1) * w])) {
            numsort_assign(a + j * w, a + (j - 1) * w, w);
            j--;
        }
        a[j * w] = k;
        if (w == 2) a[j * w + 1] = v;
    }
}

/* Bounded insertion sort: returns false if more than LIMIT shifts are needed. */
static RBIMPL_ATTR_FORCEINLINE() bool
numsort_partial_insertion_sort(VALUE *a, size_t n, const int w)
{
    size_t moved = 0;
    for (size_t i = 1; i < n; i++) {
        if (!numsort_lt(a[i * w], a[(i - 1) * w])) continue;
        VALUE k = a[i * w];
        VALUE v = (w == 2) ? a[i * w + 1] : 0;
        size_t j = i;
        do {
            numsort_assign(a + j * w, a + (j - 1) * w, w);
            j--;
            if (++moved > NUMSORT_PARTIAL_INSERT_LIMIT) {
                a[j * w] = k;
                if (w == 2) a[j * w + 1] = v;
                return false;
            }
        } while (j > 0 && numsort_lt(k, a[(j - 1) * w]));
        a[j * w] = k;
        if (w == 2) a[j * w + 1] = v;
    }
    return true;
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_sift_down(VALUE *a, size_t root, size_t n, const int w)
{
    VALUE k = a[root * w];
    VALUE v = (w == 2) ? a[root * w + 1] : 0;
    for (;;) {
        size_t child = 2 * root + 1;
        if (child >= n) break;
        if (child + 1 < n && numsort_lt(a[child * w], a[(child + 1) * w])) {
            child++;
        }
        if (!numsort_lt(k, a[child * w])) break;
        numsort_assign(a + root * w, a + child * w, w);
        root = child;
    }
    a[root * w] = k;
    if (w == 2) a[root * w + 1] = v;
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_heapsort(VALUE *a, size_t n, const int w)
{
    if (n < 2) return;
    for (size_t i = n / 2; i > 0; i--) {
        numsort_sift_down(a, i - 1, n, w);
    }
    for (size_t end = n - 1; end > 0; end--) {
        numsort_swap(a, a + end * w, w);
        numsort_sift_down(a, 0, end, w);
    }
}

/* ---- Pattern-defeating quicksort (ipnsort / pdqsort) --------------------- */

static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_median3(const VALUE *a, size_t i, size_t j, size_t k, const int w)
{
    VALUE ai = a[i * w], aj = a[j * w], ak = a[k * w];
    if (numsort_lt(ai, aj)) {
        if (numsort_lt(aj, ak)) return j;
        return numsort_lt(ai, ak) ? k : i;
    }
    else {
        if (numsort_lt(ai, ak)) return i;
        return numsort_lt(aj, ak) ? k : j;
    }
}

/* Choose a pivot via median-of-3 or Tukey's ninther and place it at a[0]. */
static RBIMPL_ATTR_FORCEINLINE() void
numsort_select_pivot(VALUE *a, size_t n, const int w)
{
    size_t mid = n / 2;
    size_t p;
    if (n >= 128) {
        size_t s = n / 8;
        size_t m1 = numsort_median3(a, 0, s, 2 * s, w);
        size_t m2 = numsort_median3(a, mid - s, mid, mid + s, w);
        size_t m3 = numsort_median3(a, n - 1 - 2 * s, n - 1 - s, n - 1, w);
        p = numsort_median3(a, m1, m2, m3, w);
    }
    else {
        p = numsort_median3(a, 0, mid, n - 1, w);
    }
    if (p != 0) numsort_swap(a, a + p * w, w);
}

/*
 * Partition a[0..n) with pivot at a[0] into (< pivot) and (>= pivot).
 * Places the pivot at a[pos] and sets *already_partitioned if no swaps
 * occurred inside the main scan.
 */
static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_partition_lt(VALUE *a, size_t n, bool *already_partitioned, const int w)
{
    VALUE pivot = a[0];
    VALUE pivot_v = (w == 2) ? a[1] : 0;
    size_t l = 1, r = n;

    while (l < r && numsort_lt(a[l * w], pivot)) l++;
    if (l == 1) {
        while (l < r && !numsort_lt(a[(r - 1) * w], pivot)) r--;
    }
    else {
        while (!numsort_lt(a[(r - 1) * w], pivot)) r--;
    }

    *already_partitioned = (l >= r);
    while (l < r) {
        numsort_swap(a + l * w, a + (r - 1) * w, w);
        l++;
        r--;
        while (numsort_lt(a[l * w], pivot)) l++;
        while (!numsort_lt(a[(r - 1) * w], pivot)) r--;
    }

    size_t pivot_pos = l - 1;
    numsort_assign(a, a + pivot_pos * w, w);
    a[pivot_pos * w] = pivot;
    if (w == 2) a[pivot_pos * w + 1] = pivot_v;
    return pivot_pos;
}

/*
 * Partition a[0..n) with pivot at a[0] into (<= pivot) and (> pivot).
 * Called only when pivot == ancestor (all elements are already >= pivot),
 * so every element <= pivot is equal to pivot and needs no further sorting.
 */
static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_partition_eq(VALUE *a, size_t n, const int w)
{
    VALUE pivot = a[0];
    size_t l = 0, r = n;
    for (;;) {
        while (l < r && !numsort_lt(pivot, a[l * w])) l++;
        while (l < r && numsort_lt(pivot, a[(r - 1) * w])) r--;
        if (l >= r) break;
        numsort_swap(a + l * w, a + (r - 1) * w, w);
        l++;
        r--;
    }
    return l;
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_quick_loop(VALUE *a, size_t n, unsigned bad_allowed, const int w)
{
    struct {
        VALUE *a;
        size_t n;
        unsigned bad;
        bool has_pred;
        VALUE pred;
    } stack[sizeof(size_t) * CHAR_BIT];
    size_t sp = 0;
    bool has_pred = false;
    VALUE pred = 0;

    for (;;) {
        if (n <= NUMSORT_INSERTION_MAX) {
            numsort_insertion_sort(a, n, w);
            if (sp == 0) return;
            sp--;
            a = stack[sp].a;
            n = stack[sp].n;
            bad_allowed = stack[sp].bad;
            has_pred = stack[sp].has_pred;
            pred = stack[sp].pred;
            continue;
        }

        numsort_select_pivot(a, n, w);

        if (has_pred && !numsort_lt(pred, a[0])) {
            /* All keys equal to pred are grouped on the left and skipped. */
            size_t eq_end = numsort_partition_eq(a, n, w);
            a += eq_end * w;
            n -= eq_end;
            has_pred = false;
            continue;
        }

        bool already_partitioned = false;
        size_t pos = numsort_partition_lt(a, n, &already_partitioned, w);
        size_t l_size = pos;
        size_t r_size = n - 1 - pos;
        bool highly_unbalanced = (l_size < n / 8 || r_size < n / 8);

        if (highly_unbalanced) {
            if (--bad_allowed == 0) {
                numsort_heapsort(a, n, w);
                if (sp == 0) return;
                sp--;
                a = stack[sp].a;
                n = stack[sp].n;
                bad_allowed = stack[sp].bad;
                has_pred = stack[sp].has_pred;
                pred = stack[sp].pred;
                continue;
            }
            /* Break adversarial patterns by perturbing sample positions. */
            if (l_size >= NUMSORT_INSERTION_MAX) {
                numsort_swap(a, a + (l_size / 4) * w, w);
                numsort_swap(a + (pos - 1) * w, a + (pos - l_size / 4) * w, w);
            }
            if (r_size >= NUMSORT_INSERTION_MAX) {
                numsort_swap(a + (pos + 1) * w, a + (pos + 1 + r_size / 4) * w, w);
                numsort_swap(a + (n - 1) * w, a + (n - 1 - r_size / 4) * w, w);
            }
        }
        else if (already_partitioned) {
            bool l_ok = numsort_partial_insertion_sort(a, l_size, w);
            bool r_ok = numsort_partial_insertion_sort(a + (pos + 1) * w, r_size, w);
            if (l_ok && r_ok) {
                if (sp == 0) return;
                sp--;
                a = stack[sp].a;
                n = stack[sp].n;
                bad_allowed = stack[sp].bad;
                has_pred = stack[sp].has_pred;
                pred = stack[sp].pred;
                continue;
            }
        }

        VALUE pivot_key = a[pos * w];
        /* Push the larger side so stack depth stays <= log2(n). */
        if (l_size < r_size) {
            stack[sp].a = a + (pos + 1) * w;
            stack[sp].n = r_size;
            stack[sp].bad = bad_allowed;
            stack[sp].has_pred = true;
            stack[sp].pred = pivot_key;
            sp++;
            n = l_size;
        }
        else {
            stack[sp].a = a;
            stack[sp].n = l_size;
            stack[sp].bad = bad_allowed;
            stack[sp].has_pred = has_pred;
            stack[sp].pred = pred;
            sp++;
            a += (pos + 1) * w;
            n = r_size;
            has_pred = true;
            pred = pivot_key;
        }
    }
}

static RBIMPL_ATTR_NOINLINE() void
numsort_quick_1(VALUE *a, size_t n)
{
    unsigned limit = (unsigned)bit_length(n) + 1;
    numsort_quick_loop(a, n, limit, 1);
}

static RBIMPL_ATTR_NOINLINE() void
numsort_quick_2(VALUE *a, size_t n)
{
    unsigned limit = (unsigned)bit_length(n) + 1;
    numsort_quick_loop(a, n, limit, 2);
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_quick(VALUE *a, size_t n, const int w)
{
    if (w == 1) numsort_quick_1(a, n);
    else numsort_quick_2(a, n);
}

/* ---- Galloping merge & Powersort run merging ----------------------------- */

/* Least index i in [0, n) with !lt(a[i], key) (lower_bound), galloping from 0. */
static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_gallop_right(VALUE key, const VALUE *a, size_t n, const int w)
{
    size_t lo = 0, hi = 1;
    if (!numsort_lt(a[0], key)) return 0;
    while (hi < n && numsort_lt(a[hi * w], key)) {
        lo = hi;
        hi = hi * 2 + 1;
    }
    if (hi > n) hi = n;
    lo++;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (numsort_lt(a[m * w], key)) lo = m + 1;
        else hi = m;
    }
    return lo;
}

/* Greatest count from the end of a[0..n) with lt(key, elem) (upper_bound from end). */
static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_gallop_left_back(VALUE key, const VALUE *a, size_t n, const int w)
{
    size_t lo = 0, hi = 1;
    if (!numsort_lt(key, a[(n - 1) * w])) return 0;
    while (hi < n && numsort_lt(key, a[(n - 1 - hi) * w])) {
        lo = hi;
        hi = hi * 2 + 1;
    }
    if (hi > n) hi = n;
    lo++;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (numsort_lt(key, a[(n - 1 - m) * w])) lo = m + 1;
        else hi = m;
    }
    return lo;
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_merge_lo(VALUE *base, size_t len1, size_t len2, VALUE *tmp, const int w)
{
    numsort_copy(tmp, base, len1, w);
    VALUE *dst = base;
    const VALUE *l = tmp, *l_end = tmp + len1 * w;
    const VALUE *r = base + len1 * w, *r_end = r + len2 * w;
    unsigned wins_l = 0, wins_r = 0;

    while (l < l_end && r < r_end) {
        if (numsort_lt(*r, *l)) {
            numsort_assign(dst, r, w);
            dst += w;
            r += w;
            wins_l = 0;
            if (++wins_r >= NUMSORT_GALLOP_MIN && r < r_end) {
                size_t k = numsort_gallop_right(*l, r, (size_t)(r_end - r) / w, w);
                if (k > 0) {
                    numsort_move(dst, r, k, w);
                    dst += k * w;
                    r += k * w;
                }
                wins_r = 0;
            }
        }
        else {
            numsort_assign(dst, l, w);
            dst += w;
            l += w;
            wins_r = 0;
            if (++wins_l >= NUMSORT_GALLOP_MIN && l < l_end) {
                size_t k = numsort_gallop_right(*r, l, (size_t)(l_end - l) / w, w);
                if (k > 0) {
                    numsort_copy(dst, l, k, w);
                    dst += k * w;
                    l += k * w;
                }
                wins_l = 0;
            }
        }
    }
    if (l < l_end) numsort_copy(dst, l, (size_t)(l_end - l) / w, w);
}

static RBIMPL_ATTR_FORCEINLINE() void
numsort_merge_hi(VALUE *base, size_t len1, size_t len2, VALUE *tmp, const int w)
{
    numsort_copy(tmp, base + len1 * w, len2, w);
    VALUE *dst = base + (len1 + len2) * w;
    const VALUE *l = base + len1 * w, *l_beg = base;
    const VALUE *r = tmp + len2 * w, *r_beg = tmp;
    unsigned wins_l = 0, wins_r = 0;

    while (l > l_beg && r > r_beg) {
        if (numsort_lt(*(r - w), *(l - w))) {
            l -= w;
            dst -= w;
            numsort_assign(dst, l, w);
            wins_r = 0;
            if (++wins_l >= NUMSORT_GALLOP_MIN && l > l_beg) {
                size_t k = numsort_gallop_left_back(*(r - w), l_beg, (size_t)(l - l_beg) / w, w);
                if (k > 0) {
                    l -= k * w;
                    dst -= k * w;
                    numsort_move(dst, l, k, w);
                }
                wins_l = 0;
            }
        }
        else {
            r -= w;
            dst -= w;
            numsort_assign(dst, r, w);
            wins_l = 0;
            if (++wins_r >= NUMSORT_GALLOP_MIN && r > r_beg) {
                size_t k = numsort_gallop_left_back(*(l - w), r_beg, (size_t)(r - r_beg) / w, w);
                if (k > 0) {
                    r -= k * w;
                    dst -= k * w;
                    numsort_copy(dst, r, k, w);
                }
                wins_r = 0;
            }
        }
    }
    if (r > r_beg) numsort_copy(base, r_beg, (size_t)(r - r_beg) / w, w);
}

struct numsort_scratch {
    VALUE *heap;
    size_t heap_values;
    VALUE stack[NUMSORT_STACK_VALUES];
};

static bool
numsort_merge(VALUE *base, size_t len1, size_t len2, struct numsort_scratch *sc, const int w)
{
    /* Narrow the merge range to the elements that actually overlap. */
    if (!numsort_lt(base[len1 * w], base[(len1 - 1) * w])) return true;

    size_t skip = numsort_gallop_right(base[len1 * w], base, len1, w);
    base += skip * w;
    len1 -= skip;
    if (len1 == 0) return true;

    size_t tail = numsort_gallop_left_back(base[(len1 - 1) * w], base + len1 * w, len2, w);
    len2 -= tail;
    if (len2 == 0) return true;

    size_t need = (len1 <= len2 ? len1 : len2) * (size_t)w;
    VALUE *tmp;
    if (need <= NUMSORT_STACK_VALUES) {
        tmp = sc->stack;
    }
    else {
        if (need > sc->heap_values) {
            if (need > SIZE_MAX / sizeof(VALUE)) return false;
            VALUE *p = realloc(sc->heap, need * sizeof(VALUE));
            if (!p) return false;
            sc->heap = p;
            sc->heap_values = need;
        }
        tmp = sc->heap;
    }

    if (len1 <= len2) numsort_merge_lo(base, len1, len2, tmp, w);
    else numsort_merge_hi(base, len1, len2, tmp, w);
    return true;
}

/* Powersort node power (Munro & Wild) for adjacent runs [s1, s1+l1) and [s1+l1, s1+l1+l2). */
static unsigned
numsort_node_power(size_t n, size_t s1, size_t l1, size_t l2)
{
    size_t a = 2 * s1 + l1;
    size_t b = 2 * (s1 + l1) + l2;
    unsigned power = 0;
    for (;;) {
        power++;
        if (a >= n) {
            a -= n;
            b -= n;
        }
        else if (b >= n) {
            break;
        }
        a <<= 1;
        b <<= 1;
    }
    return power;
}

/* Length of the natural run starting at a[0..n); reverses strictly descending runs. */
static RBIMPL_ATTR_FORCEINLINE() size_t
numsort_natural_run(VALUE *a, size_t n, const int w)
{
    if (n <= 1) return n;
    size_t i = 2;
    if (numsort_lt(a[w], a[0])) {
        while (i < n && numsort_lt(a[i * w], a[(i - 1) * w])) i++;
        numsort_reverse(a, i, w);
    }
    else {
        while (i < n && !numsort_lt(a[i * w], a[(i - 1) * w])) i++;
    }
    return i;
}

struct numsort_run {
    size_t start;
    size_t len;
    unsigned power;
};

static RBIMPL_ATTR_FORCEINLINE() void
numsort_core(VALUE *base, size_t n, const int w)
{
    if (n <= NUMSORT_SMALL_TIE_MAX) {
        numsort_insertion_sort(base, n, w);
        return;
    }

    struct numsort_run stack[NUMSORT_RUN_STACK_MAX];
    size_t sp = 0;
    struct numsort_scratch sc = { NULL, 0, { 0 } };
    size_t pos = 0;

    while (pos < n) {
        size_t run_start = pos;
        size_t run_len = numsort_natural_run(base + pos * w, n - pos, w);
        if (run_len == n) return; /* already sorted or reversed */

        if (run_len < NUMSORT_RUN_MIN) {
            /* Accumulate an unsorted gap until a genuine natural run or end. */
            pos += run_len;
            while (pos < n) {
                size_t probe = numsort_natural_run(base + pos * w, n - pos, w);
                if (probe >= NUMSORT_RUN_MIN) break;
                pos += probe;
            }
            run_len = pos - run_start;
            if (run_start == 0 && run_len == n) {
                /* No long natural runs anywhere: sort purely in place. */
                numsort_quick(base, n, w);
                return;
            }
            numsort_quick(base + run_start * w, run_len, w);
        }
        else {
            pos += run_len;
        }

        if (sp > 0) {
            unsigned p = numsort_node_power(n, stack[sp - 1].start, stack[sp - 1].len, run_len);
            while (sp > 1 && stack[sp - 2].power > p) {
                if (!numsort_merge(base + stack[sp - 2].start * w,
                                   stack[sp - 2].len, stack[sp - 1].len, &sc, w)) {
                    free(sc.heap);
                    numsort_quick(base, n, w);
                    return;
                }
                stack[sp - 2].len += stack[sp - 1].len;
                sp--;
            }
            stack[sp - 1].power = p;
        }

        stack[sp].start = run_start;
        stack[sp].len = run_len;
        stack[sp].power = 0;
        sp++;
    }

    while (sp > 1) {
        if (!numsort_merge(base + stack[sp - 2].start * w,
                           stack[sp - 2].len, stack[sp - 1].len, &sc, w)) {
            free(sc.heap);
            numsort_quick(base, n, w);
            return;
        }
        stack[sp - 2].len += stack[sp - 1].len;
        sp--;
    }
    free(sc.heap);
}

void
rb_numsort1(VALUE *base, rb_len_t len)
{
    if (len < 2) return;
    numsort_core(base, (size_t)len, 1);
}

void
rb_numsort2(VALUE *base, rb_len_t len)
{
    if (len < 2) return;
    numsort_core(base, (size_t)len, 2);
}
