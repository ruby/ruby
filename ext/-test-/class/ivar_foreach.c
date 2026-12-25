#include <ruby/ruby.h>

static int
ivar_foreach_i(ID name, VALUE val, st_data_t arg)
{
    rb_ary_push((VALUE)arg, rb_assoc_new(ID2SYM(name), val));
    return ST_CONTINUE;
}

static VALUE
ivar_foreach(VALUE self, VALUE obj)
{
    VALUE ary = rb_ary_new();
    rb_ivar_foreach(obj, ivar_foreach_i, (st_data_t)ary);
    return ary;
}

void
Init_ivar_foreach(VALUE klass)
{
    rb_ext_ractor_safe(true);
    rb_define_singleton_method(klass, "ivar_foreach", ivar_foreach, 1);
}
