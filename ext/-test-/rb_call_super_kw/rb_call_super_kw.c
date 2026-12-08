#include <ruby.h>

static VALUE
rb_call_super_kw_m(int argc, VALUE *argv, VALUE self)
{
    return rb_call_super_kw(argc, argv, RB_PASS_CALLED_KEYWORDS);
}

static VALUE
rb_call_super_kw_in_block(RB_BLOCK_CALL_FUNC_ARGLIST(yielded_arg, callback_arg))
{
    return rb_call_super_kw(0, NULL, RB_NO_KEYWORDS);
}

// Like `def in_instance_exec(new_self) = new_self.instance_exec { super() }`
static VALUE
rb_call_super_kw_in_instance_exec(VALUE self, VALUE new_self)
{
    return rb_block_call(new_self, rb_intern("instance_exec"), 0, NULL, rb_call_super_kw_in_block, Qnil);
}

void
Init_rb_call_super_kw(void)
{
    VALUE module = rb_define_module("Bug");
    module = rb_define_module_under(module, "RbCallSuperKw");
    rb_define_method(module, "m", rb_call_super_kw_m, -1);
    rb_define_method(module, "in_instance_exec", rb_call_super_kw_in_instance_exec, 1);
}
