/* Compares what Onigmo and Onigawara know of a pattern. Both engines receive the same bytes; Ruby's own preprocessing of
 * Regexp sources is not involved. */

#include "ruby/ruby.h"
#include "ruby/encoding.h"
#include "ruby/onigmo.h"
#include "internal/re.h"
#if USE_ONIGAWARA
# include "internal/onigawara.h"
#endif

#define SET(h, k, v) rb_hash_aset((h), ID2SYM(rb_intern(k)), (v))

static VALUE
info_to_hash(int num_mem, unsigned int options, VALUE names)
{
    VALUE h = rb_hash_new();
    SET(h, "num_mem", INT2NUM(num_mem));
    SET(h, "options", UINT2NUM(options));
    SET(h, "names", names);
    return h;
}

static int
onigmo_name_iter(const OnigUChar *name, const OnigUChar *name_end, int ngroups, int *groups,
                 regex_t *reg, void *arg)
{
    VALUE g = rb_ary_new();
    for (int i = 0; i < ngroups; i++) rb_ary_push(g, INT2NUM(groups[i]));
    rb_ary_push((VALUE)arg, rb_assoc_new(rb_str_new((const char *)name, name_end - name), g));
    return 0;
}

static VALUE
compile_onigmo(VALUE src, unsigned int options, rb_encoding *enc)
{
    regex_t *reg;
    OnigErrorInfo einfo;
    const char *p = RSTRING_PTR(src);
    /* onig_new compiles with the default engine; this side must be Onigmo. */
    rb_regexp_engine_t saved = rb_reg_default_engine();
    rb_reg_default_engine_set(RB_REGEXP_ENGINE_ONIGMO);
    int r = onig_new(&reg, (const OnigUChar *)p, (const OnigUChar *)p + RSTRING_LEN(src),
                     options, enc, ONIG_SYNTAX_RUBY, &einfo);
    rb_reg_default_engine_set(saved);
    if (r) {
        OnigUChar buf[ONIG_MAX_ERROR_MESSAGE_LEN];
        onig_error_code_to_str(buf, r, &einfo);
        return rb_ary_new_from_args(3, ID2SYM(rb_intern("error")), INT2NUM(r), rb_str_new_cstr((char *)buf));
    }
    VALUE names = rb_ary_new();
    onig_foreach_name(reg, onigmo_name_iter, (void *)names);
    VALUE h = info_to_hash(reg->num_mem, reg->options, names);
    onig_free(reg);
    return h;
}

#if USE_ONIGAWARA
static VALUE
compile_onigawara(VALUE src, unsigned int options, rb_encoding *enc)
{
    static int inited;
    if (!inited) {
        rb_onigawara_init(ONIG_ENCODING_ASCII, rb_utf8_encoding());
        inited = 1;
    }
    rb_onigawara_t *h;
    struct rb_regexp_compile_result res;
    int flags = RB_REGEXP_WARN_ENABLED | (RTEST(ruby_verbose) ? RB_REGEXP_WARN_VERBOSE : 0);
    int r = rb_onigawara_compile((const unsigned char *)RSTRING_PTR(src), RSTRING_LEN(src),
                                   options, enc, flags, 0, &h, &res);
    /* Emitted only after the engine returned: rb_warn may raise. */
    for (size_t i = 0; i < res.warnings_len; i += strlen((char *)res.warnings + i) + 1) {
        rb_warn("%s", (char *)res.warnings + i);
    }
    rb_onigawara_free_bytes(res.warnings, res.warnings_len);
    if (r == RB_REGEXP_PANICKED) {
        char msg[256];
        rb_onigawara_take_panic_message(msg, sizeof(msg));
        rb_raise(rb_eRegexpError, "[BUG] regexp engine panic: %s", msg);
    }
    if (r) {
        return rb_ary_new_from_args(3, ID2SYM(rb_intern("error")), INT2NUM(r), rb_str_new_cstr((char *)res.message));
    }
    VALUE names = rb_ary_new();
    size_t n = rb_onigawara_name_count(h);
    for (size_t i = 0; i < n; i++) {
        const unsigned char *name;
        size_t len;
        int ngroups;
        const int *groups;
        rb_onigawara_name_at(h, i, &name, &len, &ngroups, &groups);
        VALUE g = rb_ary_new();
        for (int j = 0; j < ngroups; j++) rb_ary_push(g, INT2NUM(groups[j]));
        rb_ary_push(names, rb_assoc_new(rb_str_new((const char *)name, (long)len), g));
    }
    struct rb_onigawara_header header;
    rb_onigawara_header(h, &header);
    VALUE hash = info_to_hash(header.num_mem, header.options, names);
    rb_onigawara_free(h);
    return hash;
}
#endif

/*
 * Bug::Regexp.compile_info(engine, source, options = 0) -> Hash or [:error, code, message]
 *
 * The encoding of +source+ is the encoding the pattern is compiled for.
 */
static VALUE
bug_reg_compile_info(int argc, VALUE *argv, VALUE self)
{
    VALUE engine, src, opts;
    rb_scan_args(argc, argv, "21", &engine, &src, &opts);
    StringValue(src);
    unsigned int options = NIL_P(opts) ? 0 : NUM2UINT(opts);
    rb_encoding *enc = rb_enc_get(src);

    if (engine == ID2SYM(rb_intern("onigmo"))) {
        return compile_onigmo(src, options, enc);
    }
#if USE_ONIGAWARA
    if (engine == ID2SYM(rb_intern("onigawara"))) {
        return compile_onigawara(src, options, enc);
    }
#endif
    rb_raise(rb_eArgError, "unknown or unavailable regexp engine: %"PRIsVALUE, engine);
}

static VALUE
bug_reg_onigawara_available_p(VALUE self)
{
    return USE_ONIGAWARA ? Qtrue : Qfalse;
}

void
Init_engine(VALUE klass)
{
    rb_define_singleton_method(klass, "compile_info", bug_reg_compile_info, -1);
    rb_define_singleton_method(klass, "onigawara_available?", bug_reg_onigawara_available_p, 0);
}
