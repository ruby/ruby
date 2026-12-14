/**********************************************************************

  re.c -

  $Author$
  created at: Mon Aug  9 18:24:49 JST 1993

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

#include "re_common.c"
#include "regint.h"

struct RRegexp_and_re_pattern_buffer {
    struct RRegexp re;
    struct re_pattern_buffer pattern; /* a.k.a. OnigRegexType, defined in onigmo.h */
};

/*
 * Onigmo must not be left by a non-local exit (an exception, a throw or
 * Thread#kill): that leaks what it has allocated (the parse tree, the match
 * stack, the match cache).  While re.c runs Onigmo (between reg_onig_begin()
 * and reg_onig_end()), what the interrupts raise in the matcher is caught and
 * raised again after Onigmo has returned, and the warnings of the parser
 * (Warning.warn may raise) are kept and emitted after the compilation.  The
 * other users of Onigmo (C extensions) and the platforms without thread-local
 * variables get the former behavior.
 */
#ifdef ONIG_THREAD_LOCAL
static ONIG_THREAD_LOCAL int reg_onig_depth;
static ONIG_THREAD_LOCAL int reg_onig_interrupt_state;
/* The kept warnings are on the heap, to keep libruby's TLS block small: on
 * glibc the whole block is in static TLS (see RB_THREAD_LOCAL_INITIAL_EXEC). */
struct reg_onig_warnings {
    size_t len, capa;
    const char *sourcefile;
    int sourceline;
    char buf[FLEX_ARY_LEN]; /* the messages, each terminated by NUL */
};
static ONIG_THREAD_LOCAL struct reg_onig_warnings *reg_onig_warnings;
#endif

static inline void
reg_onig_begin(void)
{
#ifdef ONIG_THREAD_LOCAL
    reg_onig_depth++;
#endif
}

static inline void
reg_onig_end(void)
{
#ifdef ONIG_THREAD_LOCAL
    reg_onig_depth--;
#endif
}

static VALUE
reg_check_ints_i(VALUE _)
{
    rb_thread_check_ints();
    return Qnil;
}

/* Called periodically by the matcher (CHECK_INTERRUPT_IN_MATCH_AT).  Returns
 * nonzero when an interrupt raised; the matcher then frees what it holds and
 * returns ONIGERR_INTERRUPTED, and reg_onig_raise_interrupt() raises again. */
int
rb_reg_check_ints(void)
{
#ifdef ONIG_THREAD_LOCAL
    if (reg_onig_depth > 0) {
        int depth = reg_onig_depth, state;

        if (!RUBY_VM_INTERRUPTED_ANY(GET_EC())) return 0;
        /* The interrupts may run Ruby code (e.g. a trap handler), which may
         * use Onigmo in turn. */
        reg_onig_depth = 0;
        rb_protect(reg_check_ints_i, Qnil, &state);
        reg_onig_depth = depth;
        if (state) {
            reg_onig_interrupt_state = state;
            return 1;
        }
        return 0;
    }
#endif
    rb_thread_check_ints();
    return 0;
}

NORETURN(static void reg_onig_raise_interrupt(void));
static void
reg_onig_raise_interrupt(void)
{
#ifdef ONIG_THREAD_LOCAL
    int state = reg_onig_interrupt_state;
    reg_onig_interrupt_state = 0;
    rb_jump_tag(state);
#else
    UNREACHABLE;
#endif
}

static void
reg_warn_now(const char *sourcefile, int sourceline, const char *msg)
{
    RBIMPL_ASSERT_OR_ASSUME(msg);
    if (sourcefile == NULL)
        rb_warn("%s", msg);
    else
        rb_compile_warn(sourcefile, sourceline, "%s", msg);
}

/* Called by the parser for each warning. */
void
rb_reg_warn(const char *sourcefile, int sourceline, const char *msg)
{
#ifdef ONIG_THREAD_LOCAL
    if (reg_onig_depth > 0) {
        struct reg_onig_warnings *w = reg_onig_warnings;
        size_t n = strlen(msg) + 1;
        size_t len = w ? w->len : 0, capa = w ? w->capa : 0;

        if (capa - len < n) {
            capa = capa * 2 + n;
            /* not ruby_xrealloc(), which raises */
            w = realloc(w, offsetof(struct reg_onig_warnings, buf) + capa);
            if (!w) return;
            w->len = len;
            w->capa = capa;
            reg_onig_warnings = w;
        }
        memcpy(w->buf + w->len, msg, n);
        w->len += n;
        w->sourcefile = sourcefile;
        w->sourceline = sourceline;
        return;
    }
#endif
    reg_warn_now(sourcefile, sourceline, msg);
}

/* Emits the warnings kept while compiling. */
static void
reg_warn_kept(void)
{
#ifdef ONIG_THREAD_LOCAL
    struct reg_onig_warnings *w = reg_onig_warnings;
    if (!w) return;

    const char *sourcefile = w->sourcefile;
    int sourceline = w->sourceline;
    VALUE msgs = rb_ary_new();
    const char *p = w->buf, *e = p + w->len;

    for (; p < e; p += strlen(p) + 1) {
        rb_ary_push(msgs, rb_str_new_cstr(p));
    }
    reg_onig_warnings = NULL;
    free(w);

    for (long i = 0; i < RARRAY_LEN(msgs); i++) {
        reg_warn_now(sourcefile, sourceline, RSTRING_PTR(RARRAY_AREF(msgs, i)));
    }
    RB_GC_GUARD(msgs);
#endif
}

static void
reg_warn_discard(void)
{
#ifdef ONIG_THREAD_LOCAL
    free(reg_onig_warnings);
    reg_onig_warnings = NULL;
#endif
}

static VALUE
reg_warn_kept_i(VALUE _)
{
    reg_warn_kept();
    return Qnil;
}

static int
onig_new_with_source(regex_t* reg, const UChar* pattern, const UChar* pattern_end,
                     OnigOptionType option, OnigEncoding enc, const OnigSyntaxType* syntax,
                     OnigErrorInfo* einfo, const char *sourcefile, int sourceline)
{
    int r;

    if (IS_NULL(reg)) return ONIGERR_MEMORY;

    r = onig_reg_init(reg, option, ONIGENC_CASE_FOLD_DEFAULT, enc, syntax);
    if (r) goto err;

    r = onig_compile_ruby(reg, pattern, pattern_end, einfo, sourcefile, sourceline);
    if (r) {
      err:
        onig_free_body(reg);
    }
    return r;
}

static bool
make_regexp(Regexp *rp, const char *s, rb_len_t len, rb_encoding *enc, int flags, onig_errmsg_buffer err,
            const char *sourcefile, int sourceline)
{
    int r;
    OnigErrorInfo einfo;

    /* Handle escaped characters first. */

    /* Build a copy of the string (in dest) with the
       escaped characters translated,  and generate the regex
       from that.
    */

    /* the caller emits the warnings (reg_warn_kept()) */
    reg_onig_begin();
    r = onig_new_with_source(rp, (UChar*)s, (UChar*)(s + len), flags,
                 enc, OnigDefaultSyntax, &einfo, sourcefile, sourceline);
    reg_onig_end();
    if (r) {
        onig_error_code_to_str((UChar*)err, r, &einfo);
        return false;
    }
    return true;
}

static rb_encoding*
rb_reg_prepare_enc(VALUE re, VALUE str, int warn)
{
    rb_encoding *enc = 0;
    int cr = rb_enc_str_coderange(str);

    if (cr == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eArgError,
            "invalid byte sequence in %s",
            rb_enc_name(rb_enc_get(str)));
    }

    rb_reg_check(re);
    enc = rb_enc_get(str);
    if (RREGEXP_PTR(re)->enc == enc) {
    }
    else if (cr == ENC_CODERANGE_7BIT &&
            RREGEXP_PTR(re)->enc == rb_usascii_encoding()) {
        enc = RREGEXP_PTR(re)->enc;
    }
    else if (!rb_enc_asciicompat(enc)) {
        reg_enc_error(re, str);
    }
    else if (rb_reg_fixed_encoding_p(re)) {
        if ((!rb_enc_asciicompat(RREGEXP_PTR(re)->enc) ||
             cr != ENC_CODERANGE_7BIT)) {
            reg_enc_error(re, str);
        }
        enc = RREGEXP_PTR(re)->enc;
    }
    else if (warn && (RBASIC(re)->flags & REG_ENCODING_NONE) &&
        enc != rb_ascii8bit_encoding() &&
        cr != ENC_CODERANGE_7BIT) {
        rb_warn("historical binary regexp match /.../n against %s string",
                rb_enc_name(enc));
    }
    return enc;
}

static regex_t *
reg_find_encoding(struct rb_regexp_variant *variant, rb_encoding *enc)
{
    for (; variant; variant = variant->next) {
        if (variant->reg.enc == enc) return &variant->reg;
    }
    return NULL;
}

static regex_t *
reg_prepare_re(VALUE re, VALUE str, bool caller_owned)
{
    int r;
    OnigErrorInfo einfo;
    VALUE unescaped;
    rb_encoding *fixed_enc = 0;
    rb_encoding *enc = rb_reg_prepare_enc(re, str, 1);

    regex_t *reg = RREGEXP_PTR(re);
    if (reg->enc == enc) return reg;

    struct rb_regexp_variant *head = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
    regex_t *cached = reg_find_encoding(head, enc);
    if (cached && !caller_owned) return cached;

    VALUE src_str = RREGEXP_SRC(re);
    const char *pattern = RSTRING_PTR(src_str);

    onig_errmsg_buffer err = "";
    unescaped = rb_reg_preprocess(
        pattern, pattern + RSTRING_LEN(src_str), enc,
        &fixed_enc, err, reg->options);

    if (NIL_P(unescaped)) {
        rb_raise(rb_eArgError, "regexp preprocess failed: %s", err);
    }

    // inherit the timeout settings
    rb_hrtime_t timelimit = reg->timelimit;

    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(unescaped, ptr, len);

    struct rb_regexp_variant *variant = ALLOC(struct rb_regexp_variant);
    reg_onig_begin();
    r = onig_new_without_alloc(&variant->reg, (UChar *)ptr, (UChar *)(ptr + len),
                               reg->options, enc, OnigDefaultSyntax, &einfo);
    reg_onig_end();

    if (r) {
        onig_free_body(&variant->reg);
        SIZED_FREE(variant);
        reg_warn_kept();
        onig_error_code_to_str((UChar*)err, r, &einfo);
        rb_reg_raise(err, re);
    }

    reg = &variant->reg;
    reg->timelimit = timelimit;
    if (reg->num_mem != RREGEXP_PTR(re)->num_mem) {
        rb_bug("group count mismatch in the recompiled regexp: %d != %d", reg->num_mem, RREGEXP_PTR(re)->num_mem);
    }

    {
        /* the new pattern is only ours: free it if a warning raises */
        int state;
        rb_protect(reg_warn_kept_i, Qnil, &state);
        if (state) {
            onig_free_body(&variant->reg);
            SIZED_FREE(variant);
            rb_jump_tag(state);
        }
    }

    if (caller_owned) {
        /* onig_free() releases with libc free(), so don't use ALLOC here. */
        reg = malloc(sizeof(regex_t));
        if (!reg) {
            onig_free_body(&variant->reg);
            SIZED_FREE(variant);
            rb_memerror();
        }
        *reg = variant->reg;
        SIZED_FREE(variant);
        RB_GC_GUARD(unescaped);
        return reg;
    }

    /* Published variants are immutable and stay alive with re. Only the head
     * changes; a failed CAS may mean another Ractor compiled this encoding. */
    for (;;) {
        variant->next = head;
        struct rb_regexp_variant *previous = RUBY_ATOMIC_PTR_CAS(RREGEXP(re)->variants, head, variant);
        if (previous == head) break;

        head = previous;
        cached = reg_find_encoding(head, enc);
        if (cached) {
            /* Discard our reg and use the cached version */
            onig_free_body(&variant->reg);
            SIZED_FREE(variant);
            reg = cached;
            break;
        }
    }

    RB_GC_GUARD(unescaped);
    RB_GC_GUARD(src_str);
    RB_GC_GUARD(re);
    return reg;
}

/* Callers of this public API free the result with onig_free() if it is not
 * RREGEXP_PTR(re), so return a copy and keep variants private. */
regex_t *
rb_reg_prepare_re(VALUE re, VALUE str)
{
    return reg_prepare_re(re, str, true);
}

OnigPosition
rb_reg_onig_match(VALUE re, VALUE str,
                  OnigPosition (*match)(regex_t *reg, VALUE str, struct re_registers *regs, void *args),
                  void *args, struct re_registers *regs)
{
    regex_t *reg = reg_prepare_re(re, str, false);

    /* Interrupt checks in the match may run other threads: don't let them
     * modify str.  The match always returns, as interrupts raise after it. */
    const char *const ptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    VALUE lock = rb_str_try_locktmp(str);
    reg_onig_begin();
    OnigPosition result = match(reg, str, regs, args);
    reg_onig_end();
    rb_str_try_unlocktmp(str, lock);

    RB_GC_GUARD(re);
    RB_GC_GUARD(str);
    RB_GC_GUARD(lock);

    if (result == ONIGERR_INTERRUPTED) reg_onig_raise_interrupt();
    /* not locked by this: the owner of the lock may have modified str */
    if (lock != Qtrue && (RSTRING_PTR(str) != ptr || RSTRING_LEN(str) != len)) {
        rb_raise(rb_eRuntimeError, "string modified");
    }

    if (result == ONIGERR_MEMORY) {
        /* e.g. for the match stack or the match cache table */
        rb_memerror();
    }
    if (result < 0) {
        switch (result) {
          case ONIG_MISMATCH:
            break;
          case ONIGERR_INTERRUPTED:
            reg_onig_raise_interrupt();
          case ONIGERR_TIMEOUT:
            rb_raise(rb_eRegexpTimeoutError, "regexp match timeout");
          default: {
            onig_errmsg_buffer err = "";
            onig_error_code_to_str((UChar*)err, (int)result);
            rb_reg_raise(err, re);
          }
        }
    }

    return result;
}

struct reg_onig_search_args {
    rb_len_t pos;
    rb_len_t range;
};

static OnigPosition
reg_onig_search(regex_t *reg, VALUE str, struct re_registers *regs, void *args_ptr)
{
    struct reg_onig_search_args *args = (struct reg_onig_search_args *)args_ptr;
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(str, ptr, len);

    return onig_search(
        reg,
        (UChar *)ptr,
        (UChar *)(ptr + len),
        (UChar *)(ptr + args->pos),
        (UChar *)(ptr + args->range),
        regs,
        ONIG_OPTION_NONE);
}

static OnigPosition
reg_onig_match(regex_t *reg, VALUE str, struct re_registers *regs, void *_)
{
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(str, ptr, len);

    return onig_match(
        reg,
        (UChar *)ptr,
        (UChar *)(ptr + len),
        (UChar *)ptr,
        regs,
        ONIG_OPTION_NONE);
}

static int
rb_reg_initialize(VALUE obj, const char *s, rb_len_t len, rb_encoding *enc,
                  int options, onig_errmsg_buffer err,
                  const char *sourcefile, int sourceline)
{
    struct RRegexp *re = RREGEXP(obj);
    VALUE unescaped;
    rb_encoding *fixed_enc = 0;
    rb_encoding *a_enc = rb_ascii8bit_encoding();

    rb_reg_initialize_check(obj);

    if (rb_enc_dummy_p(enc)) {
        errcpy(err, "can't make regexp with dummy encoding");
        return -1;
    }

    unescaped = rb_reg_preprocess(s, s+len, enc, &fixed_enc, err, options);
    if (NIL_P(unescaped))
        return -1;

    if (fixed_enc) {
        if ((fixed_enc != enc && (options & ARG_ENCODING_FIXED)) ||
            (fixed_enc != a_enc && (options & ARG_ENCODING_NONE))) {
            errcpy(err, "incompatible character encoding");
            return -1;
        }
        if (fixed_enc != a_enc) {
            options |= ARG_ENCODING_FIXED;
            enc = fixed_enc;
        }
    }
    else if (!(options & ARG_ENCODING_FIXED)) {
       enc = rb_usascii_encoding();
    }

    regex_t reg;
    bool success = make_regexp(&reg, RSTRING_PTR(unescaped), RSTRING_LEN(unescaped), enc,
                          options & ARG_REG_OPTION_MASK, err,
                          sourcefile, sourceline);
    if (!success) {
        reg_warn_kept();
        return -1;
    }
    if (OBJ_FROZEN(obj) || FL_TEST_RAW(obj, RREGEXP_INITIALIZED)) {
        onig_free_body(&reg);
        rb_reg_initialize_check(obj);
    }
    *RREGEXP_PTR(obj) = reg;

    rb_enc_associate((VALUE)re, enc);
    if ((options & ARG_ENCODING_FIXED) || fixed_enc) {
        re->basic.flags |= KCODE_FIXED;
    }
    if (options & ARG_ENCODING_NONE) {
        re->basic.flags |= REG_ENCODING_NONE;
    }
    FL_SET_RAW(obj, RREGEXP_INITIALIZED);
    /* after the flag, so that GC frees the pattern if a warning raises */
    reg_warn_kept();

    if (RBASIC_CLASS(obj) == rb_cRegexp) {
        OBJ_FREEZE(obj);
    }
    RB_GC_GUARD(unescaped);
    return 0;
}

VALUE
rb_reg_s_alloc(VALUE klass)
{
    NEWOBJ_OF(re, struct RRegexp, klass, T_REGEXP, sizeof(struct RRegexp_and_re_pattern_buffer));

    MEMZERO(RREGEXP_PTR((VALUE)re), struct re_pattern_buffer, 1);
    RB_OBJ_WRITE((VALUE)re, &re->src, 0);
    re->variants = NULL;

    return (VALUE)re;
}

static VALUE
reg_copy(VALUE copy, VALUE orig)
{
    int r;
    rb_reg_initialize_check(copy);
    if ((r = onig_reg_copy_body(RREGEXP_PTR(copy), RREGEXP_PTR(orig))) != 0) {
        /* ONIGERR_MEMORY only */
        rb_raise(rb_eRegexpError, "%s", onig_error_code_to_format(r));
    }
    FL_SET_RAW(copy, RREGEXP_INITIALIZED);

    RB_OBJ_WRITE(copy, &RREGEXP(copy)->src, RREGEXP(orig)->src);
    RREGEXP_PTR(copy)->timelimit = RREGEXP_PTR(orig)->timelimit;
    rb_enc_copy(copy, orig);
    FL_SET_RAW(copy, FL_TEST_RAW(orig, KCODE_FIXED|REG_ENCODING_NONE));
    if (RBASIC_CLASS(copy) == rb_cRegexp) {
        OBJ_FREEZE(copy);
    }

    return copy;
}

static void
re_warn(const char *s)
{
    rb_warn("%s", s);
}

// This function is periodically called during regexp matching
bool
rb_reg_timeout_p(regex_t *reg, void *end_time_)
{
    rb_hrtime_t *end_time = (rb_hrtime_t *)end_time_;

    if (*end_time == 0) {
        // This is the first time to check interrupts;
        // just measure the current time and determine the end time
        // if timeout is set.
        rb_hrtime_t timelimit = reg->timelimit;

        if (!timelimit) {
            // no per-object timeout.
            timelimit = rb_reg_match_time_limit;
        }

        if (timelimit) {
            *end_time = rb_hrtime_add(timelimit, rb_hrtime_now());
        }
        else {
            // no timeout is set
            *end_time = RB_HRTIME_MAX;
        }
    }
    else {
        if (*end_time < rb_hrtime_now()) {
            // Timeout has exceeded
            return true;
        }
    }

    return false;
}


static rb_hrtime_t *
reg_timelimit(VALUE re)
{
    return &RREGEXP_PTR(re)->timelimit;
}

static bool
reg_compiles_p(const char *ptr, rb_len_t len, rb_encoding *enc, int options)
{
    Regexp *rp;
    VALUE verbose = ruby_verbose;
    rb_encoding *fixed_enc = 0;
    onig_errmsg_buffer errmsg = "";
    VALUE unescaped;
    int err = 1;

    unescaped = rb_reg_preprocess(ptr, ptr + len, enc, &fixed_enc, errmsg, options);
    if (!NIL_P(unescaped) && (!fixed_enc || fixed_enc == enc)) {
        ruby_verbose = Qnil;
        reg_onig_begin();
        err = onig_new(&rp, (UChar *)RSTRING_PTR(unescaped),
                       (UChar *)RSTRING_END(unescaped), options,
                       enc, OnigDefaultSyntax, NULL);
        reg_onig_end();
        onig_free(rp);
        ruby_verbose = verbose;
        reg_warn_discard();
        RB_GC_GUARD(unescaped);
    }
    return !err;
}

static OnigPosition
reg_search(VALUE re, VALUE str, rb_len_t pos, int reverse, struct re_registers *regs)
{
    struct reg_onig_search_args args = {
        .pos = pos,
        .range = reverse ? 0 : RSTRING_LEN(str),
    };

    return rb_reg_onig_match(re, str, reg_onig_search, &args, regs);
}

static OnigPosition
reg_match_head(VALUE re, VALUE str, struct re_registers *regs)
{
    return rb_reg_onig_match(re, str, reg_onig_match, NULL, regs);
}

size_t
rb_reg_memsize(VALUE re)
{
    /* regex_t is in the slot */
    size_t size = onig_memsize(RREGEXP_PTR(re)) - sizeof(regex_t);
    for (struct rb_regexp_variant *variant = RUBY_ATOMIC_PTR_LOAD(RREGEXP(re)->variants);
         variant; variant = variant->next) {
        size += sizeof(*variant) - sizeof(variant->reg) + onig_memsize(&variant->reg);
    }
    return size;
}

static void
reg_engine_init(void)
{
    onigenc_set_default_encoding(ONIG_ENCODING_ASCII);
    onig_set_warn_func(re_warn);
    onig_set_verb_warn_func(re_warn);
}
