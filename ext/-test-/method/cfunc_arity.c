#include "ruby.h"

/*
 * C methods with fixed arities 0 through 8 that return their arguments as an
 * array. 8 covers the integer argument registers of both the SysV x86-64 ABI
 * (6) and AAPCS64 (8). Since self is passed first, arities 5 and 7 are the
 * last that fit in registers on each platform, and arity 8 passes an argument
 * on the stack on both.
 */

static VALUE cfunc_arity0(VALUE self) { return rb_ary_new_from_args(0); }
static VALUE cfunc_arity1(VALUE self, VALUE a1) { return rb_ary_new_from_args(1, a1); }
static VALUE cfunc_arity2(VALUE self, VALUE a1, VALUE a2) { return rb_ary_new_from_args(2, a1, a2); }
static VALUE cfunc_arity3(VALUE self, VALUE a1, VALUE a2, VALUE a3) { return rb_ary_new_from_args(3, a1, a2, a3); }
static VALUE cfunc_arity4(VALUE self, VALUE a1, VALUE a2, VALUE a3, VALUE a4) { return rb_ary_new_from_args(4, a1, a2, a3, a4); }
static VALUE cfunc_arity5(VALUE self, VALUE a1, VALUE a2, VALUE a3, VALUE a4, VALUE a5) { return rb_ary_new_from_args(5, a1, a2, a3, a4, a5); }
static VALUE cfunc_arity6(VALUE self, VALUE a1, VALUE a2, VALUE a3, VALUE a4, VALUE a5, VALUE a6) { return rb_ary_new_from_args(6, a1, a2, a3, a4, a5, a6); }
static VALUE cfunc_arity7(VALUE self, VALUE a1, VALUE a2, VALUE a3, VALUE a4, VALUE a5, VALUE a6, VALUE a7) { return rb_ary_new_from_args(7, a1, a2, a3, a4, a5, a6, a7); }
static VALUE cfunc_arity8(VALUE self, VALUE a1, VALUE a2, VALUE a3, VALUE a4, VALUE a5, VALUE a6, VALUE a7, VALUE a8) { return rb_ary_new_from_args(8, a1, a2, a3, a4, a5, a6, a7, a8); }

void
Init_cfunc_arity(VALUE mod)
{
    rb_define_module_function(mod, "cfunc_arity0", cfunc_arity0, 0);
    rb_define_module_function(mod, "cfunc_arity1", cfunc_arity1, 1);
    rb_define_module_function(mod, "cfunc_arity2", cfunc_arity2, 2);
    rb_define_module_function(mod, "cfunc_arity3", cfunc_arity3, 3);
    rb_define_module_function(mod, "cfunc_arity4", cfunc_arity4, 4);
    rb_define_module_function(mod, "cfunc_arity5", cfunc_arity5, 5);
    rb_define_module_function(mod, "cfunc_arity6", cfunc_arity6, 6);
    rb_define_module_function(mod, "cfunc_arity7", cfunc_arity7, 7);
    rb_define_module_function(mod, "cfunc_arity8", cfunc_arity8, 8);
}
