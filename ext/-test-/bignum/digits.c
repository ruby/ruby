#include "internal/bignum.h"

/* Bug::Bignum.digits_gmp / _pow2 / _chunks / _simple / _dc / _dcc (num, base): the digits of the
 * positive Integer num in base (an Integer, 2 or more) by one way, nil if it does not apply
 * to the base. */

static VALUE
big(VALUE x)
{
    if (FIXNUM_P(x))
        return rb_int2big(FIX2LONG(x));
    if (RB_TYPE_P(x, T_BIGNUM))
        return x;
    rb_raise(rb_eTypeError, "can't convert %s to Bignum",
            rb_obj_classname(x));
}

static VALUE
check_base(VALUE base)
{
    base = rb_to_int(base);
    if (RB_TYPE_P(base, T_BIGNUM))
        base = rb_big_norm(base);
    if (RB_TYPE_P(base, T_BIGNUM) ? BIGNUM_NEGATIVE_P(base) : FIX2LONG(base) < 2)
        rb_raise(rb_eArgError, "invalid radix");
    return base;
}

static VALUE
check_num(VALUE num)
{
    num = rb_to_int(num);
    if (FIXNUM_P(num) ? FIX2LONG(num) <= 0 : BIGNUM_NEGATIVE_P(num))
        rb_raise(rb_eArgError, "not a positive number");
    return big(num);
}

#define DIGITS_WAY(name) \
    static VALUE \
    digits_##name(VALUE klass, VALUE num, VALUE base) \
    { \
        return rb_big_digits_##name(check_num(num), check_base(base)); \
    }

#if USE_GMP
DIGITS_WAY(gmp)
#else
#define digits_gmp rb_f_notimplement
#endif
DIGITS_WAY(pow2)
DIGITS_WAY(chunks)
DIGITS_WAY(simple)
DIGITS_WAY(dc)
DIGITS_WAY(dcc)

void
Init_digits(VALUE klass)
{
    rb_define_singleton_method(klass, "digits_gmp", digits_gmp, 2);
    rb_define_singleton_method(klass, "digits_pow2", digits_pow2, 2);
    rb_define_singleton_method(klass, "digits_chunks", digits_chunks, 2);
    rb_define_singleton_method(klass, "digits_simple", digits_simple, 2);
    rb_define_singleton_method(klass, "digits_dc", digits_dc, 2);
    rb_define_singleton_method(klass, "digits_dcc", digits_dcc, 2);
}
