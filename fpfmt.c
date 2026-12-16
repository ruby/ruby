/*
 * Copyright 2025 The Go Authors. All rights reserved.
 * Use of this source code is governed by a BSD-style
 * license that can be found in the LICENSE file.
 *
 * exact_digits, round_digits and parse_exact are adapted from Zig's
 * lib/std/fmt/fp.zig and lib/std/fmt/fp_bigint.zig
 * (https://codeberg.org/ziglang/zig), Copyright (c) Zig contributors,
 * under the MIT License. See LEGAL.
 */

#include "internal/bits.h"
#include "fpfmt_pow10.h"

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

/* log10_pow2(x) returns ⌊log₁₀ 2**x⌋ = ⌊x * log₁₀ 2⌋. */
static inline int
log10_pow2(int x)
{
    /* log₁₀ 2 ≈ 0.30102999566 ≈ 78913 / 2^18 */
    return floor_shift((int64_t)x * 78913, 18);
}

/* log2_pow10(x) returns ⌊log₂ 10**x⌋ = ⌊x * log₂ 10⌋. */
static inline int
log2_pow10(int x)
{
    /* log₂ 10 ≈ 3.32192809489 ≈ 108853 / 2^15 */
    return floor_shift((int64_t)x * 108853, 15);
}

/*
 * skewed computes the skewed footprint of m * 2**e,
 * which is ⌊log₁₀ 3/4 * 2**e⌋ = ⌊e*(log₁₀ 2)-(log₁₀ 4/3)⌋.
 */
static inline int
skewed(int e)
{
    return floor_shift((int64_t)e * 631305 - 261663, 21);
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
    size_t len;

    STATIC_ASSERT(bdigit_dbl_holds_uint64, sizeof(BDIGIT_DBL) >= sizeof(uint64_t));
    len = ruby_convert_to_decimals(buf + n, d);
    memset(buf, '0', n - len);
}

/*
 * unpack returns m, e such that d = m * 2**e.
 * The caller is expected to have handled 0, NaN, and ±Inf already.
 */
static uint64_t
unpack(double d, int *e)
{
    uint64_t b, m;
    int be;

    memcpy(&b, &d, sizeof(b));
    m = (b & ((UINT64_C(1) << 52) - 1)) << 11;
    be = (int)((b >> 52) & 0x7ff);
    if (be == 0) {
        int s = (int)nlz_int64(m);
        *e = -1085 - s;
        return m << s;
    }
    *e = be - 1 - 1085;
    return m | (UINT64_C(1) << 63);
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

static inline uint64_t un_floor(unrounded u) { return u >> 2; }
static inline uint64_t un_ceil(unrounded u) { return (u + 3) >> 2; }
static inline uint64_t un_round(unrounded u) { return (u + 1 + ((u >> 2) & 1)) >> 2; }

static inline unrounded
un_div(unrounded u, uint64_t d)
{
    return (u / d) | (u & 1) | (u % d != 0);
}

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
round_digits(char *buf, int len, int more, int n, int *decpt)
{
    int i, r, odd;

    if (n >= len) return len;
    if (n < 0) return 0;
    r = buf[n];
    for (i = n + 1; i < len && !more; i++) more = buf[i] != '0';
    odd = n > 0 && ((buf[n - 1] - '0') & 1);
    if (r > '5' || (r == '5' && (more || odd))) {
        for (i = n - 1; i >= 0 && buf[i] == '9'; i--);
        if (i < 0) {
            buf[0] = '1';
            ++*decpt;
            return 1;
        }
        buf[i]++;
        return i + 1;
    }
    return n;
}

static int
trim_zeros(const char *buf, int len)
{
    while (len > 0 && buf[len - 1] == '0') len--;
    return len;
}

static inline uint64_t
rotr64(uint64_t x, int s)
{
    return (x >> s) | (x << (64 - s));
}

/*
 * strip_zeros removes the trailing decimal zeros of x, which is not 0, and
 * returns how many it removed in *z. x is divisible by 10**k exactly when
 * x times the inverse of 5**k mod 2**64, rotated right by k, is at most
 * (2**64-1) / 10**k.
 */
static uint64_t
strip_zeros(uint64_t x, int *z)
{
    uint64_t d;

    *z = 0;
    if ((d = rotr64(x * UINT64_C(0xcccccccccccccccd), 1)) > UINT64_MAX / 10) return x;
    x = d, *z += 1;
    if ((d = rotr64(x * UINT64_C(0xc767074b22e90e21), 8)) <= UINT64_MAX / 100000000) x = d, *z += 8;
    if ((d = rotr64(x * UINT64_C(0xd288ce703afb7e91), 4)) <= UINT64_MAX / 10000) x = d, *z += 4;
    if ((d = rotr64(x * UINT64_C(0x8f5c28f5c28f5c29), 2)) <= UINT64_MAX / 100) x = d, *z += 2;
    if ((d = rotr64(x * UINT64_C(0xcccccccccccccccd), 1)) <= UINT64_MAX / 10) x = d, *z += 1;
    return x;
}

/*
 * shortest computes the shortest formatting of m * 2**e,
 * using as few digits as possible that will still round trip
 * back to the original double.
 */
static uint64_t
shortest(uint64_t m, int e, int *pp)
{
    const int min_exp = -1085;
    uint64_t min, max, dmin, dmax, d;
    int z = 11; /* extra zero bits at bottom of m; 11 for 53-bit m */
    int p, odd;

    if (m == UINT64_C(1) << 63 && e > min_exp) {
        p = -skewed(e + z);
        min = m - (UINT64_C(1) << (z - 2)); /* min = m - 1/4 * 2**(e+z) */
    }
    else {
        if (e < min_exp) z = 11 + (min_exp - e);
        p = -log10_pow2(e + z);
        min = m - (UINT64_C(1) << (z - 1)); /* min = m - 1/2 * 2**(e+z) */
    }
    max = m + (UINT64_C(1) << (z - 1)); /* max = m + 1/2 * 2**(e+z) */
    odd = (int)(m >> z) & 1;

    dmin = un_ceil(uscale(min, e, p) + odd);
    dmax = un_floor(uscale(max, e, p) - odd);

    d = dmax / 10;
    if (d * 10 >= dmin) {
        p--;
        if (d != 0) {
            int z;
            d = strip_zeros(d, &z);
            p -= z;
        }
    }
    else {
        d = dmin;
        if (d < dmax) d = un_round(uscale(m, e, p));
    }
    *pp = -p;
    return d;
}

int
ruby_dtoa(double d, int mode, int ndigits, int *decpt, int *sign, char *buf)
{
    uint64_t m, dd;
    int e, p, n, len, more;

    *sign = signbit(d) ? 1 : 0;
    if (d == 0) {
        buf[0] = '0';
        *decpt = 1;
        return 1;
    }
    m = unpack(d, &e);

    if (mode == 0) {
        double a = fabs(d);
        if (a < 9007199254740992.0 && (double)(uint64_t)a == a) {
            /* an integer below 2**53 is its own shortest form */
            dd = (uint64_t)a;
            len = count_digits(dd);
            put_digits(buf, len, dd);
            *decpt = len;
            return trim_zeros(buf, len);
        }
        dd = shortest(m, e, &p);
        len = count_digits(dd);
        put_digits(buf, len, dd);
        *decpt = len + p;
        return trim_zeros(buf, len);
    }

    if (mode == 2) {
        n = ndigits < 1 ? 1 : ndigits;
        if (n <= 18) {
            unrounded u;
            p = n - 1 - log10_pow2(e + 63);
            u = uscale(m, e, p);
            dd = un_round(u);
            if (dd >= uint64_pow10[n]) {
                dd = un_round(un_div(u, 10));
                p--;
            }
            goto fixed;
        }
    }
    else {
        int L = log10_pow2(e + 63);
        n = L + 2 + ndigits;
        if (n <= 18) {
            unrounded u;
            if (n < 1) n = 1;
            p = n - 1 - L;
            u = uscale(m, e, p);
            for (; p > ndigits && u > 1; p--) u = un_div(u, 10);
            p = ndigits;
            dd = un_round(u);
            if (dd == 0) {
                *decpt = -ndigits;
                return 0;
            }
            goto fixed;
        }
    }

    len = exact_digits(m >> 11, e + 11, buf, RUBY_DTOA_BUFSIZE, decpt, &more);
    if (mode == 3) {
        n = *decpt + ndigits;
        if (n < 0) {
            *decpt = -ndigits;
            return 0;
        }
    }
    len = round_digits(buf, len, more, n, decpt);
    if (len == 0) *decpt = -ndigits;
    return trim_zeros(buf, len);

  fixed:
    len = count_digits(dd);
    put_digits(buf, len, dd);
    *decpt = len - p;
    return trim_zeros(buf, len);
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
parse_exact(const char *digits, const char *end, long decpt, double lo, double hi)
{
    char hbuf[RUBY_DTOA_BUFSIZE];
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
    long int_sig = 0, frac_zeros = 0, adj = 0, exp = 0;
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
        long p = adj + exp;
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
                long decpt = (int_sig ? int_sig : -frac_zeros) + exp;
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
