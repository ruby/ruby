#include <ruby.h>
#include <ruby/re.h>
#include <ruby/onigmo.h>

static OnigPosition
search(regex_t *reg, VALUE str, struct re_registers *regs, void *args)
{
    const UChar *beg = (const UChar *)RSTRING_PTR(str);
    const UChar *end = beg + RSTRING_LEN(str);
    return onig_search(reg, beg, end, beg, end, regs, ONIG_OPTION_NONE);
}

static VALUE
reg_onig_search(VALUE self, VALUE re, VALUE str)
{
    struct re_registers regs;
    onig_region_init(&regs);
    OnigPosition pos = rb_reg_onig_match(re, str, search, NULL, &regs);
    onig_region_free(&regs, 0);
    return LONG2NUM((long)pos);
}

void
Init_onig_match(VALUE klass)
{
    rb_define_singleton_method(klass, "onig_search", reg_onig_search, 2);
}
