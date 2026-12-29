#include "ruby.h"

static VALUE
method_basic_definition_p(VALUE self, VALUE mod, VALUE mid)
{
    return rb_method_basic_definition_p(mod, rb_sym2id(mid)) ? Qtrue : Qfalse;
}

void
Init_basic_definition(VALUE mod)
{
    rb_define_module_function(mod, "basic_definition_p", method_basic_definition_p, 2);
}
