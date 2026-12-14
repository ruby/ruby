#include <ruby.h>

static VALUE
usr_dumper(VALUE self)
{
    return self;
}

static VALUE
usr_loader(VALUE self, VALUE m)
{
    VALUE val = rb_ivar_get(m, rb_intern("@value"));
    *(int *)DATA_PTR(self) = NUM2INT(val);
    return self;
}

static VALUE
compat_mload(VALUE self, VALUE data)
{
    rb_ivar_set(self, rb_intern("@value"), data);
    return self;
}

static const rb_data_type_t compat_hash_type = {
    "CompatHash",
    {0},
    0, 0,
    RUBY_TYPED_WB_PROTECTED,
};

static VALUE
compat_hash_alloc(VALUE klass)
{
    return TypedData_Wrap_Struct(klass, &compat_hash_type, NULL);
}

static VALUE
compat_hash_dumper(VALUE self)
{
    VALUE hash = rb_hash_new();
    rb_hash_aset(hash, ID2SYM(rb_intern("k")), INT2FIX(1));
    return hash;
}

static VALUE
compat_hash_loader(VALUE self, VALUE hash)
{
    return self;
}

void
Init_compat(void)
{
    VALUE mMarshal = rb_path2class("Bug::Marshal");
    VALUE newclass = rb_const_get(mMarshal, rb_intern("UsrMarshal"));
    VALUE oldclass = rb_define_class_under(newclass, "compat", rb_cObject);

    rb_define_method(oldclass, "marshal_load", compat_mload, 1);
    rb_marshal_define_compat(newclass, oldclass, usr_dumper, usr_loader);

    VALUE compat_hash = rb_define_class_under(mMarshal, "CompatHash", rb_cObject);
    rb_define_alloc_func(compat_hash, compat_hash_alloc);
    rb_marshal_define_compat(compat_hash, rb_cHash, compat_hash_dumper, compat_hash_loader);
}
