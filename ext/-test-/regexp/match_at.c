#include <ruby.h>
#include <ruby/re.h>
#include <ruby/onigmo.h>

static VALUE
regs_to_ary(rb_len_t ret, struct re_registers *regs)
{
    VALUE ary = rb_ary_new();
    if (ret >= 0) {
        for (int i = 0; i < regs->num_regs; i++) {
            rb_ary_push(ary, regs->beg[i] < 0 ? Qnil :
                        rb_assoc_new(LONG2NUM((long)regs->beg[i]), LONG2NUM((long)regs->end[i])));
        }
    }
    return rb_assoc_new(LONG2NUM((long)ret), ary);
}

static VALUE
reg_match_at(VALUE self, VALUE re, VALUE str, VALUE beg, VALUE pos)
{
    struct re_registers regs;
    onig_region_init(&regs);
    rb_len_t ret = rb_reg_match_at(re, str, NUM2LONG(beg), NUM2LONG(pos), &regs);
    VALUE result = regs_to_ary(ret, &regs);
    onig_region_free(&regs, 0);
    return result;
}

static VALUE
reg_search_from(VALUE self, VALUE re, VALUE str, VALUE beg, VALUE pos)
{
    struct re_registers regs;
    onig_region_init(&regs);
    rb_len_t ret = rb_reg_search_from(re, str, NUM2LONG(beg), NUM2LONG(pos), &regs);
    VALUE result = regs_to_ary(ret, &regs);
    onig_region_free(&regs, 0);
    return result;
}

void
Init_match_at(VALUE klass)
{
    rb_define_singleton_method(klass, "match_at", reg_match_at, 4);
    rb_define_singleton_method(klass, "search_from", reg_search_from, 4);
}
