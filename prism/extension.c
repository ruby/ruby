#include "prism/extension.h"

#ifdef _WIN32
#include <ruby/win32.h>
#endif

#include <errno.h>

// NOTE: this file should contain only bindings. All non-trivial logic should be
// in libprism so it can be shared its the various callers.

VALUE rb_cPrism;
VALUE rb_cPrismNode;
VALUE rb_cPrismSource;
VALUE rb_cPrismToken;
VALUE rb_cPrismLocation;

VALUE rb_cPrismComment;
VALUE rb_cPrismInlineComment;
VALUE rb_cPrismEmbDocComment;
VALUE rb_cPrismMagicComment;
VALUE rb_cPrismParseError;
VALUE rb_cPrismParseWarning;
VALUE rb_cPrismResult;
VALUE rb_cPrismParseResult;
VALUE rb_cPrismLexResult;
VALUE rb_cPrismParseLexResult;
VALUE rb_cPrismStringQuery;
VALUE rb_cPrismScope;
VALUE rb_cPrismCurrentVersionError;

VALUE rb_cPrismDebugEncoding;

ID rb_id_option_attach_comments;
ID rb_id_option_command_line;
ID rb_id_option_encoding;
ID rb_id_option_filepath;
ID rb_id_option_freeze;
ID rb_id_option_frozen_string_literal;
ID rb_id_option_line;
ID rb_id_option_main_script;
ID rb_id_option_partial_script;
ID rb_id_option_raise_error;
ID rb_id_option_scopes;
ID rb_id_option_version;

ID rb_id_source_for;

ID rb_id_forwarding_positionals;
ID rb_id_forwarding_keywords;
ID rb_id_forwarding_block;
ID rb_id_forwarding_all;

ID rb_id_raise_error_plain;
ID rb_id_raise_error_style;
ID rb_id_raise_error_color;

/******************************************************************************/
/* Result struct for working with functions that may need to raise errors.    */
/******************************************************************************/

typedef struct {
    enum {
        RESULT_OK,
        RESULT_ERR
    } type;
    VALUE value;
} result_t;

static result_t
result_ok(VALUE value) {
    return (result_t) { .type = RESULT_OK, .value = value };
}

static result_t
result_err(VALUE value) {
    return (result_t) { .type = RESULT_ERR, .value = value };
}

static VALUE
result_get(result_t result) {
    if (result.type == RESULT_OK) {
        return result.value;
    } else {
        rb_exc_raise(result.value);
    }
}

/******************************************************************************/
/* IO of Ruby code                                                            */
/******************************************************************************/

/**
 * Check if the given VALUE is a string. If it's not a string, then raise a
 * TypeError. Otherwise return the VALUE as a C string.
 */
static const char *
check_string(VALUE value) {
    // Check if the value is a string. If it's not, then raise a type error.
    if (!RB_TYPE_P(value, T_STRING)) {
        rb_raise(rb_eTypeError, "wrong argument type %" PRIsVALUE " (expected String)", rb_obj_class(value));
    }

    // Otherwise, return the value as a C string.
    return RSTRING_PTR(value);
}

/******************************************************************************/
/* Building C options from Ruby options                                       */
/******************************************************************************/

/**
 * Build the scopes associated with the provided Ruby keyword value.
 */
static void
build_options_scopes(pm_options_t *options, VALUE scopes) {
    // Check if the value is an array. If it's not, then raise a type error.
    if (!RB_TYPE_P(scopes, T_ARRAY)) {
        rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Array)", rb_obj_class(scopes));
    }

    // Initialize the scopes array.
    size_t scopes_count = RARRAY_LEN(scopes);
    if (!pm_options_scopes_init(options, scopes_count)) {
        rb_raise(rb_eNoMemError, "failed to allocate memory");
    }

    // Iterate over the scopes and add them to the options.
    for (size_t scope_index = 0; scope_index < scopes_count; scope_index++) {
        VALUE scope = rb_ary_entry(scopes, scope_index);

        // The scope can be either an array or it can be a Prism::Scope object.
        // Parse out the correct values here from either.
        VALUE locals;
        uint8_t forwarding = PM_OPTIONS_SCOPE_FORWARDING_NONE;

        if (RB_TYPE_P(scope, T_ARRAY)) {
            locals = scope;
        } else if (rb_obj_is_kind_of(scope, rb_cPrismScope)) {
            locals = rb_ivar_get(scope, rb_intern("@locals"));
            if (!RB_TYPE_P(locals, T_ARRAY)) {
                rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Array)", rb_obj_class(locals));
            }

            VALUE names = rb_ivar_get(scope, rb_intern("@forwarding"));
            if (!RB_TYPE_P(names, T_ARRAY)) {
                rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Array)", rb_obj_class(names));
            }

            size_t names_count = RARRAY_LEN(names);
            for (size_t name_index = 0; name_index < names_count; name_index++) {
                VALUE name = rb_ary_entry(names, name_index);

                // Check that the name is a symbol. If it's not, then raise
                // a type error.
                if (!RB_TYPE_P(name, T_SYMBOL)) {
                    rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Symbol)", rb_obj_class(name));
                }

                ID id = SYM2ID(name);
                if (id == rb_id_forwarding_positionals) {
                    forwarding |= PM_OPTIONS_SCOPE_FORWARDING_POSITIONALS;
                } else if (id == rb_id_forwarding_keywords) {
                    forwarding |= PM_OPTIONS_SCOPE_FORWARDING_KEYWORDS;
                } else if (id == rb_id_forwarding_block) {
                    forwarding |= PM_OPTIONS_SCOPE_FORWARDING_BLOCK;
                } else if (id == rb_id_forwarding_all) {
                    forwarding |= PM_OPTIONS_SCOPE_FORWARDING_ALL;
                } else {
                    rb_raise(rb_eArgError, "invalid forwarding value: %" PRIsVALUE, name);
                }
            }
        } else {
            rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Array or Prism::Scope)", rb_obj_class(scope));
        }

        // Initialize the scope array.
        size_t locals_count = RARRAY_LEN(locals);
        pm_options_scope_t *options_scope = pm_options_scope_mut(options, scope_index);
        pm_options_scope_init(options_scope, locals_count);

        // Iterate over the locals and add them to the scope.
        for (size_t local_index = 0; local_index < locals_count; local_index++) {
            VALUE local = rb_ary_entry(locals, local_index);

            // Check that the local is a symbol. If it's not, then raise a
            // type error.
            if (!RB_TYPE_P(local, T_SYMBOL)) {
                rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Symbol)", rb_obj_class(local));
            }

            // Add the local to the scope.
            pm_string_t *scope_local = pm_options_scope_local_mut(options_scope, local_index);
            VALUE name = rb_id2str(SYM2ID(local));
            pm_string_init(scope_local, (const uint8_t *) RSTRING_PTR(name), RSTRING_LEN(name));
        }

        // Now set the forwarding options.
        pm_options_scope_forwarding_set(options_scope, forwarding);
    }
}

/**
 * Return true if the running Ruby is older than 3.3, the lowest version of Ruby
 * that prism supports.
 */
static bool
ruby_version_before_lowest_p(void) {
    return ruby_version[0] < '3' || (ruby_version[0] == '3' && ruby_version[2] < '3');
}

/**
 * Set the version option to the syntax version of the currently running Ruby,
 * or to the closest version prism supports if it does not know that one.
 */
static void
options_version_set_nearest(pm_options_t *options) {
    if (!pm_options_version_set(options, ruby_version, 3)) {
        // Prism doesn't know this specific version. Is it lower?
        if (ruby_version_before_lowest_p()) {
            pm_options_version_set_lowest(options);
        } else {
            // Must be higher.
            pm_options_version_set_highest(options);
        }
    }
}

struct build_options_data {
    pm_options_t *options;
    VALUE keywords;
    VALUE filepath;
};

/* Ruby exposes canonical encoding names as C strings. */
static pm_string_t
encoding_name(rb_encoding *encoding) {
    const char *name = rb_enc_name(encoding);
    return (pm_string_t) { (const uint8_t *) name, strlen(name) };
}

/**
 * An iterator function that is called for each key-value in the keywords hash.
 */
static int
build_options_i(VALUE key, VALUE value, VALUE argument) {
    struct build_options_data *data = (struct build_options_data *) argument;
    pm_options_t *options = data->options;
    ID key_id = SYM2ID(key);

    if (key_id == rb_id_option_filepath) {
        if (!NIL_P(value)) {
            check_string(value);
            /* A positional filepath takes precedence over the keyword. */
            if (NIL_P(data->filepath)) data->filepath = value;
        }
    } else if (key_id == rb_id_option_encoding) {
        if (!NIL_P(value)) {
            if (value == Qfalse) {
                pm_options_encoding_locked_set(options, true);
            } else {
                rb_encoding *encoding = rb_to_encoding(value);
                if (encoding == NULL) rb_raise(rb_eArgError, "unknown encoding name - %" PRIsVALUE, value);
                if (!rb_enc_asciicompat(encoding)) rb_raise(rb_eArgError, "invalid source encoding");

                pm_string_t name = encoding_name(encoding);
                pm_options_encoding_set(options, (const char *) name.source, name.length);
            }
        }
    } else if (key_id == rb_id_option_line) {
        if (!NIL_P(value)) pm_options_line_set(options, NUM2INT(value));
    } else if (key_id == rb_id_option_frozen_string_literal) {
        if (!NIL_P(value)) pm_options_frozen_string_literal_set(options, RTEST(value));
    } else if (key_id == rb_id_option_version) {
        if (!NIL_P(value)) {
            const char *version = check_string(value);

            if (RSTRING_LEN(value) == 7 && strncmp(version, "current", 7) == 0) {
                if (!pm_options_version_set(options, ruby_version, 3)) {
                    rb_exc_raise(rb_exc_new_cstr(rb_cPrismCurrentVersionError, ruby_version));
                }
            } else if (RSTRING_LEN(value) == 7 && strncmp(version, "nearest", 7) == 0) {
                options_version_set_nearest(options);
            } else if (!pm_options_version_set(options, version, RSTRING_LEN(value))) {
                rb_raise(rb_eArgError, "invalid version: %" PRIsVALUE, value);
            }
        }
    } else if (key_id == rb_id_option_scopes) {
        if (!NIL_P(value)) build_options_scopes(options, value);
    } else if (key_id == rb_id_option_command_line) {
        if (!NIL_P(value)) {
            const char *flags = check_string(value);
            long length = RSTRING_LEN(value);
            uint8_t command_line = 0;

            for (long index = 0; index < length; index++) {
                switch (flags[index]) {
                    case 'a': command_line |= PM_OPTIONS_COMMAND_LINE_A; break;
                    case 'e': command_line |= PM_OPTIONS_COMMAND_LINE_E; break;
                    case 'l': command_line |= PM_OPTIONS_COMMAND_LINE_L; break;
                    case 'n': command_line |= PM_OPTIONS_COMMAND_LINE_N; break;
                    case 'p': command_line |= PM_OPTIONS_COMMAND_LINE_P; break;
                    case 'x': command_line |= PM_OPTIONS_COMMAND_LINE_X; break;
                    default: rb_raise(rb_eArgError, "invalid command line flag: '%c'", flags[index]); break;
                }
            }

            pm_options_command_line_set(options, command_line);
        }
    } else if (key_id == rb_id_option_main_script) {
        if (!NIL_P(value)) pm_options_main_script_set(options, RTEST(value));
    } else if (key_id == rb_id_option_partial_script) {
        if (!NIL_P(value)) pm_options_partial_script_set(options, RTEST(value));
    } else if (key_id == rb_id_option_freeze) {
        if (!NIL_P(value)) pm_options_freeze_set(options, RTEST(value));
    } else if (key_id == rb_id_option_attach_comments) {
        if (!NIL_P(value)) pm_options_attach_comments_set(options, RTEST(value));
    } else if (key_id == rb_id_option_raise_error) {
        if (!NIL_P(value)) {
            if (value == Qtrue) {
                /* When given true, color when $stderr is a terminal (unless
                 * NO_COLOR is set), bold styling when NO_COLOR is set, plain
                 * otherwise.
                 *
                 * rb_stderr_tty_p is not available to extensions, so instead
                 * we call the tty? method on $stderr, guarding against it
                 * having been replaced by an object that does not respond to
                 * tty?. */
                if (rb_respond_to(rb_stderr, rb_intern_const("tty?")) && RTEST(rb_funcall(rb_stderr, rb_intern_const("tty?"), 0))) {
                    const char *no_color = getenv("NO_COLOR");
                    if (no_color == NULL || no_color[0] == '\0') {
                        pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_COLOR);
                    } else {
                        pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_STYLE);
                    }
                } else {
                    pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_PLAIN);
                }
            } else {
                if (!SYMBOL_P(value)) {
                    rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected Symbol)", rb_obj_class(value));
                }

                ID value_id = SYM2ID(value);
                if (value_id == rb_id_raise_error_plain) {
                    pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_PLAIN);
                } else if (value_id == rb_id_raise_error_style) {
                    pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_STYLE);
                } else if (value_id == rb_id_raise_error_color) {
                    pm_options_raise_error_set(options, (uint8_t) PM_ERRORS_FORMAT_COLOR);
                } else {
                    rb_raise(rb_eArgError, "invalid raise_error value: %" PRIsVALUE, value);
                }
            }
        }
    } else {
        rb_raise(rb_eArgError, "unknown keyword: %" PRIsVALUE, key);
    }

    return ST_CONTINUE;
}

/**
 * Build the options and return the Ruby string that owns the filepath bytes.
 */
static VALUE
build_options(VALUE argument) {
    struct build_options_data *data = (struct build_options_data *) argument;
    if (!NIL_P(data->keywords)) rb_hash_foreach(data->keywords, build_options_i, argument);
    if (NIL_P(data->filepath)) return Qnil;

    /*
     * Option conversions can change the string. Take its bytes once they have
     * finished, and keep them stable across any callbacks during parsing.
     */
    VALUE filepath = rb_str_new_frozen(data->filepath);
    pm_options_filepath_set(data->options, RSTRING_PTR(filepath), RSTRING_LEN(filepath));

    rb_encoding *encoding = rb_enc_get(filepath);
    pm_string_t name = encoding_name(encoding);
    pm_options_filepath_encoding_set(data->options, (const char *) name.source, name.length, rb_enc_asciicompat(encoding));

    return filepath;
}

/**
 * Extract the options from the given keyword arguments.
 */
static VALUE
extract_options(pm_options_t *options, VALUE filepath, VALUE keywords) {
    pm_options_line_set(options, 1); /* default */
    options_version_set_nearest(options); /* default */

    if (NIL_P(keywords) && NIL_P(filepath)) return Qnil;

    struct build_options_data data = { .options = options, .keywords = keywords, .filepath = filepath };
    int state = 0;

    VALUE snapshot = rb_protect(build_options, (VALUE) &data, &state);
    if (state != 0) {
        pm_options_free(options);
        rb_jump_tag(state);
    }

    return snapshot;
}

/**
 * Read options for methods that look like (source, **options).
 */
static VALUE
string_options(int argc, VALUE *argv, pm_options_t *options, VALUE *filepath) {
    VALUE string;
    VALUE keywords;
    rb_scan_args(argc, argv, "1:", &string, &keywords);

    if (!RB_TYPE_P(string, T_STRING)) {
        pm_options_free(options);
        rb_raise(rb_eTypeError, "wrong argument type %"PRIsVALUE" (expected String)", rb_obj_class(string));
    }

    *filepath = extract_options(options, Qnil, keywords);
    return string;
}

/**
 * Read options for methods that look like (filepath, **options).
 */
static pm_source_t *
file_options(int argc, VALUE *argv, pm_options_t *options, VALUE *parser_filepath) {
    VALUE filepath;
    VALUE keywords;
    rb_scan_args(argc, argv, "1:", &filepath, &keywords);

    int state = 0;
    filepath = rb_protect(rb_get_path, filepath, &state);
    if (state != 0) {
        pm_options_free(options);
        rb_jump_tag(state);
    }

    VALUE ospath = rb_protect(rb_str_encode_ospath, filepath, &state);
    if (state != 0) {
        pm_options_free(options);
        rb_jump_tag(state);
    }

    *parser_filepath = extract_options(options, filepath, keywords);

    const char *source = RSTRING_PTR(ospath);
    pm_source_init_result_t result;
    pm_source_t *pm_src = pm_source_file_new(source, &result);

    switch (result) {
        case PM_SOURCE_INIT_SUCCESS:
            break;
        case PM_SOURCE_INIT_ERROR_GENERIC: {
            pm_options_free(options);

#ifdef _WIN32
            int e = rb_w32_map_errno(GetLastError());
#else
            int e = errno;
#endif

            rb_syserr_fail(e, source);
            break;
        }
        case PM_SOURCE_INIT_ERROR_DIRECTORY:
            pm_options_free(options);
            rb_syserr_fail(EISDIR, source);
            break;
        default:
            pm_options_free(options);
            rb_raise(rb_eRuntimeError, "Unknown error (%d) initializing file: %s", result, source);
            break;
    }

    RB_GC_GUARD(ospath);
    return pm_src;
}

/**
 * Check if the given parser has any errors and the raise option was set. If
 * both are true, format them and return the formatted error wrapped in a
 * result.
 */
static result_t
check_raise_error_option(pm_parser_t *parser, const pm_options_t *options, rb_encoding *path_encoding) {
    if (pm_parser_errors_size(parser) == 0) return result_ok(Qnil);

    uint8_t raise_error = pm_options_raise_error(options);
    if (raise_error == 0) return result_ok(Qnil);

    pm_buffer_t *buffer = pm_buffer_new();
    if (buffer == NULL) {
        return result_err(rb_exc_new_cstr(rb_eNoMemError, "failed to allocate memory"));
    }

    pm_error_level_t error_level = pm_errors_format(parser, buffer, (pm_errors_format_type_t) raise_error);

    /* Copy the message out of the buffer and free it before building any
     * other Ruby objects so that the buffer cannot be leaked if building the
     * objects raises. */
    rb_encoding *message_encoding = (error_level == PM_ERROR_LEVEL_LOAD) ? rb_locale_encoding() : rb_enc_find(pm_parser_encoding_name(parser));
    VALUE message = rb_enc_str_new(pm_buffer_value(buffer), (long) pm_buffer_length(buffer), message_encoding);
    pm_buffer_free(buffer);

    VALUE error = Qnil;
    switch (error_level) {
        case PM_ERROR_LEVEL_SYNTAX: {
            error = rb_exc_new_str(rb_eSyntaxError, message);

            rb_encoding *path_encoding_normal = path_encoding == NULL ? rb_utf8_encoding() : path_encoding;
            VALUE path = rb_enc_str_new((const char *) pm_string_source(pm_options_filepath(options)), pm_string_length(pm_options_filepath(options)), path_encoding_normal);
            rb_ivar_set(error, rb_intern_const("@path"), path);
            break;
        }
        case PM_ERROR_LEVEL_ARGUMENT: {
            error = rb_exc_new_str(rb_eArgError, message);
            break;
        }
        case PM_ERROR_LEVEL_LOAD: {
            error = rb_exc_new_str(rb_eLoadError, message);
            rb_ivar_set(error, rb_intern_const("@path"), Qnil);
            break;
        }
        case PM_ERROR_LEVEL_STACK: {
            error = rb_exc_new_str(rb_eSysStackError, message);
            break;
        }
        case PM_ERROR_LEVEL_ENCODING_COMPATIBILITY:
            error = rb_exc_new_str(rb_eEncCompatError, message);
            break;
    }

    return result_err(error);
}

#ifndef PRISM_EXCLUDE_SERIALIZATION

/******************************************************************************/
/* Serializing the AST                                                        */
/******************************************************************************/

/**
 * Dump the AST corresponding to the given input to a string.
 */
static result_t
dump_input(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);
    pm_node_t *node = pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        pm_buffer_t *buffer = pm_buffer_new();
        if (buffer) {
            pm_serialize(parser, node, buffer);
            result = result_ok(rb_str_new(pm_buffer_value(buffer), pm_buffer_length(buffer)));
            pm_buffer_free(buffer);

            if (pm_options_freeze(options)) rb_obj_freeze(result.value);
        } else {
            result = result_err(rb_exc_new_cstr(rb_eNoMemError, "failed to allocate memory"));
        }
    }

    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   dump(source, **options) -> String
 *
 * Dump the AST corresponding to the given string to a string. For supported
 * options, see Prism.parse.
 */
static VALUE
dump(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    const uint8_t *source = (const uint8_t *) RSTRING_PTR(string);
    size_t length = RSTRING_LEN(string);

#ifdef PRISM_BUILD_DEBUG
    char* dup = xmalloc(length);
    memcpy(dup, source, length);
    source = (const uint8_t *) dup;
#endif

    result_t result = dump_input(source, length, options, rb_enc_get(filepath));

#ifdef PRISM_BUILD_DEBUG
#ifdef xfree_sized
    xfree_sized(dup, length);
#else
    xfree(dup);
#endif
#endif

    pm_options_free(options);
    RB_GC_GUARD(filepath);
    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   dump_file(filepath, **options) -> String
 *
 * Dump the AST corresponding to the given file to a string. For supported
 * options, see Prism.parse.
 */
static VALUE
dump_file(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = dump_input(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath));
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

#endif

/******************************************************************************/
/* Extracting values for the parse result                                     */
/******************************************************************************/

/**
 * The same as rb_class_new_instance, but accepts an additional boolean to
 * indicate whether or not the resulting class instance should be frozen.
 */
static inline VALUE
rb_class_new_instance_freeze(int argc, const VALUE *argv, VALUE klass, bool freeze) {
    VALUE value = rb_class_new_instance(argc, argv, klass);
    if (freeze) rb_obj_freeze(value);
    return value;
}

/**
 * Create a new Location instance from the given parser and bounds.
 */
static inline VALUE
parser_location(VALUE source, bool freeze, uint32_t start, uint32_t length) {
    VALUE argv[] = { source, LONG2FIX(start), LONG2FIX(length) };
    return rb_class_new_instance_freeze(3, argv, rb_cPrismLocation, freeze);
}

/**
 * Create a new Location instance from the given parser and location.
 */
#define PARSER_LOCATION(source, freeze, location) \
    parser_location(source, freeze, location.start, location.length)

/**
 * Build a new Comment instance from the given parser and comment.
 */
static inline VALUE
parser_comment(VALUE source, bool freeze, const pm_comment_t *comment) {
    VALUE argv[] = { PARSER_LOCATION(source, freeze, pm_comment_location(comment)) };
    VALUE type = (pm_comment_type(comment) == PM_COMMENT_EMBDOC) ? rb_cPrismEmbDocComment : rb_cPrismInlineComment;
    return rb_class_new_instance_freeze(1, argv, type, freeze);
}

/**
 * Extract the comments out of the parser into the given array, which was
 * created before the source so that the source could hold it. The caller may
 * have already resized it to the number of comments, so each comment is stored
 * at its index rather than pushed.
 */
static void
parser_comments(const pm_parser_t *parser, VALUE comments, VALUE source, bool freeze) {
    long index = 0;
    for (const pm_comment_t *comment = pm_parser_comments_first(parser); comment != NULL; comment = pm_comment_next(comment)) {
        rb_ary_store(comments, index++, parser_comment(source, freeze, comment));
    }

    if (freeze) rb_obj_freeze(comments);
}

/**
 * Build a new MagicComment instance from the given parser and magic comment.
 */
static inline VALUE
parser_magic_comment(VALUE source, bool freeze, const pm_magic_comment_t *magic_comment) {
    pm_location_t key = pm_magic_comment_key(magic_comment);
    pm_location_t value = pm_magic_comment_value(magic_comment);

    VALUE key_loc = parser_location(source, freeze, key.start, key.length);
    VALUE value_loc = parser_location(source, freeze, value.start, value.length);

    VALUE argv[] = { key_loc, value_loc };
    return rb_class_new_instance_freeze(2, argv, rb_cPrismMagicComment, freeze);
}

/**
 * Extract the magic comments out of the parser into an array.
 */
static VALUE
parser_magic_comments(const pm_parser_t *parser, VALUE source, bool freeze) {
    VALUE magic_comments = rb_ary_new_capa(pm_parser_magic_comments_size(parser));

    for (const pm_magic_comment_t *magic_comment = pm_parser_magic_comments_first(parser); magic_comment != NULL; magic_comment = pm_magic_comment_next(magic_comment)) {
        rb_ary_push(magic_comments, parser_magic_comment(source, freeze, magic_comment));
    }

    if (freeze) rb_obj_freeze(magic_comments);
    return magic_comments;
}

/**
 * Extract out the data location from the parser into a Location instance if one
 * exists.
 */
static VALUE
parser_data_loc(const pm_parser_t *parser, VALUE source, bool freeze) {
    const pm_location_t *data_loc = pm_parser_data_loc(parser);

    if (data_loc->length == 0) {
        return Qnil;
    } else {
        return parser_location(source, freeze, data_loc->start, data_loc->length);
    }
}

/**
 * Build a new ParseError instance from the given error.
 */
static VALUE
parser_error(const pm_diagnostic_t *diagnostic, rb_encoding *encoding, VALUE source, bool freeze) {
    VALUE type = ID2SYM(rb_intern(pm_diagnostic_type(diagnostic)));
    VALUE message = rb_obj_freeze(rb_enc_str_new_cstr(pm_diagnostic_message(diagnostic), encoding));
    VALUE location = PARSER_LOCATION(source, freeze, pm_diagnostic_location(diagnostic));

    pm_error_level_t error_level = pm_diagnostic_error_level(diagnostic);
    VALUE level = Qnil;

    switch (error_level) {
        case PM_ERROR_LEVEL_SYNTAX:
            level = ID2SYM(rb_intern("syntax"));
            break;
        case PM_ERROR_LEVEL_ARGUMENT:
            level = ID2SYM(rb_intern("argument"));
            break;
        case PM_ERROR_LEVEL_LOAD:
            level = ID2SYM(rb_intern("load"));
            break;
        case PM_ERROR_LEVEL_STACK:
            level = ID2SYM(rb_intern("stack"));
            break;
        case PM_ERROR_LEVEL_ENCODING_COMPATIBILITY:
            level = ID2SYM(rb_intern("encoding_compatibility"));
            break;
        default:
            rb_raise(rb_eRuntimeError, "Unknown level: %" PRIu8, error_level);
    }

    VALUE argv[] = { type, message, location, level };
    return rb_class_new_instance_freeze(4, argv, rb_cPrismParseError, freeze);
}

/**
 * Extract the errors out of the parser into an array.
 */
static VALUE
parser_errors(const pm_parser_t *parser, rb_encoding *encoding, VALUE source, bool freeze) {
    VALUE errors = rb_ary_new_capa(pm_parser_errors_size(parser));

    for (const pm_diagnostic_t *error = pm_parser_errors_first(parser); error != NULL; error = pm_diagnostic_next(error)) {
        rb_ary_push(errors, parser_error(error, encoding, source, freeze));
    }

    if (freeze) rb_obj_freeze(errors);
    return errors;
}

/**
 * Build a new ParseWarning instance from the given warning.
 */
static VALUE
parser_warning(const pm_diagnostic_t *diagnostic, rb_encoding *encoding, VALUE source, bool freeze) {
    VALUE type = ID2SYM(rb_intern(pm_diagnostic_type(diagnostic)));
    VALUE message = rb_obj_freeze(rb_enc_str_new_cstr(pm_diagnostic_message(diagnostic), encoding));
    VALUE location = PARSER_LOCATION(source, freeze, pm_diagnostic_location(diagnostic));

    pm_warning_level_t warning_level = pm_diagnostic_warning_level(diagnostic);
    VALUE level = Qnil;

    switch (warning_level) {
        case PM_WARNING_LEVEL_DEFAULT:
            level = ID2SYM(rb_intern("default"));
            break;
        case PM_WARNING_LEVEL_VERBOSE:
            level = ID2SYM(rb_intern("verbose"));
            break;
        default:
            rb_raise(rb_eRuntimeError, "Unknown level: %" PRIu8, warning_level);
    }

    VALUE argv[] = { type, message, location, level };
    return rb_class_new_instance_freeze(4, argv, rb_cPrismParseWarning, freeze);
}

/**
 * Extract the warnings out of the parser into an array.
 */
static VALUE
parser_warnings(const pm_parser_t *parser, rb_encoding *encoding, VALUE source, bool freeze) {
    VALUE warnings = rb_ary_new_capa(pm_parser_warnings_size(parser));

    for (const pm_diagnostic_t *warning = pm_parser_warnings_first(parser); warning != NULL; warning = pm_diagnostic_next(warning)) {
        rb_ary_push(warnings, parser_warning(warning, encoding, source, freeze));
    }

    if (freeze) rb_obj_freeze(warnings);
    return warnings;
}

/**
 * Create the arrays that hold the comments attached to each node, sized for the
 * parser's comment attachments. They stay empty unless the attach_comments
 * option was set.
 */
static void
parser_attachments_new(const pm_parser_t *parser, VALUE *attachments, VALUE *ranges) {
    uint32_t ranges_size = pm_parser_comment_ranges_size(parser);
    *attachments = rb_ary_new_capa(ranges_size == 0 ? 0 : (long) pm_parser_comments_size(parser));
    *ranges = rb_ary_new_capa(ranges_size == 0 ? 0 : (long) ranges_size + 1);
}

/**
 * Fill in the comments attached to each node. The attachments are the Comment
 * objects in the order of the parser's comment attachments, which groups them
 * by node in order of node id. The ranges are indexed by node id: for each node
 * that owns comments, the index at which its comments begin is stored at its
 * node id and the index at which they end is stored at the following node id.
 */
static void
parser_attachments(const pm_parser_t *parser, VALUE comments, VALUE attachments, VALUE ranges, bool freeze) {
    uint32_t ranges_size = pm_parser_comment_ranges_size(parser);

    if (ranges_size > 0) {
        long size = RARRAY_LEN(comments);

        for (long index = 0; index < size; index++) {
            rb_ary_store(attachments, index, RARRAY_AREF(comments, pm_parser_comment_attachment(parser, (uint32_t) index)));
        }

        for (uint32_t node_id = 0; node_id < ranges_size; node_id++) {
            pm_comment_range_t range = pm_parser_comment_range(parser, node_id);

            if (range.length > 0) {
                rb_ary_store(ranges, (long) node_id, LONG2FIX(range.index));
                rb_ary_store(ranges, (long) node_id + 1, LONG2FIX(range.index + range.length));
            }
        }
    }

    if (freeze) {
        rb_obj_freeze(attachments);
        rb_obj_freeze(ranges);
    }
}

/**
 * Create a new parse result from the given parser, value, encoding, and source.
 */
static VALUE
parse_result_create(VALUE class, const pm_parser_t *parser, VALUE value, rb_encoding *encoding, VALUE source, bool freeze) {
    VALUE result_argv[] = {
        value,
        parser_magic_comments(parser, source, freeze),
        parser_data_loc(parser, source, freeze),
        parser_errors(parser, encoding, source, freeze),
        parser_warnings(parser, encoding, source, freeze),
        pm_parser_continuable(parser) ? Qtrue : Qfalse,
        source
    };

    return rb_class_new_instance_freeze(7, result_argv, class, freeze);
}

/******************************************************************************/
/* Lexing Ruby code                                                           */
/******************************************************************************/

/**
 * This struct gets stored in the parser and passed in to the lex callback any
 * time a new token is found. We use it to store the necessary information to
 * initialize a Token instance.
 */
typedef struct {
    VALUE source;
    VALUE tokens;
    rb_encoding *encoding;
    bool freeze;
} parse_lex_data_t;

/**
 * This is passed as a callback to the parser. It gets called every time a new
 * token is found. Once found, we initialize a new instance of Token and push it
 * onto the tokens array.
 */
static void
parse_lex_token(pm_parser_t *parser, pm_token_t *token, void *data) {
    parse_lex_data_t *parse_lex_data = (parse_lex_data_t *) data;

    VALUE value = pm_token_new(parser, token, parse_lex_data->encoding, parse_lex_data->source, parse_lex_data->freeze);
    rb_ary_push(parse_lex_data->tokens, value);
}

/**
 * This is called whenever the encoding changes based on the magic comment at
 * the top of the file. We use it to update the encoding that we are using to
 * create tokens.
 */
static void
parse_lex_encoding_changed_callback(pm_parser_t *parser) {
    parse_lex_data_t *parse_lex_data = (parse_lex_data_t *) pm_parser_lex_callback_data(parser);
    parse_lex_data->encoding = rb_enc_find(pm_parser_encoding_name(parser));

    // Since the encoding changed, we need to go back and change the encoding of
    // the tokens that were already lexed. This is only going to end up being
    // one or two tokens, since the encoding can only change at the top of the
    // file.
    VALUE tokens = parse_lex_data->tokens;
    VALUE next_tokens = rb_ary_new();

    for (long index = 0; index < RARRAY_LEN(tokens); index++) {
        VALUE token = rb_ary_entry(tokens, index);
        VALUE value = rb_ivar_get(token, rb_intern("@value"));
        VALUE next_value = rb_str_dup(value);

        rb_enc_associate(next_value, parse_lex_data->encoding);
        if (parse_lex_data->freeze) rb_obj_freeze(next_value);

        VALUE next_token_argv[] = {
            parse_lex_data->source,
            rb_ivar_get(token, rb_intern("@type")),
            next_value,
            rb_ivar_get(token, rb_intern("@location")),
            rb_ivar_get(token, rb_intern("@state")),
        };

        VALUE next_token = rb_class_new_instance(5, next_token_argv, rb_cPrismToken);

        if (parse_lex_data->freeze) {
            rb_obj_freeze(next_token);
        }

        rb_ary_push(next_tokens, next_token);
    }

    rb_ary_replace(parse_lex_data->tokens, next_tokens);
}

/**
 * Parse the given input and return a ParseResult containing just the tokens or
 * the nodes and tokens.
 */
static result_t
parse_lex_input(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding, bool return_nodes) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);
    pm_parser_encoding_changed_callback_set(parser, parse_lex_encoding_changed_callback);

    VALUE source_string = rb_str_new((const char *) input, input_length);
    VALUE offsets = rb_ary_new_capa(pm_parser_line_offsets(parser)->size);
    VALUE comments = rb_ary_new();
    VALUE attachments = rb_ary_new();
    VALUE ranges = rb_ary_new();
    VALUE source = rb_funcall(rb_cPrismSource, rb_id_source_for, 6, source_string, LONG2NUM(pm_parser_start_line(parser)), offsets, comments, attachments, ranges);

    parse_lex_data_t parse_lex_data = {
        .source = source,
        .tokens = rb_ary_new(),
        .encoding = rb_enc_find(pm_parser_encoding_name(parser)),
        .freeze = pm_options_freeze(options),
    };

    parse_lex_data_t *data = &parse_lex_data;
    pm_parser_lex_callback_set(parser, parse_lex_token, data);

    pm_node_t *node = pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        /* Update the Source object with the correct encoding, line offsets,
         * and source hash, which are only available after pm_parse()
         * completes. */
        rb_encoding *encoding = rb_enc_find(pm_parser_encoding_name(parser));
        rb_enc_associate(source_string, encoding);
        rb_funcall(source, rb_intern("replace_encoding"), 1, rb_enc_from_encoding(encoding));

        const pm_line_offset_list_t *line_offsets = pm_parser_line_offsets(parser);
        for (size_t index = 0; index < line_offsets->size; index++) {
            rb_ary_store(offsets, (long) index, ULONG2NUM(line_offsets->offsets[index]));
        }

        rb_funcall(source, rb_intern("replace_checksum"), 1, ULL2NUM(pm_parser_checksum(parser)));

        if (pm_options_freeze(options)) {
            rb_obj_freeze(source_string);
            rb_obj_freeze(offsets);
            rb_obj_freeze(source);
            rb_obj_freeze(parse_lex_data.tokens);
        }

        /* The comment lists were created along with the source before parsing,
         * so they are grown to their final sizes now that those are known. */
        uint32_t ranges_size = pm_parser_comment_ranges_size(parser);
        rb_ary_resize(comments, (long) pm_parser_comments_size(parser));

        if (ranges_size > 0) {
            rb_ary_resize(attachments, (long) pm_parser_comments_size(parser));
            rb_ary_resize(ranges, (long) ranges_size + 1);
        }

        parser_comments(parser, comments, source, pm_options_freeze(options));
        parser_attachments(parser, comments, attachments, ranges, pm_options_freeze(options));

        if (return_nodes) {
            VALUE value = rb_ary_new_capa(2);
            rb_ary_push(value, pm_ast_new(parser, node, parse_lex_data.encoding, path_encoding, source, pm_options_freeze(options)));
            rb_ary_push(value, parse_lex_data.tokens);
            if (pm_options_freeze(options)) rb_obj_freeze(value);
            result = result_ok(parse_result_create(rb_cPrismParseLexResult, parser, value, parse_lex_data.encoding, source, pm_options_freeze(options)));
        } else {
            result = result_ok(parse_result_create(rb_cPrismLexResult, parser, parse_lex_data.tokens, parse_lex_data.encoding, source, pm_options_freeze(options)));
        }
    }

    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   lex(source, **options) -> LexResult
 *
 * Return a LexResult instance that contains an array of Token instances
 * corresponding to the given string. For supported options, see Prism.parse.
 */
static VALUE
lex(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    result_t result = parse_lex_input((const uint8_t *) RSTRING_PTR(string), RSTRING_LEN(string), options, rb_enc_get(filepath), false);
    pm_options_free(options);
    RB_GC_GUARD(filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   lex_file(filepath, **options) -> LexResult
 *
 * Return a LexResult instance that contains an array of Token instances
 * corresponding to the given file. For supported options, see Prism.parse.
 */
static VALUE
lex_file(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = parse_lex_input(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath), false);
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

/******************************************************************************/
/* Parsing Ruby code                                                          */
/******************************************************************************/

/**
 * Parse the given input and return a ParseResult instance.
 */
static result_t
parse_input(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);

    pm_node_t *node = pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        rb_encoding *encoding = rb_enc_find(pm_parser_encoding_name(parser));

        bool freeze = pm_options_freeze(options);
        VALUE comments = rb_ary_new_capa(pm_parser_comments_size(parser));
        VALUE attachments, ranges;
        parser_attachments_new(parser, &attachments, &ranges);

        VALUE source = pm_source_new(parser, encoding, comments, attachments, ranges, freeze);
        parser_comments(parser, comments, source, freeze);
        parser_attachments(parser, comments, attachments, ranges, freeze);

        VALUE value = pm_ast_new(parser, node, encoding, path_encoding, source, freeze);
        result = result_ok(parse_result_create(rb_cPrismParseResult, parser, value, encoding, source, freeze));
    }

    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   parse(source, **options) -> ParseResult
 *
 * Parse the given string and return a ParseResult instance. The options that
 * are supported are:
 *
 * * `attach_comments` - whether or not to attach each comment to the node that
 *       owns it. When set, the comments on the result are sorted by start
 *       offset. This should be a boolean or nil.
 * * `command_line` - either nil or a string of the various options that were
 *       set on the command line. Valid values are combinations of "a", "l",
 *       "n", "p", and "x".
 * * `encoding` - the encoding of the source being parsed. This should be an
 *       encoding or nil.
 * * `filepath` - the filepath of the source being parsed. This should be a
 *       string or nil.
 * * `freeze` - whether or not to deeply freeze the AST. This should be a
 *       boolean or nil.
 * * `frozen_string_literal` - whether or not the frozen string literal pragma
 *       has been set. This should be a boolean or nil.
 * * `line` - the line number that the parse starts on. This should be an
 *       integer or nil. Note that this is 1-indexed.
 * * `main_script` - a boolean indicating whether or not the source being parsed
 *       is the main script being run by the interpreter. This controls whether
 *       or not shebangs are parsed for additional flags and whether or not the
 *       parser will attempt to find a matching shebang if the first one does
 *       not contain the word "ruby".
 * * `partial_script` - when the file being parsed is considered a "partial"
 *       script, jumps will not be marked as errors if they are not contained
 *       within loops/blocks. This is used in the case that you're parsing a
 *       script that you know will be embedded inside another script later, but
 *       you do not have that context yet. For example, when parsing an ERB
 *       template that will be evaluated inside another script.
 * * `raise_error` - either nil, true, or a symbol indicating that an error
 *       should be raised if the source contains any errors. The message of
 *       the error will include the source of the lines that contain errors
 *       when possible, and the value of this option controls how those lines
 *       are formatted. Valid values are `:plain` (no formatting), `:style`
 *       (bold formatting), and `:color` (bold and color formatting). When
 *       `true` is given, the formatting is determined by whether or not
 *       `$stderr` is a terminal and whether or not the `NO_COLOR` environment
 *       variable is set, mirroring the behavior of CRuby itself. Syntax-level
 *       errors raise SyntaxError, argument-level errors raise ArgumentError,
 *       and load-level errors raise LoadError. Note that this option is
 *       honored by every API that accepts these options, including predicates
 *       like Prism.parse_success?, which will raise instead of returning a
 *       boolean when the source contains errors.
 * * `scopes` - the locals that are in scope surrounding the code that is being
 *       parsed. This should be an array of arrays of symbols or nil. Scopes are
 *       ordered from the outermost scope to the innermost one.
 * * `version` - the version of Ruby syntax that prism should used to parse Ruby
 *       code. By default prism parses with the syntax version nearest to the
 *       current Ruby that is running (which you can trigger with `nil` or
 *       `"nearest"`): the running version if prism supports it, otherwise the
 *       closest version that it does support. You may also restrict the syntax
 *       to a specific version of Ruby, e.g., with `"3.3.0"`. To parse with
 *       exactly the same syntax version that the current Ruby is running use
 *       `version: "current"`, which raises Prism::CurrentVersionError if prism
 *       does not support it. To parse with the latest version of Ruby syntax
 *       that prism supports, use `version: "latest"`. Raises ArgumentError if
 *       the version is not currently supported by Prism.
 */
static VALUE
parse(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    const uint8_t *source = (const uint8_t *) RSTRING_PTR(string);
    size_t length = RSTRING_LEN(string);

#ifdef PRISM_BUILD_DEBUG
    char* dup = xmalloc(length);
    memcpy(dup, source, length);
    source = (const uint8_t *) dup;
#endif

    result_t result = parse_input(source, length, options, rb_enc_get(filepath));

#ifdef PRISM_BUILD_DEBUG
#ifdef xfree_sized
    xfree_sized(dup, length);
#else
    xfree(dup);
#endif
#endif

    pm_options_free(options);
    RB_GC_GUARD(filepath);
    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_file(filepath, **options) -> ParseResult
 *
 * Parse the given file and return a ParseResult instance. For supported
 * options, see Prism.parse.
 */
static VALUE
parse_file(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = parse_input(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath));
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

/**
 * Parse the given input and return nothing.
 */
static result_t
profile_input(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);

    pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   profile(source, **options) -> nil
 *
 * Parse the given string and return nothing. This method is meant to allow
 * profilers to avoid the overhead of reifying the AST to Ruby. For supported
 * options, see Prism.parse.
 */
static VALUE
profile(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    result_t result = profile_input((const uint8_t *) RSTRING_PTR(string), RSTRING_LEN(string), options, rb_enc_get(filepath));
    pm_options_free(options);
    RB_GC_GUARD(filepath);
    result_get(result);

    return Qnil;
}

/**
 * :markup: markdown
 * call-seq:
 *   profile_file(filepath, **options) -> nil
 *
 * Parse the given file and return nothing. This method is meant to allow
 * profilers to avoid the overhead of reifying the AST to Ruby. For supported
 * options, see Prism.parse.
 */
static VALUE
profile_file(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = profile_input(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath));
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);
    result_get(result);

    return Qnil;
}

static int
parse_stream_eof(void *stream) {
    if (rb_funcall((VALUE) stream, rb_intern("eof?"), 0)) {
        return 1;
    }
    return 0;
}

/**
 * The largest number of bytes a single character can occupy in any encoding
 * that Ruby supports (CESU-8). `IO#gets(limit)` treats its argument as a soft
 * limit: to avoid splitting a multi-byte character it may return up to
 * `MAX_ENC_LEN - 1` more bytes than requested. Reserving `MAX_ENC_LEN` bytes of
 * headroom therefore leaves room for both that overshoot and the terminating
 * NUL byte.
 *
 * The value can be re-derived from the Ruby source tree with:
 *
 *   grep -Erh "max (enc|byte) length" enc | grep -Eo '[0-9]+' | sort | tail -n1
 */
#define MAX_ENC_LEN 6

/**
 * An implementation of fgets that is suitable for use with Ruby IO objects. As
 * required by pm_source_stream_fgets_t, this never writes more than `size`
 * bytes into `string` (including the terminating NUL byte).
 */
static char *
parse_stream_fgets(char *string, int size, void *stream) {
    RUBY_ASSERT(size > MAX_ENC_LEN);

    /*
     * Request fewer bytes than the buffer can hold. `gets` may return more
     * bytes than requested when the limit falls in the middle of a multi-byte
     * character, and the reserved headroom guarantees the result still fits.
     */
    VALUE line = rb_funcall((VALUE) stream, rb_intern("gets"), 1, INT2FIX(size - MAX_ENC_LEN));

    /*
     * A well-behaved stream returns a String, or nil at EOF. Coerce anything
     * else to nil so that we never treat a non-String as a byte buffer.
     */
    line = rb_check_string_type(line);
    if (NIL_P(line)) {
        return NULL;
    }

    const char *cstr = RSTRING_PTR(line);
    size_t length = (size_t) RSTRING_LEN(line);

    /*
     * Defensively clamp the copy. A misbehaving `gets` may ignore the limit
     * entirely and return an arbitrarily long string; we must never write past
     * the caller's buffer. One byte is reserved for the NUL terminator.
     */
    if (length > (size_t) (size - 1)) {
        length = (size_t) (size - 1);
    }

    memcpy(string, cstr, length);
    string[length] = '\0';

    return string;
}

#undef MAX_ENC_LEN

/**
 * :markup: markdown
 * call-seq:
 *   parse_stream(stream, **options) -> ParseResult
 *
 * Parse the given object that responds to `gets` and return a ParseResult
 * instance. The options that are supported are the same as Prism.parse.
 */
static VALUE
parse_stream(int argc, VALUE *argv, VALUE self) {
    VALUE stream;
    VALUE keywords;
    rb_scan_args(argc, argv, "1:", &stream, &keywords);

    pm_options_t *options = pm_options_new();
    VALUE filepath = extract_options(options, Qnil, keywords);

    pm_source_t *src = pm_source_stream_new((void *) stream, parse_stream_fgets, parse_stream_eof);
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser;

    pm_node_t *node = pm_parse_stream(&parser, arena, src, options);

    rb_encoding *path_encoding = rb_enc_get(filepath);
    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        rb_encoding *encoding = rb_enc_find(pm_parser_encoding_name(parser));

        VALUE comments = rb_ary_new_capa(pm_parser_comments_size(parser));
        VALUE attachments, ranges;
        parser_attachments_new(parser, &attachments, &ranges);

        VALUE source = pm_source_new(parser, encoding, comments, attachments, ranges, pm_options_freeze(options));
        parser_comments(parser, comments, source, pm_options_freeze(options));
        parser_attachments(parser, comments, attachments, ranges, pm_options_freeze(options));

        VALUE value = pm_ast_new(parser, node, encoding, path_encoding, source, pm_options_freeze(options));

        result = result_ok(parse_result_create(rb_cPrismParseResult, parser, value, encoding, source, pm_options_freeze(options)));
    }

    pm_source_free(src);
    pm_parser_free(parser);
    pm_arena_free(arena);
    pm_options_free(options);
    RB_GC_GUARD(filepath);

    return result_get(result);
}

/**
 * Parse the given input and return an array of Comment objects.
 */
static result_t
parse_input_comments(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);

    pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        rb_encoding *encoding = rb_enc_find(pm_parser_encoding_name(parser));

        VALUE comments = rb_ary_new_capa(pm_parser_comments_size(parser));
        VALUE attachments, ranges;
        parser_attachments_new(parser, &attachments, &ranges);

        VALUE source = pm_source_new(parser, encoding, comments, attachments, ranges, pm_options_freeze(options));
        parser_comments(parser, comments, source, pm_options_freeze(options));
        parser_attachments(parser, comments, attachments, ranges, pm_options_freeze(options));

        result = result_ok(comments);
    }

    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_comments(source, **options) -> Array
 *
 * Parse the given string and return an array of Comment objects. For supported
 * options, see Prism.parse.
 */
static VALUE
parse_comments(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    result_t result = parse_input_comments((const uint8_t *) RSTRING_PTR(string), RSTRING_LEN(string), options, rb_enc_get(filepath));
    pm_options_free(options);
    RB_GC_GUARD(filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_file_comments(filepath, **options) -> Array
 *
 * Parse the given file and return an array of Comment objects. For supported
 * options, see Prism.parse.
 */
static VALUE
parse_file_comments(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = parse_input_comments(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath));
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_lex(source, **options) -> ParseLexResult
 *
 * Parse the given string and return a ParseLexResult instance that contains a
 * 2-element array, where the first element is the AST and the second element is
 * an array of Token instances.
 *
 * This API is only meant to be used in the case where you need both the AST and
 * the tokens. If you only need one or the other, use either Prism.parse or
 * Prism.lex.
 *
 * For supported options, see Prism.parse.
 */
static VALUE
parse_lex(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    result_t result = parse_lex_input((const uint8_t *) RSTRING_PTR(string), RSTRING_LEN(string), options, rb_enc_get(filepath), true);
    pm_options_free(options);
    RB_GC_GUARD(filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_lex_file(filepath, **options) -> ParseLexResult
 *
 * Parse the given file and return a ParseLexResult instance that contains a
 * 2-element array, where the first element is the AST and the second element is
 * an array of Token instances.
 *
 * This API is only meant to be used in the case where you need both the AST and
 * the tokens. If you only need one or the other, use either Prism.parse_file
 * or Prism.lex_file.
 *
 * For supported options, see Prism.parse.
 */
static VALUE
parse_lex_file(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = parse_lex_input(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath), true);
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

/**
 * Parse the given input and return true if it parses without errors.
 */
static result_t
parse_input_success_p(const uint8_t *input, size_t input_length, const pm_options_t *options, rb_encoding *path_encoding) {
    pm_arena_t *arena = pm_arena_new();
    pm_parser_t *parser = pm_parser_new(arena, input, input_length, options);
    pm_parse(parser);

    result_t result = check_raise_error_option(parser, options, path_encoding);
    if (result.type == RESULT_OK) {
        result = result_ok(pm_parser_errors_size(parser) == 0 ? Qtrue : Qfalse);
    }

    pm_parser_free(parser);
    pm_arena_free(arena);

    return result;
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_success?(source, **options) -> bool
 *
 * Parse the given string and return true if it parses without errors. For
 * supported options, see Prism.parse.
 */
static VALUE
parse_success_p(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();
    VALUE filepath;
    VALUE string = string_options(argc, argv, options, &filepath);

    result_t result = parse_input_success_p((const uint8_t *) RSTRING_PTR(string), RSTRING_LEN(string), options, rb_enc_get(filepath));
    pm_options_free(options);
    RB_GC_GUARD(filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_failure?(source, **options) -> bool
 *
 * Parse the given string and return true if it parses with errors. For
 * supported options, see Prism.parse.
 */
static VALUE
parse_failure_p(int argc, VALUE *argv, VALUE self) {
    return RTEST(parse_success_p(argc, argv, self)) ? Qfalse : Qtrue;
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_file_success?(filepath, **options) -> bool
 *
 * Parse the given file and return true if it parses without errors. For
 * supported options, see Prism.parse.
 */
static VALUE
parse_file_success_p(int argc, VALUE *argv, VALUE self) {
    pm_options_t *options = pm_options_new();

    VALUE encoded_filepath;
    pm_source_t *src = file_options(argc, argv, options, &encoded_filepath);

    result_t result = parse_input_success_p(pm_source_source(src), pm_source_length(src), options, rb_enc_get(encoded_filepath));
    pm_source_free(src);
    pm_options_free(options);
    RB_GC_GUARD(encoded_filepath);

    return result_get(result);
}

/**
 * :markup: markdown
 * call-seq:
 *   parse_file_failure?(filepath, **options) -> bool
 *
 * Parse the given file and return true if it parses with errors. For
 * supported options, see Prism.parse.
 */
static VALUE
parse_file_failure_p(int argc, VALUE *argv, VALUE self) {
    return RTEST(parse_file_success_p(argc, argv, self)) ? Qfalse : Qtrue;
}

/******************************************************************************/
/* String query methods                                                       */
/******************************************************************************/

/**
 * Return the version that a string query answers for by default: the running
 * Ruby if prism supports it, otherwise the closest version that it does. 3.3 is
 * the lowest version that prism supports, and NULL is the latest.
 */
static const char *
string_query_nearest_version(size_t *length) {
    if (pm_options_version_supported_p(ruby_version, 3)) {
        *length = 3;
        return ruby_version;
    } else if (ruby_version_before_lowest_p()) {
        *length = 3;
        return "3.3";
    } else {
        *length = 0;
        return NULL;
    }
}

/**
 * Resolve the version keyword for a string query the same way as the parse
 * methods. The query itself checks explicit version numbers.
 */
static const char *
string_query_version(VALUE *value, size_t *length) {
    if (*value == Qundef || NIL_P(*value)) {
        return string_query_nearest_version(length);
    }

    const char *version = StringValuePtr(*value);
    *length = RSTRING_LEN(*value);

    if (*length != 7) {
        return version;
    } else if (memcmp(version, "nearest", 7) == 0) {
        return string_query_nearest_version(length);
    } else if (memcmp(version, "current", 7) == 0) {
        if (!pm_options_version_supported_p(ruby_version, 3)) {
            rb_exc_raise(rb_exc_new_cstr(rb_cPrismCurrentVersionError, ruby_version));
        }

        *length = 3;
        return ruby_version;
    } else {
        return version;
    }
}

/** The source, encoding name, and version for a string query. */
typedef struct {
    const uint8_t *source; size_t source_length;
    const char *encoding; size_t encoding_length;
    const char *version; size_t version_length;

    /* Keep a coerced Ruby string alive for the query and any error message. */
    VALUE version_value;
} string_query_arguments_t;

static void
string_query_arguments(int argc, VALUE *argv, string_query_arguments_t *args) {
    VALUE string, keywords;
    rb_scan_args(argc, argv, "1:", &string, &keywords);
    check_string(string);

    args->version_value = Qundef;
    if (!NIL_P(keywords)) {
        ID keys[1] = { rb_id_option_version };
        rb_get_kwargs(keywords, keys, 0, 1, &args->version_value);
    }

    args->version = string_query_version(&args->version_value, &args->version_length);

    pm_string_t name = encoding_name(rb_enc_get(string));
    args->encoding = (const char *) name.source;
    args->encoding_length = name.length;

    args->source = (const uint8_t *) RSTRING_PTR(string);
    args->source_length = RSTRING_LEN(string);
}

/** Convert a string query result to a Ruby boolean or raise the corresponding error. */
static VALUE
string_query_result(pm_string_query_t result, VALUE version) {
    switch (result) {
        case PM_STRING_QUERY_ERROR_VERSION:
            rb_raise(rb_eArgError, "invalid version: %" PRIsVALUE, version);
            return Qfalse;
        case PM_STRING_QUERY_ERROR:
            rb_raise(rb_eArgError, "Invalid or non ascii-compatible encoding");
            return Qfalse;
        case PM_STRING_QUERY_FALSE:
            return Qfalse;
        case PM_STRING_QUERY_TRUE:
            return Qtrue;
    }

    return Qfalse;
}

/**
 * :markup: markdown
 * call-seq:
 *   local?(string, version: nil) -> bool
 *
 * Returns true if the string constitutes a valid local variable name. Note that
 * this means the names that can be set through Binding#local_variable_set, not
 * necessarily the ones that can be set through a local variable assignment.
 *
 * The version is the version of Ruby to answer for, as the `version` option of
 * the parse methods reads it. It defaults to the nearest version to the running
 * Ruby.
 */
static VALUE
string_query_local_p(int argc, VALUE *argv, VALUE self) {
    string_query_arguments_t args;
    string_query_arguments(argc, argv, &args);

    pm_string_query_t result = pm_string_query_local(args.source, args.source_length, args.encoding, args.encoding_length, args.version, args.version_length);
    return string_query_result(result, args.version_value);
}

/**
 * :markup: markdown
 * call-seq:
 *   constant?(string, version: nil) -> bool
 *
 * Returns true if the string constitutes a valid constant name. Note that this
 * means the names that can be set through Module#const_set, not necessarily the
 * ones that can be set through a constant assignment.
 *
 * The version is the version of Ruby to answer for, as the `version` option of
 * the parse methods reads it. It defaults to the nearest version to the running
 * Ruby. Which letters begin a constant name depends on it.
 */
static VALUE
string_query_constant_p(int argc, VALUE *argv, VALUE self) {
    string_query_arguments_t args;
    string_query_arguments(argc, argv, &args);

    pm_string_query_t result = pm_string_query_constant(args.source, args.source_length, args.encoding, args.encoding_length, args.version, args.version_length);
    return string_query_result(result, args.version_value);
}

/**
 * :markup: markdown
 * call-seq:
 *   method_name?(string, version: nil) -> bool
 *
 * Returns true if the string constitutes a valid method name.
 *
 * The version is the version of Ruby to answer for, as the `version` option of
 * the parse methods reads it. It defaults to the nearest version to the running
 * Ruby.
 */
static VALUE
string_query_method_name_p(int argc, VALUE *argv, VALUE self) {
    string_query_arguments_t args;
    string_query_arguments(argc, argv, &args);

    pm_string_query_t result = pm_string_query_method_name(args.source, args.source_length, args.encoding, args.encoding_length, args.version, args.version_length);
    return string_query_result(result, args.version_value);
}

/**
 * :markup: markdown
 * call-seq:
 *   keyword?(string, version: nil) -> bool
 *
 * Returns true if the string is a valid keyword, such as `if`, `defined?`, or
 * `__FILE__`.
 *
 * The version is the version of Ruby to answer for, as the `version` option of
 * the parse methods reads it. It defaults to the nearest version to the running
 * Ruby.
 */
static VALUE
string_query_keyword_p(int argc, VALUE *argv, VALUE self) {
    string_query_arguments_t args;
    string_query_arguments(argc, argv, &args);

    pm_string_query_t result = pm_string_query_keyword(args.source, args.source_length, args.encoding, args.encoding_length, args.version, args.version_length);
    return string_query_result(result, args.version_value);
}

/******************************************************************************/
/* Initialization of the extension                                            */
/******************************************************************************/

/**
 * The init function that Ruby calls when loading this extension.
 */
RUBY_FUNC_EXPORTED void
Init_prism(void) {
    /* Make sure that the prism library version matches the expected version.
     * Otherwise something was compiled incorrectly. */
    if (strcmp(pm_version(), EXPECTED_PRISM_VERSION) != 0) {
        rb_raise(
            rb_eRuntimeError,
            "The prism library version (%s) does not match the expected version (%s)",
            pm_version(),
            EXPECTED_PRISM_VERSION
        );
    }

#ifdef HAVE_RB_EXT_RACTOR_SAFE
    /* Mark this extension as Ractor-safe. */
    rb_ext_ractor_safe(true);
#endif

    VALUE mRuby = rb_define_module("Ruby"); rb_cPrism = rb_define_module_under(mRuby, "Prism");
    rb_cPrismNode = rb_define_class_under(rb_cPrism, "Node", rb_cObject);
    rb_cPrismSource = rb_define_class_under(rb_cPrism, "Source", rb_cObject);
    rb_cPrismToken = rb_define_class_under(rb_cPrism, "Token", rb_cObject);
    rb_cPrismLocation = rb_define_class_under(rb_cPrism, "Location", rb_cObject);
    rb_cPrismComment = rb_define_class_under(rb_cPrism, "Comment", rb_cObject);
    rb_cPrismInlineComment = rb_define_class_under(rb_cPrism, "InlineComment", rb_cPrismComment);
    rb_cPrismEmbDocComment = rb_define_class_under(rb_cPrism, "EmbDocComment", rb_cPrismComment);
    rb_cPrismMagicComment = rb_define_class_under(rb_cPrism, "MagicComment", rb_cObject);
    rb_cPrismParseError = rb_define_class_under(rb_cPrism, "ParseError", rb_cObject);
    rb_cPrismParseWarning = rb_define_class_under(rb_cPrism, "ParseWarning", rb_cObject);
    rb_cPrismResult = rb_define_class_under(rb_cPrism, "Result", rb_cObject);
    rb_cPrismParseResult = rb_define_class_under(rb_cPrism, "ParseResult", rb_cPrismResult);
    rb_cPrismLexResult = rb_define_class_under(rb_cPrism, "LexResult", rb_cPrismResult);
    rb_cPrismParseLexResult = rb_define_class_under(rb_cPrism, "ParseLexResult", rb_cPrismResult);
    rb_cPrismStringQuery = rb_define_class_under(rb_cPrism, "StringQuery", rb_cObject);
    rb_cPrismScope = rb_define_class_under(rb_cPrism, "Scope", rb_cObject);

    rb_cPrismCurrentVersionError = rb_const_get(rb_cPrism, rb_intern("CurrentVersionError"));

    /* Intern all of the IDs eagerly that we support so that we do not have to
     * do it every time we parse. */
    rb_id_option_attach_comments = rb_intern_const("attach_comments");
    rb_id_option_command_line = rb_intern_const("command_line");
    rb_id_option_encoding = rb_intern_const("encoding");
    rb_id_option_filepath = rb_intern_const("filepath");
    rb_id_option_freeze = rb_intern_const("freeze");
    rb_id_option_frozen_string_literal = rb_intern_const("frozen_string_literal");
    rb_id_option_line = rb_intern_const("line");
    rb_id_option_main_script = rb_intern_const("main_script");
    rb_id_option_partial_script = rb_intern_const("partial_script");
    rb_id_option_raise_error = rb_intern_const("raise_error");
    rb_id_option_scopes = rb_intern_const("scopes");
    rb_id_option_version = rb_intern_const("version");

    rb_id_source_for = rb_intern("for");

    rb_id_forwarding_positionals = rb_intern("*");
    rb_id_forwarding_keywords = rb_intern("**");
    rb_id_forwarding_block = rb_intern("&");
    rb_id_forwarding_all = rb_intern("...");

    rb_id_raise_error_plain = rb_intern_const("plain");
    rb_id_raise_error_style = rb_intern_const("style");
    rb_id_raise_error_color = rb_intern_const("color");

    /**
     * The version of the prism library.
     */
    rb_define_const(rb_cPrism, "VERSION", rb_str_freeze(rb_str_new_cstr(EXPECTED_PRISM_VERSION)));

    /**
     * The compatibility version for syntax tree structure and node ID assignment.
     */
    rb_define_const(rb_cPrism, "AST_VERSION", UINT2NUM(pm_ast_version()));

    rb_define_singleton_method(rb_cPrism, "lex", lex, -1);
    rb_define_singleton_method(rb_cPrism, "lex_file", lex_file, -1);
    rb_define_singleton_method(rb_cPrism, "parse", parse, -1);
    rb_define_singleton_method(rb_cPrism, "parse_file", parse_file, -1);
    rb_define_singleton_method(rb_cPrism, "profile", profile, -1);
    rb_define_singleton_method(rb_cPrism, "profile_file", profile_file, -1);
    rb_define_singleton_method(rb_cPrism, "parse_stream", parse_stream, -1);
    rb_define_singleton_method(rb_cPrism, "parse_comments", parse_comments, -1);
    rb_define_singleton_method(rb_cPrism, "parse_file_comments", parse_file_comments, -1);
    rb_define_singleton_method(rb_cPrism, "parse_lex", parse_lex, -1);
    rb_define_singleton_method(rb_cPrism, "parse_lex_file", parse_lex_file, -1);
    rb_define_singleton_method(rb_cPrism, "parse_success?", parse_success_p, -1);
    rb_define_singleton_method(rb_cPrism, "parse_failure?", parse_failure_p, -1);
    rb_define_singleton_method(rb_cPrism, "parse_file_success?", parse_file_success_p, -1);
    rb_define_singleton_method(rb_cPrism, "parse_file_failure?", parse_file_failure_p, -1);

#ifndef PRISM_EXCLUDE_SERIALIZATION
    rb_define_singleton_method(rb_cPrism, "dump", dump, -1);
    rb_define_singleton_method(rb_cPrism, "dump_file", dump_file, -1);
#endif

    rb_define_singleton_method(rb_cPrismStringQuery, "local?", string_query_local_p, -1);
    rb_define_singleton_method(rb_cPrismStringQuery, "constant?", string_query_constant_p, -1);
    rb_define_singleton_method(rb_cPrismStringQuery, "method_name?", string_query_method_name_p, -1);
    rb_define_singleton_method(rb_cPrismStringQuery, "keyword?", string_query_keyword_p, -1);

    Init_prism_api_node();
}
