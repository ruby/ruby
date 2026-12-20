#include "ruby.h"
#include "internal/string.h"

static VALUE
bug_str_capacity(VALUE klass, VALUE str)
{
    if (!STR_EMBED_P(str) && STR_SHARED_P(str)) {
        return INT2FIX(0);
    }

    return LONG2FIX(rb_str_capacity(str));
}

static VALUE
bug_str_new_shared(VALUE klass, VALUE str)
{
    return rb_str_new_shared(str);
}

static VALUE
bug_str_tmp_frozen_acquire_release(VALUE klass, VALUE str)
{
    VALUE tmp = rb_str_tmp_frozen_acquire(str);
    rb_str_tmp_frozen_release(str, tmp);
    return str;
}

static VALUE
bug_str_no_gvl_safe_acquire_release(VALUE klass, VALUE str)
{
    VALUE tmp = rb_str_no_gvl_safe_acquire(str);
    rb_str_no_gvl_safe_release(str, tmp);
    return str;
}

static VALUE
bug_str_no_gvl_safe_acquire_embedded_p(VALUE klass, VALUE str)
{
    VALUE tmp = rb_str_no_gvl_safe_acquire(str);
    bool embedded = STR_EMBED_P(tmp) ||
        (STR_SHARED_P(tmp) && STR_EMBED_P(RSTRING(tmp)->as.heap.aux.shared));
    rb_str_no_gvl_safe_release(str, tmp);
    return embedded ? Qtrue : Qfalse;
}

static VALUE
bug_str_no_gvl_safe_acquire_terminated_p(VALUE klass, VALUE str)
{
    VALUE tmp = rb_str_no_gvl_safe_acquire(str);
    int termlen = rb_enc_mbminlen(rb_enc_get(str));
    const char *end = RSTRING_PTR(tmp) + RSTRING_LEN(tmp);
    bool terminated = true;
    for (int i = 0; i < termlen; i++) {
        if (end[i] != '\0') terminated = false;
    }
    rb_str_no_gvl_safe_release(str, tmp);
    return terminated ? Qtrue : Qfalse;
}

void
Init_string_capacity(VALUE klass)
{
    rb_define_singleton_method(klass, "capacity", bug_str_capacity, 1);
    rb_define_singleton_method(klass, "rb_str_new_shared", bug_str_new_shared, 1);
    rb_define_singleton_method(klass, "tmp_frozen_acquire_release", bug_str_tmp_frozen_acquire_release, 1);
    rb_define_singleton_method(klass, "no_gvl_safe_acquire_release", bug_str_no_gvl_safe_acquire_release, 1);
    rb_define_singleton_method(klass, "no_gvl_safe_acquire_embedded?", bug_str_no_gvl_safe_acquire_embedded_p, 1);
    rb_define_singleton_method(klass, "no_gvl_safe_acquire_terminated?", bug_str_no_gvl_safe_acquire_terminated_p, 1);
}
