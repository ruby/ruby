#include <psych.h>

/*
 * Psych::Parser's private methods.  Each one unboxes its arguments, calls one
 * function of the parser API in psych_parser.h, and boxes what comes back.
 * Type errors are raised here and nowhere below.
 */

VALUE cPsychParser;

static ID id_read;

/* The parser reads from the input for the whole parse, so the Ruby object
 * keeps it alive next to the parser. */
typedef struct {
    psych_parser_t *parser;
    VALUE input;
} psych_parser_box_t;

/* rb_gc_mark pins, which keeps the buffer of an embedded String in place. */
static void box_mark(void *ptr)
{
    psych_parser_box_t *box = ptr;

    rb_gc_mark(box->input);
}

static void box_free(void *ptr)
{
    psych_parser_box_t *box = ptr;

    if (box->parser) psych_parser_free(box->parser);
    xfree(box);
}

static const rb_data_type_t psych_parser_type = {
    "Psych/parser",
    {box_mark, box_free, 0,},
    0, 0,
#ifdef RUBY_TYPED_FREE_IMMEDIATELY
    RUBY_TYPED_FREE_IMMEDIATELY,
#endif
};

static VALUE allocate(VALUE klass)
{
    psych_parser_box_t *box;
    VALUE obj = TypedData_Make_Struct(klass, psych_parser_box_t, &psych_parser_type, box);

    box->input = Qnil;
    box->parser = psych_parser_new();

    return obj;
}

static psych_parser_box_t *unbox(VALUE self)
{
    psych_parser_box_t *box;

    TypedData_Get_Struct(self, psych_parser_box_t, &psych_parser_type, box);
    return box;
}

static psych_parser_t *unbox_parser(VALUE self)
{
    return unbox(self)->parser;
}

/* The libraries hand out UTF-8.  This transcodes to Encoding.default_internal
 * when there is one. */
static VALUE box_string(const char *ptr, size_t length)
{
    return rb_external_str_new_with_enc(ptr, (rb_len_t)length, rb_utf8_encoding());
}

static VALUE box_cstring(const char *ptr)
{
    return ptr ? box_string(ptr, strlen(ptr)) : Qnil;
}

static VALUE box_message(const char *ptr)
{
    return ptr ? rb_utf8_str_new_cstr(ptr) : Qnil;
}

static VALUE set_string(VALUE self, VALUE string, VALUE encoding)
{
    psych_parser_box_t *box = unbox(self);
    int enc = NUM2INT(encoding);

    Check_Type(string, T_STRING);
    RUBY_ASSERT(OBJ_FROZEN(string));

    box->input = string;
    return INT2NUM(psych_parser_set_string(box->parser, RSTRING_PTR(string), (size_t)RSTRING_LEN(string), enc));
}

/* Not a boxing wrapper: the libraries ask for more input in the middle of
 * producing an event, so this is where the parser calls into Ruby. */
static size_t io_read(void *data, void *buffer, size_t size)
{
    psych_parser_box_t *box = data;
    VALUE string = rb_funcall(box->input, id_read, 1, SIZET2NUM(size));
    char *str;
    size_t length;

    if (NIL_P(string)) return 0;

    str = StringValuePtr(string);
    length = (size_t)RSTRING_LEN(string);

    /* IO#read(size) is documented to return at most `size` bytes, but a
     * misbehaving IO-like object may return more. Clamp the copy to the
     * buffer we were given to avoid writing past its end, rounding down
     * to a character boundary so a multibyte character is never split. */
    if (length > size) {
        rb_encoding *enc = rb_enc_get(string);
        length = (size_t)(rb_enc_left_char_head(str, str + size, str + length, enc) - str);
    }

    memcpy(buffer, str, length);
    return length;
}

static VALUE set_io(VALUE self, VALUE io, VALUE encoding)
{
    psych_parser_box_t *box = unbox(self);
    int enc = NUM2INT(encoding);

    box->input = io;
    return INT2NUM(psych_parser_set_reader(box->parser, io_read, box, enc));
}

static VALUE next_event(VALUE self)
{
    return INT2NUM(psych_parser_next_event(unbox_parser(self)));
}

#define READER(_name, _box) \
    static VALUE _name(VALUE self) \
    { \
        return _box(psych_parser_##_name(unbox_parser(self))); \
    }

#define INDEXED_READER(_name, _box) \
    static VALUE _name(VALUE self, VALUE index) \
    { \
        return _box(psych_parser_##_name(unbox_parser(self), NUM2SIZET(index))); \
    }

READER(start_line, SIZET2NUM)
READER(start_column, SIZET2NUM)
READER(end_line, SIZET2NUM)
READER(end_column, SIZET2NUM)

READER(mark_index, SIZET2NUM)
READER(mark_line, SIZET2NUM)
READER(mark_column, SIZET2NUM)

READER(error_line, SIZET2NUM)
READER(error_column, SIZET2NUM)
READER(error_offset, SIZET2NUM)
READER(error_problem, box_message)
READER(error_context, box_message)

READER(stream_encoding, INT2NUM)

READER(document_has_version, RBOOL)
READER(document_version_major, INT2NUM)
READER(document_version_minor, INT2NUM)
READER(document_tag_directive_count, SIZET2NUM)
INDEXED_READER(document_tag_directive_handle, box_cstring)
INDEXED_READER(document_tag_directive_prefix, box_cstring)
READER(document_start_implicit, RBOOL)
READER(document_end_implicit, RBOOL)

READER(alias_anchor, box_cstring)

static VALUE scalar_value(VALUE self)
{
    psych_parser_t *parser = unbox_parser(self);

    return box_string(psych_parser_scalar_value(parser), psych_parser_scalar_length(parser));
}

READER(scalar_anchor, box_cstring)
READER(scalar_tag, box_cstring)
READER(scalar_plain_implicit, RBOOL)
READER(scalar_quoted_implicit, RBOOL)
READER(scalar_style, INT2NUM)

READER(sequence_anchor, box_cstring)
READER(sequence_tag, box_cstring)
READER(sequence_implicit, RBOOL)
READER(sequence_style, INT2NUM)

READER(mapping_anchor, box_cstring)
READER(mapping_tag, box_cstring)
READER(mapping_implicit, RBOOL)
READER(mapping_style, INT2NUM)

void Init_psych_parser(void)
{
#undef rb_intern
#if 0
    mPsych = rb_define_module("Psych");
#endif

    cPsychParser = rb_define_class_under(mPsych, "Parser", rb_cObject);
    rb_define_alloc_func(cPsychParser, allocate);

    /* Any encoding: Let the parser choose the encoding */
    rb_define_const(cPsychParser, "ANY", INT2NUM(PSYCH_ANY_ENCODING));

    /* UTF-8 Encoding */
    rb_define_const(cPsychParser, "UTF8", INT2NUM(PSYCH_UTF8_ENCODING));

    /* UTF-16-LE Encoding with BOM */
    rb_define_const(cPsychParser, "UTF16LE", INT2NUM(PSYCH_UTF16LE_ENCODING));

    /* UTF-16-BE Encoding with BOM */
    rb_define_const(cPsychParser, "UTF16BE", INT2NUM(PSYCH_UTF16BE_ENCODING));

    rb_define_const(cPsychParser, "INPUT_ACCEPTED", INT2FIX(PSYCH_INPUT_ACCEPTED));
    rb_define_const(cPsychParser, "INPUT_UNSUPPORTED", INT2FIX(PSYCH_INPUT_UNSUPPORTED));

    rb_define_const(cPsychParser, "EVENT_SYNTAX_ERROR", INT2FIX(PSYCH_SYNTAX_ERROR));
    rb_define_const(cPsychParser, "EVENT_STREAM_START", INT2FIX(PSYCH_STREAM_START_EVENT));
    rb_define_const(cPsychParser, "EVENT_STREAM_END", INT2FIX(PSYCH_STREAM_END_EVENT));
    rb_define_const(cPsychParser, "EVENT_DOCUMENT_START", INT2FIX(PSYCH_DOCUMENT_START_EVENT));
    rb_define_const(cPsychParser, "EVENT_DOCUMENT_END", INT2FIX(PSYCH_DOCUMENT_END_EVENT));
    rb_define_const(cPsychParser, "EVENT_ALIAS", INT2FIX(PSYCH_ALIAS_EVENT));
    rb_define_const(cPsychParser, "EVENT_SCALAR", INT2FIX(PSYCH_SCALAR_EVENT));
    rb_define_const(cPsychParser, "EVENT_SEQUENCE_START", INT2FIX(PSYCH_SEQUENCE_START_EVENT));
    rb_define_const(cPsychParser, "EVENT_SEQUENCE_END", INT2FIX(PSYCH_SEQUENCE_END_EVENT));
    rb_define_const(cPsychParser, "EVENT_MAPPING_START", INT2FIX(PSYCH_MAPPING_START_EVENT));
    rb_define_const(cPsychParser, "EVENT_MAPPING_END", INT2FIX(PSYCH_MAPPING_END_EVENT));

    rb_define_private_method(cPsychParser, "_set_string", set_string, 2);
    rb_define_private_method(cPsychParser, "_set_io", set_io, 2);
    rb_define_private_method(cPsychParser, "_next_event", next_event, 0);

#define DEFINE_READER(_name, _arity) rb_define_private_method(cPsychParser, "_" #_name, _name, _arity)
    DEFINE_READER(start_line, 0);
    DEFINE_READER(start_column, 0);
    DEFINE_READER(end_line, 0);
    DEFINE_READER(end_column, 0);
    DEFINE_READER(mark_index, 0);
    DEFINE_READER(mark_line, 0);
    DEFINE_READER(mark_column, 0);
    DEFINE_READER(error_line, 0);
    DEFINE_READER(error_column, 0);
    DEFINE_READER(error_offset, 0);
    DEFINE_READER(error_problem, 0);
    DEFINE_READER(error_context, 0);
    DEFINE_READER(stream_encoding, 0);
    DEFINE_READER(document_has_version, 0);
    DEFINE_READER(document_version_major, 0);
    DEFINE_READER(document_version_minor, 0);
    DEFINE_READER(document_tag_directive_count, 0);
    DEFINE_READER(document_tag_directive_handle, 1);
    DEFINE_READER(document_tag_directive_prefix, 1);
    DEFINE_READER(document_start_implicit, 0);
    DEFINE_READER(document_end_implicit, 0);
    DEFINE_READER(alias_anchor, 0);
    DEFINE_READER(scalar_value, 0);
    DEFINE_READER(scalar_anchor, 0);
    DEFINE_READER(scalar_tag, 0);
    DEFINE_READER(scalar_plain_implicit, 0);
    DEFINE_READER(scalar_quoted_implicit, 0);
    DEFINE_READER(scalar_style, 0);
    DEFINE_READER(sequence_anchor, 0);
    DEFINE_READER(sequence_tag, 0);
    DEFINE_READER(sequence_implicit, 0);
    DEFINE_READER(sequence_style, 0);
    DEFINE_READER(mapping_anchor, 0);
    DEFINE_READER(mapping_tag, 0);
    DEFINE_READER(mapping_implicit, 0);
    DEFINE_READER(mapping_style, 0);
#undef DEFINE_READER

    id_read = rb_intern("read");
}
