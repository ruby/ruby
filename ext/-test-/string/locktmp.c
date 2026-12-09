#include "ruby.h"

static VALUE
bug_str_s_locktmp(VALUE klass, VALUE str)
{
    return rb_str_locktmp(str);
}

static VALUE
bug_str_s_unlocktmp(VALUE klass, VALUE str)
{
    return rb_str_unlocktmp(str);
}

void
Init_string_locktmp(VALUE klass)
{
    rb_define_singleton_method(klass, "locktmp", bug_str_s_locktmp, 1);
    rb_define_singleton_method(klass, "unlocktmp", bug_str_s_unlocktmp, 1);
}
