#include <psych.h>

/*
 * Psych::Emitter's private methods.  Each one unboxes its arguments, calls one
 * function of the emitter API in psych_emitter.h, and raises if it failed.
 * lib/psych/emitter.rb converts strings to UTF-8 first, and checks the tag
 * directives it flattens.  Every other type check is here.
 */

VALUE cPsychEmitter;

static ID id_write;

/* The emitter writes to the output whenever it flushes, so the Ruby object
 * keeps it alive next to the emitter. */
typedef struct {
    psych_emitter_t *emitter;
    VALUE output;
    int has_output;
    /* The libraries call the output's #write in the middle of an event, and an
     * event emitted from there frees the one in progress, so the flag is set
     * around #write to reject such a call. */
    int writing;
} psych_emitter_box_t;

/* rb_gc_mark pins, which keeps the output where the writer can find it. */
static void box_mark(void *ptr)
{
    psych_emitter_box_t *box = ptr;

    rb_gc_mark(box->output);
}

static void box_free(void *ptr)
{
    psych_emitter_box_t *box = ptr;

    if (box->emitter) psych_emitter_free(box->emitter);
    xfree(box);
}

static const rb_data_type_t psych_emitter_type = {
    "Psych/emitter",
    {box_mark, box_free, 0,},
    0, 0,
#ifdef RUBY_TYPED_FREE_IMMEDIATELY
    RUBY_TYPED_FREE_IMMEDIATELY,
#endif
};

static VALUE allocate(VALUE klass)
{
    psych_emitter_box_t *box;
    VALUE obj = TypedData_Make_Struct(klass, psych_emitter_box_t, &psych_emitter_type, box);

    box->output = Qnil;
    box->emitter = psych_emitter_new();

    return obj;
}

static psych_emitter_box_t *unbox(VALUE self)
{
    psych_emitter_box_t *box;

    TypedData_Get_Struct(self, psych_emitter_box_t, &psych_emitter_type, box);
    return box;
}

static psych_emitter_t *unbox_emitter(VALUE self)
{
    return unbox(self)->emitter;
}

static void check_not_writing(psych_emitter_box_t *box)
{
    if (box->writing) {
        rb_raise(rb_const_get(mPsych, rb_intern("Exception")),
                "emitter is already emitting, it cannot be reused from the output's write");
    }
}

/* An emitter made by allocate or dup, or by a subclass that skips super, has
 * nowhere to write, and the libraries abort when they flush. */
static psych_emitter_t *unbox_initialized(VALUE self)
{
    psych_emitter_box_t *box = unbox(self);

    if (!box->has_output) rb_raise(rb_eTypeError, "uninitialized Psych::Emitter");
    check_not_writing(box);
    return box->emitter;
}

static VALUE check(psych_emitter_t *emitter, int ok)
{
    if (!ok) rb_raise(rb_eRuntimeError, "%s", psych_emitter_error_problem(emitter));
    return Qnil;
}

/* Anchors and tags may be nil. */
static const char *optional_cstr(VALUE *string)
{
    if (NIL_P(*string)) return NULL;

    Check_Type(*string, T_STRING);
    return StringValueCStr(*string);
}

/* Booleans test against false, so nil counts as true here. */
#define FLAG(_value) ((_value) ? 1 : 0)

struct writer_args {
    psych_emitter_box_t *box;
    const char *buffer;
    size_t size;
    int wrote;
};

static VALUE writer_body(VALUE data)
{
    struct writer_args *args = (struct writer_args *)data;
    VALUE str = rb_utf8_str_new(args->buffer, (rb_len_t)args->size);
    VALUE wrote = rb_funcall(args->box->output, id_write, 1, str);

    args->wrote = (int)NUM2INT(wrote);
    return Qnil;
}

static VALUE writer_ensure(VALUE data)
{
    ((psych_emitter_box_t *)data)->writing = 0;
    return Qnil;
}

/* Not a boxing wrapper: the libraries flush in the middle of emitting an
 * event, so this is where the emitter calls into Ruby. */
static int writer(void *data, const char *buffer, size_t size)
{
    struct writer_args args;

    args.box = data;
    args.buffer = buffer;
    args.size = size;
    args.wrote = 0;
    args.box->writing = 1;
    rb_ensure(writer_body, (VALUE)&args, writer_ensure, (VALUE)args.box);

    return args.wrote;
}

static VALUE set_output(VALUE self, VALUE output)
{
    psych_emitter_box_t *box = unbox(self);

    /* libyaml asserts when the output is set twice. */
    if (box->has_output) rb_raise(rb_eTypeError, "already initialized Psych::Emitter");

    box->output = output;
    box->has_output = 1;
    psych_emitter_set_output(box->emitter, writer, box);

    return Qnil;
}

static VALUE start_stream(VALUE self, VALUE encoding)
{
    psych_emitter_t *emitter = unbox_initialized(self);

    Check_Type(encoding, T_FIXNUM);
    return check(emitter, psych_emitter_stream_start(emitter, NUM2INT(encoding)));
}

static VALUE end_stream(VALUE self)
{
    psych_emitter_t *emitter = unbox_initialized(self);

    return check(emitter, psych_emitter_stream_end(emitter));
}

/* tags is a flat Array of handles and prefixes. */
static VALUE start_document(VALUE self, VALUE version, VALUE tags, VALUE imp)
{
    psych_emitter_t *emitter = unbox_initialized(self);
    int version_numbers[2];
    const int *version_ptr = NULL;
    psych_tag_directive_t *directives;
    rb_len_t count, i;
    VALUE buffer = 0;

    Check_Type(version, T_ARRAY);
    Check_Type(tags, T_ARRAY);

    if (RARRAY_LEN(version) > 0) {
        version_numbers[0] = NUM2INT(rb_ary_entry(version, 0));
        version_numbers[1] = NUM2INT(rb_ary_entry(version, 1));
        version_ptr = version_numbers;
    }

    count = RARRAY_LEN(tags) / 2;
    directives = ALLOCV_N(psych_tag_directive_t, buffer, count);

    for (i = 0; i < count; i++) {
        VALUE handle = rb_ary_entry(tags, i * 2);
        VALUE prefix = rb_ary_entry(tags, i * 2 + 1);

        Check_Type(handle, T_STRING);
        Check_Type(prefix, T_STRING);
        directives[i].handle = StringValueCStr(handle);
        directives[i].prefix = StringValueCStr(prefix);
    }

    check(emitter, psych_emitter_document_start(emitter, version_ptr,
                directives, (size_t)count, FLAG(imp)));
    ALLOCV_END(buffer);
    RB_GC_GUARD(tags);

    return Qnil;
}

static VALUE end_document(VALUE self, VALUE imp)
{
    psych_emitter_t *emitter = unbox_initialized(self);

    return check(emitter, psych_emitter_document_end(emitter, FLAG(imp)));
}

static VALUE scalar(
        VALUE self,
        VALUE value,
        VALUE anchor,
        VALUE tag,
        VALUE plain,
        VALUE quoted,
        VALUE style
        ) {
    psych_emitter_t *emitter = unbox_initialized(self);
    int scalar_style = NUM2INT(style);
    const char *anchor_ptr, *tag_ptr;

    Check_Type(value, T_STRING);
    anchor_ptr = optional_cstr(&anchor);
    tag_ptr = optional_cstr(&tag);

    check(emitter, psych_emitter_scalar(emitter,
                RSTRING_PTR(value), (size_t)RSTRING_LEN(value),
                anchor_ptr, tag_ptr, FLAG(plain), FLAG(quoted), scalar_style));
    RB_GC_GUARD(value);
    RB_GC_GUARD(anchor);
    RB_GC_GUARD(tag);

    return Qnil;
}

static VALUE start_sequence(VALUE self, VALUE anchor, VALUE tag, VALUE implicit, VALUE style)
{
    psych_emitter_t *emitter = unbox_initialized(self);
    int sequence_style = NUM2INT(style);
    const char *anchor_ptr = optional_cstr(&anchor);
    const char *tag_ptr = optional_cstr(&tag);

    check(emitter, psych_emitter_sequence_start(emitter,
                anchor_ptr, tag_ptr, FLAG(implicit), sequence_style));
    RB_GC_GUARD(anchor);
    RB_GC_GUARD(tag);

    return Qnil;
}

static VALUE end_sequence(VALUE self)
{
    psych_emitter_t *emitter = unbox_initialized(self);

    return check(emitter, psych_emitter_sequence_end(emitter));
}

static VALUE start_mapping(VALUE self, VALUE anchor, VALUE tag, VALUE implicit, VALUE style)
{
    psych_emitter_t *emitter = unbox_initialized(self);
    int mapping_style = NUM2INT(style);
    const char *anchor_ptr = optional_cstr(&anchor);
    const char *tag_ptr = optional_cstr(&tag);

    check(emitter, psych_emitter_mapping_start(emitter,
                anchor_ptr, tag_ptr, FLAG(implicit), mapping_style));
    RB_GC_GUARD(anchor);
    RB_GC_GUARD(tag);

    return Qnil;
}

static VALUE end_mapping(VALUE self)
{
    psych_emitter_t *emitter = unbox_initialized(self);

    return check(emitter, psych_emitter_mapping_end(emitter));
}

static VALUE alias(VALUE self, VALUE anchor)
{
    psych_emitter_t *emitter = unbox_initialized(self);
    const char *anchor_ptr;

    /* An alias always has an anchor. */
    Check_Type(anchor, T_STRING);
    anchor_ptr = StringValueCStr(anchor);

    check(emitter, psych_emitter_alias(emitter, anchor_ptr));
    RB_GC_GUARD(anchor);

    return Qnil;
}

static VALUE canonical(VALUE self)
{
    return RBOOL(psych_emitter_canonical(unbox_emitter(self)));
}

static VALUE set_canonical(VALUE self, VALUE canonical)
{
    psych_emitter_t *emitter = unbox_emitter(self);

    if (!psych_emitter_set_canonical(emitter, Qtrue == canonical))
        rb_raise(rb_eNotImpError, "%s", psych_emitter_error_problem(emitter));

    return Qnil;
}

static VALUE indentation(VALUE self)
{
    return INT2NUM(psych_emitter_indentation(unbox_emitter(self)));
}

static VALUE set_indentation(VALUE self, VALUE level)
{
    psych_emitter_box_t *box = unbox(self);

#ifdef PSYCH_USE_LIBFYAML
    /* libfyaml creates its emitter again for a new option. */
    check_not_writing(box);
#endif
    psych_emitter_set_indentation(box->emitter, NUM2INT(level));
    return Qnil;
}

static VALUE line_width(VALUE self)
{
    return INT2NUM(psych_emitter_line_width(unbox_emitter(self)));
}

static VALUE set_line_width(VALUE self, VALUE width)
{
    psych_emitter_box_t *box = unbox(self);

#ifdef PSYCH_USE_LIBFYAML
    check_not_writing(box);
#endif
    psych_emitter_set_line_width(box->emitter, NUM2INT(width));
    return Qnil;
}

void Init_psych_emitter(void)
{
#undef rb_intern
    VALUE psych     = rb_define_module("Psych");
    VALUE handler   = rb_define_class_under(psych, "Handler", rb_cObject);
    cPsychEmitter   = rb_define_class_under(psych, "Emitter", handler);

    rb_define_alloc_func(cPsychEmitter, allocate);

#define DEFINE_PRIVATE(_name, _arity) rb_define_private_method(cPsychEmitter, "_" #_name, _name, _arity)
    DEFINE_PRIVATE(set_output, 1);
    DEFINE_PRIVATE(start_stream, 1);
    DEFINE_PRIVATE(end_stream, 0);
    DEFINE_PRIVATE(start_document, 3);
    DEFINE_PRIVATE(end_document, 1);
    DEFINE_PRIVATE(scalar, 6);
    DEFINE_PRIVATE(start_sequence, 4);
    DEFINE_PRIVATE(end_sequence, 0);
    DEFINE_PRIVATE(start_mapping, 4);
    DEFINE_PRIVATE(end_mapping, 0);
    DEFINE_PRIVATE(alias, 1);
    DEFINE_PRIVATE(canonical, 0);
    DEFINE_PRIVATE(set_canonical, 1);
    DEFINE_PRIVATE(indentation, 0);
    DEFINE_PRIVATE(set_indentation, 1);
    DEFINE_PRIVATE(line_width, 0);
    DEFINE_PRIVATE(set_line_width, 1);
#undef DEFINE_PRIVATE

    id_write = rb_intern("write");
}
