/*
 * Copyright 2025 The Go Authors. All rights reserved.
 * Use of this source code is governed by a BSD-style
 * license reproduced in LEGAL.
 *
 * exact_digits and parse_exact are adapted from Zig's
 * lib/std/fmt/fp.zig and lib/std/fmt/fp_bigint.zig
 * (https://codeberg.org/ziglang/zig), Copyright (c) Zig contributors,
 * under the MIT License. See LEGAL.
 */

#include "internal/bignum.h"
#include "internal/bits.h"
#include "fpfmt_pow10.h"

/* Binary64 input conversion from ruby/ruby#20557 (d183101cce). */
static inline int
hex_digit(int c)
{
    int d = ruby_digit36_to_number_table[(unsigned char)c];
    return d < 16 ? d : -1;
}

/*
 * parse_hex_float parses the hex digits and binary exponent of a hex float,
 * after the "0x", and rounds them once to the nearest double. It sets *endp
 * past what it parsed, or to NULL if s isn't a valid hex float.
 */
static double
parse_hex_float(const char *s, const char **endp)
{
    uint64_t m = 0;
    double rv = 0;
    int sticky = 0, d;
    int64_t e = 0;

    if (hex_digit(*s) < 0 && *s != '.') goto invalid;
    for (; (d = hex_digit(*s)) >= 0; s++) {
        if (m >> 60 == 0) m = m * 16 + d;
        else e += 4, sticky |= d;
    }
    if (*s == '.') {
        for (s++; (d = hex_digit(*s)) >= 0; s++) {
            if (m >> 60 == 0) m = m * 16 + d, e -= 4;
            else sticky |= d;
        }
    }
    if (*s == 'P' || *s == 'p') {
        int64_t nd = 0;
        int neg = 0;

        s++;
        if (*s == '-' || *s == '+') neg = *s++ == '-';
        if (!ISDIGIT(*s)) goto invalid;
        do {
            if (nd < 100000000) nd = nd * 10 + (*s - '0');
        } while (ISDIGIT(*++s));
        e += neg ? -nd : nd;
    }
    if (m) {
        int z = (int)nlz_int64(m), shift = 11;
        uint64_t rest;

        /* Normalize so bit 63 of m is set: the value is 1.xxx * 2**(e + 63) */
        m <<= z;
        e -= z;
        if (e + 63 > 1023) {
            rv = HUGE_VAL;
        }
        else {
            /* Keep 53 bits, or fewer for subnormals, which end at 2**-1074 */
            if (e + 63 < -1022) {
                /* Smaller values all round to 0; clamp to keep the shift small */
                if (e + 63 < -1022 - 54) e = -1022 - 54 - 63;
                shift += (int)(-1022 - (e + 63));
            }
            /* rest is the dropped bits, aligned so 1 << 63 is exactly half */
            if (shift < 64) rest = m << (64 - shift), m >>= shift;
            else if (shift == 64) rest = m, m = 0;
            else rest = 0, m = 0, sticky = 1;
            e += shift;
            /* Round to nearest, ties to even */
            if (rest > (UINT64_C(1) << 63) ||
                (rest == (UINT64_C(1) << 63) && (sticky || (m & 1)))) {
                m++;
            }
            /* Exact, unless rounding up overflowed to Infinity */
            RUBY_ASSERT(m <= UINT64_C(1) << 53 && e >= -1074);
            rv = ldexp((double)m, (int)e);
        }
        if (rv == 0 || isinf(rv)) errno = ERANGE;
    }
    *endp = s;
    return rv;

  invalid:
    *endp = NULL;
    return 0;
}

static inline uint64_t
mul64(uint64_t a, uint64_t b, uint64_t *lo)
{
#ifdef HAVE_UINT128_T
    uint128_t r = (uint128_t)a * b;
    *lo = (uint64_t)r;
    return (uint64_t)(r >> 64);
#else
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    *lo = (mid << 32) | (uint32_t)p00;
    return p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
#endif
}

static inline int
floor_shift(int64_t v, int s)
{
    return (int)(v >= 0 ? v >> s : ~(~v >> s));
}

/* log2_pow10(x) returns ⌊log₂ 10**x⌋ = ⌊x * log₂ 10⌋. */
static inline int
log2_pow10(int x)
{
    /* log₂ 10 ≈ 3.32192809489 ≈ 108853 / 2^15 */
    return floor_shift((int64_t)x * 108853, 15);
}

/* uint64_pow10[x] is 10**x. */
static const uint64_t uint64_pow10[20] = {
    1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000,
    1000000000, 10000000000, 100000000000, 1000000000000, 10000000000000,
    100000000000000, 1000000000000000, 10000000000000000,
    100000000000000000, 1000000000000000000, 10000000000000000000U,
};

/* count_digits returns the number of decimal digits in d. */
static int
count_digits(uint64_t d)
{
    int n = 1;
    while (n < 20 && d >= uint64_pow10[n]) n++;
    return n;
}

/*
 * put_digits formats the decimal representation of d into the n bytes at buf.
 * The caller is responsible for ensuring that n is big enough to hold d.
 * If n is too big, leading zeros will be filled in as needed.
 */
static void
put_digits(char *buf, int n, uint64_t d)
{
    if (sizeof(BDIGIT_DBL) >= sizeof(d)) {
        size_t len = ruby_convert_to_decimals(buf + n, (BDIGIT_DBL)d);
        memset(buf, '0', n - len);
        return;
    }
    /* Preserve the full input on platforms with a narrower BDIGIT_DBL. */
    while (n > 0) {
        buf[--n] = (char)('0' + d % 10);
        d /= 10;
    }
}

/*
 * pack takes m, e and returns m * 2**e.
 * It assumes the caller has provided a 53-bit mantissa m.
 * If e is too large for the mantissa, it returns HUGE_VAL.
 */
static double
pack(uint64_t m, int e)
{
    uint64_t b = m;
    double d;

    if (m & (UINT64_C(1) << 52)) {
        if (e + 1075 >= 0x7ff) return HUGE_VAL;
        b = (m & ~(UINT64_C(1) << 52)) | ((uint64_t)(e + 1075) << 52);
    }
    memcpy(&d, &b, sizeof(d));
    return d;
}

/* An unrounded represents an unrounded value. */
typedef uint64_t unrounded;

static inline uint64_t un_round(unrounded u) { return (u + 1 + ((u >> 2) & 1)) >> 2; }

/*
 * uscale returns the unrounded x * 2**e * 10**p.
 * The caller should have left-justified x so its high bit is set.
 */
static unrounded
uscale(uint64_t x, int e, int p)
{
    const struct pow10 *pm = &pow10_tab[p - POW10_MIN];
    int s = -(e + log2_pow10(p) + 3);
    uint64_t hi, mid, mid2, unused, sticky = 1;

    RUBY_ASSERT(POW10_MIN <= p && p <= POW10_MAX);
    hi = mul64(x, pm->hi, &mid);
    if ((hi & ((UINT64_C(1) << (s & 63)) - 1)) == 0) {
        mid2 = mul64(x, pm->lo, &unused);
        sticky = mid - mid2 > 1;
        hi -= mid < mid2;
    }
    return (s < 64 ? hi >> s : 0) | sticky;
}

#define BIG_LIMBS 40

struct digit_sink {
    char *buf;
    int len, max, decpt, more, started;
};

static void
sink_put(struct digit_sink *o, int c, int int_part)
{
    if (!o->started) {
        if (c == '0') {
            if (!int_part) o->decpt--;
            return;
        }
        o->started = 1;
    }
    if (int_part) o->decpt++;
    if (o->len < o->max) o->buf[o->len++] = (char)c;
    else if (c != '0') o->more = 1;
}

static void
sink_put9(struct digit_sink *o, uint32_t chunk, int int_part)
{
    char tmp[9];
    int i;
    put_digits(tmp, 9, chunk);
    for (i = 0; i < 9; i++) sink_put(o, tmp[i], int_part);
}

static int
exact_digits(uint64_t m, int e, char *buf, int max, int *decpt, int *more)
{
    uint32_t a[BIG_LIMBS];
    int n = 0, i;
    struct digit_sink o = {buf, 0, max, 0, 0, 0};

    if (e >= 0) {
        uint32_t chunks[(BIG_LIMBS * 32 + 28) / 29];
        int nchunks = 0, w = e / 32, b = e % 32;

        RUBY_ASSERT(w + 3 <= BIG_LIMBS);
        memset(a, 0, sizeof(a));
        a[w] = (uint32_t)(m << b);
        a[w + 1] = (uint32_t)((m << b) >> 32);
        a[w + 2] = (uint32_t)(b ? (m >> 32) >> (32 - b) : 0);
        n = w + 3;
        while (n > 0 && a[n - 1] == 0) n--;
        while (n > 0) {
            uint64_t r = 0;
            for (i = n - 1; i >= 0; i--) {
                r = (r << 32) | a[i];
                a[i] = (uint32_t)(r / 1000000000);
                r %= 1000000000;
            }
            chunks[nchunks++] = (uint32_t)r;
            while (n > 0 && a[n - 1] == 0) n--;
        }
        while (nchunks > 0) sink_put9(&o, chunks[--nchunks], 1);
    }
    else {
        int k = -e, w = k / 32, b = k % 32;
        char tmp[20];

        RUBY_ASSERT(w + 2 <= BIG_LIMBS);
        if (k < 64) {
            uint64_t ip = m >> k;
            int nd = count_digits(ip);
            put_digits(tmp, nd, ip);
            for (i = 0; i < nd; i++) sink_put(&o, tmp[i], 1);
            m &= (UINT64_C(1) << k) - 1;
        }
        a[0] = (uint32_t)m;
        a[1] = (uint32_t)(m >> 32);
        n = a[1] ? 2 : a[0] ? 1 : 0;
        while (n > 0) {
            uint64_t c = 0, chunk;
            for (i = 0; i < n; i++) {
                c += (uint64_t)a[i] * 1000000000;
                a[i] = (uint32_t)c;
                c >>= 32;
            }
            while (c) {
                a[n++] = (uint32_t)c;
                c >>= 32;
            }
            RUBY_ASSERT(n <= w + 2);
            for (i = n; i < w + 2; i++) a[i] = 0;
            chunk = (((uint64_t)a[w + 1] << 32) | a[w]) >> b;
            a[w] &= ((uint32_t)1 << b) - 1;
            RUBY_ASSERT(chunk < 1000000000);
            n = w + 1;
            while (n > 0 && a[n - 1] == 0) n--;
            sink_put9(&o, (uint32_t)chunk, 0);
        }
    }
    *decpt = o.decpt;
    *more = o.more;
    return o.len;
}

static int
trim_zeros(const char *buf, int len)
{
    while (len > 0 && buf[len - 1] == '0') len--;
    return len;
}

/*
 * uscale_parse rounds d * 10**p to the nearest double.
 * d must be nonzero and can have at most 19 digits.
 */
static double
uscale_parse(uint64_t d, int p)
{
    int b = 64 - (int)nlz_int64(d);
    int lp = log2_pow10(p);
    int e = 53 - b - lp, s;
    unrounded u;

    RUBY_ASSERT(d != 0 && d <= uint64_pow10[19]);
    if (e > 1074) e = 1074;
    u = uscale(d << (64 - b), e - (64 - b), p);
    /*
     * This block is branch-free code for:
     *	if (un_round(u) >= 1<<53) {
     *		u = (u >> 1) | (u & 1);
     *		e = e - 1;
     *	}
     */
    s = u >= (UINT64_C(1) << 55) - 2;
    u = (u >> s) | (u & 1);
    e -= s;
    return pack(un_round(u), -e);
}

static inline int
is_digit(int c)
{
    return (unsigned)(c - '0') < 10;
}

static double
parse_exact(const char *digits, const char *end, int64_t decpt, double lo, double hi)
{
    /* Enough for the exact decimal midpoint of adjacent binary64 values. */
    char hbuf[800];
    uint64_t b, m;
    int e, hdecpt, hlen, more, i = 0, c, h;

    memcpy(&b, &lo, sizeof(b));
    m = b & ((UINT64_C(1) << 52) - 1);
    e = (int)(b >> 52);
    if (e) {
        m |= UINT64_C(1) << 52;
        e -= 1075;
    }
    else {
        e = -1074;
    }
    hlen = exact_digits(2 * m + 1, e - 1, hbuf, (int)sizeof(hbuf), &hdecpt, &more);
    RUBY_ASSERT(!more);
    hlen = trim_zeros(hbuf, hlen);

    if (decpt != hdecpt) return decpt > hdecpt ? hi : lo;
    for (; digits < end; digits++) {
        if (*digits == '.') continue;
        c = *digits;
        h = i < hlen ? hbuf[i++] : '0';
        if (c != h) return c > h ? hi : lo;
    }
    if (i < hlen) return lo;
    return (m & 1) ? hi : lo;
}

double
ruby_strtod(const char *str, char **endptr)
{
    const char *s = str, *sig = NULL, *digits_end;
    int sign = 0, nz0 = 0, nsig = 0, trunc = 0, any = 0;
    int64_t int_sig = 0, frac_zeros = 0, adj = 0, exp = 0;
    uint64_t d = 0;
    double rv = 0, hi;

    errno = 0;
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) s++;
    if (*s == '-' || *s == '+') {
        sign = *s == '-';
        if (!*++s) goto ret0;
    }

    if (*s == '0' && (s[1] == 'x' || s[1] == 'X')) {
        rv = parse_hex_float(s + 2, &s);
        if (!s) goto ret0;
        goto ret;
    }

    if (*s == '0') {
        nz0 = 1;
        while (*++s == '0');
        if (!*s) goto ret;
    }
    for (; is_digit(*s); s++) {
        if (!sig) sig = s;
        int_sig++;
        if (nsig < 19) d = d * 10 + (*s - '0'), nsig++;
        else adj++, trunc |= *s != '0';
    }
    if (*s == '.') {
        if (!is_digit(*++s)) goto dig_done;
        for (; is_digit(*s); s++) {
            any = 1;
            if (!sig) {
                if (*s == '0') {
                    frac_zeros++;
                    adj--;
                    continue;
                }
                sig = s;
            }
            if (nsig < 19) d = d * 10 + (*s - '0'), nsig++, adj--;
            else trunc |= *s != '0';
        }
    }
  dig_done:
    digits_end = s;
    if (*s == 'e' || *s == 'E') {
        const char *e_pos = s;
        int esign = 0;
        if (!sig && !any && !nz0) goto ret0;
        s++;
        if (*s == '-' || *s == '+') esign = *s++ == '-';
        if (is_digit(*s)) {
            for (; is_digit(*s); s++) {
                if (exp < 100000000) exp = exp * 10 + (*s - '0');
            }
            if (esign) exp = -exp;
        }
        else {
            s = e_pos;
        }
    }
    if (!sig) {
        if (!any && !nz0) goto ret0;
        goto ret;
    }

    {
        int64_t p = adj + exp;
        if (p > 308) {
            rv = HUGE_VAL;
            errno = ERANGE;
            goto ret;
        }
        if (p < -343) {
            errno = ERANGE;
            goto ret;
        }
        rv = uscale_parse(d, (int)p);
        if (trunc) {
            hi = uscale_parse(d + 1, (int)p);
            if (hi != rv) {
                int64_t decpt = (int_sig ? int_sig : -frac_zeros) + exp;
                rv = parse_exact(sig, digits_end, decpt, rv, hi);
            }
        }
        if (rv == 0 || isinf(rv)) errno = ERANGE;
    }

  ret:
    if (endptr) *endptr = (char *)s;
    return sign ? -rv : rv;

  ret0:
    if (endptr) *endptr = (char *)str;
    return 0.0;
}
