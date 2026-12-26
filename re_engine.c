// Glue between Regexp (re.c) and the regexp engines: Onigmo and Onigawara. Selecting the engine and calling into Rust happen here.

#include "internal.h"
#include "internal/re.h"
#include "ruby/encoding.h"

#ifndef RB_DEFAULT_REGEXP_ENGINE
# define RB_DEFAULT_REGEXP_ENGINE RB_REGEXP_ENGINE_ONIGMO
#endif

#if USE_ONIGAWARA
# include "internal/onigawara.h"
#endif

static rb_regexp_engine_t default_engine = RB_DEFAULT_REGEXP_ENGINE;

rb_regexp_engine_t
rb_reg_default_engine(void)
{
    return default_engine;
}

/* Returns false when +engine+ is not built into this ruby. */
bool
rb_reg_default_engine_set(rb_regexp_engine_t engine)
{
    switch (engine) {
      case RB_REGEXP_ENGINE_ONIGMO:
        break;
      case RB_REGEXP_ENGINE_ONIGAWARA:
#if USE_ONIGAWARA
        if (rb_onigawara_abi_version() != RB_ONIGAWARA_ABI_VERSION) {
            rb_bug("regexp engine ABI mismatch: %u != %u",
                   rb_onigawara_abi_version(), RB_ONIGAWARA_ABI_VERSION);
        }
        rb_onigawara_init(ONIG_ENCODING_ASCII, rb_utf8_encoding());
        break;
#else
        return false;
#endif
      default:
        return false;
    }
    default_engine = engine;
    return true;
}

#if USE_ONIGAWARA
#include "hrtime.h"
#include "regint.h"
#include "vm_core.h"

#define ONIGAWARA_HANDLE(reg) ((rb_onigawara_t *)(reg)->reserved1)

NORETURN(static void onigawara_panicked(void));

static void
onigawara_panicked(void)
{
    char msg[256] = "";
    rb_onigawara_take_panic_message(msg, sizeof(msg));
#if RUBY_DEBUG
    rb_bug("regexp engine panic: %s", msg);
#else
    rb_raise(rb_eRegexpError, "[BUG] regexp engine panic: %s", msg);
#endif
}

/* Passes warnings collected while compiling to rb_reg_warn, as onig_syntax_warn does. */
static void
emit_warnings(VALUE *kept, unsigned char *warnings, size_t len, const char *sourcefile, int sourceline)
{
    for (size_t i = 0; i < len; i += strlen((char *)warnings + i) + 1) {
        rb_reg_warn(kept, sourcefile, sourceline, (char *)warnings + i);
    }
}

/*
 * The lowest machine stack address the recursion of the Rust parser and
 * compiler may reach, with room left for the C frames around it and for
 * Ruby's own overflow handling. 0 disables the check.
 */
static uintptr_t
onigawara_stack_limit(void)
{
#if defined(STACK_GROW_DIRECTION) && STACK_GROW_DIRECTION < 0
    const rb_execution_context_t *ec = GET_EC();
    uintptr_t start = (uintptr_t)ec->machine.stack_start;
    size_t size = ec->machine.stack_maxsize;
    /* Room for one level of recursion between two checks and the leaf calls
     * below it. SystemStackError is raised after the engine has returned. */
    const size_t margin = 16 * 1024;
    if (!start || size < 4 * margin) return 0;
    return start - size + margin;
#else
    return 0;
#endif
}

/*
 * Called at the top of onig_compile_ruby. Compiles with Onigawara when
 * it is the default and the pattern uses the Ruby syntax and case folding,
 * filling the regex_t header. Returns false to let Onigmo compile.
 */
int
rb_reg_onigawara_compile_hook(regex_t *reg, const UChar *pattern, const UChar *pattern_end,
                         OnigErrorInfo *einfo, const char *sourcefile, int sourceline,
                         VALUE *warnings, int *result)
{
    if (!rb_reg_onigawara_engine_p()) return 0;
    if (reg->syntax != ONIG_SYNTAX_RUBY || reg->case_fold_flag != ONIGENC_CASE_FOLD_DEFAULT) return 0;

    rb_onigawara_t *h;
    struct rb_regexp_compile_result res;
    int flags = RB_REGEXP_WARN_ENABLED | (RTEST(ruby_verbose) ? RB_REGEXP_WARN_VERBOSE : 0);
    int r = rb_onigawara_compile(pattern, pattern_end - pattern, reg->options, reg->enc, flags,
                                   onigawara_stack_limit(), &h, &res);

    if (r == 0) {
        struct rb_onigawara_header hd;
        rb_onigawara_header(h, &hd);
        reg->options = hd.options;
        reg->num_mem = hd.num_mem;
        reg->case_fold_flag = hd.case_fold_flag;
        reg->reserved1 = (int *)h;
    }
    else if (r != RB_REGEXP_PANICKED && einfo && res.has_par) {
        einfo->enc = reg->enc;
        einfo->par = (UChar *)pattern + res.par_off;
        einfo->par_end = einfo->par + res.par_len;
    }

    /* Ruby code runs from here on: Warning.warn may raise. */
    if (res.warnings_len) {
        unsigned char *w = res.warnings;
        size_t wl = res.warnings_len;
        VALUE buf = rb_str_new((const char *)w, (long)wl);
        rb_onigawara_free_bytes(w, wl);
        /* the exceptions below skip the caller, which would emit the kept ones */
        bool raises = r == RB_REGEXP_PANICKED || r == RB_REGEXP_STACK_OVERFLOW;
        emit_warnings(raises ? NULL : warnings, (unsigned char *)RSTRING_PTR(buf), wl, sourcefile, sourceline);
        RB_GC_GUARD(buf);
    }
    if (r == RB_REGEXP_PANICKED) onigawara_panicked();
    if (r == RB_REGEXP_STACK_OVERFLOW) rb_raise(rb_eSysStackError, "stack level too deep");

    *result = r;
    return 1;
}

struct onigawara_check_data {
    regex_t *reg;
    rb_hrtime_t end_time;
    int state;
};

/* CHECK_INTERRUPT_IN_MATCH_AT for Onigawara: never longjmps. */
static int
onigawara_check(void *data)
{
    struct onigawara_check_data *d = data;
    if (rb_reg_timeout_p(d->reg, &d->end_time)) return ONIGERR_TIMEOUT;
    d->state = rb_reg_check_ints();
    return d->state ? RB_REGEXP_INTERRUPTED : 0;
}

/* Onigawara has returned; now it is safe to longjmp. */
static OnigPosition
onigawara_result(OnigPosition r, struct onigawara_check_data *d)
{
    if (r == RB_REGEXP_INTERRUPTED) rb_jump_tag(d->state);
    if (r == RB_REGEXP_PANICKED) onigawara_panicked();
    return r;
}

OnigPosition
rb_reg_onigawara_search(regex_t *reg, const UChar *str, const UChar *end, const UChar *global_pos,
                   const UChar *start, const UChar *range, OnigRegion *region, OnigOptionType option,
                   struct rb_reg_search_cache *cache)
{
    if (region) {
        int r = onig_region_resize(region, reg->num_mem + 1);
        if (r) return r;
        onig_region_clear(region);
    }
    VALUE bits = cache ? cache->bits : 0;
    if (bits) cache->size = (size_t)RSTRING_LEN(bits);
    struct onigawara_check_data d = { reg, 0, 0 };
    OnigPosition r = rb_onigawara_search(ONIGAWARA_HANDLE(reg), str, end - str,
                                           global_pos - str, start - str, range - str,
                                           region ? region->beg : NULL, region ? region->end : NULL,
                                           region ? region->num_regs : 0, option, onigawara_check, &d,
                                           bits ? (unsigned char *)RSTRING_PTR(bits) : NULL,
                                           cache ? &cache->size : NULL, 0);
    RB_GC_GUARD(bits);
    return onigawara_result(r, &d);
}

/* A bounded search without interrupts, encoding callbacks or Ruby allocations. */
OnigPosition
rb_reg_onigawara_try(regex_t *reg, VALUE str, rb_len_t pos, OnigRegion *region)
{
    int n = region ? region->num_regs : 0;
    rb_len_t len = RSTRING_LEN(str);
    OnigPosition r = rb_onigawara_search(ONIGAWARA_HANDLE(reg), (const UChar *)RSTRING_PTR(str), len,
                                         pos, pos, len, region ? region->beg : NULL, region ? region->end : NULL,
                                         n, 0, NULL, NULL, NULL, NULL, 2);
    if (r == RB_REGEXP_PANICKED) onigawara_panicked();
    return r;
}

static OnigPosition
search_batch(regex_t *reg, VALUE str, OnigRegion *region, void *arg)
{
    if (!RB_REG_ONIGAWARA_P(reg) || reg->num_mem) return 0;
    const rb_len_t start = *(rb_len_t *)arg;
    const rb_len_t len = RSTRING_LEN(str);
    OnigPosition count = rb_onigawara_search(ONIGAWARA_HANDLE(reg), (const UChar *)RSTRING_PTR(str), len,
                                             start, start, len, region->beg, region->end, region->allocated,
                                             0, NULL, NULL, NULL, NULL, 1);
    if (count == RB_REGEXP_PANICKED) onigawara_panicked();
    return count;
}

int
rb_reg_search_batch(VALUE re, VALUE str, rb_len_t start, struct rb_reg_batch *batch)
{
    if ((rb_reg_options(re) & ARG_ENCODING_NONE) || !RB_REG_ONIGAWARA_P(RREGEXP_PTR(re)) ||
        RREGEXP_PTR(re)->num_mem) {
        return 0;
    }
    OnigRegion region = {
        .allocated = numberof(batch->beg),
        .beg = batch->beg,
        .end = batch->end,
    };
    return (int)rb_reg_onig_match(re, str, search_batch, &start, &region);
}

OnigPosition
rb_reg_onigawara_match(regex_t *reg, const UChar *str, const UChar *end, const UChar *at,
                  OnigRegion *region, OnigOptionType option)
{
    struct onigawara_check_data d = { reg, 0, 0 };
    OnigPosition r = rb_onigawara_match(ONIGAWARA_HANDLE(reg), str, end - str, at - str,
                                          region ? region->beg : NULL, region ? region->end : NULL,
                                          region ? region->num_regs : 0, option, onigawara_check, &d);
    return onigawara_result(r, &d);
}

void
rb_reg_onigawara_free_body(regex_t *reg)
{
    rb_onigawara_free(ONIGAWARA_HANDLE(reg));
    reg->reserved1 = NULL;
}

size_t
rb_reg_onigawara_memsize(const regex_t *reg)
{
    return sizeof(regex_t) + rb_onigawara_memsize(ONIGAWARA_HANDLE(reg));
}

int
rb_reg_onigawara_copy_body(regex_t *nreg, const regex_t *oreg)
{
    *nreg = *oreg;
    nreg->reserved1 = (int *)rb_onigawara_copy(ONIGAWARA_HANDLE(oreg));
    return 0;
}

int
rb_reg_onigawara_linear_time_p(const regex_t *reg)
{
    return rb_onigawara_linear_time_p(ONIGAWARA_HANDLE(reg));
}

int
rb_reg_onigawara_number_of_names(const regex_t *reg)
{
    return (int)rb_onigawara_name_count(ONIGAWARA_HANDLE(reg));
}

int
rb_reg_onigawara_foreach_name(regex_t *reg, int (*func)(const UChar *, const UChar *, int, int *, regex_t *, void *),
                         void *arg)
{
    size_t n = rb_onigawara_name_count(ONIGAWARA_HANDLE(reg));
    for (size_t i = 0; i < n; i++) {
        const unsigned char *name;
        size_t len;
        int ngroups;
        const int *groups;
        if (!rb_onigawara_name_at(ONIGAWARA_HANDLE(reg), i, &name, &len, &ngroups, &groups)) break;
        int r = func(name, name + len, ngroups, (int *)groups, reg, arg);
        if (r != 0) return r;
    }
    return 0;
}

int
rb_reg_onigawara_name_to_group_numbers(regex_t *reg, const UChar *name, const UChar *name_end, int **nums)
{
    const int *groups;
    int n = rb_onigawara_name_find(ONIGAWARA_HANDLE(reg), name, name_end - name, &groups);
    if (n == 0) return ONIGERR_UNDEFINED_NAME_REFERENCE;
    *nums = (int *)groups;
    return n;
}
#endif
