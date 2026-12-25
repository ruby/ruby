/*
    $Id$

    Copyright (c) 1999-2006 Minero Aoki

    This program is free software.
    You can redistribute this program under the terms of the Ruby's or 2-clause
    BSD License.  For details, see the COPYING and LICENSE.txt files.
*/

#include "ruby/ruby.h"
#include "ruby/re.h"
#include "ruby/encoding.h"

#ifndef HAVE_RB_LEN_T
typedef long rb_len_t;
# define LEN2NUM LONG2NUM
# define NUM2LEN NUM2LONG
# define PRIdLEN "ld"
#endif

#ifdef RUBY_EXTCONF_H
#  include RUBY_EXTCONF_H
#endif

#ifdef HAVE_ONIG_REGION_MEMSIZE
extern size_t onig_region_memsize(const struct re_registers *regs);
#endif

#include <stdbool.h>

#define STRSCAN_VERSION "3.2.1"


#ifdef HAVE_RB_DEPRECATE_CONSTANT
/* In ruby 3.0, defined but exposed in external headers */
extern void rb_deprecate_constant(VALUE mod, const char *name);
#else
# define rb_deprecate_constant(mod, name) ((void)0)
#endif

/* =======================================================================
                         Data Type Definitions
   ======================================================================= */

static VALUE StringScanner;
static VALUE ScanError;

static int usascii_encindex, utf8_encindex, binary_encindex;

struct strscanner
{
    /* multi-purpose flags */
    unsigned long flags;
#define FLAG_MATCHED (1 << 0)

    /* the string to scan */
    VALUE str;

    /* scan pointers */
    rb_len_t prev;   /* legal only when MATCHED_P(s) */
    rb_len_t curr;   /* always legal */

    /* the regexp register; legal only when MATCHED_P(s) */
    struct re_registers regs;

    /* regexp used for last scan */
    VALUE regex;

    /* anchor mode */
    bool fixed_anchor_p;
};

#define MATCHED_P(s)          ((s)->flags & FLAG_MATCHED)
#define MATCHED(s)            ((s)->flags |= FLAG_MATCHED)
#define CLEAR_MATCHED(s)      ((s)->flags &= ~FLAG_MATCHED)
#define CLEAR_NAMED_CAPTURES(s) ((s)->regex = Qnil)
#define CLEAR_MATCH_STATUS(s) do {\
    CLEAR_MATCHED(s);\
    CLEAR_NAMED_CAPTURES(s);\
} while (0)

#define S_PBEG(s)  (RSTRING_PTR((s)->str))
#define S_LEN(s)  (RSTRING_LEN((s)->str))
#define S_PEND(s)  (S_PBEG(s) + S_LEN(s))
#define CURPTR(s) (S_PBEG(s) + (s)->curr)
#define S_RESTLEN(s) (S_LEN(s) - (s)->curr)

#define EOS_P(s) ((s)->curr >= RSTRING_LEN((s)->str))

#define GET_SCANNER(obj,var) do {\
    (var) = check_strscan(obj);\
    if (NIL_P((var)->str)) rb_raise(rb_eArgError, "uninitialized StringScanner object");\
} while (0)

/* =======================================================================
                            Function Prototypes
   ======================================================================= */

static inline rb_len_t minl _((const rb_len_t n, const rb_len_t x));
static VALUE extract_range _((struct strscanner *p, rb_len_t beg_i, rb_len_t end_i));
static VALUE extract_beg_len _((struct strscanner *p, rb_len_t beg_i, rb_len_t len));

static struct strscanner *check_strscan _((VALUE obj));
static void strscan_mark _((void *p));
static void strscan_free _((void *p));
static size_t strscan_memsize _((const void *p));
static VALUE strscan_s_allocate _((VALUE klass));
static VALUE strscan_initialize _((int argc, VALUE *argv, VALUE self));
static VALUE strscan_init_copy _((VALUE vself, VALUE vorig));

static VALUE strscan_s_mustc _((VALUE self));
static VALUE strscan_terminate _((VALUE self));
static VALUE strscan_get_string _((VALUE self));
static VALUE strscan_set_string _((VALUE self, VALUE str));
static VALUE strscan_concat _((VALUE self, VALUE str));
static VALUE strscan_get_pos _((VALUE self));
static VALUE strscan_set_pos _((VALUE self, VALUE pos));
static VALUE strscan_do_scan _((VALUE self, VALUE regex,
                                int succptr, int getstr, int headonly));
static VALUE strscan_scan _((VALUE self, VALUE re));
static VALUE strscan_match_p _((VALUE self, VALUE re));
static VALUE strscan_skip _((VALUE self, VALUE re));
static VALUE strscan_check _((VALUE self, VALUE re));
static VALUE strscan_scan_full _((VALUE self, VALUE re,
                                  VALUE succp, VALUE getp));
static VALUE strscan_scan_until _((VALUE self, VALUE re));
static VALUE strscan_skip_until _((VALUE self, VALUE re));
static VALUE strscan_check_until _((VALUE self, VALUE re));
static VALUE strscan_search_full _((VALUE self, VALUE re,
                                    VALUE succp, VALUE getp));
static void adjust_registers_to_matched _((struct strscanner *p));
static VALUE strscan_getch _((VALUE self));
static VALUE strscan_get_byte _((VALUE self));
static VALUE strscan_peek _((VALUE self, VALUE len));
static VALUE strscan_scan_base10_integer _((VALUE self));
static VALUE strscan_unscan _((VALUE self));
static VALUE strscan_bol_p _((VALUE self));
static VALUE strscan_eos_p _((VALUE self));
static VALUE strscan_rest_p _((VALUE self));
static VALUE strscan_matched_p _((VALUE self));
static VALUE strscan_matched _((VALUE self));
static VALUE strscan_matched_size _((VALUE self));
static VALUE strscan_aref _((VALUE self, VALUE idx));
static VALUE strscan_pre_match _((VALUE self));
static VALUE strscan_post_match _((VALUE self));
static VALUE strscan_rest _((VALUE self));
static VALUE strscan_rest_size _((VALUE self));

static VALUE strscan_inspect _((VALUE self));
static VALUE inspect1 _((struct strscanner *p));
static VALUE inspect2 _((struct strscanner *p));

/* =======================================================================
                                   Utils
   ======================================================================= */

static VALUE
str_new(struct strscanner *p, const char *ptr, rb_len_t len)
{
    VALUE str = rb_str_new(ptr, len);
    rb_enc_copy(str, p->str);
    return str;
}

static inline rb_len_t
minl(const rb_len_t x, const rb_len_t y)
{
    return (x < y) ? x : y;
}

static VALUE
extract_range(struct strscanner *p, rb_len_t beg_i, rb_len_t end_i)
{
    if (beg_i > S_LEN(p)) return Qnil;
    end_i = minl(end_i, S_LEN(p));
    return str_new(p, S_PBEG(p) + beg_i, end_i - beg_i);
}

static VALUE
extract_beg_len(struct strscanner *p, rb_len_t beg_i, rb_len_t len)
{
    if (beg_i > S_LEN(p)) return Qnil;
    len = minl(len, S_LEN(p) - beg_i);
    return str_new(p, S_PBEG(p) + beg_i, len);
}

/* =======================================================================
                               Constructor
   ======================================================================= */

#ifdef RUBY_TYPED_EMBEDDABLE
#  define HAVE_RUBY_TYPED_EMBEDDABLE 1
#else
# ifdef HAVE_CONST_RUBY_TYPED_EMBEDDABLE
#  define RUBY_TYPED_EMBEDDABLE RUBY_TYPED_EMBEDDABLE
#  define HAVE_RUBY_TYPED_EMBEDDABLE 1
# else
#  define RUBY_TYPED_EMBEDDABLE 0
# endif
#endif

#ifdef HAVE_RB_GC_LOCATION
static void
strscan_compact(void *ptr)
{
    struct strscanner *p = ptr;
    p->str = rb_gc_location(p->str);
    p->regex = rb_gc_location(p->regex);
}
#else
#define rb_gc_mark_movable rb_gc_mark
#endif

static void
strscan_mark(void *ptr)
{
    struct strscanner *p = ptr;
    rb_gc_mark_movable(p->str);
    rb_gc_mark_movable(p->regex);
}

static void
strscan_free(void *ptr)
{
    struct strscanner *p = ptr;
    onig_region_free(&(p->regs), 0);
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    ruby_xfree(p);
#endif
}

static size_t
strscan_memsize(const void *ptr)
{
    size_t size = 0;
#ifndef HAVE_RUBY_TYPED_EMBEDDABLE
    size += sizeof(struct strscanner);
#endif

#ifdef HAVE_ONIG_REGION_MEMSIZE
    const struct strscanner *p = ptr;
    size += onig_region_memsize(&p->regs) - sizeof(p->regs);
#endif
    return size;
}

#ifndef RUBY_TYPED_THREAD_SAFE_FREE
#define RUBY_TYPED_THREAD_SAFE_FREE RUBY_TYPED_FREE_IMMEDIATELY
#endif

static const rb_data_type_t strscanner_type = {
    .wrap_struct_name = "StringScanner",
    .function = {
        .dmark = strscan_mark,
        .dfree = strscan_free,
        .dsize = strscan_memsize,
#ifdef HAVE_RB_GC_LOCATION
        .dcompact = strscan_compact,
#endif
    },
    .flags = RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED | RUBY_TYPED_EMBEDDABLE
};

static VALUE
strscan_s_allocate(VALUE klass)
{
    struct strscanner *p;
    VALUE obj = TypedData_Make_Struct(klass, struct strscanner, &strscanner_type, p);

    CLEAR_MATCH_STATUS(p);
    onig_region_init(&(p->regs));
    p->str = Qnil;
    return obj;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   StringScanner.new(string, fixed_anchor: false) -> string_scanner
 *
 * Returns a new `StringScanner` object whose [stored string][1]
 * is the given `string`;
 * sets the [fixed-anchor property][10]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.string        # => "foobarbaz"
 * scanner.fixed_anchor? # => false
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "foobarbaz"
 * #   rest_size: 9
 * ```
 *
 */
static VALUE
strscan_initialize(int argc, VALUE *argv, VALUE self)
{
    struct strscanner *p;
    VALUE str, options;

    p = check_strscan(self);
    rb_scan_args(argc, argv, "11", &str, &options);
    options = rb_check_hash_type(options);
    if (!NIL_P(options)) {
        VALUE fixed_anchor;
        ID keyword_ids[1];
        keyword_ids[0] = rb_intern("fixed_anchor");
        rb_get_kwargs(options, keyword_ids, 0, 1, &fixed_anchor);
        if (fixed_anchor == Qundef) {
            p->fixed_anchor_p = false;
        }
        else {
            p->fixed_anchor_p = RTEST(fixed_anchor);
        }
    }
    else {
        p->fixed_anchor_p = false;
    }
    StringValue(str);
    RB_OBJ_WRITE(self, &p->str, str);
    p->curr = 0;
    CLEAR_MATCH_STATUS(p);

    return self;
}

static struct strscanner *
check_strscan(VALUE obj)
{
    return rb_check_typeddata(obj, &strscanner_type);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   dup -> shallow_copy
 *
 * Returns a shallow copy of `self`;
 * the [stored string][1] in the copy is the same string as in `self`.
 */
static VALUE
strscan_init_copy(VALUE vself, VALUE vorig)
{
    struct strscanner *self, *orig;

    self = check_strscan(vself);
    orig = check_strscan(vorig);
    if (self != orig) {
	self->flags = orig->flags;
	RB_OBJ_WRITE(vself, &self->str, orig->str);
	self->prev = orig->prev;
	self->curr = orig->curr;
	RB_OBJ_WRITE(vself, &self->regex, orig->regex);
	self->fixed_anchor_p = orig->fixed_anchor_p;
	if (rb_reg_region_copy(&self->regs, &orig->regs))
	    rb_memerror();
	RB_GC_GUARD(vorig);
    }

    return vself;
}

/* =======================================================================
                          Instance Methods
   ======================================================================= */

/*
 * call-seq:
 *   StringScanner.must_C_version -> self
 *
 * Returns +self+; defined for backward compatibility.
 */

 /* :nodoc: */
static VALUE
strscan_s_mustc(VALUE self)
{
    return self;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   reset -> self
 *
 * Sets both [byte position][2] and [character position][7] to zero,
 * and clears [match values][9];
 * returns +self+:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.exist?(/bar/)          # => 6
 * scanner.reset                  # => #<StringScanner 0/9 @ "fooba...">
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "foobarbaz"
 * #   rest_size: 9
 * # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_reset(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    p->curr = 0;
    CLEAR_MATCH_STATUS(p);
    return self;
}

/*
 * :markup: markdown
 * :call-seq:
 *   terminate -> self
 *
 * :include: strscan/link_refs.txt
 * Sets the scanner to end-of-string;
 * returns +self+:
 *
 * - Sets both [positions][11] to end-of-stream.
 * - Clears [match values][9].
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string                 # => "こんにちは"
 * scanner.scan_until(/に/)
 * put_situation(scanner)
 * # Situation:
 * #   pos:       9
 * #   charpos:   3
 * #   rest:      "ちは"
 * #   rest_size: 6
 * match_values_cleared?(scanner) # => false
 *
 * scanner.terminate              # => #<StringScanner fin>
 * put_situation(scanner)
 * # Situation:
 * #   pos:       15
 * #   charpos:   5
 * #   rest:      ""
 * #   rest_size: 0
 * match_values_cleared?(scanner) # => true
 * ```
 */
static VALUE
strscan_terminate(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    p->curr = S_LEN(p);
    CLEAR_MATCH_STATUS(p);
    return self;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   string -> stored_string
 *
 * Returns the [stored string][1]:
 *
 * ```rb
 * scanner = StringScanner.new('foobar')
 * scanner.string # => "foobar"
 * scanner.concat('baz')
 * scanner.string # => "foobarbaz"
 * ```
 *
 */
static VALUE
strscan_get_string(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    return p->str;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   string = other_string -> other_string
 *
 * Replaces the [stored string][1] with the given `other_string`:
 *
 * - Sets both [positions][11] to zero.
 * - Clears [match values][9].
 * - Returns `other_string`.
 *
 * ```rb
 * scanner = StringScanner.new('foobar')
 * scanner.scan(/foo/)
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "bar"
 * #   rest_size: 3
 * match_values_cleared?(scanner) # => false
 *
 * scanner.string = 'baz'         # => "baz"
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "baz"
 * #   rest_size: 3
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_set_string(VALUE self, VALUE str)
{
    struct strscanner *p = check_strscan(self);

    StringValue(str);
    RB_OBJ_WRITE(self, &p->str, str);
    p->curr = 0;
    CLEAR_MATCH_STATUS(p);
    return str;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   concat(more_string) -> self
 *
 * - Appends the given `more_string`
 *   to the [stored string][1].
 * - Returns `self`.
 * - Does not affect the [positions][11]
 *   or [match values][9].
 *
 *
 * ```rb
 * scanner = StringScanner.new('foo')
 * scanner.string           # => "foo"
 * scanner.terminate
 * scanner.concat('barbaz') # => #<StringScanner 3/9 "foo" @ "barba...">
 * scanner.string           # => "foobarbaz"
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "barbaz"
 * #   rest_size: 6
 * ```
 *
 */
static VALUE
strscan_concat(VALUE self, VALUE str)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    StringValue(str);
    rb_str_append(p->str, str);
    return self;
}

/*
 * :markup: markdown
 * :call-seq:
 *   pos -> byte_position
 *
 * :include: strscan/link_refs.txt
 * Returns the integer [byte position][2],
 * which may be different from the [character position][7]:
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string  # => "こんにちは"
 * scanner.pos     # => 0
 * scanner.getch   # => "こ" # 3-byte character.
 * scanner.charpos # => 1
 * scanner.pos     # => 3
 * ```
 */
static VALUE
strscan_get_pos(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    return LEN2NUM(p->curr);
}

/*
 * :markup: markdown
 * :call-seq:
 *   charpos -> character_position
 *
 * :include: strscan/link_refs.txt
 * Returns the [character position][7] (initially zero),
 * which may be different from the [byte position][2]
 * given by method #pos:
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string # => "こんにちは"
 * scanner.getch  # => "こ" # 3-byte character.
 * scanner.getch  # => "ん" # 3-byte character.
 * put_situation(scanner)
 * # Situation:
 * #   pos:       6
 * #   charpos:   2
 * #   rest:      "にちは"
 * #   rest_size: 9
 * ```
 */
static VALUE
strscan_get_charpos(VALUE self)
{
    struct strscanner *p;
    const char *s;

    GET_SCANNER(self, p);

    s = EOS_P(p) ? S_PEND(p) : CURPTR(p);
    return LEN2NUM(rb_enc_strlen(S_PBEG(p), s, rb_enc_get(p->str)));
}

/*
 * :markup: markdown
 * :call-seq:
 *   pos = n -> n
 *   pointer = n -> n
 *
 * :include: strscan/link_refs.txt
 * Sets the [byte position][2] and the [character position][11];
 * returns `n`.
 *
 * Does not affect [match values][9].
 *
 * For non-negative `n`, sets the position to `n`:
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string  # => "こんにちは"
 * scanner.pos = 3 # => 3
 * scanner.rest    # => "んにちは"
 * scanner.charpos # => 1
 * ```
 *
 * For negative `n`, counts from the end of the [stored string][1]:
 *
 * ```rb
 * scanner.pos = -9 # => -9
 * scanner.pos      # => 6
 * scanner.rest     # => "にちは"
 * scanner.charpos  # => 2
 * ```
 */
static VALUE
strscan_set_pos(VALUE self, VALUE v)
{
    struct strscanner *p;
    rb_len_t i;

    GET_SCANNER(self, p);
    i = NUM2LEN(v);
    if (i < 0) i += S_LEN(p);
    if (i < 0) rb_raise(rb_eRangeError, "index out of range");
    if (i > S_LEN(p)) rb_raise(rb_eRangeError, "index out of range");
    p->curr = i;
    return LEN2NUM(i);
}

static inline UChar *
match_target(struct strscanner *p)
{
    if (p->fixed_anchor_p) {
        return (UChar *)S_PBEG(p);
    }
    else
    {
        return (UChar *)CURPTR(p);
    }
}

static inline bool
curr_char_head_p(struct strscanner *p)
{
    const char *pbeg = S_PBEG(p);
    const char *curr = CURPTR(p);

    if (curr == pbeg) return true;
    /*
     * Workaround only for backward compatibility (GH-237). The result
     * of matching from the middle of a character is undefined, so we
     * want to remove this and return nil for UTF-8 too in the future.
     *
     * This is safe for UTF-8: Onigmo treats each continuation byte as
     * a 1-byte invalid character, so it never reads past the end.
     */
    if (RB_ENCODING_GET(p->str) == utf8_encindex) return true;
    return rb_enc_left_char_head(pbeg, curr, S_PEND(p),
                                 rb_enc_get(p->str)) == curr;
}

static inline void
set_registers(struct strscanner *p, size_t pos, size_t length)
{
    const int at = 0;
    OnigRegion *regs = &(p->regs);
    onig_region_clear(regs);
    if (onig_region_resize(regs, at + 1) != 0) return;
    if (p->fixed_anchor_p) {
        regs->beg[at] = pos + p->curr;
        regs->end[at] = pos + p->curr + length;
    }
    else
    {
        regs->beg[at] = pos;
        regs->end[at] = pos + length;
    }
}

static inline void
succ(struct strscanner *p)
{
    if (p->fixed_anchor_p) {
        p->curr = p->regs.end[0];
    }
    else
    {
        p->curr += p->regs.end[0];
    }
}

static inline rb_len_t
last_match_length(struct strscanner *p)
{
    if (p->fixed_anchor_p) {
        return p->regs.end[0] - p->prev;
    }
    else
    {
        return p->regs.end[0];
    }
}

static inline rb_len_t
adjust_register_position(struct strscanner *p, rb_len_t position)
{
    if (p->fixed_anchor_p) {
        return position;
    }
    else {
        return p->prev + position;
    }
}

/* rb_reg_onig_match is available in Ruby 3.3 and later. */
#ifndef HAVE_RB_REG_ONIG_MATCH
static OnigPosition
rb_reg_onig_match(VALUE re, VALUE str,
                  OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                  void *args, struct re_registers *regs)
{
    OnigPosition result;
    regex_t *reg = rb_reg_prepare_re(re, str);

    bool tmpreg = reg != RREGEXP_PTR(re);
    if (!tmpreg) RREGEXP(re)->usecnt++;

    result = match(reg, str, regs, args);

    if (!tmpreg) RREGEXP(re)->usecnt--;
    if (tmpreg) {
        if (RREGEXP(re)->usecnt) {
            onig_free(reg);
        }
        else {
            onig_free(RREGEXP_PTR(re));
            RREGEXP_PTR(re) = reg;
        }
    }

    if (result < 0) {
        if (result != ONIG_MISMATCH) {
            rb_raise(ScanError, "regexp buffer overflow");
        }
    }

    return result;
}
#endif

static OnigPosition
strscan_match(regex_t *reg, VALUE str, struct re_registers *regs, void *args_ptr)
{
    struct strscanner *p = (struct strscanner *)args_ptr;

    if (!curr_char_head_p(p)) {
        return ONIG_MISMATCH;
    }

    return onig_match(reg,
                      match_target(p),
                      (UChar* )(CURPTR(p) + S_RESTLEN(p)),
                      (UChar* )CURPTR(p),
                      regs,
                      ONIG_OPTION_NONE);
}

static OnigPosition
strscan_search(regex_t *reg, VALUE str, struct re_registers *regs, void *args_ptr)
{
    struct strscanner *p = (struct strscanner *)args_ptr;

    if (!curr_char_head_p(p)) {
        return ONIG_MISMATCH;
    }

    return onig_search(reg,
                       match_target(p),
                       (UChar *)(CURPTR(p) + S_RESTLEN(p)),
                       (UChar *)CURPTR(p),
                       (UChar *)(CURPTR(p) + S_RESTLEN(p)),
                       regs,
                       ONIG_OPTION_NONE);
}

static void
strscan_enc_check(VALUE str1, VALUE str2)
{
    if (RB_ENCODING_GET(str1) != RB_ENCODING_GET(str2)) {
        rb_enc_check(str1, str2);
    }
}

static VALUE
strscan_do_scan(VALUE self, VALUE pattern, int succptr, int getstr, int headonly)
{
    struct strscanner *p;

    GET_SCANNER(self, p);

    CLEAR_MATCH_STATUS(p);
    if (S_RESTLEN(p) < 0) {
        return Qnil;
    }

    if (RB_TYPE_P(pattern, T_REGEXP)) {
        OnigPosition ret;
        RB_OBJ_WRITE(self, &p->regex, pattern);
        ret = rb_reg_onig_match(p->regex,
                                p->str,
                                headonly ? strscan_match : strscan_search,
                                (void *)p,
                                &(p->regs));

        if (ret == ONIG_MISMATCH) {
            return Qnil;
        }
    }
    else {
        StringValue(pattern);
        if (S_RESTLEN(p) < RSTRING_LEN(pattern)) {
            strscan_enc_check(p->str, pattern);
            return Qnil;
        }

        if (headonly) {
            strscan_enc_check(p->str, pattern);
            if (!curr_char_head_p(p)) {
                return Qnil;
            }

            if (memcmp(CURPTR(p), RSTRING_PTR(pattern), RSTRING_LEN(pattern)) != 0) {
                return Qnil;
            }
            set_registers(p, 0, RSTRING_LEN(pattern));
        }
        else {
            rb_encoding *enc = rb_enc_check(p->str, pattern);
            const char *search = CURPTR(p);
            rb_len_t pos, offset = 0;
            if (!curr_char_head_p(p)) {
                return Qnil;
            }
            for (;;) {
                const char *head;
                pos = rb_memsearch(RSTRING_PTR(pattern), RSTRING_LEN(pattern),
                                   search, S_RESTLEN(p) - offset, enc);
                if (pos == -1) {
                    return Qnil;
                }
                head = rb_enc_right_char_head(search, search + pos, S_PEND(p), enc);
                if (head == search + pos) break;
                /* matched in the middle of a character */
                offset += head - search;
                search = head;
            }
            set_registers(p, offset + pos, RSTRING_LEN(pattern));
        }
    }

    MATCHED(p);
    p->prev = p->curr;

    if (succptr) {
        succ(p);
    }
    {
        const rb_len_t length = last_match_length(p);
        if (getstr) {
            return extract_beg_len(p, p->prev, length);
        }
        else {
            return LEN2NUM(length);
        }
    }
}

/*
 * :markup: markdown
 * :call-seq:
 *   scan(pattern) -> substring or nil
 *
 * :include: strscan/link_refs.txt
 * Attempts to [match][17] the given `pattern`
 * at the beginning of the [target substring][3].
 *
 * If the match succeeds:
 *
 * - Returns the matched substring.
 * - Increments the [byte position][2] by <tt>substring.bytesize</tt>,
 *   and may increment the [character position][7].
 * - Sets [match values][9].
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string     # => "こんにちは"
 * scanner.pos = 6
 * scanner.scan(/に/) # => "に"
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "こん"
 * #   matched  :      "に"
 * #   post_match:     "ちは"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["に", nil]
 * #   []:
 * #     [0]:          "に"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       9
 * #   charpos:   3
 * #   rest:      "ちは"
 * #   rest_size: 6
 * ```
 *
 * If the match fails:
 *
 * - Returns `nil`.
 * - Does not increment byte and character positions.
 * - Clears match values.
 *
 * ```rb
 * scanner.scan(/nope/)           # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 */
static VALUE
strscan_scan(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 1, 1, 1);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   match?(pattern) -> match_size or nil
 *
 * Attempts to [match][17] the given `pattern`
 * at the beginning of the [target substring][3];
 * does not modify the [positions][11].
 *
 * If the match succeeds:
 *
 * - Sets [match values][9].
 * - Returns the size in bytes of the matched substring.
 *
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.pos = 3
 * scanner.match?(/bar/) => 3
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "foo"
 * #   matched  :      "bar"
 * #   post_match:     "baz"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["bar", nil]
 * #   []:
 * #     [0]:          "bar"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "barbaz"
 * #   rest_size: 6
 * ```
 *
 * If the match fails:
 *
 * - Clears match values.
 * - Returns `nil`.
 * - Does not increment positions.
 *
 * ```rb
 * scanner.match?(/nope/)         # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_match_p(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 0, 0, 1);
}

/*
 * :markup: markdown
 * call-seq:
 *   skip(pattern) -> match_size or nil
 *
 * :include: strscan/link_refs.txt
 * Attempts to [match][17] the given `pattern`
 * at the beginning of the [target substring][3];
 *
 * If the match succeeds:
 *
 * - Increments the [byte position][2] by substring.bytesize,
 *   and may increment the [character position][7].
 * - Sets [match values][9].
 * - Returns the size (bytes) of the matched substring.
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string                  # => "こんにちは"
 * scanner.pos = 6
 * scanner.skip(/に/)              # => 3
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "こん"
 * #   matched  :      "に"
 * #   post_match:     "ちは"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["に", nil]
 * #   []:
 * #     [0]:          "に"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       9
 * #   charpos:   3
 * #   rest:      "ちは"
 * #   rest_size: 6
 *
 * scanner.skip(/nope/)            # => nil
 * match_values_cleared?(scanner)  # => true
 * ```
 */
static VALUE
strscan_skip(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 1, 0, 1);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   check(pattern) -> matched_substring or nil
 *
 * Attempts to [match][17] the given `pattern`
 * at the beginning of the [target substring][3];
 * does not modify the [positions][11].
 *
 * If the match succeeds:
 *
 * - Returns the matched substring.
 * - Sets all [match values][9].
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.pos = 3
 * scanner.check('bar') # => "bar"
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "foo"
 * #   matched  :      "bar"
 * #   post_match:     "baz"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["bar", nil]
 * #   []:
 * #     [0]:          "bar"
 * #     [1]:          nil
 * # => 0..1
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "barbaz"
 * #   rest_size: 6
 * ```
 *
 * If the match fails:
 *
 * - Returns `nil`.
 * - Clears all [match values][9].
 *
 * ```rb
 * scanner.check(/nope/)          # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_check(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 0, 1, 1);
}

/*
 * call-seq:
 *   scan_full(pattern, advance_pointer_p, return_string_p) -> matched_substring or length or nil
 *
 * Equivalent to one of the following:
 *
 * - +advance_pointer_p+ +true+:
 *
 *   - +return_string_p+ +true+: StringScanner#scan(pattern).
 *   - +return_string_p+ +false+: StringScanner#skip(pattern).
 *
 * - +advance_pointer_p+ +false+:
 *
 *   - +return_string_p+ +true+: StringScanner#check(pattern).
 *   - +return_string_p+ +false+: StringScanner#match?(pattern).
 *
 */

 /* :nodoc: */
static VALUE
strscan_scan_full(VALUE self, VALUE re, VALUE s, VALUE f)
{
    return strscan_do_scan(self, re, RTEST(s), RTEST(f), 1);
}

/*
 * :markup: markdown
 * :call-seq:
 *   scan_until(pattern) -> substring or nil
 *
 * :include: strscan/link_refs.txt
 * Attempts to [match][17] the given `pattern`
 * anywhere (at any [position][2]) in the [target substring][3].
 *
 * If the match attempt succeeds:
 *
 * - Sets [match values][9].
 * - Sets the [byte position][2] to the end of the matched substring;
 *   may adjust the [character position][7].
 * - Returns the matched substring.
 *
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string           # => "こんにちは"
 * scanner.pos = 6
 * scanner.scan_until(/ち/) # => "にち"
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "こんに"
 * #   matched  :      "ち"
 * #   post_match:     "は"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["ち", nil]
 * #   []:
 * #     [0]:          "ち"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       12
 * #   charpos:   4
 * #   rest:      "は"
 * #   rest_size: 3
 * ```
 *
 * If the match attempt fails:
 *
 * - Clears match data.
 * - Returns `nil`.
 * - Does not update positions.
 *
 * ```rb
 * scanner.scan_until(/nope/)     # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 */
static VALUE
strscan_scan_until(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 1, 1, 0);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   exist?(pattern) -> byte_offset or nil
 *
 * Attempts to [match][17] the given `pattern`
 * anywhere (at any [position][2])
 * n the [target substring][3];
 * does not modify the [positions][11].
 *
 * If the match succeeds:
 *
 * - Returns a byte offset:
 *   the distance in bytes between the current [position][2]
 *   and the end of the matched substring.
 * - Sets all [match values][9].
 *
 * ```rb
 * scanner = StringScanner.new('foobarbazbatbam')
 * scanner.pos = 6
 * scanner.exist?(/bat/) # => 6
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "foobarbaz"
 * #   matched  :      "bat"
 * #   post_match:     "bam"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["bat", nil]
 * #   []:
 * #     [0]:          "bat"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       6
 * #   charpos:   6
 * #   rest:      "bazbatbam"
 * #   rest_size: 9
 * ```
 *
 * If the match fails:
 *
 * - Returns `nil`.
 * - Clears all [match values][9].
 *
 * ```rb
 * scanner.exist?(/nope/)         # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_exist_p(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 0, 0, 0);
}

/*
 * :markup: markdown
 * :call-seq:
 *   skip_until(pattern) -> matched_substring_size or nil
 *
 * :include: strscan/link_refs.txt
 * Attempts to [match][17] the given `pattern`
 * anywhere (at any [position][2]) in the [target substring][3].
 *
 * If the match attempt succeeds:
 *
 * - Sets [match values][9].
 * - Sets the [byte position][2] to the end of the matched substring;
 *   may adjust the [character position][7].
 * - Returns the size of the matched substring.
 *
 * ```rb
 * scanner = StringScanner.new(HIRAGANA_TEXT)
 * scanner.string           # => "こんにちは"
 * scanner.pos = 6
 * scanner.skip_until(/ち/) # => 6
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "こんに"
 * #   matched  :      "ち"
 * #   post_match:     "は"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["ち", nil]
 * #   []:
 * #     [0]:          "ち"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       12
 * #   charpos:   4
 * #   rest:      "は"
 * #   rest_size: 3
 * ```
 *
 * If the match attempt fails:
 *
 * - Clears match values.
 * - Returns `nil`.
 * - Does not update positions.
 *
 * ```rb
 * scanner.skip_until(/nope/)     # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 */
static VALUE
strscan_skip_until(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 1, 0, 0);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   check_until(pattern) -> substring or nil
 *
 * Attempts to [match][17] the given `pattern`
 * anywhere (at any [position][2])
 * in the [target substring][3];
 * does not modify the [positions][11].
 *
 * If the match succeeds:
 *
 * - Sets all [match values][9].
 * - Returns the matched substring,
 *   which extends from the current [position][2]
 *   to the end of the matched substring.
 *
 * ```rb
 * scanner = StringScanner.new('foobarbazbatbam')
 * scanner.pos = 6
 * scanner.check_until(/bat/) # => "bazbat"
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "foobarbaz"
 * #   matched  :      "bat"
 * #   post_match:     "bam"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["bat", nil]
 * #   []:
 * #     [0]:          "bat"
 * #     [1]:          nil
 * put_situation(scanner)
 * # Situation:
 * #   pos:       6
 * #   charpos:   6
 * #   rest:      "bazbatbam"
 * #   rest_size: 9
 * ```
 *
 * If the match fails:
 *
 * - Clears all [match values][9].
 * - Returns `nil`.
 *
 * ```rb
 * scanner.check_until(/nope/)    # => nil
 * match_values_cleared?(scanner) # => true
 * ```
 *
 */
static VALUE
strscan_check_until(VALUE self, VALUE re)
{
    return strscan_do_scan(self, re, 0, 1, 0);
}

/*
 * call-seq:
 *   search_full(pattern, advance_pointer_p, return_string_p) -> matched_substring or position_delta or nil
 *
 * Equivalent to one of the following:
 *
 * - +advance_pointer_p+ +true+:
 *
 *   - +return_string_p+ +true+: StringScanner#scan_until(pattern).
 *   - +return_string_p+ +false+: StringScanner#skip_until(pattern).
 *
 * - +advance_pointer_p+ +false+:
 *
 *   - +return_string_p+ +true+: StringScanner#check_until(pattern).
 *   - +return_string_p+ +false+: StringScanner#exist?(pattern).
 *
 */

 /* :nodoc: */
static VALUE
strscan_search_full(VALUE self, VALUE re, VALUE s, VALUE f)
{
    return strscan_do_scan(self, re, RTEST(s), RTEST(f), 0);
}

static void
adjust_registers_to_matched(struct strscanner *p)
{
    onig_region_clear(&(p->regs));
    if (onig_region_resize(&(p->regs), 1) != 0) return;
    if (p->fixed_anchor_p) {
        /* Store absolute positions without narrowing them to int: scan
         * positions can exceed INT_MAX (64-bit builds). */
        p->regs.beg[0] = p->prev;
        p->regs.end[0] = p->curr;
    }
    else {
        p->regs.beg[0] = 0;
        p->regs.end[0] = p->curr - p->prev;
    }
}

/*
 * :markup: markdown
 * :call-seq:
 *   getch -> character or nil
 *
 * :include: strscan/link_refs.txt
 * Returns the next (possibly multibyte) character,
 * if available:
 *
 * - If the [position][2]
 *   is at the beginning of a character:
 *
 *     - Returns the character.
 *     - Increments the [character position][7] by 1.
 *     - Increments the [byte position][2]
 *       by the size (in bytes) of the character.
 *
 *     ```rb
 *     scanner = StringScanner.new(HIRAGANA_TEXT)
 *     scanner.string                                # => "こんにちは"
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["こ", 3, 1]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["ん", 6, 2]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["に", 9, 3]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["ち", 12, 4]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["は", 15, 5]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => [nil, 15, 5]
 *     ```
 *
 * - If the [position][2] is within a multi-byte character
 *   (that is, not at its beginning),
 *   behaves like #get_byte (returns a 1-byte character):
 *
 *     ```rb
 *     scanner.pos = 1
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["\x81", 2, 2]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["\x93", 3, 1]
 *     [scanner.getch, scanner.pos, scanner.charpos] # => ["ん", 6, 2]
 *     ```
 *
 * - If the [position][2] is at the end of the [stored string][1],
 *   returns `nil` and does not modify the positions:
 *
 *     ```rb
 *     scanner.terminate
 *     [scanner.getch, scanner.pos, scanner.charpos] # => [nil, 15, 5]
 *     ```
 */
static VALUE
strscan_getch(VALUE self)
{
    struct strscanner *p;
    rb_len_t len;

    GET_SCANNER(self, p);
    CLEAR_MATCH_STATUS(p);
    if (EOS_P(p))
        return Qnil;

    len = rb_enc_mbclen(CURPTR(p), S_PEND(p), rb_enc_get(p->str));
    len = minl(len, S_RESTLEN(p));
    p->prev = p->curr;
    p->curr += len;
    MATCHED(p);
    adjust_registers_to_matched(p);
    return extract_range(p,
                         adjust_register_position(p, p->regs.beg[0]),
                         adjust_register_position(p, p->regs.end[0]));
}

/*
 * call-seq:
 *   scan_byte -> integer_byte or nil
 *
 * Scans one byte and returns it as an integer.
 * This method is not multibyte character sensitive.
 * See also: #getch.
 *
 */
static VALUE
strscan_scan_byte(VALUE self)
{
    struct strscanner *p;
    VALUE byte;

    GET_SCANNER(self, p);
    CLEAR_MATCH_STATUS(p);
    if (EOS_P(p))
        return Qnil;

    byte = INT2FIX((unsigned char)*CURPTR(p));
    p->prev = p->curr;
    p->curr++;
    MATCHED(p);
    adjust_registers_to_matched(p);
    return byte;
}

/*
 * Peeks at the current byte and returns it as an integer.
 *
 *   s = StringScanner.new('ab')
 *   s.peek_byte         # => 97
 */
static VALUE
strscan_peek_byte(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (EOS_P(p))
        return Qnil;

    return INT2FIX((unsigned char)*CURPTR(p));
}

/*
 * :markup: markdown
 * :call-seq:
 *   get_byte -> byte_as_character or nil
 *
 * :include: strscan/link_refs.txt
 * Returns the next byte, if available:
 *
 * - If the [position][2]
 *   is not at the end of the [stored string][1]:
 *
 *     - Returns the next byte.
 *     - Increments the [byte position][2].
 *     - Adjusts the [character position][7].
 *
 *     ```rb
 *     scanner = StringScanner.new(HIRAGANA_TEXT)
 *     # => #<StringScanner 0/15 @ "\xE3\x81\x93\xE3\x82...">
 *     scanner.string                                   # => "こんにちは"
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\xE3", 1, 1]
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\x81", 2, 2]
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\x93", 3, 1]
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\xE3", 4, 2]
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\x82", 5, 3]
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => ["\x93", 6, 2]
 *     ```
 *
 * - Otherwise, returns `nil`, and does not change the positions.
 *
 *     ```rb
 *     scanner.terminate
 *     [scanner.get_byte, scanner.pos, scanner.charpos] # => [nil, 15, 5]
 *     ```
 */
static VALUE
strscan_get_byte(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    CLEAR_MATCH_STATUS(p);
    if (EOS_P(p))
        return Qnil;

    p->prev = p->curr;
    p->curr++;
    MATCHED(p);
    adjust_registers_to_matched(p);
    return extract_range(p,
                         adjust_register_position(p, p->regs.beg[0]),
                         adjust_register_position(p, p->regs.end[0]));
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   peek(length) -> substring
 *
 * Returns the substring `string[pos, length]`;
 * does not update [match values][9] or [positions][11]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.pos = 3
 * scanner.peek(3)   # => "bar"
 * scanner.terminate
 * scanner.peek(3)   # => ""
 * ```
 *
 */
static VALUE
strscan_peek(VALUE self, VALUE vlen)
{
    struct strscanner *p;
    rb_len_t len;

    GET_SCANNER(self, p);

    len = NUM2LEN(vlen);
    if (EOS_P(p))
        return str_new(p, "", 0);

    len = minl(len, S_RESTLEN(p));
    return extract_beg_len(p, p->curr, len);
}

static VALUE
strscan_parse_integer(struct strscanner *p, int base, rb_len_t len)
{
    VALUE buffer_v, integer;

    char *buffer = RB_ALLOCV_N(char, buffer_v, len + 1);

    MEMCPY(buffer, CURPTR(p), char, len);
    buffer[len] = '\0';
    integer = rb_cstr2inum(buffer, base);
    RB_ALLOCV_END(buffer_v);
    p->curr += len;

    MATCHED(p);
    adjust_registers_to_matched(p);

    return integer;
}

static inline bool
strscan_ascii_compat_fastpath(VALUE str)
{
    int encindex = ENCODING_GET_INLINED(str);
    /* The overwhelming majority of strings are in one of these 3 encodings. */
    return encindex == utf8_encindex || encindex == binary_encindex || encindex == usascii_encindex;
}

static inline void
strscan_must_ascii_compat(VALUE str)
{
    /* The overwhelming majority of strings are in one of these 3 encodings. */
    if (RB_LIKELY(strscan_ascii_compat_fastpath(str))) {
        return;
    }

    rb_must_asciicompat(str);
}

/* :nodoc: */
static VALUE
strscan_scan_base10_integer(VALUE self)
{
    char *ptr;
    rb_len_t len = 0, remaining_len;
    struct strscanner *p;

    GET_SCANNER(self, p);
    CLEAR_MATCH_STATUS(p);

    strscan_must_ascii_compat(p->str);

    ptr = CURPTR(p);

    remaining_len = S_RESTLEN(p);

    if (remaining_len <= 0) {
        return Qnil;
    }

    if (ptr[len] == '-' || ptr[len] == '+') {
        len++;
    }

    if (!rb_isdigit(ptr[len])) {
        return Qnil;
    }

    p->prev = p->curr;

    while (len < remaining_len && rb_isdigit(ptr[len])) {
        len++;
    }

    return strscan_parse_integer(p, 10, len);
}

/* :nodoc: */
static VALUE
strscan_scan_base16_integer(VALUE self)
{
    char *ptr;
    rb_len_t len = 0, remaining_len;
    struct strscanner *p;

    GET_SCANNER(self, p);
    CLEAR_MATCH_STATUS(p);

    strscan_must_ascii_compat(p->str);

    ptr = CURPTR(p);

    remaining_len = S_RESTLEN(p);

    if (remaining_len <= 0) {
        return Qnil;
    }

    if (ptr[len] == '-' || ptr[len] == '+') {
        len++;
    }

    if ((remaining_len >= (len + 3)) && ptr[len] == '0' && ptr[len + 1] == 'x' && rb_isxdigit(ptr[len + 2])) {
        len += 2;
    }

    if (len >= remaining_len || !rb_isxdigit(ptr[len])) {
        return Qnil;
    }

    p->prev = p->curr;

    while (len < remaining_len && rb_isxdigit(ptr[len])) {
        len++;
    }

    return strscan_parse_integer(p, 16, len);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   unscan -> self
 *
 * Sets the [position][2] to its value previous to the recent successful
 * [match][17] attempt:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.scan(/foo/)
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "barbaz"
 * #   rest_size: 6
 * scanner.unscan
 * # => #<StringScanner 0/9 @ "fooba...">
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "foobarbaz"
 * #   rest_size: 9
 * ```
 *
 * Raises an exception if match values are clear:
 *
 * ```rb
 * scanner.scan(/nope/)           # => nil
 * match_values_cleared?(scanner) # => true
 * scanner.unscan                 # Raises StringScanner::Error.
 * ```
 *
 */
static VALUE
strscan_unscan(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p))
        rb_raise(ScanError, "unscan failed: previous match record not exist");
    p->curr = p->prev;
    CLEAR_MATCH_STATUS(p);
    return self;
}

/*
 *
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   beginning_of_line? -> true or false
 *
 * Returns whether the [position][2] is at the beginning of a line;
 * that is, at the beginning of the [stored string][1]
 * or immediately after a newline:
 *
 *     scanner = StringScanner.new(MULTILINE_TEXT)
 *     scanner.string
 *     # => "Go placidly amid the noise and haste,\nand remember what peace there may be in silence.\n"
 *     scanner.pos                # => 0
 *     scanner.beginning_of_line? # => true
 *
 *     scanner.scan_until(/,/)    # => "Go placidly amid the noise and haste,"
 *     scanner.beginning_of_line? # => false
 *
 *     scanner.scan(/\n/)         # => "\n"
 *     scanner.beginning_of_line? # => true
 *
 *     scanner.terminate
 *     scanner.beginning_of_line? # => true
 *
 *     scanner.concat('x')
 *     scanner.terminate
 *     scanner.beginning_of_line? # => false
 *
 * StringScanner#bol? is an alias for StringScanner#beginning_of_line?.
 */
static VALUE
strscan_bol_p(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (CURPTR(p) > S_PEND(p)) return Qnil;
    if (p->curr == 0) return Qtrue;
    return (*(CURPTR(p) - 1) == '\n') ? Qtrue : Qfalse;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   eos? -> true or false
 *
 * Returns whether the [position][2]
 * is at the end of the [stored string][1]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.eos? # => false
 * pos = 3
 * scanner.eos? # => false
 * scanner.terminate
 * scanner.eos? # => true
 * ```
 *
 */
static VALUE
strscan_eos_p(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    return EOS_P(p) ? Qtrue : Qfalse;
}

/*
 * call-seq:
 *   rest?
 *
 * Returns true if and only if there is more data in the string.  See #eos?.
 *
 *   s = StringScanner.new('test string')
 *   # These two are opposites
 *   s.eos? # => false
 *   s.rest? # => true
 */

 /* :nodoc: */
static VALUE
strscan_rest_p(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    return EOS_P(p) ? Qfalse : Qtrue;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   matched? -> true or false
 *
 * Returns `true` of the most recent [match attempt][17] was successful,
 * `false` otherwise;
 * see [Basic Matched Values][18]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.matched?       # => false
 * scanner.pos = 3
 * scanner.exist?(/baz/)  # => 6
 * scanner.matched?       # => true
 * scanner.exist?(/nope/) # => nil
 * scanner.matched?       # => false
 * ```
 *
 */
static VALUE
strscan_matched_p(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    return MATCHED_P(p) ? Qtrue : Qfalse;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   matched -> matched_substring or nil
 *
 * Returns the matched substring from the most recent [match][17] attempt
 * if it was successful,
 * or `nil` otherwise;
 * see [Basic Matched Values][18]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.matched        # => nil
 * scanner.pos = 3
 * scanner.match?(/bar/)  # => 3
 * scanner.matched        # => "bar"
 * scanner.match?(/nope/) # => nil
 * scanner.matched        # => nil
 * ```
 *
 */
static VALUE
strscan_matched(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p)) return Qnil;
    return extract_range(p,
                         adjust_register_position(p, p->regs.beg[0]),
                         adjust_register_position(p, p->regs.end[0]));
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   matched_size -> substring_size or nil
 *
 * Returns the size (in bytes) of the matched substring
 * from the most recent match [match attempt][17] if it was successful,
 * or `nil` otherwise;
 * see [Basic Matched Values][18]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.matched_size   # => nil
 *
 * pos = 3
 * scanner.exist?(/baz/)  # => 9
 * scanner.matched_size   # => 3
 *
 * scanner.exist?(/nope/) # => nil
 * scanner.matched_size   # => nil
 * ```
 *
 */
static VALUE
strscan_matched_size(VALUE self)
{
    struct strscanner *p;
    rb_len_t beg, end;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p)) return Qnil;
    beg = adjust_register_position(p, p->regs.beg[0]);
    if (beg > S_LEN(p)) return Qnil;
    end = minl(adjust_register_position(p, p->regs.end[0]), S_LEN(p));
    return LEN2NUM(end - beg);
}

static int
name_to_backref_number(struct re_registers *regs, VALUE regexp, const char* name, const char* name_end, rb_encoding *enc)
{
    if (RTEST(regexp)) {
        int num = onig_name_to_backref_number(RREGEXP_PTR(regexp),
                                              (const unsigned char* )name,
                                              (const unsigned char* )name_end,
                                              regs);
        if (num >= 1) {
	    return num;
        }
    }
    rb_enc_raise(enc, rb_eIndexError, "undefined group name reference: %.*s",
                 rb_long2int(name_end - name), name);
}

/*
 * Resolve capture group index from Integer, Symbol, or String.
 * Returns the resolved register index, or -1 if unmatched/out of range.
 * For Symbol/String specifiers, raises IndexError if the named group
 * does not exist.
 */
static long
resolve_capture_index(struct strscanner *p, VALUE specifier)
{
    const char *name;
    rb_len_t len;
    long i;
    if (! MATCHED_P(p)) return -1;
    switch (TYPE(specifier)) {
        case T_SYMBOL:
            specifier = rb_sym2str(specifier);
            /* fall through */
        case T_STRING:
            RSTRING_GETMEM(specifier, name, len);
            i = name_to_backref_number(&(p->regs), p->regex, name, name + len,
                                       rb_enc_get(specifier));
            break;
        default:
            i = NUM2LONG(specifier);
    }
    if (i < 0)
        i += p->regs.num_regs;
    if (i < 0)                 return -1;
    if (i >= p->regs.num_regs) return -1;
    if (p->regs.beg[i] == -1)  return -1;
    return i;
}

/*
 *
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   [](specifier) -> substring or nil
 *
 * Returns a captured substring or `nil`;
 * see [Captured Match Values][13].
 *
 * When there are captures:
 *
 * ```rb
 * scanner = StringScanner.new('Fri Dec 12 1975 14:39')
 * scanner.scan(/(?<wday>\w+) (?<month>\w+) (?<day>\d+) /)
 * ```
 *
 * - `specifier` zero: returns the entire matched substring:
 *
 *     ```rb
 *     scanner[0]         # => "Fri Dec 12 "
 *     scanner.pre_match  # => ""
 *     scanner.post_match # => "1975 14:39"
 *     ```
 *
 * - `specifier` positive integer. returns the `n`th capture, or `nil` if out of range:
 *
 *     ```rb
 *     scanner[1] # => "Fri"
 *     scanner[2] # => "Dec"
 *     scanner[3] # => "12"
 *     scanner[4] # => nil
 *     ```
 *
 * - `specifier` negative integer. counts backward from the last subgroup:
 *
 *     ```rb
 *     scanner[-1] # => "12"
 *     scanner[-4] # => "Fri Dec 12 "
 *     scanner[-5] # => nil
 *     ```
 *
 * - `specifier` symbol or string. returns the named subgroup, or `nil` if no such:
 *
 *     ```rb
 *     scanner[:wday]  # => "Fri"
 *     scanner['wday'] # => "Fri"
 *     scanner[:month] # => "Dec"
 *     scanner[:day]   # => "12"
 *     scanner[:nope]  # => nil
 *     ```
 *
 * When there are no captures, only `[0]` returns non-`nil`:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.exist?(/bar/)
 * scanner[0] # => "bar"
 * scanner[1] # => nil
 * ```
 *
 * For a failed match, even `[0]` returns `nil`:
 *
 * ```rb
 * scanner.scan(/nope/) # => nil
 * scanner[0]           # => nil
 * scanner[1]           # => nil
 * ```
 *
 */
static VALUE
strscan_aref(VALUE self, VALUE idx)
{
    struct strscanner *p;
    long i;

    GET_SCANNER(self, p);
    i = resolve_capture_index(p, idx);
    if (i < 0) return Qnil;

    return extract_range(p,
                         adjust_register_position(p, p->regs.beg[i]),
                         adjust_register_position(p, p->regs.end[i]));
}

/*
 * :markup: markdown
 *
 * call-seq:
 *   integer_at(specifier, base=10) -> integer or nil
 *
 * Returns the captured substring at the given `specifier` as an Integer,
 * following the behavior of `String#to_i(base)`.
 *
 * `specifier` can be an Integer (positive, negative, or zero), a Symbol,
 * or a String for named capture groups.
 *
 * Returns `nil` if:
 * - No match has been performed or the last match failed
 * - The `specifier` is an Integer and is out of range
 * - The group at `specifier` did not participate in the match
 *
 * Raises IndexError if `specifier` is a Symbol or String that does not
 * correspond to a named capture group, consistent with
 * `StringScanner#[]`.
 *
 * This is semantically equivalent to `self[specifier]&.to_i(base)`
 * but avoids the allocation of a temporary String when possible.
 *
 * ```rb
 * scanner = StringScanner.new("2024-06-15")
 * scanner.scan(/(\d{4})-(\d{2})-(\d{2})/)
 * scanner.integer_at(1)       # => 2024
 * scanner.integer_at(1, 16)   # => 8228
 * ```
 */
static VALUE
strscan_integer_at(int argc, VALUE *argv, VALUE self)
{
    struct strscanner *p;
    long i;
    rb_len_t beg, end, len;
    const char *ptr;
    VALUE rb_specifier;
    VALUE rb_base;
    int base = 10;

    GET_SCANNER(self, p);
    rb_scan_args(argc, argv, "11", &rb_specifier, &rb_base);
    if (argc > 1)
        base = NUM2INT(rb_base);
    i = resolve_capture_index(p, rb_specifier);
    if (i < 0)
        return Qnil;

    beg = adjust_register_position(p, p->regs.beg[i]);
    if (beg > S_LEN(p))
        return Qnil;
    end = adjust_register_position(p, p->regs.end[i]);
    end = minl(end, S_LEN(p));
    len = end - beg;
    if (len == 0)
        return Qnil;
    ptr = S_PBEG(p) + beg;
#ifdef HAVE_RB_INT_PARSE_CSTR
    {
      /*
       * Ruby 2.5 or later export the rb_int_parse_cstr() symbol but
       * prototype definition isn't provided. Ruby 4.1 or later
       * provide prototype definition.
       */
#  ifndef RB_INT_PARSE_DEFAULT
        VALUE rb_int_parse_cstr(const char *str, ssize_t len, char **endp,
                                size_t *ndigits, int base, int flags);
#    define RB_INT_PARSE_DEFAULT 0x07
#  endif
        char *endp;
        return rb_int_parse_cstr(ptr, len, &endp, NULL, base,
                                 RB_INT_PARSE_DEFAULT);
    }
#else
    return rb_str_to_inum(rb_str_new(ptr, len), base, 0);
#endif
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   size -> captures_count
 *
 * Returns the count of captures if the most recent match attempt succeeded, `nil` otherwise;
 * see [Captures Match Values][13]:
 *
 * ```rb
 * scanner = StringScanner.new('Fri Dec 12 1975 14:39')
 * scanner.size                        # => nil
 *
 * pattern = /(?<wday>\w+) (?<month>\w+) (?<day>\d+) /
 * scanner.match?(pattern)
 * scanner.values_at(*0..scanner.size) # => ["Fri Dec 12 ", "Fri", "Dec", "12", nil]
 * scanner.size                        # => 4
 *
 * scanner.match?(/nope/)              # => nil
 * scanner.size                        # => nil
 * ```
 *
 */
static VALUE
strscan_size(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p))        return Qnil;
    return INT2FIX(p->regs.num_regs);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   captures -> substring_array or nil
 *
 * Returns the array of [captured match values][13] at indexes `(1..)`
 * if the most recent match attempt succeeded, or `nil` otherwise:
 *
 * ```rb
 * scanner = StringScanner.new('Fri Dec 12 1975 14:39')
 * scanner.captures         # => nil
 *
 * scanner.exist?(/(?<wday>\w+) (?<month>\w+) (?<day>\d+) /)
 * scanner.captures         # => ["Fri", "Dec", "12"]
 * scanner.values_at(*0..4) # => ["Fri Dec 12 ", "Fri", "Dec", "12", nil]
 *
 * scanner.exist?(/Fri/)
 * scanner.captures         # => []
 *
 * scanner.scan(/nope/)
 * scanner.captures         # => nil
 * ```
 *
 */
static VALUE
strscan_captures(VALUE self)
{
    struct strscanner *p;
    int   i, num_regs;
    VALUE new_ary;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p))        return Qnil;

    num_regs = p->regs.num_regs;
    new_ary  = rb_ary_new2(num_regs);

    for (i = 1; i < num_regs; i++) {
        VALUE str;
        if (p->regs.beg[i] == -1)
            str = Qnil;
        else
            str = extract_range(p,
                                adjust_register_position(p, p->regs.beg[i]),
                                adjust_register_position(p, p->regs.end[i]));
        rb_ary_push(new_ary, str);
    }

    return new_ary;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   values_at(*specifiers) -> array_of_captures or nil
 *
 * Returns an array of captured substrings, or `nil` of none.
 *
 * For each `specifier`, the returned substring is `[specifier]`;
 * see #[].
 *
 * ```rb
 * scanner = StringScanner.new('Fri Dec 12 1975 14:39')
 * pattern = /(?<wday>\w+) (?<month>\w+) (?<day>\d+) /
 * scanner.match?(pattern)
 * scanner.values_at(*0..3)               # => ["Fri Dec 12 ", "Fri", "Dec", "12"]
 * scanner.values_at(*%i[wday month day]) # => ["Fri", "Dec", "12"]
 * ```
 *
 */

static VALUE
strscan_values_at(int argc, VALUE *argv, VALUE self)
{
    struct strscanner *p;
    long i;
    VALUE new_ary;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p))        return Qnil;

    new_ary = rb_ary_new2(argc);
    for (i = 0; i<argc; i++) {
        rb_ary_push(new_ary, strscan_aref(self, argv[i]));
    }

    return new_ary;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   pre_match -> substring
 *
 * Returns the substring that precedes the matched substring
 * from the most recent match attempt if it was successful,
 * or `nil` otherwise;
 * see [Basic Match Values][18]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.pre_match      # => nil
 *
 * scanner.pos = 3
 * scanner.exist?(/baz/)  # => 6
 * scanner.pre_match      # => "foobar" # Substring of entire string, not just target string.
 *
 * scanner.exist?(/nope/) # => nil
 * scanner.pre_match      # => nil
 * ```
 *
 */
static VALUE
strscan_pre_match(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p)) return Qnil;
    return extract_range(p,
                         0,
                         adjust_register_position(p, p->regs.beg[0]));
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   post_match -> substring
 *
 * Returns the substring that follows the matched substring
 * from the most recent match attempt if it was successful,
 * or `nil` otherwise;
 * see [Basic Match Values][18]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.post_match     # => nil
 *
 * scanner.pos = 3
 * scanner.match?(/bar/)  # => 3
 * scanner.post_match     # => "baz"
 *
 * scanner.match?(/nope/) # => nil
 * scanner.post_match     # => nil
 * ```
 *
 */
static VALUE
strscan_post_match(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (! MATCHED_P(p)) return Qnil;
    return extract_range(p,
                         adjust_register_position(p, p->regs.end[0]),
                         S_LEN(p));
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   rest -> target_substring
 *
 * Returns the 'rest' of the [stored string][1] (all after the current [position][2]),
 * which is the [target substring][3]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.rest # => "foobarbaz"
 * scanner.pos = 3
 * scanner.rest # => "barbaz"
 * scanner.terminate
 * scanner.rest # => ""
 * ```
 *
 */
static VALUE
strscan_rest(VALUE self)
{
    struct strscanner *p;

    GET_SCANNER(self, p);
    if (EOS_P(p)) {
        return str_new(p, "", 0);
    }
    return extract_range(p, p->curr, S_LEN(p));
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   rest_size -> integer
 *
 * Returns the size (in bytes) of the #rest of the [stored string][1]:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.rest      # => "foobarbaz"
 * scanner.rest_size # => 9
 * scanner.pos = 3
 * scanner.rest      # => "barbaz"
 * scanner.rest_size # => 6
 * scanner.terminate
 * scanner.rest      # => ""
 * scanner.rest_size # => 0
 * ```
 *
 */
static VALUE
strscan_rest_size(VALUE self)
{
    struct strscanner *p;
    rb_len_t i;

    GET_SCANNER(self, p);
    if (EOS_P(p)) {
        return INT2FIX(0);
    }
    i = S_RESTLEN(p);
    return LEN2NUM(i);
}

#define INSPECT_LENGTH 5

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   inspect -> string
 *
 * Returns a string representation of `self` that may show:
 *
 * 1. The current [position][2].
 * 2. The size (in bytes) of the [stored string][1].
 * 3. The substring preceding the current position.
 * 4. The substring following the current position (which is also the [target substring][3]).
 *
 * ```rb
 * scanner = StringScanner.new("Fri Dec 12 1975 14:39")
 * scanner.pos = 11
 * scanner.inspect # => "#<StringScanner 11/21 \"...c 12 \" @ \"1975 ...\">"
 * ```
 *
 * If at beginning-of-string, item 4 above (following substring) is omitted:
 *
 * ```rb
 * scanner.reset
 * scanner.inspect # => "#<StringScanner 0/21 @ \"Fri D...\">"
 * ```
 *
 * If at end-of-string, all items above are omitted:
 *
 * ```rb
 * scanner.terminate
 * scanner.inspect # => "#<StringScanner fin>"
 * ```
 *
 */
static VALUE
strscan_inspect(VALUE self)
{
    struct strscanner *p;
    VALUE a, b;

    p = check_strscan(self);
    if (NIL_P(p->str)) {
	a = rb_sprintf("#<%"PRIsVALUE" (uninitialized)>", rb_obj_class(self));
	return a;
    }
    if (EOS_P(p)) {
	a = rb_sprintf("#<%"PRIsVALUE" fin>", rb_obj_class(self));
	return a;
    }
    if (p->curr == 0) {
	b = inspect2(p);
	a = rb_sprintf("#<%"PRIsVALUE" %"PRIdLEN"/%"PRIdLEN" @ %"PRIsVALUE">",
		       rb_obj_class(self),
		       p->curr, S_LEN(p),
		       b);
	return a;
    }
    a = inspect1(p);
    b = inspect2(p);
    a = rb_sprintf("#<%"PRIsVALUE" %"PRIdLEN"/%"PRIdLEN" %"PRIsVALUE" @ %"PRIsVALUE">",
		   rb_obj_class(self),
		   p->curr, S_LEN(p),
		   a, b);
    return a;
}

static VALUE
inspect1(struct strscanner *p)
{
    VALUE str;
    rb_len_t len;

    if (p->curr == 0) return rb_str_new2("");
    if (p->curr > INSPECT_LENGTH) {
	str = rb_str_new_cstr("...");
	len = INSPECT_LENGTH;
    }
    else {
	str = rb_str_new(0, 0);
	len = p->curr;
    }
    rb_str_cat(str, CURPTR(p) - len, len);
    return rb_str_dump(str);
}

static VALUE
inspect2(struct strscanner *p)
{
    VALUE str;
    rb_len_t len;

    if (EOS_P(p)) return rb_str_new2("");
    len = S_RESTLEN(p);
    if (len > INSPECT_LENGTH) {
	str = rb_str_new(CURPTR(p), INSPECT_LENGTH);
	rb_str_cat2(str, "...");
    }
    else {
	str = rb_str_new(CURPTR(p), len);
    }
    return rb_str_dump(str);
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   fixed_anchor? -> true or false
 *
 * Returns whether the [fixed-anchor property][10] is set.
 */
static VALUE
strscan_fixed_anchor_p(VALUE self)
{
    struct strscanner *p;
    p = check_strscan(self);
    return p->fixed_anchor_p ? Qtrue : Qfalse;
}

typedef struct {
    VALUE self;
    VALUE captures;
} named_captures_data;

static int
named_captures_iter(const OnigUChar *name,
                    const OnigUChar *name_end,
                    int back_num,
                    int *back_refs,
                    OnigRegex regex,
                    void *arg)
{
    named_captures_data *data = arg;

    VALUE key = rb_str_new((const char *)name, name_end - name);
    VALUE value = RUBY_Qnil;
    int i;
    for (i = 0; i < back_num; i++) {
        VALUE v = strscan_aref(data->self, INT2NUM(back_refs[i]));
        if (!RB_NIL_P(v)) {
            value = v;
        }
    }
    rb_hash_aset(data->captures, key, value);
    return 0;
}

/*
 * :markup: markdown
 * :include: strscan/link_refs.txt
 *
 * call-seq:
 *   named_captures -> hash
 *
 * Returns a hash of named captures for the most recent regexp match,
 * or an empty hash if there are no named captures;
 * see [Captured Match Values][13]:
 *
 * ```rb
 * scanner = StringScanner.new('Fri Dec 12 1975 14:39')
 * scanner.named_captures # => {}
 *
 * pattern = /(?<wday>\w+) (?<month>\w+) (?<day>\d+) /
 * scanner.match?(pattern)
 * scanner.named_captures # => {"wday"=>"Fri", "month"=>"Dec", "day"=>"12"}
 *
 * scanner.string = 'nope'
 * scanner.match?(pattern)
 * scanner.named_captures # => {"wday"=>nil, "month"=>nil, "day"=>nil}
 *
 * scanner.match?(/nosuch/)
 * scanner.named_captures # => {}
 * ```
 *
 */
static VALUE
strscan_named_captures(VALUE self)
{
    struct strscanner *p;
    named_captures_data data;
    GET_SCANNER(self, p);
    data.self = self;
    data.captures = rb_hash_new();
    if (!RB_NIL_P(p->regex)) {
        onig_foreach_name(RREGEXP_PTR(p->regex), named_captures_iter, &data);
    }

    return data.captures;
}

/* =======================================================================
                              Ruby Interface
   ======================================================================= */

/*
 * Document-class: StringScanner::Error
 *
 * The error class for StringScanner.
 * See StringScanner#unscan.
 */

/*
 * Document-class: StringScanner
 *
 * :markup: markdown
 *
 * :include: strscan/link_refs.txt
 * \Class `StringScanner` supports processing a stored string as a stream;
 * this code creates a new `StringScanner` object with string `'foobarbaz'`:
 *
 * ```rb
 * require 'strscan'
 * scanner = StringScanner.new('foobarbaz')
 * ```
 *
 * ## About the Examples
 *
 * All examples here assume that `StringScanner` has been required:
 *
 * ```rb
 * require 'strscan'
 * ```
 *
 * Some examples here assume that these constants are defined:
 *
 * ```rb
 * MULTILINE_TEXT = <<~EOT
 * Go placidly amid the noise and haste,
 * and remember what peace there may be in silence.
 * EOT
 *
 * HIRAGANA_TEXT = 'こんにちは'
 *
 * ENGLISH_TEXT = 'Hello'
 * ```
 *
 * Some examples here assume that certain helper methods are defined:
 *
 * - `put_situation(scanner)`:
 *   Displays the values of the scanner's
 *   methods #pos, #charpos, #rest, and #rest_size.
 * - `put_match_values(scanner)`:
 *   Displays the scanner's [match values][9].
 * - `match_values_cleared?(scanner)`:
 *   Returns whether the scanner's [match values][9] are cleared.
 *
 * See examples at [helper methods](strscan/helper_methods.md).
 *
 * ## The `StringScanner` \Object
 *
 * This code creates a `StringScanner` object
 * (we'll call it simply a _scanner_),
 * and shows some of its basic properties:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.string # => "foobarbaz"
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "foobarbaz"
 * #   rest_size: 9
 * ```
 *
 * The scanner has:
 *
 * * A <i>stored string</i>, which is:
 *
 *     * Initially set by StringScanner.new(string) to the given `string`
 *       (`'foobarbaz'` in the example above).
 *     * Modifiable by methods #string=(new_string) and #concat(more_string).
 *     * Returned by method #string.
 *
 *     More at [Stored String][1] below.
 *
 * * A _position_;
 *   a zero-based index into the bytes of the stored string (_not_ into its characters):
 *
 *     * Initially set by StringScanner.new to `0`.
 *     * Returned by method #pos.
 *     * Modifiable explicitly by methods #reset, #terminate, and #pos=(new_pos).
 *     * Modifiable implicitly (various traversing methods, among others).
 *
 *     More at [Byte Position][2] below.
 *
 * * A <i>target substring</i>,
 *   which is a trailing substring of the stored string;
 *   it extends from the current position to the end of the stored string:
 *
 *     * Initially set by StringScanner.new(string) to the given `string`
 *       (`'foobarbaz'` in the example above).
 *     * Returned by method #rest.
 *     * Modified by any modification to either the stored string or the position.
 *
 *     <b>Most importantly</b>:
 *     the searching and traversing methods operate on the target substring,
 *     which may be (and often is) less than the entire stored string.
 *
 *     More at [Target Substring][3] below.
 *
 * ## Stored \String
 *
 * The <i>stored string</i> is the string stored in the `StringScanner` object.
 *
 * Each of these methods sets, modifies, or returns the stored string:
 *
 * | Method               | Effect                                          |
 * |----------------------|-------------------------------------------------|
 * | ::new(string)        | Creates a new scanner for the given string.     |
 * | #string=(new_string) | Replaces the existing stored string.            |
 * | #concat(more_string) | Appends a string to the existing stored string. |
 * | #string              | Returns the stored string.                      |
 *
 * ## Positions
 *
 * A `StringScanner` object maintains a zero-based <i>byte position</i>
 * and a zero-based <i>character position</i>.
 *
 * Each of these methods explicitly sets positions:
 *
 * | Method                   | Effect                                                    |
 * |--------------------------|-----------------------------------------------------------|
 * | #reset                   | Sets both positions to zero (beginning of stored string). |
 * | #terminate               | Sets both positions to the end of the stored string.      |
 * | #pos=(new_byte_position) | Sets byte position; adjusts character position.           |
 *
 * ### Byte Position (Position)
 *
 * The byte position (or simply _position_)
 * is a zero-based index into the bytes in the scanner's stored string;
 * for a new `StringScanner` object, the byte position is zero.
 *
 * When the byte position is:
 *
 * * Zero (at the beginning), the target substring is the entire stored string.
 * * Equal to the size of the stored string (at the end),
 *   the target substring is the empty string `''`.
 *
 * To get or set the byte position:
 *
 * * \#pos: returns the byte position.
 * * \#pos=(new_pos): sets the byte position.
 *
 * Many methods use the byte position as the basis for finding matches;
 * many others set, increment, or decrement the byte position:
 *
 * ```rb
 * scanner = StringScanner.new('foobar')
 * scanner.pos # => 0
 * scanner.scan(/foo/) # => "foo" # Match found.
 * scanner.pos         # => 3     # Byte position incremented.
 * scanner.scan(/foo/) # => nil   # Match not found.
 * scanner.pos # => 3             # Byte position not changed.
 * ```
 *
 * Some methods implicitly modify the byte position;
 * see:
 *
 * * [Setting the Target Substring][4].
 * * [Traversing the Target Substring][5].
 *
 * The values of these methods are derived directly from the values of #pos and #string:
 *
 * - \#charpos: the [character position][7].
 * - \#rest: the [target substring][3].
 * - \#rest_size: `rest.size`.
 *
 * ### Character Position
 *
 * The character position is a zero-based index into the _characters_
 * in the stored string;
 * for a new `StringScanner` object, the character position is zero.
 *
 * \Method #charpos returns the character position;
 * its value may not be reset explicitly.
 *
 * Some methods change (increment or reset) the character position;
 * see:
 *
 * * [Setting the Target Substring][4].
 * * [Traversing the Target Substring][5].
 *
 * Example (string includes multi-byte characters):
 *
 * ```rb
 * scanner = StringScanner.new(ENGLISH_TEXT) # Five 1-byte characters.
 * scanner.concat(HIRAGANA_TEXT)             # Five 3-byte characters
 * scanner.string # => "Helloこんにちは"       # Twenty bytes in all.
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "Helloこんにちは"
 * #   rest_size: 20
 * scanner.scan(/Hello/) # => "Hello" # Five 1-byte characters.
 * put_situation(scanner)
 * # Situation:
 * #   pos:       5
 * #   charpos:   5
 * #   rest:      "こんにちは"
 * #   rest_size: 15
 * scanner.getch         # => "こ"    # One 3-byte character.
 * put_situation(scanner)
 * # Situation:
 * #   pos:       8
 * #   charpos:   6
 * #   rest:      "んにちは"
 * #   rest_size: 12
 * ```
 *
 * ## Target Substring
 *
 * The target substring is the part of the [stored string][1]
 * that extends from the current [byte position][2] to the end of the stored string;
 * it is always either:
 *
 * - The entire stored string (byte position is zero).
 * - A trailing substring of the stored string (byte position positive).
 *
 * The target substring is returned by method #rest,
 * and its size is returned by method #rest_size.
 *
 * Examples:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * put_situation(scanner)
 * # Situation:
 * #   pos:       0
 * #   charpos:   0
 * #   rest:      "foobarbaz"
 * #   rest_size: 9
 * scanner.pos = 3
 * put_situation(scanner)
 * # Situation:
 * #   pos:       3
 * #   charpos:   3
 * #   rest:      "barbaz"
 * #   rest_size: 6
 * scanner.pos = 9
 * put_situation(scanner)
 * # Situation:
 * #   pos:       9
 * #   charpos:   9
 * #   rest:      ""
 * #   rest_size: 0
 * ```
 *
 * ### Setting the Target Substring
 *
 * The target substring is set whenever:
 *
 * * The [stored string][1] is set (position reset to zero; target substring set to stored string).
 * * The [byte position][2] is set (target substring adjusted accordingly).
 *
 * ### Querying the Target Substring
 *
 * This table summarizes (details and examples at the links):
 *
 * | Method     | Returns                           |
 * |------------|-----------------------------------|
 * | #rest      | Target substring.                 |
 * | #rest_size | Size (bytes) of target substring. |
 *
 * ### Searching the Target Substring
 *
 * A _search_ method examines the target substring,
 * but does not advance the [positions][11]
 * or (by implication) shorten the target substring.
 *
 * This table summarizes (details and examples at the links):
 *
 * | Method                | Returns                                       | Sets Match Values? |
 * |-----------------------|-----------------------------------------------|--------------------|
 * | #check(pattern)       | Matched leading substring or +nil+.           | Yes.               |
 * | #check_until(pattern) | Matched substring (anywhere) or +nil+.        | Yes.               |
 * | #exist?(pattern)      | Matched substring (anywhere) end index.       | Yes.               |
 * | #match?(pattern)      | Size of matched leading substring or +nil+.   | Yes.               |
 * | #peek(size)           | Leading substring of given length (bytes).    | No.                |
 * | #peek_byte            | Integer leading byte or +nil+.                | No.                |
 * | #rest                 | Target substring (from byte position to end). | No.                |
 *
 * ### Traversing the Target Substring
 *
 * A _traversal_ method examines the target substring,
 * and, if successful:
 *
 * - Advances the [positions][11].
 * - Shortens the target substring.
 *
 *
 * This table summarizes (details and examples at links):
 *
 * | Method               | Returns                                              | Sets Match Values? |
 * |----------------------|------------------------------------------------------|--------------------|
 * | #get_byte            | Leading byte or +nil+.                               | No.                |
 * | #getch               | Leading character or +nil+.                          | No.                |
 * | #scan(pattern)       | Matched leading substring or +nil+.                  | Yes.               |
 * | #scan_byte           | Integer leading byte or +nil+.                       | No.                |
 * | #scan_until(pattern) | Matched substring (anywhere) or +nil+.               | Yes.               |
 * | #skip(pattern)       | Matched leading substring size or +nil+.             | Yes.               |
 * | #skip_until(pattern) | Position delta to end-of-matched-substring or +nil+. | Yes.               |
 * | #unscan              | +self+.                                              | No.                |
 *
 * ## Querying the Scanner
 *
 * Each of these methods queries the scanner object
 * without modifying it (details and examples at links)
 *
 * | Method              | Returns                          |
 * |---------------------|----------------------------------|
 * | #beginning_of_line? | +true+ or +false+.               |
 * | #charpos            | Character position.              |
 * | #eos?               | +true+ or +false+.               |
 * | #fixed_anchor?      | +true+ or +false+.               |
 * | #inspect            | String representation of +self+. |
 * | #pos                | Byte position.                   |
 * | #rest               | Target substring.                |
 * | #rest_size          | Size of target substring.        |
 * | #string             | Stored string.                   |
 *
 * ## Matching
 *
 * `StringScanner` implements pattern matching via Ruby class [Regexp][6],
 * and its matching behaviors are the same as Ruby's
 * except for the [fixed-anchor property][10].
 *
 * ### Matcher Methods
 *
 * Each <i>matcher method</i> takes a single argument `pattern`,
 * and attempts to find a matching substring in the [target substring][3].
 *
 * | Method       | Pattern Type      | Matches Target Substring | Success Return     | May Update Positions? |
 * |--------------|-------------------|--------------------------|--------------------|-----------------------|
 * | #check       | Regexp or String. | At beginning.            | Matched substring. | No.                   |
 * | #check_until | Regexp or String. | Anywhere.                | Substring.         | No.                   |
 * | #match?      | Regexp or String. | At beginning.            | Match size.        | No.                   |
 * | #exist?      | Regexp or String. | Anywhere.                | Substring size.    | No.                   |
 * | #scan        | Regexp or String. | At beginning.            | Matched substring. | Yes.                  |
 * | #scan_until  | Regexp or String. | Anywhere.                | Substring.         | Yes.                  |
 * | #skip        | Regexp or String. | At beginning.            | Match size.        | Yes.                  |
 * | #skip_until  | Regexp or String. | Anywhere.                | Substring size.    | Yes.                  |
 *
 * <br>
 *
 * Which matcher you choose will depend on:
 *
 * - Where you want to find a match:
 *
 *     - Only at the beginning of the target substring:
 *       #check, #match?, #scan, #skip.
 *     - Anywhere in the target substring:
 *       #check_until, #exist?, #scan_until, #skip_until.
 *
 * - Whether you want to:
 *
 *     - Traverse, by advancing the positions:
 *       #scan, #scan_until, #skip, #skip_until.
 *     - Keep the positions unchanged:
 *       #check, #check_until, #match?, #exist?.
 *
 * - What you want for the return value:
 *
 *     - The matched substring: #check, #scan.
 *     - The substring: #check_until, #scan_until.
 *     - The match size: #match?, #skip.
 *     - The substring size: #exist?, #skip_until.
 *
 * ### Match Values
 *
 * The <i>match values</i> in a `StringScanner` object
 * generally contain the results of the most recent attempted match.
 *
 * Each match value may be thought of as:
 *
 * * _Clear_: Initially, or after an unsuccessful match attempt:
 *   usually, `false`, `nil`, or `{}`.
 * * _Set_: After a successful match attempt:
 *   `true`, string, array, or hash.
 *
 * Each of these methods clears match values:
 *
 * - ::new(string).
 * - \#reset.
 * - \#terminate.
 *
 * Each of these methods attempts a match based on a pattern,
 * and either sets match values (if successful) or clears them (if not);
 *
 * - \#check(pattern)
 * - \#check_until(pattern)
 * - \#exist?(pattern)
 * - \#match?(pattern)
 * - \#scan(pattern)
 * - \#scan_until(pattern)
 * - \#skip(pattern)
 * - \#skip_until(pattern)
 *
 * #### Basic Match Values
 *
 * Basic match values are those not related to captures.
 *
 * Each of these methods returns a basic match value:
 *
 * | Method          | Return After Match                     | Return After No Match |
 * |-----------------|----------------------------------------|-----------------------|
 * | #matched?       | +true+.                                | +false+.              |
 * | #matched_size   | Size of matched substring.             | +nil+.                |
 * | #matched        | Matched substring.                     | +nil+.                |
 * | #pre_match      | Substring preceding matched substring. | +nil+.                |
 * | #post_match     | Substring following matched substring. | +nil+.                |
 *
 * <br>
 *
 * See examples below.
 *
 * #### Captured Match Values
 *
 * Captured match values are those related to [captures][16].
 *
 * Each of these methods returns a captured match value:
 *
 * | Method          | Return After Match                      | Return After No Match |
 * |-----------------|-----------------------------------------|-----------------------|
 * | #size           | Count of captured substrings.           | +nil+.                |
 * | #\[\](n)        | <tt>n</tt>th captured substring.        | +nil+.                |
 * | #captures       | Array of all captured substrings.       | +nil+.                |
 * | #values_at(*n)  | Array of specified captured substrings. | +nil+.                |
 * | #named_captures | Hash of named captures.                 | <tt>{}</tt>.          |
 *
 * <br>
 *
 * See examples below.
 *
 * #### Match Values Examples
 *
 * Successful basic match attempt (no captures):
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.exist?(/bar/)
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   3
 * #   pre_match:      "foo"
 * #   matched  :      "bar"
 * #   post_match:     "baz"
 * # Captured match values:
 * #   size:           1
 * #   captures:       []
 * #   named_captures: {}
 * #   values_at:      ["bar", nil]
 * #   []:
 * #     [0]:          "bar"
 * #     [1]:          nil
 * ```
 *
 * Failed basic match attempt (no captures);
 *
 * ```rb
 * scanner = StringScanner.new('foobarbaz')
 * scanner.exist?(/nope/)
 * match_values_cleared?(scanner) # => true
 * ```
 *
 * Successful unnamed capture match attempt:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbazbatbam')
 * scanner.exist?(/(foo)bar(baz)bat(bam)/)
 * put_match_values(scanner)
 * # Basic match values:
 * #   matched?:       true
 * #   matched_size:   15
 * #   pre_match:      ""
 * #   matched  :      "foobarbazbatbam"
 * #   post_match:     ""
 * # Captured match values:
 * #   size:           4
 * #   captures:       ["foo", "baz", "bam"]
 * #   named_captures: {}
 * #   values_at:      ["foobarbazbatbam", "foo", "baz", "bam", nil]
 * #   []:
 * #     [0]:          "foobarbazbatbam"
 * #     [1]:          "foo"
 * #     [2]:          "baz"
 * #     [3]:          "bam"
 * #     [4]:          nil
 * ```
 *
 * Successful named capture match attempt;
 * same as unnamed above, except for #named_captures:
 *
 * ```rb
 * scanner = StringScanner.new('foobarbazbatbam')
 * scanner.exist?(/(?<x>foo)bar(?<y>baz)bat(?<z>bam)/)
 * scanner.named_captures # => {"x"=>"foo", "y"=>"baz", "z"=>"bam"}
 * ```
 *
 * Failed unnamed capture match attempt:
 *
 * ```rb
 * scanner = StringScanner.new('somestring')
 * scanner.exist?(/(foo)bar(baz)bat(bam)/)
 * match_values_cleared?(scanner) # => true
 * ```
 *
 * Failed named capture match attempt;
 * same as unnamed above, except for #named_captures:
 *
 * ```rb
 * scanner = StringScanner.new('somestring')
 * scanner.exist?(/(?<x>foo)bar(?<y>baz)bat(?<z>bam)/)
 * match_values_cleared?(scanner) # => false
 * scanner.named_captures # => {"x"=>nil, "y"=>nil, "z"=>nil}
 * ```
 *
 * ## Fixed-Anchor Property
 *
 * Pattern matching in `StringScanner` is the same as in Ruby's,
 * except for its fixed-anchor property,
 * which determines the meaning of `'\A'` and `'^'`:
 *
 * * `false` (the default): matches the current byte position.
 *
 *     ```rb
 *     scanner = StringScanner.new('foobar')
 *     scanner.scan(/\A./) # => "f"
 *     scanner.scan(/\A./) # => "o"
 *     scanner.scan(/\A./) # => "o"
 *     scanner.scan(/\A./) # => "b"
 *     ```
 *
 * * `true`: matches the beginning of the target substring;
 *   never matches unless the byte position is zero:
 *
 *     ```rb
 *     scanner = StringScanner.new('foobar', fixed_anchor: true)
 *     scanner.scan(/\A./) # => "f"
 *     scanner.scan(/\A./) # => nil
 *     scanner.reset
 *     scanner.scan(/\A./) # => "f"
 *     ```
 *
 * The line anchor `^` also matches at the current position by default,
 * even in the middle of a line. To match only at the start of a line
 * in the target string, use `fixed_anchor: true`.
 * You can also check the current position with #beginning_of_line?.
 *
 * ```rb
 * scanner = StringScanner.new("foobar\nbar")
 * scanner.scan(/foo/)   # => "foo"
 * scanner.scan(/^bar/)  # => "bar"
 *
 * scanner = StringScanner.new("foobar\nbar", fixed_anchor: true)
 * scanner.scan(/foo/)   # => "foo"
 * scanner.scan(/^bar/)  # => nil
 * scanner.scan(/bar\n/) # => "bar\n"
 * scanner.scan(/^bar/)  # => "bar"
 * ```
 *
 * The fixed-anchor property is set when the `StringScanner` object is created,
 * and may not be modified
 * (see StringScanner.new);
 * method #fixed_anchor? returns the setting.
 *
 */
void
Init_strscan(void)
{
#ifdef HAVE_RB_EXT_RACTOR_SAFE
    rb_ext_ractor_safe(true);
#endif

#undef rb_intern
    VALUE tmp;

    usascii_encindex = rb_usascii_encindex();
    utf8_encindex = rb_utf8_encindex();
    binary_encindex = rb_ascii8bit_encindex();

    StringScanner = rb_define_class("StringScanner", rb_cObject);
    ScanError = rb_define_class_under(StringScanner, "Error", rb_eStandardError);
    tmp = rb_str_new2(STRSCAN_VERSION);
    rb_obj_freeze(tmp);
    rb_const_set(StringScanner, rb_intern("Version"), tmp);

    rb_define_alloc_func(StringScanner, strscan_s_allocate);
    rb_define_private_method(StringScanner, "initialize", strscan_initialize, -1);
    rb_define_private_method(StringScanner, "initialize_copy", strscan_init_copy, 1);
    rb_define_singleton_method(StringScanner, "must_C_version", strscan_s_mustc, 0);
    rb_define_method(StringScanner, "reset",       strscan_reset,       0);
    rb_define_method(StringScanner, "terminate",   strscan_terminate,   0);
    rb_define_method(StringScanner, "string",      strscan_get_string,  0);
    rb_define_method(StringScanner, "string=",     strscan_set_string,  1);
    rb_define_method(StringScanner, "concat",      strscan_concat,      1);
    rb_define_method(StringScanner, "<<",          strscan_concat,      1);
    rb_define_method(StringScanner, "pos",         strscan_get_pos,     0);
    rb_define_method(StringScanner, "pos=",        strscan_set_pos,     1);
    rb_define_method(StringScanner, "charpos",     strscan_get_charpos, 0);
    rb_define_method(StringScanner, "pointer",     strscan_get_pos,     0);
    rb_define_method(StringScanner, "pointer=",    strscan_set_pos,     1);

    rb_define_method(StringScanner, "scan",        strscan_scan,        1);
    rb_define_method(StringScanner, "skip",        strscan_skip,        1);
    rb_define_method(StringScanner, "match?",      strscan_match_p,     1);
    rb_define_method(StringScanner, "check",       strscan_check,       1);
    rb_define_method(StringScanner, "scan_full",   strscan_scan_full,   3);

    rb_define_method(StringScanner, "scan_until",  strscan_scan_until,  1);
    rb_define_method(StringScanner, "skip_until",  strscan_skip_until,  1);
    rb_define_method(StringScanner, "exist?",      strscan_exist_p,     1);
    rb_define_method(StringScanner, "check_until", strscan_check_until, 1);
    rb_define_method(StringScanner, "search_full", strscan_search_full, 3);

    rb_define_method(StringScanner, "getch",       strscan_getch,       0);
    rb_define_method(StringScanner, "get_byte",    strscan_get_byte,    0);
    rb_define_method(StringScanner, "scan_byte",   strscan_scan_byte,   0);
    rb_define_method(StringScanner, "peek",        strscan_peek,        1);
    rb_define_method(StringScanner, "peek_byte",   strscan_peek_byte,   0);

    rb_define_private_method(StringScanner, "scan_base10_integer", strscan_scan_base10_integer, 0);
    rb_define_private_method(StringScanner, "scan_base16_integer", strscan_scan_base16_integer, 0);

    rb_define_method(StringScanner, "unscan",      strscan_unscan,      0);

    rb_define_method(StringScanner, "beginning_of_line?", strscan_bol_p, 0);
    rb_alias(StringScanner, rb_intern("bol?"), rb_intern("beginning_of_line?"));
    rb_define_method(StringScanner, "eos?",        strscan_eos_p,       0);
    rb_define_method(StringScanner, "rest?",       strscan_rest_p,      0);

    rb_define_method(StringScanner, "matched?",    strscan_matched_p,   0);
    rb_define_method(StringScanner, "matched",     strscan_matched,     0);
    rb_define_method(StringScanner, "matched_size", strscan_matched_size, 0);
    rb_define_method(StringScanner, "[]",          strscan_aref,        1);
    rb_define_method(StringScanner, "integer_at",  strscan_integer_at, -1);
    rb_define_method(StringScanner, "pre_match",   strscan_pre_match,   0);
    rb_define_method(StringScanner, "post_match",  strscan_post_match,  0);
    rb_define_method(StringScanner, "size",        strscan_size,        0);
    rb_define_method(StringScanner, "captures",    strscan_captures,    0);
    rb_define_method(StringScanner, "values_at",   strscan_values_at,  -1);

    rb_define_method(StringScanner, "rest",        strscan_rest,        0);
    rb_define_method(StringScanner, "rest_size",   strscan_rest_size,   0);

    rb_define_method(StringScanner, "inspect",     strscan_inspect,     0);

    rb_define_method(StringScanner, "fixed_anchor?", strscan_fixed_anchor_p, 0);

    rb_define_method(StringScanner, "named_captures", strscan_named_captures, 0);
}
