#ifndef INTERNAL_RE_H                                    /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_RE_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header for Regexp.
 */
#include "ruby/internal/stdbool.h"     /* for bool */
#include "ruby/ruby.h"          /* for VALUE */
#include "ruby/re.h"            /* for struct RMatch and struct re_registers */

#define RREGEXP_INITIALIZED FL_USER5

struct rb_regexp_variant {
    struct rb_regexp_variant *next;
    struct re_pattern_buffer reg; /* cut to RB_REG_SIZE */
};

#define RMATCH_ONIG FL_USER1

static inline OnigPosition *
RMATCH_BEG_PTR(VALUE match)
{
    if (FL_TEST_RAW(match, RMATCH_ONIG)) {
        return RMATCH(match)->as.onig.beg;
    }
    else {
        return &RMATCH(match)->as.embed[0];
    }
}

static inline OnigPosition *
RMATCH_END_PTR(VALUE match)
{
    if (FL_TEST_RAW(match, RMATCH_ONIG)) {
        return RMATCH(match)->as.onig.end;
    }
    else {
        return &RMATCH(match)->as.embed[RMATCH(match)->num_regs];
    }
}

static inline rb_len_t
RMATCH_BEG(VALUE match, int i)
{
    return RMATCH_BEG_PTR(match)[i];
}

static inline rb_len_t
RMATCH_END(VALUE match, int i)
{
    return RMATCH_END_PTR(match)[i];
}

static inline int
RMATCH_NREGS(VALUE match)
{
    return RMATCH(match)->num_regs;
}

/* re.c */
VALUE rb_reg_s_alloc(VALUE klass);
VALUE rb_reg_compile(VALUE str, int options, const char *sourcefile, int sourceline);
VALUE rb_reg_check_preprocess(VALUE);
#if USE_ONIGAWARA
/* Matches found ahead of the others, for methods that go through them all. */
struct rb_reg_batch {
    int count;  /* how many there are, or -1 to search for each instead */
    int at;     /* the current one */
    int nregs;  /* the registers of each */
    int wait, next_wait; /* how many to search for after a failure */
    bool last;  /* there are no more after these */
    OnigPosition beg[32], end[32];
};

static inline void
rb_reg_batch_init(struct rb_reg_batch *batch)
{
    batch->count = batch->at = batch->nregs = batch->wait = batch->next_wait = 0;
    batch->last = false;
}

int rb_reg_batch_next(VALUE re, VALUE str, rb_len_t start, struct rb_reg_batch *batch, bool empty);
VALUE rb_reg_batch_match(VALUE re, VALUE subject, const struct rb_reg_batch *batch);
int rb_reg_onigawara_batch(regex_t *reg, VALUE str, rb_len_t start, OnigPosition *beg, OnigPosition *end, int n, bool empty);
#endif
struct rb_reg_search_cache {
    VALUE subject;
    VALUE bits;
    const void *reg;
    size_t size;
};
rb_len_t rb_reg_search0(VALUE, VALUE, rb_len_t, int, int, VALUE *, struct rb_reg_search_cache *);
VALUE rb_reg_match_data(VALUE re, VALUE str);
VALUE rb_reg_match_p(VALUE re, VALUE str, rb_len_t pos);
VALUE rb_reg_regsub_match(VALUE str, VALUE src, VALUE match);
VALUE rb_reg_init_copy(VALUE copy, VALUE re);
VALUE rb_match_init_copy(VALUE copy, VALUE orig);
/* MatchData transfer for the Ractor courier (ractor.c). */
void *rb_match_blob_dump(VALUE match, VALUE *regexp_out, VALUE *str_out, int *num_regs_out, bool release_source);
VALUE rb_match_blob_alloc(VALUE klass, int num_regs);
void rb_match_blob_load(VALUE match, VALUE regexp, VALUE str, int num_regs, const void *blob);
void rb_match_blob_free(void *blob);
bool rb_reg_start_with_p(VALUE re, VALUE str);
VALUE rb_reg_hash(VALUE re);
VALUE rb_reg_equal(VALUE re1, VALUE re2);
VALUE rb_backref_set_string(VALUE string, rb_len_t pos, rb_len_t len);
void rb_match_unbusy(VALUE);
int rb_match_count(VALUE match);
VALUE rb_reg_new_from_values(rb_len_t cnt, const VALUE *elements, int opt);
VALUE rb_reg_last_defined(VALUE match);

#define ARG_REG_OPTION_MASK \
    (ONIG_OPTION_IGNORECASE|ONIG_OPTION_MULTILINE|ONIG_OPTION_EXTEND)
#define ARG_ENCODING_FIXED    16
#define ARG_ENCODING_NONE     32

#ifndef USE_ONIGAWARA
# define USE_ONIGAWARA 0
#endif

/* The engine that compiles new Regexp objects (re_engine.c). */
typedef enum {
    RB_REGEXP_ENGINE_ONIGMO,
    RB_REGEXP_ENGINE_ONIGAWARA,
} rb_regexp_engine_t;

RUBY_SYMBOL_EXPORT_BEGIN
/* exported for ext/-test-/regexp */
rb_regexp_engine_t rb_reg_default_engine(void);
bool rb_reg_default_engine_set(rb_regexp_engine_t engine);
RUBY_SYMBOL_EXPORT_END

/*
 * A regexp for one call of the match function of rb_reg_onig_match. It has
 * only the members that RB_REG_SIZE covers, with RB_REG_SUBJECT_OPTION.
 * Onigawara locks str before an interrupt check may run other threads, so a
 * match without one needs no rb_ensure. The option also tells Onigawara that
 * str is not broken.
 */
struct rb_reg_subject {
    VALUE str;
    struct re_pattern_buffer reg;
};
#define RB_REG_SUBJECT_OPTION (ONIG_OPTION_MAXBIT << 1)
/* For rb_reg_onigawara_search: the result can be any place if there is a match. */
#define RB_REG_ANY_PLACE_OPTION (RB_REG_SUBJECT_OPTION << 1)

#define rb_reg_onigawara_engine_p() (rb_reg_default_engine() == RB_REGEXP_ENGINE_ONIGAWARA)

#endif /* INTERNAL_RE_H */
