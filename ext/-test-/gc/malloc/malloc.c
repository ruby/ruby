#include "ruby.h"

static void *allocation;
static ID malloc_increase_id;
static ID malloc_limit_id;
static ID oldmalloc_limit_id;

static VALUE
gc_malloc_allocate(VALUE self, VALUE size)
{
    if (allocation) {
        rb_raise(rb_eRuntimeError, "an allocation is already being retained");
    }

    allocation = ruby_xmalloc(NUM2SIZET(size));
    return Qnil;
}

static VALUE
gc_malloc_deallocate(VALUE self)
{
    if (allocation) {
        ruby_xfree(allocation);
        allocation = NULL;
    }
    return Qnil;
}

static VALUE
gc_malloc_stat(ID id)
{
    return SIZET2NUM(rb_gc_stat(ID2SYM(id)));
}

static VALUE
gc_malloc_limit(VALUE self)
{
    return gc_malloc_stat(malloc_limit_id);
}

static VALUE
gc_malloc_measure_growth(VALUE self)
{
    /* Avoid Ruby allocations between reading the increase and starting GC,
     * since they would change the input to the growth calculation. */
    VALUE increase = gc_malloc_stat(malloc_increase_id);
    rb_gc_enable();
    rb_gc_start();
    VALUE limit = gc_malloc_stat(malloc_limit_id);

    return rb_ary_new_from_args(2, increase, limit);
}

static VALUE
gc_oldmalloc_limit(VALUE self)
{
    return gc_malloc_stat(oldmalloc_limit_id);
}

void
Init_malloc(void)
{
    VALUE mBug = rb_define_module("Bug");
    VALUE mGC = rb_define_module_under(mBug, "GC");
    VALUE mMalloc = rb_define_module_under(mGC, "Malloc");

    malloc_increase_id = rb_intern("malloc_increase_bytes");
    malloc_limit_id = rb_intern("malloc_increase_bytes_limit");
    oldmalloc_limit_id = rb_intern("oldmalloc_increase_bytes_limit");

    rb_define_singleton_method(mMalloc, "allocate", gc_malloc_allocate, 1);
    rb_define_singleton_method(mMalloc, "deallocate", gc_malloc_deallocate, 0);
    rb_define_singleton_method(mMalloc, "malloc_limit", gc_malloc_limit, 0);
    rb_define_singleton_method(mMalloc, "measure_growth", gc_malloc_measure_growth, 0);
    rb_define_singleton_method(mMalloc, "oldmalloc_limit", gc_oldmalloc_limit, 0);
}
