/**********************************************************************

  naraku_re.c -

  $Author$
  created at: Mon Aug  9 18:24:49 JST 1993

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

#include "re_common.c"
#include "internal/naraku_re.h"
#include "internal/numeric.h"
#include "naraku_onigmo_xcheck.h"
#include "vm_sync.h"

#include <naraku/engine.h>
#include <naraku/syntax.h>

struct reg_resources {
    nk_pattern_limits_t pattern_limits;
    /* The timeout is timelimit, not in it. */
    nk_match_limits_t match_limits;
    nk_match_options_t match_options;
    bool no_backtrack;
    bool must_be_memoizable;
};

/*
 * The regexps that share a pattern and a program, the last of which frees them.  Allocated at a multiple of
 * RB_REG_CACHE_LINE_SIZE, so that use, which the matching holding the program changes, shares no cache line with
 * other memory.
 */
struct reg_shared {
    RUBY_ALIGNAS(RB_REG_CACHE_LINE_SIZE) rb_atomic_t count;
    /* Whether this is the head of a struct reg_literal. */
    bool literal;
    struct rb_reg_program_use use;
};

/* Freed with reg_line_free(); a platform without an aligned allocation gets malloc(), as only the speed of the
 * matchings of Ractors depends on the alignment. */
static void *
reg_line_malloc(size_t size)
{
    size = (size + RB_REG_CACHE_LINE_SIZE - 1) & ~(size_t)(RB_REG_CACHE_LINE_SIZE - 1);
#if defined(_WIN32)
    return _aligned_malloc(size, RB_REG_CACHE_LINE_SIZE);
#elif defined(HAVE_POSIX_MEMALIGN)
    void *p;
    return posix_memalign(&p, RB_REG_CACHE_LINE_SIZE, size) == 0 ? p : NULL;
#else
    return malloc(size);
#endif
}

static void
reg_line_free(void *p)
{
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

/* GC counts the variants in the memory that triggers it, as it would count ALLOC(), which cannot align them. */
static struct rb_regexp_variant *
reg_variant_alloc(void)
{
    struct rb_regexp_variant *variant = reg_line_malloc(sizeof(*variant));
    if (variant) rb_gc_adjust_memory_usage((ssize_t)sizeof(*variant));
    return variant;
}

/* Frees the program of variant, but not the pattern and the names, which its regexp or its literal frees. */
static void
reg_variant_free(struct rb_regexp_variant *variant)
{
    nk_program_free(variant->reg.program);
    reg_line_free(variant);
    rb_gc_adjust_memory_usage(-(ssize_t)sizeof(*variant));
}

/*
 * The stateless program of an encoding, which the matchings of a regexp run with at once without holding it while
 * more than one Ractor runs.  Published once for an encoding and freed with the regexp.
 */
struct reg_stateless {
    RUBY_ALIGNAS(RB_REG_CACHE_LINE_SIZE) struct reg_stateless *next;
    rb_encoding *enc;
    /* NULL for the program of the regexp. */
    regex_t *reg;
    /* Whether other variants of enc may be left to free. */
    rb_atomic_t leftovers;
};

static void
reg_stateless_free(struct reg_stateless *stateless)
{
    reg_line_free(stateless);
    rb_gc_adjust_memory_usage(-(ssize_t)sizeof(*stateless));
}

struct RRegexp_and_naraku {
    struct RRegexp re;
    struct re_pattern_buffer pattern;
    struct reg_resources resources;
    unsigned int feature_set;
    /* Whether this got the pattern and the program from another regexp, whose size has them. */
    bool program_borrowed;
    uint16_t known_matching_encodings;
    struct reg_shared *shared;
    /* The variant of the literal of a constant interpolation that it last took, which the literal frees. */
    struct rb_regexp_variant *literal_variant;
    struct reg_stateless *stateless;
};

void
rb_reg_encoding_cache_free(void *cache)
{
    nk_encoding_cache_free(cache);
}

static inline nk_encoding_cache_t *
reg_encoding_cache(void)
{
    rb_ractor_t *r = GET_RACTOR();
    nk_encoding_cache_t *cache = r->reg_encoding_cache;
    if (RB_UNLIKELY(!cache)) {
        cache = nk_encoding_cache_new();
        if (!cache) rb_memerror();
        r->reg_encoding_cache = cache;
    }
    return cache;
}

static rb_hrtime_t *
reg_timelimit(VALUE re)
{
    return &RREGEXP_PTR(re)->timelimit;
}

static struct reg_resources *
reg_resources(VALUE re)
{
    return &((struct RRegexp_and_naraku *)re)->resources;
}

static unsigned int
reg_feature_set(VALUE re)
{
    return ((struct RRegexp_and_naraku *)re)->feature_set;
}

static void
reg_set_feature_set(VALUE re, unsigned int feature_set)
{
    ((struct RRegexp_and_naraku *)re)->feature_set = feature_set;
}

static const struct {
    const char *name;
    unsigned int feature;
} reg_features[] = {
    {"class_sets", RB_REG_FEATURE_CLASS_SETS},
    {"string_escapes", RB_REG_FEATURE_STRING_ESCAPES},
    {"unicode_consistent", RB_REG_FEATURE_UNICODE_CONSISTENT},
    {"strict_escapes", RB_REG_FEATURE_STRICT_ESCAPES},
    {"grapheme_cluster_boundaries", RB_REG_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES},
    {"strict_assertion_quantifiers", RB_REG_FEATURE_STRICT_ASSERTION_QUANTIFIERS},
    {"character_names", RB_REG_FEATURE_CHARACTER_NAMES},
    {"possessive_intervals", RB_REG_FEATURE_POSSESSIVE_INTERVALS},
    {"strict_class_ranges", RB_REG_FEATURE_STRICT_CLASS_RANGES},
};

/* A version has the switches that Ruby of the version has. */
static const struct {
    const char *name;
    unsigned int feature_set;
} reg_feature_presets[] = {
    {"none", 0},
    {"4.1", RB_REG_FEATURE_CLASS_SETS | RB_REG_FEATURE_STRING_ESCAPES | RB_REG_FEATURE_UNICODE_CONSISTENT |
            RB_REG_FEATURE_STRICT_ESCAPES | RB_REG_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES |
            RB_REG_FEATURE_STRICT_ASSERTION_QUANTIFIERS | RB_REG_FEATURE_CHARACTER_NAMES |
            RB_REG_FEATURE_POSSESSIVE_INTERVALS | RB_REG_FEATURE_STRICT_CLASS_RANGES},
};

static bool
reg_feature_name_p(const char *name, const char *s, long len)
{
    return (long)strlen(name) == len && memcmp(name, s, len) == 0;
}

bool
rb_reg_feature_set_parse(const char *s, long len, unsigned int *feature_set)
{
    const char *end = s + len;
    unsigned int result = 0;

    for (;;) {
        const char *item_end = memchr(s, ',', end - s);
        if (!item_end) item_end = end;
        bool off = s < item_end && *s == '-';
        const char *name = off ? s + 1 : s;
        long name_len = item_end - name;
        bool found = false;

        for (size_t i = 0; !found && i < numberof(reg_features); i++) {
            if (reg_feature_name_p(reg_features[i].name, name, name_len)) {
                if (off) result &= ~reg_features[i].feature;
                else result |= reg_features[i].feature;
                found = true;
            }
        }
        for (size_t i = 0; !found && !off && i < numberof(reg_feature_presets); i++) {
            if (reg_feature_name_p(reg_feature_presets[i].name, name, name_len)) {
                result |= reg_feature_presets[i].feature_set;
                found = true;
            }
        }
        if (!found) return false;
        if (item_end == end) break;
        s = item_end + 1;
    }
    *feature_set = result;
    return true;
}

static VALUE
reg_feature_set_names(unsigned int feature_set)
{
    if (!feature_set) return Qnil;
    VALUE names = rb_usascii_str_new(0, 0);
    for (size_t i = 0; i < numberof(reg_features); i++) {
        if (!(feature_set & reg_features[i].feature)) continue;
        if (RSTRING_LEN(names) > 0) rb_str_cat_cstr(names, ",");
        rb_str_cat_cstr(names, reg_features[i].name);
    }
    return names;
}

static unsigned int
reg_feature_set_of_names(VALUE names)
{
    unsigned int feature_set = 0;
    if (NIL_P(names)) return 0;
    StringValue(names);
    if (!rb_reg_feature_set_parse(RSTRING_PTR(names), RSTRING_LEN(names), &feature_set)) {
        rb_raise(rb_eArgError, "invalid regexp feature set: %"PRIsVALUE, names);
    }
    return feature_set;
}

static VALUE
reg_resource_value(VALUE hash, const char *key)
{
    return rb_hash_lookup2(hash, ID2SYM(rb_intern(key)), Qnil);
}

static void
reg_set_resource_size(VALUE hash, const char *key, size_t max, size_t *limit)
{
    VALUE v = reg_resource_value(hash, key);
    if (NIL_P(v)) return;
    v = rb_to_int(v);
    if (rb_num_negative_int_p(v)) {
        rb_raise(rb_eArgError, "invalid %s: %"PRIsVALUE, key, v);
    }
    size_t n = NUM2SIZET(v);
    if (n > max) {
        rb_raise(rb_eRangeError, "%s too big: %"PRIsVALUE, key, v);
    }
    *limit = n;
}

static void
reg_set_resource_uint32(VALUE hash, const char *key, uint32_t *limit)
{
    size_t n = *limit;
    reg_set_resource_size(hash, key, UINT32_MAX, &n);
    *limit = (uint32_t)n;
}

static void
reg_resource_hash_set_size(VALUE hash, const char *key, size_t value)
{
    rb_hash_aset(hash, ID2SYM(rb_intern(key)), SIZET2NUM(value));
}

static const char *const reg_memo_table_strategy_names[] = {
    [NK_MEMO_TABLE_STRATEGY_AUTO] = "auto",
    [NK_MEMO_TABLE_STRATEGY_KEEP_ALL] = "keep_all",
    [NK_MEMO_TABLE_STRATEGY_EVICT] = "evict",
    [NK_MEMO_TABLE_STRATEGY_NONE] = "none",
};

static nk_memo_table_strategy_t
reg_memo_table_strategy(VALUE v)
{
    ID id = SYMBOL_P(v) ? SYM2ID(v) : 0;
    for (int i = 0; i < numberof(reg_memo_table_strategy_names); i++) {
        if (id == rb_intern(reg_memo_table_strategy_names[i])) return (nk_memo_table_strategy_t)i;
    }
    rb_raise(rb_eArgError, "invalid memo_table: %+"PRIsVALUE, v);
}

static nk_pattern_limits_t
reg_pattern_limits_of(VALUE hash)
{
    nk_pattern_limits_t limits = nk_pattern_limits_default();
    if (NIL_P(hash)) return limits;
    reg_set_resource_uint32(hash, "max_interval_bound", &limits.max_interval_bound);
    reg_set_resource_uint32(hash, "max_parse_depth", &limits.max_parse_depth);
    reg_set_resource_size(hash, "max_parse_arena_size", SIZE_MAX, &limits.max_parse_arena_size);
    reg_set_resource_size(hash, "max_parse_stack_size", SIZE_MAX, &limits.max_parse_stack_size);
    reg_set_resource_size(hash, "max_nfa_size", SIZE_MAX, &limits.max_nfa_size);
    reg_set_resource_size(hash, "max_dfa_cache_size", SIZE_MAX, &limits.max_dfa_cache_size);
    reg_set_resource_size(hash, "max_pike_cache_size", SIZE_MAX, &limits.max_pike_cache_size);
    return limits;
}

/* The stack of a matching is unlimited by default as in Onigmo, and raises NoMemoryError when it cannot grow. */
static nk_match_limits_t
reg_match_limits_of(VALUE hash)
{
    nk_match_limits_t limits = nk_match_limits_default();
    limits.max_match_stack_size = SIZE_MAX;
    if (NIL_P(hash)) return limits;
    reg_set_resource_size(hash, "max_match_stack_size", SIZE_MAX, &limits.max_match_stack_size);
    reg_set_resource_size(hash, "max_memo_table_size", SIZE_MAX, &limits.max_memo_table_size);
    return limits;
}

/* An integer from 0 to SIZE_MAX, and nothing else. */
static void
reg_set_match_option_size(VALUE hash, const char *key, size_t *option)
{
    VALUE v = reg_resource_value(hash, key);
    if (NIL_P(v)) return;
    if (!RB_INTEGER_TYPE_P(v) || rb_num_negative_int_p(v) ||
        (!FIXNUM_P(v) && rb_absint_size(v, NULL) > sizeof(size_t))) {
        rb_raise(rb_eArgError, "invalid %s: %+"PRIsVALUE, key, v);
    }
    *option = NUM2SIZET(v);
}

static nk_match_options_t
reg_match_options_of(VALUE hash)
{
    nk_match_options_t options = nk_match_options_default();
    if (NIL_P(hash)) return options;
    VALUE v = reg_resource_value(hash, "memo_table");
    if (!NIL_P(v)) options.memo_table = reg_memo_table_strategy(v);
    reg_set_match_option_size(hash, "upgrade_len", &options.upgrade_len);
    reg_set_match_option_size(hash, "upgrade_ticks", &options.upgrade_ticks);
    return options;
}

static struct reg_resources
reg_resources_default(void)
{
    return (struct reg_resources){
        .pattern_limits = reg_pattern_limits_of(Qnil),
        .match_limits = reg_match_limits_of(Qnil),
        .match_options = reg_match_options_of(Qnil),
    };
}

static void
reg_set_resources(VALUE re, const struct reg_init_args *args)
{
    struct reg_resources resources = {
        .pattern_limits = reg_pattern_limits_of(args->pattern_limits),
        .match_limits = reg_match_limits_of(args->match_limits),
        .match_options = reg_match_options_of(args->match_options),
        .no_backtrack = RTEST(args->no_backtrack),
        .must_be_memoizable = RTEST(args->must_be_memoizable),
    };
    *reg_resources(re) = resources;
}

static VALUE
reg_pattern_limits_hash(VALUE re)
{
    const nk_pattern_limits_t *limits = &reg_resources(re)->pattern_limits;
    VALUE hash = rb_hash_new();
    reg_resource_hash_set_size(hash, "max_interval_bound", limits->max_interval_bound);
    reg_resource_hash_set_size(hash, "max_parse_depth", limits->max_parse_depth);
    reg_resource_hash_set_size(hash, "max_parse_arena_size", limits->max_parse_arena_size);
    reg_resource_hash_set_size(hash, "max_parse_stack_size", limits->max_parse_stack_size);
    reg_resource_hash_set_size(hash, "max_nfa_size", limits->max_nfa_size);
    reg_resource_hash_set_size(hash, "max_dfa_cache_size", limits->max_dfa_cache_size);
    reg_resource_hash_set_size(hash, "max_pike_cache_size", limits->max_pike_cache_size);
    return hash;
}

static VALUE
reg_match_limits_hash(VALUE re)
{
    const nk_match_limits_t *limits = &reg_resources(re)->match_limits;
    VALUE hash = rb_hash_new();
    reg_resource_hash_set_size(hash, "max_match_stack_size", limits->max_match_stack_size);
    reg_resource_hash_set_size(hash, "max_memo_table_size", limits->max_memo_table_size);
    return hash;
}

static VALUE
reg_match_options_hash(VALUE re)
{
    const nk_match_options_t *options = &reg_resources(re)->match_options;
    VALUE hash = rb_hash_new();
    rb_hash_aset(hash, ID2SYM(rb_intern("memo_table")), ID2SYM(rb_intern(reg_memo_table_strategy_names[options->memo_table])));
    reg_resource_hash_set_size(hash, "upgrade_len", options->upgrade_len);
    reg_resource_hash_set_size(hash, "upgrade_ticks", options->upgrade_ticks);
    return hash;
}

static bool
reg_no_backtrack_p(VALUE re)
{
    return reg_resources(re)->no_backtrack;
}

static bool
reg_must_be_memoizable_p(VALUE re)
{
    return reg_resources(re)->must_be_memoizable;
}

static void
reg_copy_resources(VALUE copy, VALUE orig)
{
    *reg_resources(copy) = *reg_resources(orig);
}

struct rb_reg_settings {
    unsigned int feature_set;
    struct reg_resources resources;
};

struct rb_reg_settings *
rb_reg_settings_dump(VALUE re)
{
    struct rb_reg_settings *settings = ALLOC(struct rb_reg_settings);
    settings->feature_set = reg_feature_set(re);
    settings->resources = *reg_resources(re);
    return settings;
}

void
rb_reg_settings_free(struct rb_reg_settings *settings)
{
    ruby_xfree(settings);
}

VALUE
rb_reg_init_str_with_settings(VALUE re, VALUE s, int options, const struct rb_reg_settings *settings)
{
    reg_set_feature_set(re, settings->feature_set);
    *reg_resources(re) = settings->resources;
    return reg_restore(re, s, options);
}

static bool
reg_resources_equal_p(const struct reg_resources *a, const struct reg_resources *b)
{
    const nk_pattern_limits_t *pa = &a->pattern_limits, *pb = &b->pattern_limits;
    const nk_match_limits_t *ma = &a->match_limits, *mb = &b->match_limits;

    return pa->max_interval_bound == pb->max_interval_bound &&
        pa->max_parse_depth == pb->max_parse_depth &&
        pa->max_parse_arena_size == pb->max_parse_arena_size &&
        pa->max_parse_stack_size == pb->max_parse_stack_size &&
        pa->max_nfa_size == pb->max_nfa_size &&
        pa->max_dfa_cache_size == pb->max_dfa_cache_size &&
        pa->max_pike_cache_size == pb->max_pike_cache_size &&
        ma->max_match_stack_size == mb->max_match_stack_size &&
        ma->max_memo_table_size == mb->max_memo_table_size &&
        ma->match_timeout_ns == mb->match_timeout_ns &&
        a->match_options.memo_table == b->match_options.memo_table &&
        a->match_options.upgrade_len == b->match_options.upgrade_len &&
        a->match_options.upgrade_ticks == b->match_options.upgrade_ticks &&
        a->no_backtrack == b->no_backtrack &&
        a->must_be_memoizable == b->must_be_memoizable;
}

/* resources is NULL for the defaults. */
static nk_pattern_options_t
reg_pattern_options(int options, const struct reg_resources *resources, unsigned int feature_set)
{
    nk_pattern_options_t pattern_options = nk_pattern_options_default();
    nk_parser_options_t *parser_options = &pattern_options.parser_options;
    struct reg_resources defaults;

    if (!resources) {
        defaults = reg_resources_default();
        resources = &defaults;
    }
    parser_options->ignore_case = (options & ONIG_OPTION_IGNORECASE) != 0;
    parser_options->extended_mode = (options & ONIG_OPTION_EXTEND) != 0;
    parser_options->dot_allows_newline = (options & ONIG_OPTION_MULTILINE) != 0;
    parser_options->class_sets = (feature_set & RB_REG_FEATURE_CLASS_SETS) != 0;
    parser_options->string_escapes = (feature_set & RB_REG_FEATURE_STRING_ESCAPES) != 0;
    parser_options->unicode_consistent = (feature_set & RB_REG_FEATURE_UNICODE_CONSISTENT) != 0;
    parser_options->strict_escapes = (feature_set & RB_REG_FEATURE_STRICT_ESCAPES) != 0;
    parser_options->grapheme_cluster_boundaries = (feature_set & RB_REG_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES) != 0;
    parser_options->strict_assertion_quantifiers = (feature_set & RB_REG_FEATURE_STRICT_ASSERTION_QUANTIFIERS) != 0;
    parser_options->character_names = (feature_set & RB_REG_FEATURE_CHARACTER_NAMES) != 0;
    parser_options->possessive_intervals = (feature_set & RB_REG_FEATURE_POSSESSIVE_INTERVALS) != 0;
    parser_options->strict_class_ranges = (feature_set & RB_REG_FEATURE_STRICT_CLASS_RANGES) != 0;
    parser_options->limits = resources->pattern_limits;
    pattern_options.fixed_encoding = (options & ARG_ENCODING_FIXED) != 0;
    pattern_options.no_encoding = (options & ARG_ENCODING_NONE) != 0;
    pattern_options.match_limits = resources->match_limits;
    pattern_options.match_options = resources->match_options;
    pattern_options.no_backtrack = resources->no_backtrack;
    pattern_options.must_be_memoizable = resources->must_be_memoizable;
    return pattern_options;
}

/* Returns the encoding of Ruby whose Naraku encoding is nk, which is one of enc and the builtin ones. */
static rb_encoding *
reg_encoding_of(const nk_encoding_t *nk, rb_encoding *enc)
{
    if (nk == enc->naraku_encoding) return enc;
    if (nk == rb_usascii_encoding()->naraku_encoding) return rb_usascii_encoding();
    if (nk == rb_utf8_encoding()->naraku_encoding) return rb_utf8_encoding();
    if (nk == rb_ascii8bit_encoding()->naraku_encoding) return rb_ascii8bit_encoding();
    rb_bug("unknown encoding of a regexp for %s", rb_enc_name(enc));
}

#define REG_NUM_KNOWN_ENCODINGS 3

enum reg_matching_encoding {
    REG_MATCHING_ENCODING_CHECKED,
    REG_MATCHING_ENCODING_OF_REGEXP,
    REG_MATCHING_ENCODING_OF_STRING,
};

static int
reg_known_matching_encoding_shift(int index, bool ascii_only)
{
    return 2 * (2 * index + ascii_only);
}

static uint16_t
reg_known_matching_encodings(const regex_t *reg)
{
    uint16_t known = 0;

    for (int index = 0; index < REG_NUM_KNOWN_ENCODINGS; index++) {
        const nk_encoding_t *str_nk = rb_enc_from_index(index)->naraku_encoding;
        for (int ascii_only = 0; ascii_only <= 1; ascii_only++) {
            const nk_encoding_t *nk;
            enum reg_matching_encoding found = REG_MATCHING_ENCODING_CHECKED;
            if (nk_pattern_matching_encoding(reg->pattern, str_nk, ascii_only, &nk) == NK_SUCCESS) {
                if (nk == reg->enc->naraku_encoding) {
                    found = REG_MATCHING_ENCODING_OF_REGEXP;
                }
                else if (nk == str_nk) {
                    found = REG_MATCHING_ENCODING_OF_STRING;
                }
            }
            known |= (uint16_t)(found << reg_known_matching_encoding_shift(index, ascii_only));
        }
    }
    return known;
}

static int *
reg_name_group_numbers(const nk_group_name_t *names, size_t num_names)
{
    size_t total = 0;

    for (size_t i = 0; i < num_names; i++) {
        total += names[i].num_groups;
    }

    /* onig_free_body() frees it with free() */
    int *numbers = malloc(total * sizeof(int));
    if (!numbers) return NULL;
    for (size_t i = 0, k = 0; i < num_names; i++) {
        for (size_t j = 0; j < names[i].num_groups; j++) {
            numbers[k++] = (int)names[i].group_nums[j];
        }
    }
    return numbers;
}

/*
 * Compiles s written in enc, stopping after the checks of the pattern, which give its errors and its warnings, and
 * leaving reg without a program, which the first matching compiles from the source parsed again.  A pattern whose
 * program may have an error of the pattern has the first program in enc or in the encoding the pattern is fixed to,
 * and its error, unless the error raises at a match, as with a literal.  With single_walk, a pattern that the
 * single-walk compile takes has the first program of it, in the same encoding.
 */
static bool
reg_compile(regex_t *reg, const char *s, rb_len_t len, rb_encoding *enc, int options,
            const struct reg_resources *resources, unsigned int feature_set, bool program_error_at_match,
            bool single_walk, onig_errmsg_buffer err, rb_encoding **reg_enc)
{
    nk_pattern_t *pattern = NULL;
    nk_program_t *program = NULL;
    nk_error_t r = nk_pattern_new((const uint8_t *)s, (size_t)len, enc->naraku_encoding,
                                  reg_pattern_options(options, resources, feature_set), reg_encoding_cache(), NULL,
                                  &pattern, single_walk ? &program : NULL);
    rb_encoding *program_enc = enc;

    if (r == NK_SUCCESS) {
        *reg_enc = reg_encoding_of(nk_pattern_encoding(pattern), enc);
        if (nk_pattern_fixed_encoding(pattern)) program_enc = *reg_enc;
        if (!program && !program_error_at_match && nk_pattern_may_have_program_errors(pattern)) {
            r = nk_program_new(pattern, program_enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
            if (r != NK_SUCCESS) nk_pattern_free(pattern);
        }
        if (r == NK_SUCCESS) nk_pattern_release_parse_result(pattern);
    }
    if (r != NK_SUCCESS) {
        if (r == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
        errcpy(err, (const char *)nk_error_message(r));
        return false;
    }

    onig_reg_init(reg, options & ARG_REG_OPTION_MASK, ONIGENC_CASE_FOLD_DEFAULT, program_enc, OnigDefaultSyntax);
    reg->pattern = pattern;
    reg->program = program;
    reg->num_mem = (int)nk_pattern_num_captures(pattern);

    size_t num_names;
    const nk_group_name_t *names = nk_pattern_group_names(pattern, &num_names);
    if (num_names > 0 && !(reg->name_group_numbers = reg_name_group_numbers(names, num_names))) {
        onig_free_body(reg);
        rb_memerror();
    }
    return true;
}

static bool
reg_ascii_control_p(int c)
{
    return (0 <= c && c < 0x20) || c == 0x7f;
}

/* Onigmo adds the pattern to a warning only within WARN_BUFSIZE (256) bytes. */
#define REG_WARN_EXPR_MAX 256

/* Cut with "..." as rb_str_ellipsize does, so that the work does not depend on the length of the pattern. */
static VALUE
reg_warn_expr_str(const char *s, rb_len_t len, rb_encoding *enc)
{
    static const char ellipsis[] = "...";
    const long ellipsis_len = sizeof(ellipsis) - 1;
    const char *p = s, *pend = s + len;
    VALUE str = rb_enc_str_new("/", 1, enc);
    long cut = -1;

    while (p < pend) {
        long prev_len = RSTRING_LEN(str);
        int clen;
        int c = rb_enc_ascget(p, pend, &clen, enc);

        if (c == -1) {
            clen = rb_enc_precise_mbclen(p, pend, enc);
            if (MBCLEN_CHARFOUND_P(clen)) {
                clen = MBCLEN_CHARFOUND_LEN(clen);
                rb_str_buf_cat(str, p, clen);
            }
            else {
                clen = 1;
                rb_str_catf(str, "\\x%02X", (unsigned char)*p);
            }
        }
        else if (reg_ascii_control_p(c)) {
            const char *escaped = 0 < c && c < 0x20 ? ruby_escaped_char(c) : NULL;
            if (escaped)
                rb_str_buf_cat2(str, escaped);
            else
                rb_str_catf(str, "\\x%02X", c);
        }
        else if (c == '/') {
            rb_str_buf_cat2(str, "\\/");
        }
        else {
            int next_len;
            if (c == '\\' && p + clen < pend) {
                int next = rb_enc_ascget(p + clen, pend, &next_len, enc);
                if (next != -1 && !reg_ascii_control_p(next)) clen += next_len;
            }
            rb_str_buf_cat(str, p, clen);
        }
        p += clen;

        if (cut < 0 && RSTRING_LEN(str) > REG_WARN_EXPR_MAX - ellipsis_len) cut = prev_len;
        if (RSTRING_LEN(str) > REG_WARN_EXPR_MAX - 1) {
            rb_str_set_len(str, cut);
            rb_str_buf_cat(str, ellipsis, ellipsis_len);
            return str;
        }
    }
    rb_str_buf_cat2(str, "/");
    return str;
}

static void
reg_warn_pattern(const regex_t *reg, const char *s, rb_len_t len, rb_encoding *enc,
                 const char *sourcefile, int sourceline)
{
    if (NIL_P(ruby_verbose)) return;

    size_t num_warnings;
    const nk_parser_warning_t *warnings = nk_pattern_warnings(reg->pattern, &num_warnings);
    bool warned_duplicate_range = false;
    VALUE expr = Qnil;

    for (size_t i = 0; i < num_warnings; i++) {
        switch (warnings[i].warning) {
          case NK_WARN_UNKNOWN_ESCAPE:
            if (!RTEST(ruby_verbose)) continue;
            break;
          case NK_WARN_DUPLICATE_RANGE_IN_CHAR_CLASS:
            if (warned_duplicate_range || !RTEST(ruby_verbose)) continue;
            warned_duplicate_range = true;
            break;
          default:
            break;
        }

        if (NIL_P(expr)) expr = reg_warn_expr_str(s, len, enc);
        VALUE msg = rb_enc_sprintf(enc, "%s: ", (const char *)nk_warning_message(warnings[i].warning));
        rb_str_buf_cat(msg, RSTRING_PTR(expr), RSTRING_LEN(expr));
        if (sourcefile == NULL)
            rb_warn("%"PRIsVALUE, msg);
        else
            rb_compile_warn(sourcefile, sourceline, "%"PRIsVALUE, msg);
    }
    RB_GC_GUARD(expr);
}

/* Whether ptr compiles in enc as it is, by the checks of the pattern, and by its program only if it may have an
 * error of the pattern. */
static bool
reg_compiles_p(const char *ptr, rb_len_t len, rb_encoding *enc, int options, unsigned int feature_set)
{
    nk_pattern_t *pattern = NULL;
    nk_error_t r = nk_pattern_new((const uint8_t *)ptr, (size_t)len, enc->naraku_encoding,
                                  reg_pattern_options(options & ARG_REG_OPTION_MASK, NULL, feature_set),
                                  reg_encoding_cache(), NULL, &pattern, NULL);

    if (r != NK_SUCCESS) return false;
    bool compiles = !nk_pattern_fixed_encoding(pattern) || nk_pattern_encoding(pattern) == enc->naraku_encoding;
    if (compiles && nk_pattern_may_have_program_errors(pattern)) {
        nk_program_t *program = NULL;
        r = nk_program_new(pattern, enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
        compiles = r == NK_SUCCESS;
        nk_program_free(program);
    }
    nk_pattern_free(pattern);
    return compiles;
}

static void
reg_literal_named_capture(void *data, const uint8_t *name, size_t name_len,
                          size_t name_offset, size_t name_length,
                          const uint32_t *capture_nums, size_t capture_nums_len)
{
    rb_ary_push(*(VALUE *)data, rb_str_new((const char *)name, name_len));
}

static rb_encoding *
reg_light_encoding(nk_parse_light_encoding_t encoding, rb_encoding *enc)
{
    switch (encoding) {
      case NK_PARSE_LIGHT_ENCODING_UTF_8:
        return rb_utf8_encoding();
      case NK_PARSE_LIGHT_ENCODING_ASCII_8BIT:
        return rb_ascii8bit_encoding();
      default:
        return enc;
    }
}

VALUE
rb_reg_check_literal(const char *s, long len, rb_encoding *enc, int options, unsigned int feature_set,
                     rb_reg_literal_name_func *name_func, void *arg,
                     long *error_offset, long *error_length)
{
    if ((options & ARG_ENCODING_NONE) && enc != rb_ascii8bit_encoding()) {
        int cr = ENC_CODERANGE_7BIT;
        rb_str_coderange_scan_restartable(s, s + len, rb_ascii8bit_encoding(), &cr);
        if (cr != ENC_CODERANGE_7BIT) {
            *error_offset = 0;
            *error_length = len;
            return rb_enc_reg_error_desc(s, len, enc, options,
                                         "/.../n has a non escaped non ASCII character in non ASCII-8BIT script");
        }
        enc = rb_ascii8bit_encoding();
    }

    VALUE names = name_func ? rb_ary_new() : Qnil;
    const nk_parse_light_callbacks_t callbacks = {
        .data = &names,
        .named_capture = name_func ? reg_literal_named_capture : NULL,
    };
    const nk_pattern_options_t pattern_options = reg_pattern_options(options, NULL, feature_set);
    nk_parse_light_result_t result =
        nk_parse_light((const uint8_t *)s, (size_t)len, enc->naraku_encoding, pattern_options.parser_options,
                       pattern_options.fixed_encoding, pattern_options.no_encoding, &callbacks);
    rb_encoding *reg_enc = reg_light_encoding(result.encoding, enc);

    if (result.error == NK_SUCCESS) {
        for (long i = 0; !NIL_P(names) && i < RARRAY_LEN(names); i++) {
            VALUE name = RARRAY_AREF(names, i);
            name_func(RSTRING_PTR(name), RSTRING_LEN(name), reg_enc, arg);
        }
        RB_GC_GUARD(names);
        return Qnil;
    }
    if (result.error == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
    *error_offset = (long)result.error_offset;
    *error_length = (long)result.error_length;
    return rb_enc_reg_error_desc(s, len, reg_enc, options, (const char *)nk_error_message(result.error));
}

VALUE
rb_reg_check_fragments(const struct rb_reg_fragment *fragments, long num_fragments, rb_encoding *enc, int options,
                       unsigned int feature_set, long *error_index, long *error_offset, long *error_length)
{
    VALUE v;
    nk_fragment_t *nk_fragments = ALLOCV_N(nk_fragment_t, v, num_fragments);
    for (long i = 0; i < num_fragments; i++) {
        nk_fragments[i] = (nk_fragment_t){
            .bytes = (const uint8_t *)fragments[i].ptr,
            .bytes_len = (size_t)fragments[i].len,
            .after_interpolation = fragments[i].after_interpolation,
        };
    }
    const nk_pattern_options_t pattern_options = reg_pattern_options(options, NULL, feature_set);
    nk_parse_fragments_result_t result =
        nk_parse_fragments(nk_fragments, (size_t)num_fragments, enc->naraku_encoding, pattern_options.parser_options,
                           pattern_options.fixed_encoding, pattern_options.no_encoding, NULL);
    ALLOCV_END(v);

    if (result.error == NK_SUCCESS) return Qnil;
    if (result.error == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
    *error_index = (long)result.error_fragment_index;
    *error_offset = (long)result.error_offset;
    *error_length = (long)result.error_length;

    long first = *error_index, last = *error_index;
    while (first > 0 && !fragments[first].after_interpolation) first--;
    while (last + 1 < num_fragments && !fragments[last + 1].after_interpolation) last++;
    VALUE text = rb_str_buf_new(0);
    for (long i = first; i <= last; i++) {
        rb_str_buf_cat(text, fragments[i].ptr, fragments[i].len);
    }
    VALUE error = rb_enc_reg_error_desc(RSTRING_PTR(text), RSTRING_LEN(text), enc, 0,
                                        (const char *)nk_error_message(result.error));
    RB_GC_GUARD(text);
    return error;
}

/* A regexp literal whose regexps share reg. */
struct reg_literal {
    struct reg_shared shared;
    struct reg_literal *next;
    st_index_t hash;
    rb_encoding *enc;
    int options;
    unsigned int feature_set;
    enum reg_origin origin;
    struct reg_resources resources;
    regex_t reg;
    /* For a constant interpolation, the programs of the encodings that its regexps have matched in, one for each. */
    struct rb_regexp_variant *variants;
    rb_encoding *reg_enc;
    uint16_t known_matching_encodings;
    rb_len_t len;
    char src[FLEX_ARY_LEN];
};

/* The VM lock guards it, and it allocates with malloc() so as not to run GC, which frees regexps and removes their literals. */
static struct {
    struct reg_literal **buckets;
    size_t num_buckets;
    size_t num_literals;
} reg_literals;

static st_index_t
reg_literal_hash(const char *s, rb_len_t len, rb_encoding *enc, int options, unsigned int feature_set,
                 enum reg_origin origin)
{
    st_index_t hash = rb_memhash(s, len);
    hash = rb_hash_uint(hash, (st_index_t)rb_enc_to_index(enc));
    hash = rb_hash_uint(hash, (st_index_t)options);
    hash = rb_hash_uint(hash, feature_set);
    hash = rb_hash_uint(hash, (st_index_t)origin);
    return rb_hash_end(hash);
}

/* Fails if the last sharer has left, which is removing the literal. */
static bool
reg_shared_acquire(struct reg_shared *shared)
{
    rb_atomic_t count = RUBY_ATOMIC_LOAD(shared->count);
    while (count > 0) {
        rb_atomic_t previous = RUBY_ATOMIC_CAS(shared->count, count, count + 1);
        if (previous == count) return true;
        count = previous;
    }
    return false;
}

/*
 * The literals of the constant interpolations last made, each of which a slot keeps as a sharer, so that the regexps
 * made again from the same source after GC frees the others share it.  The VM lock guards them.
 */
#define REG_CONSTANT_INTERPOLATION_SLOTS 64
static struct reg_literal *reg_constant_interpolation_slots[REG_CONSTANT_INTERPOLATION_SLOTS];

/* Called with the VM lock to keep literal in its slot, and returns the literal that the slot kept, which the caller releases without the lock. */
static struct reg_literal *
reg_constant_interpolation_keep(struct reg_literal *literal)
{
    struct reg_literal **slot = &reg_constant_interpolation_slots[literal->hash % REG_CONSTANT_INTERPOLATION_SLOTS];
    if (*slot == literal || !reg_shared_acquire(&literal->shared)) return NULL;
    struct reg_literal *released = *slot;
    *slot = literal;
    return released;
}

/* Returns the literal with the caller as a new sharer, or NULL. */
static struct reg_literal *
reg_literal_find(st_index_t hash, const char *s, rb_len_t len, rb_encoding *enc, int options,
                 unsigned int feature_set, enum reg_origin origin, const struct reg_resources *resources,
                 struct reg_literal **released)
{
    struct reg_literal *found = NULL;

    RB_VM_LOCKING() {
        struct reg_literal *literal =
            reg_literals.num_buckets ? reg_literals.buckets[hash & (reg_literals.num_buckets - 1)] : NULL;
        for (; literal && !found; literal = literal->next) {
            if (literal->hash == hash && literal->len == len && literal->enc == enc &&
                literal->options == options && literal->feature_set == feature_set && literal->origin == origin &&
                reg_resources_equal_p(&literal->resources, resources) && memcmp(literal->src, s, len) == 0 &&
                reg_shared_acquire(&literal->shared)) {
                found = literal;
            }
        }
        if (found && origin == REG_ORIGIN_CONSTANT_INTERPOLATION) *released = reg_constant_interpolation_keep(found);
    }
    return found;
}

static bool
reg_literals_insert(struct reg_literal *literal)
{
    if (reg_literals.num_literals >= reg_literals.num_buckets) {
        size_t num_buckets = reg_literals.num_buckets ? reg_literals.num_buckets * 2 : 64;
        struct reg_literal **buckets = calloc(num_buckets, sizeof(*buckets));
        if (buckets) {
            for (size_t i = 0; i < reg_literals.num_buckets; i++) {
                struct reg_literal *next;
                for (struct reg_literal *l = reg_literals.buckets[i]; l; l = next) {
                    next = l->next;
                    l->next = buckets[l->hash & (num_buckets - 1)];
                    buckets[l->hash & (num_buckets - 1)] = l;
                }
            }
            free(reg_literals.buckets);
            reg_literals.buckets = buckets;
            reg_literals.num_buckets = num_buckets;
        }
        else if (!reg_literals.num_buckets) {
            return false;
        }
    }
    struct reg_literal **bucket = &reg_literals.buckets[literal->hash & (reg_literals.num_buckets - 1)];
    literal->next = *bucket;
    *bucket = literal;
    reg_literals.num_literals++;
    return true;
}

/* Returns the sharing of reg compiled from the literal, or NULL if it cannot be shared. */
static struct reg_shared *
reg_literal_add(st_index_t hash, const char *s, rb_len_t len, rb_encoding *enc, int options,
                unsigned int feature_set, enum reg_origin origin, const struct reg_resources *resources,
                const regex_t *reg, rb_encoding *reg_enc, uint16_t known_matching_encodings,
                struct reg_literal **released)
{
    struct reg_literal *literal = reg_line_malloc(offsetof(struct reg_literal, src) + len);
    if (!literal) return NULL;

    *literal = (struct reg_literal){
        .shared = {.count = 1, .literal = true},
        .hash = hash,
        .enc = enc,
        .options = options,
        .feature_set = feature_set,
        .origin = origin,
        .resources = *resources,
        .reg = *reg,
        .reg_enc = reg_enc,
        .known_matching_encodings = known_matching_encodings,
        .len = len,
    };
    memcpy(literal->src, s, len);

    bool inserted;
    RB_VM_LOCKING() {
        inserted = reg_literals_insert(literal);
        if (inserted && origin == REG_ORIGIN_CONSTANT_INTERPOLATION) {
            *released = reg_constant_interpolation_keep(literal);
        }
    }
    if (!inserted) {
        reg_line_free(literal);
        return NULL;
    }
    return &literal->shared;
}

/* Leaves the sharing of reg, and frees it if this is the last of the sharers. */
static void
reg_release(regex_t *reg, struct reg_shared *shared)
{
    if (shared && RUBY_ATOMIC_FETCH_SUB(shared->count, 1) > 1) return;
    if (shared && shared->literal) {
        struct reg_literal *literal = (struct reg_literal *)shared;
        /* GC calls this, and must not take the VM lock with the barrier. */
        RB_VM_LOCKING_NO_BARRIER() {
            struct reg_literal **p = &reg_literals.buckets[literal->hash & (reg_literals.num_buckets - 1)];
            while (*p != literal) p = &(*p)->next;
            *p = literal->next;
            reg_literals.num_literals--;
        }
        struct rb_regexp_variant *variant = literal->variants;
        while (variant) {
            struct rb_regexp_variant *next = variant->next;
            reg_variant_free(variant);
            variant = next;
        }
        onig_free_body(reg);
        reg_line_free(literal);
        return;
    }
    else if (shared) {
        reg_line_free(shared);
    }
    onig_free_body(reg);
}

static void
reg_literal_release(struct reg_literal *literal)
{
    if (literal) reg_release(&literal->reg, &literal->shared);
}

static struct reg_shared *
reg_shared_new(regex_t *reg)
{
    struct reg_shared *shared = reg_line_malloc(sizeof(*shared));
    if (!shared) {
        onig_free_body(reg);
        rb_memerror();
    }
    *shared = (struct reg_shared){.count = 1, .literal = false};
    return shared;
}

static int
rb_reg_initialize(VALUE obj, const char *s, rb_len_t len, rb_encoding *enc,
                  int options, enum reg_origin origin, onig_errmsg_buffer err,
                  const char *sourcefile, int sourceline)
{
    struct RRegexp *re = RREGEXP(obj);
    bool literal = origin == REG_ORIGIN_LITERAL || origin == REG_ORIGIN_CONSTANT_INTERPOLATION;
    struct reg_literal *released = NULL;
    rb_encoding *reg_enc;
    regex_t reg;
    uint16_t known;
    struct reg_shared *shared = NULL;
    bool borrowed = false;
    st_index_t hash = 0;

    rb_reg_initialize_check(obj);

    if (rb_enc_dummy_p(enc)) {
        errcpy(err, "can't make regexp with dummy encoding");
        return -1;
    }

    if (literal) {
        hash = reg_literal_hash(s, len, enc, options, reg_feature_set(obj), origin);
        struct reg_literal *found =
            reg_literal_find(hash, s, len, enc, options, reg_feature_set(obj), origin, reg_resources(obj), &released);
        if (found) {
            reg = found->reg;
            reg_enc = found->reg_enc;
            known = found->known_matching_encodings;
            shared = &found->shared;
            borrowed = true;
        }
    }
    if (!shared) {
        if (!reg_compile(&reg, s, len, enc, options, reg_resources(obj), reg_feature_set(obj),
                         origin == REG_ORIGIN_RESTORED || origin == REG_ORIGIN_LITERAL,
                         origin == REG_ORIGIN_NEW, err, &reg_enc)) {
            return -1;
        }
        known = reg_known_matching_encodings(&reg);
        if (literal) {
            shared = reg_literal_add(hash, s, len, enc, options, reg_feature_set(obj), origin, reg_resources(obj), &reg,
                                     reg_enc, known, &released);
        }
        if (!shared) shared = reg_shared_new(&reg);
    }
    reg_literal_release(released);
    if (OBJ_FROZEN(obj) || FL_TEST_RAW(obj, RREGEXP_INITIALIZED)) {
        reg_release(&reg, shared);
        rb_reg_initialize_check(obj);
    }
    *RREGEXP_PTR(obj) = reg;
    ((struct RRegexp_and_naraku *)obj)->shared = shared;
    ((struct RRegexp_and_naraku *)obj)->program_borrowed = borrowed;
    ((struct RRegexp_and_naraku *)obj)->known_matching_encodings = known;

    rb_enc_associate((VALUE)re, reg_enc);
    if (nk_pattern_fixed_encoding(reg.pattern)) {
        re->basic.flags |= KCODE_FIXED;
    }
    if (options & ARG_ENCODING_NONE) {
        re->basic.flags |= REG_ENCODING_NONE;
    }
    FL_SET_RAW(obj, RREGEXP_INITIALIZED);
    /* after the flag, so that GC frees the pattern if a warning raises */
    reg_warn_pattern(&reg, s, len, enc, sourcefile, sourceline);

    if (RBASIC_CLASS(obj) == rb_cRegexp) {
        OBJ_FREEZE(obj);
    }
    return 0;
}

/* A source of ASCII only has the encoding of the regexp as in Onigmo, and another keeps the encoding it is written in. */
static void
reg_set_source(VALUE reg, VALUE str, rb_encoding *enc)
{
    if (rb_enc_str_asciionly_p(str)) enc = rb_enc_get(reg);
    if (rb_enc_get(str) != enc) str = rb_enc_associate(rb_str_dup(str), enc);
    RB_OBJ_WRITE(reg, &RREGEXP(reg)->src, rb_fstring(str));
}

VALUE
rb_reg_s_alloc(VALUE klass)
{
    NEWOBJ_OF(re, struct RRegexp, klass, T_REGEXP, sizeof(struct RRegexp_and_naraku));

    MEMZERO(RREGEXP_PTR((VALUE)re), struct re_pattern_buffer, 1);
    *reg_resources((VALUE)re) = reg_resources_default();
    reg_set_feature_set((VALUE)re, 0);
    ((struct RRegexp_and_naraku *)re)->program_borrowed = false;
    ((struct RRegexp_and_naraku *)re)->known_matching_encodings = 0;
    ((struct RRegexp_and_naraku *)re)->shared = NULL;
    ((struct RRegexp_and_naraku *)re)->literal_variant = NULL;
    ((struct RRegexp_and_naraku *)re)->stateless = NULL;
    RB_OBJ_WRITE((VALUE)re, &re->src, 0);
    re->variants = NULL;

    return (VALUE)re;
}

/* The pattern and the program do not change, so copy shares them with orig, and the last of the sharers frees them. */
static void
reg_share(VALUE copy, VALUE orig)
{
    struct reg_shared *shared = ((struct RRegexp_and_naraku *)orig)->shared;
    RUBY_ATOMIC_INC(shared->count);

    regex_t *reg = RREGEXP_PTR(copy);
    *reg = *RREGEXP_PTR(orig);
    ((struct RRegexp_and_naraku *)copy)->shared = shared;
    ((struct RRegexp_and_naraku *)copy)->program_borrowed = true;
    ((struct RRegexp_and_naraku *)copy)->known_matching_encodings =
        ((struct RRegexp_and_naraku *)orig)->known_matching_encodings;
}

static VALUE
reg_copy(VALUE copy, VALUE orig, unsigned int feature_set)
{
    VALUE src = RREGEXP(orig)->src;

    rb_reg_initialize_check(copy);
    reg_set_feature_set(copy, feature_set);
    if (feature_set == reg_feature_set(orig) && reg_resources_equal_p(reg_resources(copy), reg_resources(orig))) {
        reg_share(copy, orig);
    }
    else {
        onig_errmsg_buffer err = "";
        regex_t reg;
        rb_encoding *reg_enc;
        /* The first program of orig is in the encoding it is written in, or the one the pattern is fixed to. */
        if (!reg_compile(&reg, RSTRING_PTR(src), RSTRING_LEN(src), RREGEXP_PTR(orig)->enc, rb_reg_options(orig),
                         reg_resources(copy), feature_set, false, false, err, &reg_enc)) {
            rb_reg_raise(err, orig);
        }
        struct reg_shared *shared = reg_shared_new(&reg);
        *RREGEXP_PTR(copy) = reg;
        ((struct RRegexp_and_naraku *)copy)->shared = shared;
        ((struct RRegexp_and_naraku *)copy)->known_matching_encodings = reg_known_matching_encodings(&reg);
    }
    FL_SET_RAW(copy, RREGEXP_INITIALIZED);

    RB_OBJ_WRITE(copy, &RREGEXP(copy)->src, src);
    *reg_timelimit(copy) = *reg_timelimit(orig);
    rb_enc_copy(copy, orig);
    FL_SET_RAW(copy, FL_TEST_RAW(orig, KCODE_FIXED|REG_ENCODING_NONE));
    if (RBASIC_CLASS(copy) == rb_cRegexp) {
        OBJ_FREEZE(copy);
    }

    return copy;
}

/* Returns what rb_reg_prepare_enc() returns for str without a warning, or NULL if it is not known without the checks. */
static inline rb_encoding *
reg_known_matching_encoding(VALUE re, VALUE str)
{
    int cr = rb_enc_str_coderange(str);
    int index = ENCODING_GET_INLINED(str);

    if ((cr != ENC_CODERANGE_7BIT && cr != ENC_CODERANGE_VALID) || index >= REG_NUM_KNOWN_ENCODINGS ||
        !reg_initialized_p(re)) {
        return NULL;
    }
    uint16_t known = ((struct RRegexp_and_naraku *)re)->known_matching_encodings;
    switch ((known >> reg_known_matching_encoding_shift(index, cr == ENC_CODERANGE_7BIT)) & 3) {
      case REG_MATCHING_ENCODING_OF_REGEXP:
        return RREGEXP_PTR(re)->enc;
      case REG_MATCHING_ENCODING_OF_STRING:
        if (!FL_TEST_RAW(re, REG_ENCODING_NONE)) return rb_enc_from_index(index);
        break;
    }
    return NULL;
}

NOINLINE(static rb_encoding *reg_check_matching_encoding(VALUE re, VALUE str, int warn));

static rb_encoding *
reg_check_matching_encoding(VALUE re, VALUE str, int warn)
{
    int cr = rb_enc_str_coderange(str);
    rb_encoding *str_enc = rb_enc_get(str);
    const nk_encoding_t *nk;

    if (cr == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eArgError,
            "invalid byte sequence in %s",
            rb_enc_name(str_enc));
    }

    rb_reg_check(re);
    regex_t *reg = RREGEXP_PTR(re);
    if (nk_pattern_matching_encoding(reg->pattern, str_enc->naraku_encoding, cr == ENC_CODERANGE_7BIT, &nk) != NK_SUCCESS) {
        reg_enc_error(re, str);
    }
    if (nk == reg->enc->naraku_encoding) {
        return reg->enc;
    }
    if (warn && (RBASIC(re)->flags & REG_ENCODING_NONE) &&
        str_enc != rb_ascii8bit_encoding() &&
        cr != ENC_CODERANGE_7BIT) {
        rb_warn("historical binary regexp match /.../n against %s string",
                rb_enc_name(str_enc));
    }
    return reg_encoding_of(nk, str_enc);
}

static inline rb_encoding *
rb_reg_prepare_enc(VALUE re, VALUE str, int warn)
{
    rb_encoding *known = reg_known_matching_encoding(re, str);
    return known ? known : reg_check_matching_encoding(re, str, warn);
}

static struct rb_regexp_variant *
reg_find_encoding(struct rb_regexp_variant *variant, rb_encoding *enc)
{
    for (; variant; variant = variant->next) {
        if (variant->reg.enc == enc) return variant;
    }
    return NULL;
}

static inline struct reg_stateless *
reg_find_stateless(VALUE re, rb_encoding *enc)
{
    struct reg_stateless *stateless =
        rbimpl_atomic_ptr_load((void **)&((struct RRegexp_and_naraku *)re)->stateless, RBIMPL_ATOMIC_ACQUIRE);
    for (; stateless; stateless = stateless->next) {
        if (stateless->enc == enc) return stateless;
    }
    return NULL;
}

NOINLINE(static regex_t *reg_new_variant(VALUE re, rb_encoding *enc, bool caller_owned, bool borrowed,
                                         struct rb_reg_program_use **use, struct rb_regexp_variant *head));
static regex_t *reg_owned_variant(VALUE re, rb_encoding *enc);
static regex_t *reg_add_variant(VALUE re, rb_encoding *enc, nk_program_t *program, bool borrowed,
                                struct rb_reg_program_use **use, struct rb_regexp_variant *head);

NOINLINE(static regex_t *reg_literal_variant(VALUE re, rb_encoding *enc, struct rb_reg_program_use **use));

/* Returns the program of enc of the literal that re shares, which the first that needs it publishes. */
static regex_t *
reg_literal_variant(VALUE re, rb_encoding *enc, struct rb_reg_program_use **use)
{
    struct reg_literal *literal = (struct reg_literal *)((struct RRegexp_and_naraku *)re)->shared;
    struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(literal->variants);
    struct rb_regexp_variant *variant = reg_find_encoding(head, enc);
    if (!variant) {
        nk_program_t *program = NULL;
        nk_error_t r = nk_program_new(RREGEXP_PTR(re)->pattern, enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
        if (r != NK_SUCCESS) {
            if (r == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
            rb_reg_raise((const char *)nk_error_message(r), re);
        }
        variant = reg_variant_alloc();
        if (!variant) {
            nk_program_free(program);
            rb_memerror();
        }
        variant->reg = *RREGEXP_PTR(re);
        variant->reg.program = program;
        variant->reg.enc = enc;
        variant->use = (struct rb_reg_program_use){0};
        for (;;) {
            variant->next = head;
            struct rb_regexp_variant *previous = RUBY_ATOMIC_PTR_CAS(literal->variants, head, variant);
            if (previous == head) break;
            head = previous;
            struct rb_regexp_variant *published = reg_find_encoding(head, enc);
            if (published) {
                reg_variant_free(variant);
                variant = published;
                break;
            }
        }
    }
    RUBY_ATOMIC_PTR_SET(((struct RRegexp_and_naraku *)re)->literal_variant, variant);
    *use = &variant->use;
    return &variant->reg;
}

/* use is NULL if caller_owned. */
static inline regex_t *
reg_prepare_re(VALUE re, VALUE str, bool caller_owned, struct rb_reg_program_use **use)
{
    rb_encoding *enc = rb_reg_prepare_enc(re, str, 1);

    regex_t *reg = RREGEXP_PTR(re);
    if (reg->enc == enc && reg->program) {
        if (use) *use = &((struct RRegexp_and_naraku *)re)->shared->use;
        return reg;
    }

    struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
    struct rb_regexp_variant *cached = reg_find_encoding(head, enc);
    if (cached && !caller_owned) {
        *use = &cached->use;
        return &cached->reg;
    }
    if (!caller_owned) {
        struct rb_regexp_variant *borrowed = RUBY_ATOMIC_PTR_LOAD(((struct RRegexp_and_naraku *)re)->literal_variant);
        if (borrowed && borrowed->reg.enc == enc) {
            *use = &borrowed->use;
            return &borrowed->reg;
        }
        struct reg_shared *shared = ((struct RRegexp_and_naraku *)re)->shared;
        if (shared->literal && ((struct reg_literal *)shared)->origin == REG_ORIGIN_CONSTANT_INTERPOLATION) {
            return reg_literal_variant(re, enc, use);
        }
    }
    return reg_new_variant(re, enc, caller_owned, false, use, head);
}

/*
 * head is the list of the variants that reg_prepare_re() looked up enc in.  A borrowed variant is one more program of
 * enc for a matching while the matchings of the other Ractors hold the others, and the matching holds it already.
 */
static regex_t *
reg_new_variant(VALUE re, rb_encoding *enc, bool caller_owned, bool borrowed, struct rb_reg_program_use **use,
                struct rb_regexp_variant *head)
{
    if (caller_owned) return reg_owned_variant(re, enc);

    nk_program_t *program = NULL;
    nk_error_t r = nk_program_new(RREGEXP_PTR(re)->pattern, enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
    if (r != NK_SUCCESS) {
        if (r == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
        rb_reg_raise((const char *)nk_error_message(r), re);
    }
    return reg_add_variant(re, enc, program, borrowed, use, head);
}

/*
 * Returns a copy of the regexp of re with a program of enc and with a pattern and names of its own, parsed again from
 * the source, which the caller frees with onig_free().
 */
static regex_t *
reg_owned_variant(VALUE re, rb_encoding *enc)
{
    VALUE src = RREGEXP_SRC(re);
    onig_errmsg_buffer err = "";
    rb_encoding *reg_enc;
    regex_t copy;
    if (!reg_compile(&copy, RSTRING_PTR(src), RSTRING_LEN(src), RREGEXP_PTR(re)->enc, rb_reg_options(re),
                     reg_resources(re), reg_feature_set(re), true, false, err, &reg_enc)) {
        rb_reg_raise(err, re);
    }

    nk_program_t *program = NULL;
    nk_error_t r = nk_program_new(RREGEXP_PTR(re)->pattern, enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
    /* onig_free() releases with libc free(), so don't use ALLOC here. */
    regex_t *reg = r == NK_SUCCESS ? malloc(sizeof(regex_t)) : NULL;
    if (!reg) {
        nk_program_free(program);
        onig_free_body(&copy);
        if (r != NK_SUCCESS && r != NK_ERR_MEMORY_ALLOCATION_FAILED) {
            rb_reg_raise((const char *)nk_error_message(r), re);
        }
        rb_memerror();
    }
    *reg = *RREGEXP_PTR(re);
    reg->pattern = copy.pattern;
    reg->name_group_numbers = copy.name_group_numbers;
    reg->program = program;
    reg->enc = enc;
    return reg;
}

/* Adds program of enc to re as reg_new_variant() does. */
static regex_t *
reg_add_variant(VALUE re, rb_encoding *enc, nk_program_t *program, bool borrowed, struct rb_reg_program_use **use,
                struct rb_regexp_variant *head)
{
    struct rb_regexp_variant *variant = reg_variant_alloc();
    if (!variant) {
        nk_program_free(program);
        rb_memerror();
    }
    variant->reg = *RREGEXP_PTR(re);
    variant->reg.program = program;
    variant->reg.enc = enc;
    variant->use = (struct rb_reg_program_use){.in_use = borrowed};

    /* Published variants stay alive with re, and only their use and the head of
     * the list change; a failed CAS may mean another Ractor compiled this encoding. */
    for (;;) {
        variant->next = head;
        struct rb_regexp_variant *previous = RUBY_ATOMIC_PTR_CAS(RREGEXP(re)->variants, head, variant);
        if (previous == head) break;

        head = previous;
        struct rb_regexp_variant *cached = borrowed ? NULL : reg_find_encoding(head, enc);
        if (cached) {
            /* Discard our reg and use the cached version */
            reg_variant_free(variant);
            variant = cached;
            break;
        }
    }
    if (rb_multi_ractor_p() && variant->reg.program == program) {
        struct reg_stateless *stateless = reg_find_stateless(re, enc);
        if (stateless) RUBY_ATOMIC_SET(stateless->leftovers, 1);
    }

    RB_GC_GUARD(re);
    *use = &variant->use;
    return &variant->reg;
}

#define REG_PROGRAM_GIVEN_OUT ((rb_atomic_t)1 << 30)

/* Callers of this public API free the result with onig_free() if it is not
 * RREGEXP_PTR(re), so return a copy and keep variants private. */
/*
 * Gives re without a first program the first program of its encoding, which it owns as one made with it.  The
 * regexps that share the pattern of a literal, or another of the sharers, keep none, as the last sharer frees what
 * its copy of reg refers to.  Another Ractor may share the pattern at once, so only one Ractor writes it.
 */
static void
reg_give_first_program(VALUE re)
{
    regex_t *reg = RREGEXP_PTR(re);
    struct reg_shared *shared = ((struct RRegexp_and_naraku *)re)->shared;
    if (reg->program || rb_multi_ractor_p() || shared->literal || ((struct RRegexp_and_naraku *)re)->program_borrowed ||
        RUBY_ATOMIC_LOAD(shared->count) != 1) {
        return;
    }
    nk_program_t *program = NULL;
    nk_error_t r = nk_program_new(reg->pattern, reg->enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
    if (r != NK_SUCCESS) {
        if (r == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
        rb_reg_raise((const char *)nk_error_message(r), re);
    }
    /* The loser frees its program and takes that of the winner. */
    if (RUBY_ATOMIC_PTR_CAS(reg->program, NULL, program) != NULL) nk_program_free(program);
}

regex_t *
rb_reg_prepare_re(VALUE re, VALUE str)
{
    if (RREGEXP_PTR(re)->pattern && rb_reg_prepare_enc(re, str, 0) == RREGEXP_PTR(re)->enc) {
        reg_give_first_program(re);
    }
    regex_t *reg = reg_prepare_re(re, str, true, NULL);
    if (reg == RREGEXP_PTR(re)) {
        /* The matchings of another Ractor may hold the program while the caller matches with it. */
        if (rb_multi_ractor_p()) return reg_new_variant(re, reg->enc, true, false, NULL, NULL);
        /* Callers match with the program without counting in in_use, which never returns to 0 to release its fast
         * compile once it has this bit. */
        ((struct RRegexp_and_naraku *)re)->shared->use.in_use |= REG_PROGRAM_GIVEN_OUT;
    }
    return reg;
}

uint64_t
rb_reg_clock(void *_)
{
    return (uint64_t)rb_hrtime_now();
}

static VALUE
reg_check_ints_i(VALUE _)
{
    rb_thread_check_ints();
    return Qnil;
}

static bool
reg_interrupt_check(void *ctx_)
{
    struct rb_reg_match_context *ctx = ctx_;

    if (!RUBY_VM_INTERRUPTED_ANY(GET_EC())) return false;
    rb_protect(reg_check_ints_i, Qnil, &ctx->interrupt_state);
    return ctx->interrupt_state != 0;
}

static inline bool
reg_hold_program(struct rb_reg_program_use *use)
{
    return RUBY_ATOMIC_LOAD(use->in_use) == 0 && RUBY_ATOMIC_CAS(use->in_use, 0, 1) == 0;
}

/* The use of a matching with a stateless program, which it does not hold; in_use never comes down to 0. */
static struct rb_reg_program_use reg_stateless_use = {.in_use = REG_PROGRAM_GIVEN_OUT};

static inline regex_t *
reg_stateless_program(VALUE re, struct reg_stateless *stateless)
{
    return stateless->reg ? stateless->reg : RREGEXP_PTR(re);
}

static bool
reg_leftover_p(struct rb_regexp_variant *variant, struct reg_stateless *stateless)
{
    return variant->reg.enc == stateless->enc && &variant->reg != stateless->reg;
}

NOINLINE(static void reg_free_leftovers(VALUE re, struct reg_stateless *stateless));

/*
 * Frees the variants of the encoding of stateless but it that no matching holds, as no matching takes them after
 * stateless is published, while the other Ractors stop where they refer to no variant that they do not hold: out of
 * their matchings or at the interrupt checks in them.
 */
static void
reg_free_leftovers(VALUE re, struct reg_stateless *stateless)
{
    bool any = false;
    for (struct rb_regexp_variant *variant = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants); variant && !any;
         variant = variant->next) {
        any = reg_leftover_p(variant, stateless) && RUBY_ATOMIC_LOAD(variant->use.in_use) == 0;
    }
    if (!any) return;

    RB_VM_LOCKING() {
        if (RUBY_ATOMIC_LOAD(stateless->leftovers)) {
            rb_vm_barrier();
            bool held = false;
            struct rb_regexp_variant **p = &RREGEXP(re)->variants;
            while (*p) {
                struct rb_regexp_variant *variant = *p;
                if (reg_leftover_p(variant, stateless) && variant->use.in_use == 0) {
                    *p = variant->next;
                    reg_variant_free(variant);
                    continue;
                }
                held = held || reg_leftover_p(variant, stateless);
                p = &variant->next;
            }
            if (!held) RUBY_ATOMIC_SET(stateless->leftovers, 0);
        }
    }
    RB_GC_GUARD(re);
}

NOINLINE(static regex_t *reg_borrow_program(VALUE re, rb_encoding *enc, struct rb_reg_program_use **use));

/*
 * Holds reg of re, whose use is *use, for a matching until reg_leave_program(), and returns what the matching holds.
 * While more than one Ractor runs, a program is held by one matching at a time, and the matching borrows a program
 * of the encoding of reg, or runs with the stateless program of the encoding without holding it.
 */
static inline regex_t *
reg_enter_program(VALUE re, regex_t *reg, struct rb_reg_program_use **use)
{
    if (!rb_multi_ractor_p()) {
        (*use)->in_use++;
        return reg;
    }
    struct reg_stateless *stateless = reg_find_stateless(re, reg->enc);
    if (stateless) {
        if (rbimpl_atomic_load(&stateless->leftovers, RBIMPL_ATOMIC_RELAXED)) reg_free_leftovers(re, stateless);
        *use = &reg_stateless_use;
        return reg_stateless_program(re, stateless);
    }
    /* Without variants, reg is the only program. */
    if (!RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants) && reg_hold_program(*use)) return reg;
    return reg_borrow_program(re, reg->enc, use);
}

/*
 * Holds the first program of enc that no matching holds, or a new one, trying the programs of enc (that of re, and
 * then the variants) from the position that the id of the current Ractor gives, so that the matchings of a Ractor
 * hold the same program as long as the number of the programs stays.
 */
static regex_t *
reg_borrow_program(VALUE re, rb_encoding *enc, struct rb_reg_program_use **use)
{
    regex_t *reg = RREGEXP_PTR(re);
    struct rb_reg_program_use *first =
        reg->enc == enc && reg->program ? &((struct RRegexp_and_naraku *)re)->shared->use : NULL;
    struct reg_shared *shared = ((struct RRegexp_and_naraku *)re)->shared;
    if (!first && shared->literal) {
        struct rb_regexp_variant *variant =
            reg_find_encoding(RUBY_ATOMIC_PTR_LOAD(((struct reg_literal *)shared)->variants), enc);
        if (variant) {
            reg = &variant->reg;
            first = &variant->use;
        }
    }
    struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
    size_t num_programs = first != NULL;
    for (struct rb_regexp_variant *variant = head; variant; variant = variant->next) {
        num_programs += variant->reg.enc == enc;
    }
    unsigned int start = 0;
    if (num_programs > 1) start = (unsigned int)rb_ractor_id(GET_RACTOR()) % (unsigned int)num_programs;

    for (int pass = 0; pass < 2; pass++) {
        size_t position = 0;
        if (first) {
            if ((position >= start) == (pass == 0) && reg_hold_program(first)) {
                *use = first;
                return reg;
            }
            position++;
        }
        for (struct rb_regexp_variant *variant = head; variant; variant = variant->next) {
            if (variant->reg.enc != enc) continue;
            if ((position >= start) == (pass == 0) && reg_hold_program(&variant->use)) {
                *use = &variant->use;
                return &variant->reg;
            }
            position++;
        }
    }
    return reg_new_variant(re, enc, false, true, use, head);
}

/*
 * About the matchings whose compare-and-swap of in_use (6 ns each) takes as long as nk_program_complete() of a usual
 * pattern (7 us).
 */
#define REG_LENDINGS_TO_COMPLETE 1200

/* Publishes reg of re as the stateless program of its encoding unless one is published. */
static void
reg_publish_stateless(VALUE re, regex_t *reg)
{
    struct reg_stateless **slot = &((struct RRegexp_and_naraku *)re)->stateless;
    struct reg_stateless *head = RUBY_ATOMIC_PTR_LOAD(*slot);
    struct reg_stateless *stateless = NULL;

    for (;;) {
        for (struct reg_stateless *s = head; s; s = s->next) {
            if (s->enc == reg->enc) {
                if (stateless) reg_stateless_free(stateless);
                return;
            }
        }
        if (!stateless) {
            stateless = reg_line_malloc(sizeof(*stateless));
            if (!stateless) return;
            rb_gc_adjust_memory_usage((ssize_t)sizeof(*stateless));
        }
        *stateless = (struct reg_stateless){
            .next = head,
            .enc = reg->enc,
            .reg = reg == RREGEXP_PTR(re) ? NULL : reg,
            .leftovers = 1,
        };
        struct reg_stateless *previous = RUBY_ATOMIC_PTR_CAS(*slot, head, stateless);
        if (previous == head) return;
        head = previous;
    }
}

NOINLINE(static void reg_complete(VALUE re, regex_t *reg, struct rb_reg_program_use *use));

/* Called by the matching that holds reg alone. */
static void
reg_complete(VALUE re, regex_t *reg, struct rb_reg_program_use *use)
{
    nk_program_t *program = reg->program;
    if (!nk_program_stateless(program) && (reg_find_stateless(re, reg->enc) || !nk_program_complete(program))) {
        use->lent++;
        return;
    }
    reg_publish_stateless(re, reg);
}

/* use is reg_stateless_use for a stateless program, which the matching does not hold. */
static inline void
reg_leave_program(VALUE re, regex_t *reg, struct rb_reg_program_use *use)
{
    if (rb_multi_ractor_p()) {
        if (use == &reg_stateless_use) return;
        /* While more than one Ractor runs, only the matchings that hold the program change use. */
        rb_atomic_t in_use = RUBY_ATOMIC_LOAD(use->in_use);
        if (in_use == 1) {
            nk_program_release_fast_compile(reg->program);
            if (use->lent < REG_LENDINGS_TO_COMPLETE) use->lent++;
            else if (use->lent == REG_LENDINGS_TO_COMPLETE) reg_complete(re, reg, use);
        }
        rbimpl_atomic_store(&use->in_use, in_use - 1, RBIMPL_ATOMIC_RELEASE);
    }
    else if (--use->in_use == 0) {
        nk_program_release_fast_compile(reg->program);
    }
}

static inline rb_hrtime_t
reg_match_timelimit(const regex_t *reg)
{
    return reg->timelimit ? reg->timelimit : rb_reg_match_time_limit;
}

static void
reg_match_context_init(struct rb_reg_match_context *ctx, const regex_t *reg, rb_hrtime_t timelimit)
{
    ctx->settings = (nk_match_settings_t){
        /* Naraku reads the clock only for a timeout. */
        .clock = rb_reg_clock,
        .interrupt_check = reg_interrupt_check,
        .interrupt_data = ctx,
    };
    ctx->interrupt_state = 0;
    if (timelimit) {
        ctx->limits = *nk_program_match_limits(reg->program);
        ctx->limits.match_timeout_ns = timelimit;
        ctx->settings.match_limits = &ctx->limits;
    }
}

NORETURN(static void reg_match_error(nk_error_t err, VALUE re));

static void
reg_match_error(nk_error_t err, VALUE re)
{
    switch (err) {
      case NK_ERR_MEMORY_ALLOCATION_FAILED:
        rb_memerror();
      case NK_ERR_MATCH_TIMEOUT:
        rb_raise(rb_eRegexpTimeoutError, "regexp match timeout");
      case NK_ERR_MATCH_STACK_LIMIT_EXCEEDED:
      case NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED:
        rb_raise(rb_eRegexpMemoryLimitError, "%s", (const char *)nk_error_message(err));
      default:
        rb_reg_raise((const char *)nk_error_message(err), re);
    }
}

static void
reg_check_modified(VALUE str, VALUE lock, const char *ptr, rb_len_t len)
{
    /* not locked by this: the owner of the lock may have modified str */
    if (lock != Qtrue && (RSTRING_PTR(str) != ptr || RSTRING_LEN(str) != len)) {
        rb_raise(rb_eRuntimeError, "string modified");
    }
}

/*
 * The API of Onigmo must not be left by a non-local exit, which leaks what a matching has allocated.  While
 * rb_reg_onig_match() runs it, what the interrupts raise in rb_reg_check_ints() is caught and raised again after it
 * has returned.  The other users of the API (C extensions) and the platforms without thread-local variables get the
 * former behavior.
 */
#if defined(RB_THREAD_LOCAL_SPECIFIER)
# define REG_THREAD_LOCAL RB_THREAD_LOCAL_SPECIFIER
#elif defined(_MSC_VER)
# define REG_THREAD_LOCAL __declspec(thread)
#elif defined(_WIN32) && defined(__GNUC__)
# define REG_THREAD_LOCAL __thread
#endif

#ifdef REG_THREAD_LOCAL
static REG_THREAD_LOCAL int reg_onig_depth;
static REG_THREAD_LOCAL int reg_onig_interrupt_state;
#endif

static inline void
reg_onig_begin(void)
{
#ifdef REG_THREAD_LOCAL
    reg_onig_depth++;
#endif
}

static inline void
reg_onig_end(void)
{
#ifdef REG_THREAD_LOCAL
    reg_onig_depth--;
#endif
}

/* Called by the matchings of the API of Onigmo; true stops the matching with ONIGERR_TIMEOUT, and
 * rb_reg_onig_match() raises again what the interrupts raised. */
bool
rb_reg_check_ints(void *_)
{
#ifdef REG_THREAD_LOCAL
    if (reg_onig_depth > 0) {
        int depth = reg_onig_depth, state;

        if (!RUBY_VM_INTERRUPTED_ANY(GET_EC())) return false;
        /* The interrupts may run Ruby code (e.g. a trap handler), which may
         * use the API of Onigmo in turn. */
        reg_onig_depth = 0;
        rb_protect(reg_check_ints_i, Qnil, &state);
        reg_onig_depth = depth;
        if (state) {
            reg_onig_interrupt_state = state;
            return true;
        }
        return false;
    }
#endif
    rb_thread_check_ints();
    return false;
}

static void
reg_onig_raise_interrupt(void)
{
#ifdef REG_THREAD_LOCAL
    int state = reg_onig_interrupt_state;
    if (!state) return;
    reg_onig_interrupt_state = 0;
    rb_jump_tag(state);
#endif
}

OnigPosition
rb_reg_onig_match(VALUE re, VALUE str,
                  OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                  void *args, struct re_registers *regs)
{
    struct rb_reg_program_use *use;
    regex_t *reg = reg_enter_program(re, reg_prepare_re(re, str, false, &use), &use);

    /* Interrupt checks in the match may run other threads: don't let them
     * modify str.  The match always returns, as interrupts raise after it. */
    const char *const ptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    VALUE lock = rb_str_try_locktmp(str);
    reg_onig_begin();
    OnigPosition result = match(reg, str, regs, args);
    reg_onig_end();
    reg_leave_program(re, reg, use);
    rb_str_try_unlocktmp(str, lock);

    RB_GC_GUARD(re);
    RB_GC_GUARD(str);
    RB_GC_GUARD(lock);

    reg_onig_raise_interrupt();
    reg_check_modified(str, lock, ptr, len);

    if (result < 0) {
        switch (result) {
          case ONIG_MISMATCH:
            break;
          case ONIGERR_MEMORY:
            rb_memerror();
          case ONIGERR_TIMEOUT:
            rb_raise(rb_eRegexpTimeoutError, "regexp match timeout");
          case ONIGERR_MATCH_STACK_LIMIT_OVER:
            reg_match_error(NK_ERR_MATCH_STACK_LIMIT_EXCEEDED, re);
          /* The API of Onigmo gives the other errors of Naraku negated. */
          case -(OnigPosition)NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED:
            reg_match_error(NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED, re);
          default: {
            onig_errmsg_buffer err = "";
            onig_error_code_to_str((UChar*)err, result);
            rb_reg_raise(err, re);
          }
        }
    }

    return result;
}

enum reg_matching_kind {
    REG_SEARCH_FORWARD,
    REG_SEARCH_EXISTS,
    REG_SEARCH_BACKWARD,
    REG_SEARCH_NEXT,
    REG_MATCH_AT,
};

void
rb_reg_match_series_restart(struct rb_reg_match_series *series)
{
    if (!series->program) return;
    nk_match_iter_destroy(&series->iter);
    series->program = NULL;
}

NOINLINE(static nk_error_t reg_match_series_begin(struct rb_reg_match_series *series,
                                                  const struct rb_reg_successive_matches *matches, const regex_t *reg,
                                                  rb_hrtime_t timelimit, nk_encoding_cache_t *cache, const char *ptr,
                                                  rb_len_t len, nk_match_t *match, bool *matched));

/*
 * Takes the next of the successive matches of series with reg by a new iterator from the end of the last match, for
 * the first match, or when the last iterator was for another program or timeout or the caller restarted series: the
 * string may have another encoding, and Regexp.timeout may change, after a block of the successive matches.
 */
static nk_error_t
reg_match_series_begin(struct rb_reg_match_series *series, const struct rb_reg_successive_matches *matches,
                       const regex_t *reg, rb_hrtime_t timelimit, nk_encoding_cache_t *cache, const char *ptr,
                       rb_len_t len, nk_match_t *match, bool *matched)
{
    struct rb_reg_match_context *ctx = &series->ctx;

    rb_reg_match_series_restart(series);
    reg_match_context_init(ctx, reg, timelimit);
    size_t start = (size_t)(matches->matched ? matches->end : matches->start);
    nk_match_iter_init(&series->iter, reg->program, &ctx->settings, cache, (const uint8_t *)ptr, (size_t)len,
                       (nk_span_t){start, (size_t)len}, false);
    series->program = reg->program;
    series->timelimit = timelimit;

    nk_error_t err = nk_match_iter_next(&series->iter, match, matched);
    /* The new iterator may find the last match again where it begins. */
    if (matches->matched && err == NK_SUCCESS && *matched &&
        match->captures[0].begin == (size_t)matches->beg && match->captures[0].end == (size_t)matches->end) {
        err = nk_match_iter_next(&series->iter, match, matched);
    }
    return err;
}

ALWAYS_INLINE(static OnigPosition reg_run_in(VALUE re, VALUE str, enum reg_matching_kind kind, rb_len_t beg,
                                             rb_len_t pos, struct rb_reg_match_series *series,
                                             const struct rb_reg_successive_matches *matches,
                                             struct rb_reg_match_context *ctx, struct re_registers *regs));

/* ctx is that of series for REG_SEARCH_NEXT, and an uninitialized one for the others. */
static inline OnigPosition
reg_run_in(VALUE re, VALUE str, enum reg_matching_kind kind, rb_len_t beg, rb_len_t pos,
           struct rb_reg_match_series *series, const struct rb_reg_successive_matches *matches,
           struct rb_reg_match_context *ctx, struct re_registers *regs)
{
    /* Allocated before the program is taken, as another Ractor may free a variant while this waits in a GC. */
    int num_regs = RREGEXP_PTR(re)->num_mem + 1;
    bool whole_match_only = !regs;
    VALUE captures_buf = 0;
    nk_span_t captures_on_stack[RUBY_ALLOCV_LIMIT / sizeof(nk_span_t)];
    nk_span_t *captures = whole_match_only || (size_t)num_regs <= numberof(captures_on_stack)
        ? captures_on_stack
        : rb_alloc_tmp_buffer2(&captures_buf, (rb_len_t)num_regs, sizeof(nk_span_t));
    struct rb_reg_program_use *use;
    regex_t *reg = reg_prepare_re(re, str, false, &use);
    nk_match_t match = {.captures = captures};
    bool matched = false;
    nk_encoding_cache_t *cache = reg_encoding_cache();
    nk_error_t err;

    reg = reg_enter_program(re, reg, &use);
    rb_hrtime_t timelimit = reg_match_timelimit(reg);
    if (kind != REG_SEARCH_NEXT) reg_match_context_init(ctx, reg, timelimit);

    /* Interrupt checks in the match may run other threads: don't let them
     * modify str.  The match always returns, as interrupts raise after it. */
    const char *const ptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    const uint8_t *const head = (const uint8_t *)ptr + beg;
    const size_t head_len = (size_t)(len - beg);
    VALUE lock = rb_str_try_locktmp(str);
    switch (kind) {
      case REG_SEARCH_FORWARD:
        err = nk_match(reg->program, &ctx->settings, cache, head, head_len, (nk_span_t){(size_t)pos, head_len},
                       whole_match_only, &match, &matched);
        break;
      case REG_SEARCH_EXISTS:
        err = nk_match(reg->program, &ctx->settings, cache, head, head_len, (nk_span_t){(size_t)pos, head_len},
                       true, NULL, &matched);
        break;
      case REG_SEARCH_BACKWARD:
        err = nk_match_backward(reg->program, &ctx->settings, cache, head, head_len, (nk_span_t){0, (size_t)pos},
                                whole_match_only, &match, &matched);
        break;
      case REG_SEARCH_NEXT:
        if (RB_LIKELY(series->program == reg->program && series->timelimit == timelimit)) {
            err = nk_match_iter_next(&series->iter, &match, &matched);
        }
        else {
            err = reg_match_series_begin(series, matches, reg, timelimit, cache, ptr, len, &match, &matched);
        }
        break;
      default:
        err = nk_match(reg->program, &ctx->settings, cache, head, head_len, (nk_span_t){(size_t)pos, (size_t)pos},
                       whole_match_only, &match, &matched);
        break;
    }
    reg_leave_program(re, reg, use);
    rb_str_try_unlocktmp(str, lock);

    RB_GC_GUARD(re);
    RB_GC_GUARD(str);
    RB_GC_GUARD(lock);

    if (ctx->interrupt_state) rb_jump_tag(ctx->interrupt_state);
    reg_check_modified(str, lock, ptr, len);
    if (err != NK_SUCCESS) reg_match_error(err, re);

    OnigPosition result = ONIG_MISMATCH;
    if (matched) {
        if (regs) {
            if (onig_region_resize(regs, num_regs)) rb_memerror();
            /* A group not set is NK_UNSET in both, which is ONIG_REGION_NOTPOS as an OnigPosition. */
            STATIC_ASSERT(reg_unset_is_notpos, (OnigPosition)NK_UNSET == ONIG_REGION_NOTPOS);
            for (int i = 0; i < num_regs; i++) {
                regs->beg[i] = (OnigPosition)captures[i].begin;
                regs->end[i] = (OnigPosition)captures[i].end;
            }
        }
        result = kind == REG_SEARCH_EXISTS ? pos : (OnigPosition)match.tried_at;
    }
    if (captures_buf) ALLOCV_END(captures_buf);
    return result;
}

/* False without a program, which has an error that raises at a match. */
static bool
reg_linear_time_p(VALUE re)
{
    regex_t *reg = RREGEXP_PTR(re);
    struct rb_reg_program_use *use = &((struct RRegexp_and_naraku *)re)->shared->use;

    if (!reg->program) {
        struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
        struct rb_regexp_variant *cached = reg_find_encoding(head, reg->enc);
        if (cached) {
            reg = &cached->reg;
            use = &cached->use;
        }
        else {
            nk_program_t *program = NULL;
            nk_error_t r = nk_program_new(reg->pattern, reg->enc->naraku_encoding, reg_encoding_cache(), NULL, &program);
            if (r == NK_ERR_MEMORY_ALLOCATION_FAILED) rb_memerror();
            if (r != NK_SUCCESS) return false;
            reg = reg_add_variant(re, reg->enc, program, false, &use, head);
        }
    }
    reg = reg_enter_program(re, reg, &use);
    bool linear = nk_program_linear_time(reg->program);
    reg_leave_program(re, reg, use);
    RB_GC_GUARD(re);
    return linear;
}

NOINLINE(static OnigPosition reg_search_backward(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos,
                                                  struct re_registers *regs));

static OnigPosition
reg_search_backward(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos, struct re_registers *regs)
{
    struct rb_reg_match_context ctx;
    return reg_run_in(re, str, REG_SEARCH_BACKWARD, beg, pos, NULL, NULL, &ctx, regs);
}

NOINLINE(static OnigPosition reg_search(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos, int reverse,
                                        struct re_registers *regs));

static OnigPosition
reg_search(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos, int reverse, struct re_registers *regs)
{
    if (reverse) return reg_search_backward(re, str, beg, pos, regs);
    struct rb_reg_match_context ctx;
    return reg_run_in(re, str, REG_SEARCH_FORWARD, beg, pos, NULL, NULL, &ctx, regs);
}

NOINLINE(static bool reg_search_exists(VALUE re, VALUE str, rb_len_t pos));

static bool
reg_search_exists(VALUE re, VALUE str, rb_len_t pos)
{
    struct rb_reg_match_context ctx;
    return reg_run_in(re, str, REG_SEARCH_EXISTS, 0, pos, NULL, NULL, &ctx, NULL) != ONIG_MISMATCH;
}

NOINLINE(static OnigPosition reg_match_at(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos, struct re_registers *regs));

static OnigPosition
reg_match_at(VALUE re, VALUE str, rb_len_t beg, rb_len_t pos, struct re_registers *regs)
{
    struct rb_reg_match_context ctx;
    return reg_run_in(re, str, REG_MATCH_AT, beg, pos, NULL, NULL, &ctx, regs);
}

static void
reg_match_series_free_positions(struct rb_reg_match_series *series)
{
    if (series->last.allocated > ONIG_NREGION) {
        ruby_xfree(series->last.beg < series->next.beg ? series->last.beg : series->next.beg);
    }
}

void
rb_reg_match_series_destroy(struct rb_reg_match_series *series)
{
    rb_reg_match_series_restart(series);
    reg_match_series_free_positions(series);
}

/* Makes the registers of series hold matches of num_regs registers, forgetting the last match if they grow. */
static void
reg_match_series_prepare(struct rb_reg_match_series *series, int num_regs)
{
    int cap = num_regs < ONIG_NREGION ? ONIG_NREGION : num_regs;
    if (series->last.allocated >= cap) return;

    reg_match_series_free_positions(series);
    series->last = series->next = (struct re_registers){0};
    OnigPosition *buf = cap == ONIG_NREGION ? series->positions : ALLOC_N(OnigPosition, (size_t)cap * 4);
    series->last = (struct re_registers){.allocated = cap, .num_regs = 0, .beg = buf, .end = buf + cap};
    series->next = (struct re_registers){.allocated = cap, .num_regs = 0, .beg = buf + 2 * cap, .end = buf + 3 * cap};
}

rb_len_t
rb_reg_search_next(VALUE re, VALUE str, struct rb_reg_successive_matches *matches, struct rb_reg_match_series *series,
                   int set_backref_str, VALUE *set_match)
{
    if (!matches->matched && (matches->start < 0 || matches->start > RSTRING_LEN(str))) {
        rb_backref_set(Qnil);
        return -1;
    }

    rb_reg_check(re);

    reg_match_series_prepare(series, RREGEXP_PTR(re)->num_mem + 1);
    OnigPosition result = reg_run_in(re, str, REG_SEARCH_NEXT, 0, 0, series, matches, &series->ctx, &series->next);
    if (result != ONIG_MISMATCH) {
        struct re_registers last = series->last;
        series->last = series->next;
        series->next = last;
        matches->matched = true;
        matches->beg = series->last.beg[0];
        matches->end = series->last.end[0];
    }

    reg_set_match(re, str, result, &series->last, set_backref_str, set_match);
    return result;
}

void
rb_reg_set_last_match(VALUE re, VALUE str, const struct rb_reg_match_series *series, VALUE *match)
{
    reg_set_match(re, str, series->last.num_regs ? 0 : ONIG_MISMATCH, &series->last, 1, match);
}

static size_t
reg_memsize(VALUE re)
{
    regex_t *reg = RREGEXP_PTR(re);
    size_t size = 0;

    /* As with a shared string, the original regexp counts what the others share with it. */
    if (!((struct RRegexp_and_naraku *)re)->program_borrowed) {
        if (reg->program) size += nk_program_size(reg->program);
        if (reg->name_group_numbers) {
            size_t num_names;
            const nk_group_name_t *names = nk_pattern_group_names(reg->pattern, &num_names);
            for (size_t i = 0; i < num_names; i++) {
                size += names[i].num_groups * sizeof(int);
            }
        }
    }
    for (struct rb_regexp_variant *variant = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
         variant; variant = variant->next) {
        size += sizeof(*variant) + nk_program_size(variant->reg.program);
    }
    for (struct reg_stateless *stateless = ((struct RRegexp_and_naraku *)re)->stateless; stateless;
         stateless = stateless->next) {
        size += sizeof(*stateless);
    }
    return size;
}

size_t
rb_reg_memsize(VALUE re)
{
    /* A GC, which must not take the VM lock with the barrier, calls this only in its checks for debugging. */
    if (!rb_multi_ractor_p() || rb_during_gc()) return reg_memsize(re);

    size_t size = 0;
    RB_VM_LOCKING() {
        /* The other Ractors stop out of their matchings or at the interrupt checks in them, where the programs that
         * they hold are not being changed. */
        rb_vm_barrier();
        size = reg_memsize(re);
    }
    return size;
}

void
rb_reg_free(VALUE re)
{
    reg_release(RREGEXP_PTR(re), ((struct RRegexp_and_naraku *)re)->shared);
    struct rb_regexp_variant *variant = RREGEXP(re)->variants;
    while (variant) {
        struct rb_regexp_variant *next = variant->next;
        reg_variant_free(variant);
        variant = next;
    }
    struct reg_stateless *stateless = ((struct RRegexp_and_naraku *)re)->stateless;
    while (stateless) {
        struct reg_stateless *next = stateless->next;
        reg_stateless_free(stateless);
        stateless = next;
    }
}

static void
re_warn(const char *s)
{
    rb_warn("%s", s);
}

static void
reg_engine_init(void)
{
    onig_set_warn_func(re_warn);
    onig_set_verb_warn_func(re_warn);
}

VALUE
rb_reg_new_from_values(rb_len_t cnt, const VALUE *elements, int opt)
{
    VALUE str = rb_str_concat_literals(cnt, elements);
    /* The compilers mark the literals that interpolate only constants, so the others interpolate more. */
    enum reg_origin origin = opt & RB_REG_CONSTANT_INTERPOLATION ? REG_ORIGIN_CONSTANT_INTERPOLATION : REG_ORIGIN_NEW;

    opt &= ~RB_REG_CONSTANT_INTERPOLATION;
    VALUE re = rb_reg_alloc();
    onig_errmsg_buffer err = "";
    reg_set_feature_set(re, rb_caller_regexp_feature_set());
    if (rb_reg_initialize_str(re, str, opt, origin, err, NULL, 0) != 0) {
        rb_reg_raise_str(str, opt, err);
    }
    return re;
}
