#include "ruby.h"
#include "ruby/encoding.h"

static VALUE
bug_memsearch(VALUE self, VALUE query)
{
    const char  *x = RSTRING_PTR(query);
    rb_len_t     m = RSTRING_LEN(query);
    const char  *y = RSTRING_PTR(self);
    rb_len_t     n = RSTRING_LEN(self);
    rb_encoding *e = rb_enc_get(self);
    rb_len_t     r = rb_memsearch(x, m, y, n, e);

    return LEN2NUM(r);
}

void
Init_string_memsearch(VALUE klass)
{
    rb_define_method(klass, "memsearch", bug_memsearch, 1);
}
