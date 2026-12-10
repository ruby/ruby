#include "ruby/internal/config.h"
#include <float.h>

#if SIZEOF_DOUBLE == 8 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && FLT_RADIX == 2
# include <math.h>
# include "internal/bignum.h"
# include "internal/util.h"
/* The vendor translation unit defines its own uint128_t. */
# undef uint128_t
/* C99 headers need not define these C11 constants. */
# ifndef DBL_DECIMAL_DIG
#  define DBL_DECIMAL_DIG 17
# endif
# ifndef FLT_DECIMAL_DIG
#  define FLT_DECIMAL_DIG 9
# endif
# ifndef __has_include
#  define __has_include(header) 0
# endif
# include "internal/zmij.h"
# ifndef ZMIJ_RUBY_PRECISION
#  define ZMIJ_RUBY_PRECISION 1
# endif
# include "missing/zmij/zmij.c"

static inline char *
integer_digits(double magnitude, int max_digits, char buffer[17], int *decpt, char **end,
               bool check_midpoint)
{
    if (sizeof(BDIGIT_DBL) < sizeof(uint64_t) ||
        !(magnitude >= 1.0 && magnitude < (double)(UINT64_C(1) << DBL_MANT_DIG))) {
        return NULL;
    }
    uint64_t integer = (uint64_t)magnitude;
    if ((double)integer != magnitude) return NULL;

    char *last = buffer + 17;
    *decpt = (int)ruby_convert_to_decimals(last, integer);
    char *first = last - *decpt;
    while (last[-1] == '0') --last;

    if (last - first > max_digits) {
        char *cut = first + max_digits;
        /* dtoa can keep trailing zeros at a tie. With at most DBL_DIG - 1
         * input digits, its quick-path error bound is below one integer unit,
         * so only an exact midpoint needs its rounding. For larger integers
         * even adjacent values can be inside the same midpoint window. */
        if (check_midpoint && (*decpt >= DBL_DIG || (*cut == '5' && cut + 1 == last))) {
            return NULL;
        }
        /* The last digit is nonzero, so a 5 followed by any digits exceeds a tie. */
        bool round_up = *cut > '5' ||
            (*cut == '5' && (cut + 1 < last || ((cut[-1] - '0') & 1)));
        last = cut;
        if (round_up) {
            while (last > first && last[-1] == '9') --last;
            if (last == first) {
                *last++ = '1';
                ++*decpt;
            }
            else {
                ++last[-1];
            }
        }
        while (last[-1] == '0') --last;
    }
    *end = last;
    return first;
}

RUBY_FUNC_EXPORTED char *
ruby_zmij_integer_digits(double magnitude, int max_digits, char buffer[17], int *decpt, char **end)
{
    return integer_digits(magnitude, max_digits, buffer, decpt, end, false);
}

char *
ruby_zmij_sprintf_integer_digits(double magnitude, int max_digits, char buffer[17], int *decpt, char **end)
{
    return integer_digits(magnitude, max_digits, buffer, decpt, end, true);
}

/* Return the shortest digit span for a finite binary64 in caller-owned storage. */
RUBY_FUNC_EXPORTED char *
ruby_zmij_shortest_digits(double value, char buffer[17], int *decpt, int *sign, char **end)
{
    uint64_t bits = double_to_bits(value);
    uint64_t fraction = double_get_sig(bits);
    int exponent = (int)double_get_exp(bits);
    *sign = double_is_negative(bits);

    if (!exponent && !fraction) {
        buffer[0] = '0';
        *decpt = 1;
        *end = buffer + 1;
        return buffer;
    }

    char *integer = ruby_zmij_integer_digits(fabs(value), 17, buffer, decpt, end);
    if (integer) return integer;

    const zmij_data *data = &static_data;
    to_decimal_result dec = exponent
        ? to_decimal_double(fraction | double_implicit_bit, exponent, fraction != 0, data)
        : to_decimal_double(fraction, 1, true, data);
    dec_digits_double digits = to_digits_double(dec.sig, data);
    memcpy(buffer, &digits.digits, 16);
    if (dec.has_last_digit) {
        buffer[16] = (char)('0' + dec.last_digit);
        *end = buffer + 17;
    }
    else {
        *end = buffer + digits.num_digits;
    }

    /* The first 16 positions hold dec.sig, padded on the left. The units
     * position of the optional seventeenth digit has exponent dec.exp. */
    char *first = buffer;
    while (*first == '0') ++first;
    *decpt = dec.exp + 17 - (int)(first - buffer);
    return first;
}
#endif
