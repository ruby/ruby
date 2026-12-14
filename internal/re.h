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
#include "ruby/atomic.h"        /* for rb_atomic_t */
#include "ruby/encoding.h"      /* for rb_encoding */
#include "ruby/re.h"            /* for struct RMatch and struct re_registers */

#define RREGEXP_INITIALIZED FL_USER5

#ifdef USE_NARAKU
/* Each call of Naraku with a program counts in in_use, so that the fast compile an upgrade replaced is released
 * when none runs.  While more than one Ractor runs, one call at a time runs with a program. */
struct rb_reg_program_use {
    rb_atomic_t in_use;
    rb_atomic_t free_pending;
    /* The matchings that have held the program alone while more than one Ractor ran, which only they change. */
    unsigned int lent;
};

/* The largest size of a cache line among the CPUs (Apple Silicon). */
#define RB_REG_CACHE_LINE_SIZE 128

/*
 * Allocated at a multiple of RB_REG_CACHE_LINE_SIZE, so that use, which the matching holding the program changes, and
 * the rest, which the other matchings read, share no cache line with each other or with other memory.
 */
struct rb_regexp_variant {
    RUBY_ALIGNAS(RB_REG_CACHE_LINE_SIZE) struct rb_reg_program_use use;
    RUBY_ALIGNAS(RB_REG_CACHE_LINE_SIZE) struct rb_regexp_variant *next;
    struct re_pattern_buffer reg;
};
#else
struct rb_regexp_variant {
    struct rb_regexp_variant *next;
    struct re_pattern_buffer reg;
};
#endif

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

/* The switches of the patterns that the magic comment regexp_feature_set turns on, one bit for each. */
enum rb_reg_feature {
    RB_REG_FEATURE_CLASS_SETS = 1 << 0,
    RB_REG_FEATURE_STRING_ESCAPES = 1 << 1,
    RB_REG_FEATURE_UNICODE_CONSISTENT = 1 << 2,
    RB_REG_FEATURE_STRICT_ESCAPES = 1 << 3,
    RB_REG_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES = 1 << 4,
    RB_REG_FEATURE_STRICT_ASSERTION_QUANTIFIERS = 1 << 5,
    RB_REG_FEATURE_CHARACTER_NAMES = 1 << 6,
    RB_REG_FEATURE_POSSESSIVE_INTERVALS = 1 << 7,
    RB_REG_FEATURE_STRICT_CLASS_RANGES = 1 << 8,
};

/* re.c */
VALUE rb_reg_s_alloc(VALUE klass);
VALUE rb_reg_compile(VALUE str, int options, const char *sourcefile, int sourceline);
VALUE rb_reg_compile_with_feature_set(VALUE str, int options, unsigned int feature_set, const char *sourcefile, int sourceline);
/* The switches of the magic comment that re is compiled with, which are not in its options; 0 with Onigmo. */
unsigned int rb_reg_feature_set(VALUE re);
/* The switches of re as the names joined by commas, or nil for none, which Marshal keeps. */
VALUE rb_reg_feature_set_names(VALUE re);
/* Restores re from the source, the options and the feature set names of a regexp; an error of its program raises
 * when it matches, as with the regexp. */
VALUE rb_reg_init_str_with_feature_set_names(VALUE re, VALUE s, int options, VALUE names);
/* The settings of a regexp but its source, its options and its timeout, which the Ractor courier (ractor.c) carries. */
struct rb_reg_settings;
/* NULL if the engine has no such setting; rb_reg_settings_free() frees the result. */
struct rb_reg_settings *rb_reg_settings_dump(VALUE re);
void rb_reg_settings_free(struct rb_reg_settings *settings);
/* As rb_reg_init_str_with_feature_set_names with the settings, which it does not free. */
VALUE rb_reg_init_str_with_settings(VALUE re, VALUE s, int options, const struct rb_reg_settings *settings);
VALUE rb_reg_check_preprocess(VALUE);
rb_len_t rb_reg_search0(VALUE, VALUE, rb_len_t, int, int, VALUE *);
VALUE rb_reg_match_p(VALUE re, VALUE str, rb_len_t pos);
VALUE rb_reg_regsub_match(VALUE str, VALUE src, VALUE match);
VALUE rb_reg_init_copy(VALUE copy, VALUE re);
size_t rb_reg_memsize(VALUE re);
void rb_reg_free(VALUE re);
#ifdef USE_NARAKU
void rb_reg_encoding_cache_free(void *cache);
#endif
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

#ifdef USE_NARAKU
RUBY_SYMBOL_EXPORT_BEGIN
/* naraku_re.c */
typedef void rb_reg_literal_name_func(const char *name, long len, rb_encoding *enc, void *arg);
/* Parses the pattern of a regexp literal without compiling it, and returns nil or the RegexpError without raising it. */
VALUE rb_reg_check_literal(const char *s, long len, rb_encoding *enc, int options, unsigned int feature_set,
                           rb_reg_literal_name_func *name_func, void *arg,
                           long *error_offset, long *error_length);
/* A part of the text written in a regexp literal with interpolations. */
struct rb_reg_fragment {
    const char *ptr;
    long len;
    /* Otherwise, it goes on from the one before it. */
    bool after_interpolation;
};
/* Checks the text written in a regexp literal with interpolations only for the errors of the escapes and of mixed encodings, and returns nil or the RegexpError without raising it. */
VALUE rb_reg_check_fragments(const struct rb_reg_fragment *fragments, long num_fragments, rb_encoding *enc, int options,
                             unsigned int feature_set, long *error_index, long *error_offset, long *error_length);
/* Reads the value of the magic comment regexp_feature_set into *feature_set, or returns false if it is invalid. */
bool rb_reg_feature_set_parse(const char *s, long len, unsigned int *feature_set);
RUBY_SYMBOL_EXPORT_END
/* The bit of the option of toregexp for a regexp literal that interpolates only constants. */
#define RB_REG_CONSTANT_INTERPOLATION 0x100
#endif

#define ARG_REG_OPTION_MASK \
    (ONIG_OPTION_IGNORECASE|ONIG_OPTION_MULTILINE|ONIG_OPTION_EXTEND)
#define ARG_ENCODING_FIXED    16
#define ARG_ENCODING_NONE     32

#endif /* INTERNAL_RE_H */
