#include "ruby/internal/config.h"
#include <float.h>

#if SIZEOF_DOUBLE == 8 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && FLT_RADIX == 2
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
# include "missing/zmij/zmij.c"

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
