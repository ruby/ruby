#ifndef PRISM_BUILD_NARAKU

/* src/regexp.c parses the patterns of regular expressions in the build without
 * Naraku. */
typedef int pm_regexp_naraku_unused_t;

#else

#include "prism/internal/regexp.h"
#include "prism/naraku.h"

#include "prism/compiler/branch.h"
#include "prism/compiler/inline.h"
#include "prism/compiler/fallthrough.h"
#include "prism/internal/arena.h"
#include "prism/internal/assert.h"
#include "prism/internal/buffer.h"
#include "prism/internal/char.h"
#include "prism/internal/diagnostic.h"
#include "prism/internal/encoding.h"
#include "prism/internal/memchr.h"
#include "prism/internal/node.h"
#include "prism/internal/options.h"
#include "prism/internal/overflow.h"
#include "prism/internal/parser.h"
#include "prism/internal/stringy.h"

#include <string.h>

/** The maximum depth of nested groups allowed in a regular expression. */
#define PM_REGEXP_PARSE_DEPTH_MAX 4096

/**
 * Whether an ASCII byte is written as it is when a regular expression is
 * quoted. That is a printable character other than the slash.
 */
static PRISM_INLINE bool
pm_regexp_format_verbatim_p(uint8_t byte) {
    return byte >= 0x20 && byte < 0x7F && byte != '/';
}

/**
 * Whether the content of a regular expression can be quoted as it is. That is
 * when every ASCII character is written as it is and every other character is
 * valid UTF-8, since messages are in UTF-8.
 */
static bool
pm_regexp_format_verbatim_content_p(const pm_encoding_t *encoding, const uint8_t *cursor, const uint8_t *end) {
    while (cursor < end) {
        if (*cursor < 0x80) {
            if (!pm_regexp_format_verbatim_p(*cursor)) return false;
            cursor++;
        } else {
            if (encoding != PM_ENCODING_UTF_8_ENTRY) return false;

            size_t width = pm_encoding_char_width(encoding, cursor, end - cursor);
            if (width == 0) return false;
            cursor += width;
        }
    }

    return true;
}

/**
 * Write the content of a regular expression the way Ruby quotes it in an
 * error. Content that can be quoted as it is gets written unchanged. Otherwise
 * each character is written like this:
 *
 * - a backslash and the character after it, unchanged, as in \n;
 * - a slash as \/;
 * - printable ASCII and whitespace, unchanged;
 * - other ASCII as \xHH, as in \x01;
 * - a byte that is not part of a valid character as \xHH;
 * - a UTF-8 or CESU-8 character as \uHHHH, or \u{HHHHH} past U+FFFF;
 * - any other character as \xHH, or as \x{HHHH} with all of its bytes.
 */
static void
pm_regexp_format_for_error(pm_buffer_t *buffer, const pm_encoding_t *encoding, const uint8_t *source, size_t length) {
    const uint8_t *cursor = source;
    const uint8_t *end = source + length;

    if (pm_regexp_format_verbatim_content_p(encoding, cursor, end)) {
        pm_buffer_append_string(buffer, (const char *) source, length);
        return;
    }

    while (cursor < end) {
        uint8_t byte = *cursor;

        if (byte == '\\' && cursor + 1 < end) {
            size_t width = pm_encoding_char_width(encoding, cursor + 1, end - cursor - 1);
            if (width == 0) width = 1;

            pm_buffer_append_string(buffer, (const char *) cursor, width + 1);
            cursor += width + 1;
        } else if (byte >= 0x80) {
            size_t width = pm_encoding_char_width(encoding, cursor, end - cursor);

            if (width == 0) {
                pm_buffer_append_byte_escape(buffer, byte);
                cursor++;
                continue;
            }

            int32_t codepoint = pm_encoding_unicode_codepoint(encoding, cursor, width);
            if (codepoint >= 0x10000) {
                PM_BUFFER_APPEND_LITERAL(buffer, "\\u{");
                pm_buffer_append_hexadecimal(buffer, (uint32_t) codepoint, 0);
                pm_buffer_append_byte(buffer, '}');
            } else if (codepoint >= 0) {
                PM_BUFFER_APPEND_LITERAL(buffer, "\\u");
                pm_buffer_append_hexadecimal(buffer, (uint32_t) codepoint, 4);
            } else if (width == 1) {
                pm_buffer_append_byte_escape(buffer, byte);
            } else {
                pm_buffer_append_string(buffer, "\\x{", 3);
                for (size_t index = 0; index < width; index++) pm_buffer_append_hexadecimal(buffer, cursor[index], 2);
                pm_buffer_append_byte(buffer, '}');
            }

            cursor += width;
        } else if (byte == '/') {
            pm_buffer_append_string(buffer, "\\/", 2);
            cursor++;
        } else if (pm_regexp_format_verbatim_p(byte) || pm_char_is_whitespace(byte)) {
            pm_buffer_append_byte(buffer, byte);
            cursor++;
        } else {
            pm_buffer_append_byte_escape(buffer, byte);
            cursor++;
        }
    }
}

/**
 * A regular expression as it is validated: its content, its options, and the
 * place in the source of the errors that are about it as a whole.
 */
typedef struct {
    /** The parser that the regular expression is in. */
    pm_parser_t *parser;

    /**
     * The content, in which the lexer keeps the escapes that the regular
     * expression engine reads as their text.
     */
    const uint8_t *source;

    /** The length of the content. */
    size_t size;

    /**
     * The encoding that the content is in. This is the source encoding,
     * except for content joined with the values of strings in another
     * encoding, or text checked in the encoding of an encoding option.
     */
    const pm_encoding_t *encoding;

    /** The flags of the regular expression, which hold its options. */
    pm_node_flags_t flags;

    /** Where errors about the regular expression as a whole are reported. */
    pm_location_t location;

    /**
     * Whether the content holds characters that the lexer did not check, as
     * the values of strings joined into it do, so that an invalid character is
     * an error of the regular expression rather than one that was reported
     * where it was lexed.
     */
    bool unlexed;
} pm_regexp_t;

/**
 * Write the option letters shown after a quoted regular expression in a
 * diagnostic and return the number written. Ruby shows m, i, and x in that
 * order and omits encoding options.
 */
static size_t
pm_regexp_option_letters(pm_node_flags_t flags, char letters[3]) {
    size_t index = 0;
    if (flags & PM_REGULAR_EXPRESSION_FLAGS_MULTI_LINE) letters[index++] = 'm';
    if (flags & PM_REGULAR_EXPRESSION_FLAGS_IGNORE_CASE) letters[index++] = 'i';
    if (flags & PM_REGULAR_EXPRESSION_FLAGS_EXTENDED) letters[index++] = 'x';
    return index;
}

/**
 * The name of a named group, in the pattern.
 */
typedef struct {
    /** The start of the name. */
    const uint8_t *start;

    /** The length of the name. */
    size_t length;

    /**
     * The place of the name as written in its first group, in the pattern,
     * which differs from the name when it is written with escapes.
     */
    size_t written_offset;

    /** The length of the name as written. */
    size_t written_length;
} pm_regexp_name_t;

/**
 * A list of the names of named groups.
 */
typedef struct {
    /** The names, which the list owns in the scratch arena. */
    pm_regexp_name_t *values;

    /** The number of names in the list. */
    size_t size;

    /** The number of names the list has room for. */
    size_t capacity;
} pm_regexp_names_t;

/**
 * The pattern of a regular expression as Naraku parses it, with what is needed
 * to report its errors at their places in the source and to keep the names of
 * its named groups. The pattern is the content of the regular expression.
 */
typedef struct {
    /** The parser that is currently being used. */
    pm_parser_t *parser;

    /** The regular expression that is being validated, which errors quote. */
    const pm_regexp_t *regexp;

    /** A pointer to the start of the pattern. */
    const uint8_t *start;

    /** A pointer to the end of the pattern. */
    const uint8_t *end;

    /**
     * Where the content stops lining up with the source, or NULL when the
     * content does not line up with the source at all, in which case errors
     * are reported at the location of the whole regular expression.
     */
    const pm_regexp_offsets_t *offsets;

    /** The offset in the source of the start of the content. */
    uint32_t source_start;

    /** The location of the whole regular expression. */
    pm_location_t location;

    /** Number of syntax diagnostics that have quoted the complete pattern. */
    uint8_t quoted_errors;

    /**
     * The names of the named groups, each once, in the order of their first
     * groups. A name that is not written as it is in the pattern (one with
     * escapes) is a copy, outside of the pattern.
     */
    pm_regexp_names_t names;
} pm_regexp_parser_t;

/**
 * Append a place to a list of places, growing the list in the scratch arena.
 */
void
pm_regexp_offsets_append(pm_parser_t *parser, pm_regexp_offsets_t *offsets, pm_regexp_offset_t offset) {
    pm_regexp_offset_t *values = offsets->values;

    if (values == NULL || offsets->size == offsets->capacity) {
        if (PRISM_UNLIKELY(values != NULL && offsets->capacity > SIZE_MAX / 2)) pm_overflow();

        size_t capacity = values == NULL ? 4 : offsets->capacity * 2;
        pm_regexp_offset_t *grown = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_regexp_offset_t, capacity);

        if (values != NULL) memcpy(grown, values, offsets->size * sizeof(pm_regexp_offset_t));
        offsets->values = grown;
        offsets->capacity = capacity;
        values = grown;
    }

    values[offsets->size++] = offset;
}

/**
 * Map an offset in the content to an offset in the source, through the places
 * where the two stop lining up. The base is the offset in the source of the
 * start of the content.
 *
 * Each byte after a place is at the same distance from it in the source as in
 * the content. A byte in text written in place of an escape maps to somewhere
 * within that escape. An offset at a place maps to the end of the escape before
 * it, so a range that starts there starts after the escape, or after the text
 * that the lexer dropped, as a line continuation, and one that ends there ends
 * after it.
 */
static uint32_t
pm_regexp_offsets_map(const pm_regexp_offsets_t *offsets, uint32_t base, uint32_t content) {
    const pm_regexp_offset_t *values = offsets->values;
    size_t size = offsets->size;

    /* Find the number of places at or before the position. */
    size_t low = 0;
    size_t high = size;

    while (low < high) {
        size_t middle = low + (high - low) / 2;

        if (values[middle].content <= content) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }

    uint32_t source = (low == 0) ? (base + content) : (values[low - 1].source + (content - values[low - 1].content));
    if (low < size && source > values[low].source) source = values[low].source;

    return source;
}

/**
 * Return the offset in the source of the given position in the pattern, as the
 * start (or else the end) of a range.
 */
static uint32_t
pm_regexp_source_offset(const pm_regexp_parser_t *parser, const uint8_t *position, bool start) {
    if (parser->offsets == NULL) {
        return start ? parser->location.start : (parser->location.start + parser->location.length);
    }

    return pm_regexp_offsets_map(parser->offsets, parser->source_start, (uint32_t) (position - parser->start));
}

/** Report a message followed by the quoted regular expression and its options. */
static void
pm_regexp_error_with_content(const pm_regexp_t *regexp, uint32_t start, uint32_t length, const char *message, size_t message_length) {
    pm_parser_t *parser = regexp->parser;

    char letters[3];
    size_t letters_length = pm_regexp_option_letters(regexp->flags, letters);

    pm_buffer_t buffer = { 0 };
    pm_buffer_append_string(&buffer, message, message_length);
    pm_buffer_append_string(&buffer, ": /", 3);
    pm_regexp_format_for_error(&buffer, regexp->encoding, regexp->source, regexp->size);
    pm_buffer_append_byte(&buffer, '/');
    pm_buffer_append_string(&buffer, letters, letters_length);

    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->error_list,
        start,
        length,
        PM_ERR_REGEXP_PARSE_ERROR,
        pm_diagnostic_slice(pm_buffer_value(&buffer), buffer.length)
    );
    pm_buffer_cleanup(&buffer);
}

/**
 * Append a syntax error to the parser's error list, at the given place in the
 * source. The first eight messages, as the count of quoted errors keeps them,
 * are followed by the quoted regular expression and its options, as in
 * "unmatched close parenthesis: /a)/i".
 */
static void
pm_regexp_pattern_error(const pm_regexp_t *regexp, uint8_t *quoted_errors, uint32_t start, uint32_t length, const char *message, size_t message_length) {
    pm_parser_t *parser = regexp->parser;

    /* Recovery can report an error for every byte of the pattern. Limit how
     * many diagnostics copy it so the total message size remains linear. */
    if (*quoted_errors == 8) {
        pm_diagnostic_list_append_slice(
            &parser->metadata_arena,
            &parser->error_list,
            start,
            length,
            PM_ERR_REGEXP_PARSE_ERROR,
            (pm_string_t) { .source = (const uint8_t *) message, .length = message_length }
        );
    } else {
        (*quoted_errors)++;
        pm_regexp_error_with_content(regexp, start, length, message, message_length);
    }
}

/**
 * Append a syntax error to the parser's error list, at the place in the source
 * of the given range of the pattern.
 */
static void
pm_regexp_parse_error(pm_regexp_parser_t *regexp_parser, const uint8_t *start, const uint8_t *end, const char *message, size_t message_length) {
    uint32_t source_start = pm_regexp_source_offset(regexp_parser, start, true);
    uint32_t source_end = pm_regexp_source_offset(regexp_parser, end, false);
    pm_regexp_pattern_error(regexp_parser->regexp, &regexp_parser->quoted_errors, source_start, source_end - source_start, message, message_length);
}

// ---------------------------------------------------------------------------
// Parsing the pattern by Naraku
// ---------------------------------------------------------------------------

/**
 * Keep a name of the named groups that Naraku gives, with the place where it
 * is written. The bytes live only during the call, so a name outside of the
 * pattern (one read from escapes) is copied.
 */
static void
pm_regexp_naraku_named_capture(void *data, const uint8_t *name, size_t name_len, size_t name_offset, size_t name_length, const uint32_t *capture_nums, size_t capture_nums_len) {
    (void) capture_nums;
    (void) capture_nums_len;

    pm_regexp_parser_t *parser = (pm_regexp_parser_t *) data;
    pm_regexp_names_t *names = &parser->names;
    size_t length = name_len;

    if ((uintptr_t) name < (uintptr_t) parser->start || (uintptr_t) (name + length) > (uintptr_t) parser->end) {
        uint8_t *copy = PM_ARENA_ALLOC_ARRAY(&parser->parser->scratch_arena, uint8_t, length);
        memcpy(copy, name, length);
        name = copy;
    }

    if (names->size == names->capacity) {
        size_t capacity = names->capacity == 0 ? 4 : names->capacity * 2;
        pm_regexp_name_t *values = (pm_regexp_name_t *) pm_arena_alloc(&parser->parser->scratch_arena, capacity * sizeof(pm_regexp_name_t), PRISM_ALIGNOF(pm_regexp_name_t));

        if (names->size > 0) memcpy(values, names->values, names->size * sizeof(pm_regexp_name_t));
        names->values = values;
        names->capacity = capacity;
    }

    names->values[names->size++] = (pm_regexp_name_t) { .start = name, .length = length, .written_offset = name_offset, .written_length = name_length };
}

/**
 * Report an error that Naraku found in the pattern, at its place, with
 * Naraku's message for its code. Naraku goes on after the errors that keep
 * the structure of the pattern, so this is called for each of them.
 *
 * An invalid character in the pattern is reported here only when the pattern
 * holds characters that the lexer did not check; otherwise it was reported
 * where it was lexed. Running out of the stack is reported as the parser of the
 * source reports it, once in a parse, at the whole pattern.
 */
static void
pm_regexp_naraku_error(void *data, nk_error_t error, size_t offset, size_t length) {
    pm_regexp_parser_t *parser = (pm_regexp_parser_t *) data;

    switch (error) {
        case NK_ERR_STACK_LIMIT_EXCEEDED: {
            uint32_t source_start = pm_regexp_source_offset(parser, parser->start, true);
            uint32_t source_end = pm_regexp_source_offset(parser, parser->end, false);
            pm_parser_err_stack_exhausted(parser->parser, source_start, source_end - source_start);
            return;
        }
        case NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN:
            if (!parser->regexp->unlexed) return;
            PRISM_FALLTHROUGH
        default: {
            const uint8_t *start = parser->start + offset;
            const char *message = (const char *) nk_prism_error_message(error);
            pm_regexp_parse_error(parser, start, start + length, message, strlen(message));
            return;
        }
    }
}

/**
 * The limits of parsing of the regular expression engine of Ruby (Onigmo),
 * which decide the same errors: the largest number of a repeat range, and the
 * deepest nesting.
 */
#define PM_REGEXP_NARAKU_REPEAT_MAXIMUM 100000

/**
 * Onigmo counts the whole pattern as a level of its depth, so that it allows
 * one level fewer of nested groups and classes than its limit; Naraku counts
 * only the groups and classes.
 */
#define PM_REGEXP_NARAKU_DEPTH_MAXIMUM (PM_REGEXP_PARSE_DEPTH_MAX - 1)

/**
 * Return the options that Naraku parses a pattern with: the options of the
 * regular expression, the switches of the regexp_feature_set magic comment, and
 * the stack that is left to the parser of the source.
 */
static nk_parser_options_t
pm_regexp_naraku_options(const pm_parser_t *parser, pm_node_flags_t flags) {
    uint32_t features = parser->regexp_feature_set;

    nk_parser_options_t options = nk_parser_options_default();
    options.extended_mode = (flags & PM_REGULAR_EXPRESSION_FLAGS_EXTENDED) != 0;
    options.ignore_case = (flags & PM_REGULAR_EXPRESSION_FLAGS_IGNORE_CASE) != 0;
    options.dot_allows_newline = (flags & PM_REGULAR_EXPRESSION_FLAGS_MULTI_LINE) != 0;
    options.class_sets = (features & PM_REGEXP_FEATURE_CLASS_SETS) != 0;
    options.string_escapes = (features & PM_REGEXP_FEATURE_STRING_ESCAPES) != 0;
    options.unicode_consistent = (features & PM_REGEXP_FEATURE_UNICODE_CONSISTENT) != 0;
    options.strict_escapes = (features & PM_REGEXP_FEATURE_STRICT_ESCAPES) != 0;
    options.grapheme_cluster_boundaries = (features & PM_REGEXP_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES) != 0;
    options.strict_assertion_quantifiers = (features & PM_REGEXP_FEATURE_STRICT_ASSERTION_QUANTIFIERS) != 0;
    options.character_names = (features & PM_REGEXP_FEATURE_CHARACTER_NAMES) != 0;
    options.possessive_intervals = (features & PM_REGEXP_FEATURE_POSSESSIVE_INTERVALS) != 0;
    options.strict_class_ranges = (features & PM_REGEXP_FEATURE_STRICT_CLASS_RANGES) != 0;
    options.limits.max_interval_bound = PM_REGEXP_NARAKU_REPEAT_MAXIMUM;
    options.limits.max_parse_depth = PM_REGEXP_NARAKU_DEPTH_MAXIMUM;
    options.limits.max_parse_stack_size = parser->stack_budget;
    options.stack_base = parser->stack_base;

    return options;
}

/**
 * Parse the pattern by Naraku in the given encoding, which the encoding option
 * of the regular expression fixes, or which /n gives no encoding. Report its
 * errors, and keep the names of its named groups if they are asked for.
 * Naraku decides the encoding of the regular expression, which is returned.
 */
static nk_parse_light_encoding_t
pm_regexp_naraku_parse(pm_regexp_parser_t *parser, const pm_encoding_t *encoding, pm_node_flags_t flags, bool fixed_encoding, bool no_encoding, bool names) {
    const nk_prism_regexp_callbacks_t callbacks = {
        .data = parser,
        .warning = NULL,
        .named_capture = names ? pm_regexp_naraku_named_capture : NULL,
        .error = pm_regexp_naraku_error
    };

    nk_parser_options_t options = pm_regexp_naraku_options(parser->parser, flags);
    return nk_prism_parse_regexp(parser->start, (size_t) (parser->end - parser->start), encoding->naraku, options, fixed_encoding, no_encoding, &callbacks).encoding;
}

// ---------------------------------------------------------------------------
// Encoding validation
// ---------------------------------------------------------------------------

/**
 * Append an error of the given kind to the regular expression as a whole, where
 * the message of that kind ends with the content.
 */
static void
pm_regexp_error_kind_with_content(const pm_regexp_t *regexp, pm_diagnostic_id_t diag_id) {
    pm_parser_t *parser = regexp->parser;

    char letters[3];
    size_t letters_length = pm_regexp_option_letters(regexp->flags, letters);

    pm_buffer_t buffer = { 0 };
    pm_regexp_format_for_error(&buffer, regexp->encoding, regexp->source, regexp->size);
    pm_diagnostic_list_append_slice_slice(
        &parser->metadata_arena,
        &parser->error_list,
        regexp->location.start,
        regexp->location.length,
        diag_id,
        pm_diagnostic_slice(pm_buffer_value(&buffer), buffer.length),
        (pm_string_t) { .source = (const uint8_t *) letters, .length = letters_length }
    );
    pm_buffer_cleanup(&buffer);
}

/**
 * An interpolated string can contain any byte produced by a string escape.
 * In the regexp's own text, the lexer already diagnosed invalid characters,
 * so only valid non-ASCII characters count against the encoding option.
 */
static bool
pm_regexp_non_ascii_p(const pm_regexp_t *regexp) {
    if (regexp->unlexed) {
        const pm_string_t string = { .source = regexp->source, .length = regexp->size };
        return !pm_string_ascii_only_p(&string);
    }

    const pm_encoding_t *encoding = regexp->encoding;
    const uint8_t *cursor = regexp->source;
    const uint8_t *end = cursor + regexp->size;

    switch ((nk_scheme_t) encoding->naraku_scheme) {
        case NK_SCHEME_US_ASCII:
            /* No byte that is not ASCII is a valid character. */
            return false;
        case NK_SCHEME_SINGLE_BYTE:
            /* Every byte that is not ASCII is a valid character. */
            for (; cursor < end; cursor++) {
                if (*cursor >= 0x80) return true;
            }
            return false;
        case NK_SCHEME_UTF_8:
            /* A byte that is not ASCII may begin an invalid character, which
             * is skipped a byte at a time as the lexer reports it. UTF-8 is
             * decoded directly, since it is by far the most common. */
            for (; cursor < end; cursor++) {
                if (*cursor >= 0x80 && pm_encoding_utf_8_char_width(cursor, end - cursor)) return true;
            }
            return false;
        default:
            /* The same as UTF-8, through the decoder of the encoding. */
            for (; cursor < end; cursor++) {
                if (*cursor >= 0x80 && pm_encoding_char_width(encoding, cursor, end - cursor)) return true;
            }
            return false;
    }
}

/**
 * Find the encoding option of a regular expression: /n, /u, /e, or /s. Return
 * its letter and set the encoding to the one it names. If there is none,
 * return '\0' and set the encoding to NULL.
 */
static char
pm_regexp_encoding_option(pm_node_flags_t flags, const pm_encoding_t **encoding) {
    if (flags & PM_REGULAR_EXPRESSION_FLAGS_ASCII_8BIT) {
        *encoding = PM_ENCODING_ASCII_8BIT_ENTRY;
        return 'n';
    } else if (flags & PM_REGULAR_EXPRESSION_FLAGS_UTF_8) {
        *encoding = PM_ENCODING_UTF_8_ENTRY;
        return 'u';
    } else if (flags & PM_REGULAR_EXPRESSION_FLAGS_EUC_JP) {
        *encoding = PM_ENCODING_EUC_JP_ENTRY;
        return 'e';
    } else if (flags & PM_REGULAR_EXPRESSION_FLAGS_WINDOWS_31J) {
        *encoding = PM_ENCODING_WINDOWS_31J_ENTRY;
        return 's';
    }

    *encoding = NULL;
    return '\0';
}

/**
 * Check the encoding option against the characters written in the content and
 * return the encoding that the content is read in. On a mismatch, report the
 * error and return the content's encoding.
 *
 * If it has an encoding option like /u, use that encoding, as long as the
 * content has no non-ASCII characters in some other encoding. Otherwise, use
 * the encoding of the content.
 *
 * The option encoding is NULL if the regular expression has no such option.
 */
static const pm_encoding_t *
pm_regexp_check_option(const pm_regexp_t *regexp, char option, const pm_encoding_t *option_encoding) {
    const pm_encoding_t *content = regexp->encoding;
    if (option_encoding == NULL) return content;
    if (content == option_encoding || !pm_regexp_non_ascii_p(regexp)) return option_encoding;

    pm_parser_t *parser = regexp->parser;
    pm_diagnostic_list_append_byte_slice(
        &parser->metadata_arena,
        &parser->error_list,
        regexp->location.start,
        regexp->location.length,
        PM_ERR_REGEXP_ENCODING_OPTION_MISMATCH,
        (uint8_t) option,
        pm_encoding_string(regexp->encoding)
    );
    return content;
}

/**
 * Return the encoding of a regular expression that Naraku decided, given the
 * encoding that its pattern was read in.
 */
static const pm_encoding_t *
pm_regexp_naraku_encoding(nk_parse_light_encoding_t decided, const pm_encoding_t *given) {
    switch (decided) {
        case NK_PARSE_LIGHT_ENCODING_NOT_FIXED: return PM_ENCODING_US_ASCII_ENTRY;
        case NK_PARSE_LIGHT_ENCODING_UTF_8: return PM_ENCODING_UTF_8_ENTRY;
        case NK_PARSE_LIGHT_ENCODING_ASCII_8BIT: return PM_ENCODING_ASCII_8BIT_ENTRY;
        default: return given;
    }
}

/**
 * Return the flag that marks the regular expression as being in the encoding
 * that Naraku decided, given the encoding that its pattern was read in. The
 * encoding that its encoding option, or else the source encoding, gives it
 * needs none, nor does an encoding that no flag marks.
 */
static pm_node_flags_t
pm_regexp_encoding_flags(const pm_parser_t *parser, nk_parse_light_encoding_t decided, const pm_encoding_t *read_encoding, const pm_encoding_t *option_encoding) {
    const pm_encoding_t *encoding = pm_regexp_naraku_encoding(decided, read_encoding);

    if (decided == NK_PARSE_LIGHT_ENCODING_GIVEN && encoding == ((option_encoding != NULL) ? option_encoding : parser->encoding)) {
        return 0;
    }

    if (encoding == PM_ENCODING_US_ASCII_ENTRY) return PM_REGULAR_EXPRESSION_FLAGS_FORCED_US_ASCII_ENCODING;
    if (encoding == PM_ENCODING_UTF_8_ENTRY) return PM_REGULAR_EXPRESSION_FLAGS_FORCED_UTF8_ENCODING;
    if (encoding == PM_ENCODING_ASCII_8BIT_ENTRY) return PM_REGULAR_EXPRESSION_FLAGS_FORCED_BINARY_ENCODING;
    return 0;
}

/**
 * Validate a regular expression, in the order that Ruby reads it, which stops
 * at the first of these steps that finds an error:
 *
 * 1. Check its encoding option against the characters written in it.
 * 2. Parse its content by Naraku, in the encoding that it is read in, with its
 *    options. Naraku reads its escapes and comments, and decides its encoding.
 *
 * The content is as the lexer left it, where the escapes that the regular
 * expression engine reads as their text are kept. The offsets map places in the
 * content to places in the source, starting at the given offset, for errors in
 * the pattern. Without them, those errors are reported at the whole regular
 * expression. Returns the flags of the encoding of the regular expression. A
 * literal can be the receiver of =~ directly or through a parenthesized command
 * argument.
 */
static pm_node_flags_t
pm_regexp_validate(const pm_regexp_t *regexp, const pm_regexp_offsets_t *offsets, uint32_t source_start, const pm_node_t *match_receiver) {
    pm_parser_t *parser = regexp->parser;
    pm_node_flags_t flags = regexp->flags;

    const pm_encoding_t *option_encoding;
    char letter = pm_regexp_encoding_option(flags, &option_encoding);

    /* Content joined with the values of strings is read in the encoding that
     * they give it, which /e, /s, and /u fix. /n still requires binary or
     * ASCII. */
    const pm_encoding_t *read_encoding = regexp->encoding;
    if (!regexp->unlexed) {
        read_encoding = pm_regexp_check_option(regexp, letter, option_encoding);
    } else if (letter == 'n' && read_encoding != option_encoding && !pm_regexp_non_ascii_p(regexp)) {
        read_encoding = option_encoding;
    }

    if (letter == 'n' && read_encoding != option_encoding) {
        pm_regexp_error_kind_with_content(regexp, PM_ERR_REGEXP_NON_ESCAPED_MBC);
        return 0;
    }

    pm_regexp_parser_t regexp_parser = {
        .parser = parser,
        .regexp = regexp,
        .start = regexp->source,
        .end = regexp->source + regexp->size,
        .offsets = offsets,
        .source_start = source_start,
        .location = regexp->location
    };

    bool fixed_encoding = letter != '\0' && letter != 'n';
    nk_parse_light_encoding_t decided = pm_regexp_naraku_parse(&regexp_parser, read_encoding, flags, fixed_encoding, letter == 'n', match_receiver != NULL);

    if (match_receiver != NULL && regexp_parser.names.size > 0 &&
        (parser->current.type == PM_TOKEN_EQUAL_TILDE || pm_parser_context_p(parser, PM_CONTEXT_PARENS))) {
        const pm_encoding_t *encoding = pm_regexp_naraku_encoding(decided, read_encoding);

        pm_regexp_match_t *match = PM_ARENA_ALLOC(&parser->scratch_arena, pm_regexp_match_t);
        match->receiver = match_receiver;
        match->size = 0;
        match->captures = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_regexp_capture_t, regexp_parser.names.size);

        for (size_t index = 0; index < regexp_parser.names.size; index++) {
            const pm_regexp_name_t *name = &regexp_parser.names.values[index];

            /* When the regexp and source encodings differ, only ASCII names can become locals. */
            if (encoding != parser->encoding) {
                const pm_string_t string = { .source = name->start, .length = name->length };
                if (!pm_string_ascii_only_p(&string)) continue;
            }

            const uint8_t *bytes = name->start;
            uint32_t start;
            uint32_t end;

            /* The name is at the place where it is written, with its escapes
             * if it has any. */
            start = pm_regexp_source_offset(&regexp_parser, regexp_parser.start + name->written_offset, true);
            end = pm_regexp_source_offset(&regexp_parser, regexp_parser.start + name->written_offset + name->written_length, false);

            /* A name read from escapes is already a copy. */
            if ((uintptr_t) bytes < (uintptr_t) regexp_parser.start || (uintptr_t) (bytes + name->length) > (uintptr_t) regexp_parser.end) {
                match->captures[match->size++] = (pm_regexp_capture_t) { .name = bytes, .length = name->length, .location = { .start = start, .length = end - start } };
                continue;
            }

            /* Joined content is in a temporary buffer. */
            if (offsets == NULL) {
                uint8_t *copy = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, uint8_t, name->length);
                memcpy(copy, bytes, name->length);
                bytes = copy;
            }

            match->captures[match->size++] = (pm_regexp_capture_t) { .name = bytes, .length = name->length, .location = { .start = start, .length = end - start } };
        }

        parser->regexp_match = match;
    }

    return pm_regexp_encoding_flags(parser, decided, read_encoding, option_encoding);
}

/**
 * Parse a regular expression and validate its encoding, returning the flags of
 * its encoding. The offsets are where its content stops lining up with the
 * source.
 */
pm_node_flags_t
pm_regexp_parse(pm_parser_t *parser, pm_regular_expression_node_t *node, const pm_regexp_offsets_t *offsets) {
    const pm_regexp_t regexp = {
        .parser = parser,
        .source = pm_string_source(&node->unescaped),
        .size = pm_string_length(&node->unescaped),
        .encoding = parser->encoding,
        .flags = PM_NODE_FLAGS(node),
        .location = node->base.location,
        .unlexed = false
    };

    return pm_regexp_validate(&regexp, offsets, node->content_loc.start, (const pm_node_t *) node);
}

// ---------------------------------------------------------------------------
// Regular expressions with interpolation
// ---------------------------------------------------------------------------

/**
 * Append the places of a part of a regular expression with interpolation to a
 * list of them, growing the list in the scratch arena.
 */
void
pm_regexp_parts_offsets_append(pm_parser_t *parser, pm_regexp_parts_offsets_t *list, pm_regexp_offsets_t offsets) {
    if (list->values == NULL || list->size == list->capacity) {
        if (PRISM_UNLIKELY(list->values != NULL && list->capacity > SIZE_MAX / 2)) pm_overflow();

        size_t capacity = list->values == NULL ? 4 : list->capacity * 2;
        pm_regexp_offsets_t *grown = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_regexp_offsets_t, capacity);

        if (list->values != NULL) memcpy(grown, list->values, list->size * sizeof(pm_regexp_offsets_t));
        list->values = grown;
        list->capacity = capacity;
    }

    list->values[list->size++] = offsets;
}

/**
 * Return the value of an interpolation that is known while parsing: a string,
 * or an interpolated string whose value is known. Return NULL for any other
 * part of a regular expression.
 */
static const pm_node_t *
pm_regexp_known_value(const pm_node_t *part) {
    if (!PM_NODE_TYPE_P(part, PM_EMBEDDED_STATEMENTS_NODE)) return NULL;

    const pm_node_t *value = pm_statements_node_single_expression_unwrap(((const pm_embedded_statements_node_t *) part)->statements);
    if (value == NULL) return NULL;

    if (PM_NODE_TYPE_P(value, PM_STRING_NODE)) return value;
    if (PM_NODE_TYPE_P(value, PM_INTERPOLATED_STRING_NODE) && PM_NODE_FLAG_P(value, PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE)) return value;
    return NULL;
}

/**
 * Whether an interpolated string whose value is known interpolates a value
 * itself, so that, without /o, a regular expression that interpolates it
 * constructs a fresh regexp each time. Dedenting a heredoc can fold a literal
 * interpolation into its text, which does not count.
 */
static bool
pm_regexp_nested_interpolation_p(const pm_interpolated_string_node_t *node) {
    for (size_t index = 0; index < node->parts.size; index++) {
        const pm_node_t *part = node->parts.nodes[index];

        if (PM_NODE_TYPE_P(part, PM_EMBEDDED_STATEMENTS_NODE)) {
            if (!PM_NODE_FLAG_P(node, PM_INTERPOLATED_STRING_NODE_FLAGS_DEDENTED)) return true;

            const pm_statements_node_t *statements = ((const pm_embedded_statements_node_t *) part)->statements;
            PRISM_ASSERT(pm_statements_node_single_expression_p(statements));
            part = statements->body.nodes[0];
        }

        if (PM_NODE_TYPE_P(part, PM_INTERPOLATED_STRING_NODE) && pm_regexp_nested_interpolation_p((const pm_interpolated_string_node_t *) part)) {
            return true;
        }
    }

    return false;
}

/**
 * The text written in a regular expression with interpolation, as Naraku
 * checks it: the fragments of its pattern between its interpolations.
 */
typedef struct {
    /** The parser that the regular expression is in. */
    pm_parser_t *parser;

    /** The fragments, which the scratch arena owns. */
    nk_fragment_t *fragments;

    /** The location in the source of the text of each fragment. */
    pm_location_t *locations;

    /**
     * Where the text of each fragment stops lining up with the source, as the
     * lexer recorded them.
     */
    const pm_regexp_offsets_t **offsets;

    /** The number of fragments. */
    size_t size;

    /** The encoding that the fragments are read in, which errors quote them in. */
    const pm_encoding_t *encoding;

    /** The flags of the regular expression, which hold its options. */
    pm_node_flags_t flags;

    /** Where the errors about the regular expression as a whole are reported. */
    pm_location_t location;

    /** Number of syntax diagnostics that have quoted a fragment. */
    uint8_t quoted_errors;
} pm_regexp_fragments_t;

/** The places of a fragment whose text lines up with the source throughout. */
static const pm_regexp_offsets_t pm_regexp_offsets_none = { 0 };

/**
 * Append a fragment to the fragments, with the location of its text and the
 * places where its text stops lining up with the source. The flag says whether
 * an interpolation comes before it; otherwise, it goes on from the fragment
 * before it, as the rest of a text that a heredoc splits.
 */
static void
pm_regexp_fragments_append(pm_regexp_fragments_t *fragments, const uint8_t *source, size_t size, pm_location_t location, const pm_regexp_offsets_t *offsets, bool after_interpolation) {
    fragments->locations[fragments->size] = location;
    fragments->offsets[fragments->size] = offsets;
    fragments->fragments[fragments->size++] = (nk_fragment_t) {
        .bytes = source,
        .bytes_len = size,
        .after_interpolation = after_interpolation
    };
}

/**
 * Report an error that Naraku found in the fragments, at its place in the
 * fragment where it begins, with Naraku's message for its code followed by the
 * quoted fragment. The place of an error that runs into the fragments after it
 * is kept within its fragment.
 *
 * An invalid character is reported here only when the fragments are read in
 * another encoding than the source, as an encoding option makes them be.
 * Otherwise, it was reported where it was lexed. Running out of the stack is
 * reported as the parser of the source reports it, once in a parse, at the
 * whole regular expression.
 */
static void
pm_regexp_naraku_fragment_error(void *data, nk_error_t error, size_t fragment_index, size_t offset, size_t length) {
    pm_regexp_fragments_t *fragments = (pm_regexp_fragments_t *) data;
    pm_parser_t *parser = fragments->parser;

    switch (error) {
        case NK_ERR_STACK_LIMIT_EXCEEDED:
            pm_parser_err_stack_exhausted(parser, fragments->location.start, fragments->location.length);
            return;
        case NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN:
            if (fragments->encoding == parser->encoding) return;
            break;
        default:
            break;
    }

    const nk_fragment_t *fragment = &fragments->fragments[fragment_index];
    size_t size = fragment->bytes_len;
    if (offset > size) offset = size;
    if (length > size - offset) length = size - offset;

    const pm_regexp_t regexp = {
        .parser = parser,
        .source = fragment->bytes,
        .size = size,
        .encoding = fragments->encoding,
        .flags = fragments->flags,
        .location = fragments->locations[fragment_index],
        .unlexed = false
    };

    const pm_regexp_offsets_t *offsets = fragments->offsets[fragment_index];
    uint32_t base = regexp.location.start;
    uint32_t start = pm_regexp_offsets_map(offsets, base, (uint32_t) offset);
    uint32_t end = pm_regexp_offsets_map(offsets, base, (uint32_t) (offset + length));

    const char *message = (const char *) nk_prism_error_message(error);
    pm_regexp_pattern_error(&regexp, &fragments->quoted_errors, start, end - start, message, strlen(message));
}

/**
 * Check the fragments by Naraku, read as one pattern with the options of the
 * regular expression, in the encoding that its encoding option fixes, as
 * ASCII-8BIT with no encoding for /n, or else in the source encoding. Naraku
 * reports only the errors of the escapes and of mixed encodings, even across
 * the fragments. Returns whether it found none.
 */
static bool
pm_regexp_fragments_check(pm_regexp_fragments_t *fragments, char option) {
    const nk_prism_fragments_callbacks_t callbacks = {
        .data = fragments,
        .error = pm_regexp_naraku_fragment_error
    };

    nk_parser_options_t options = pm_regexp_naraku_options(fragments->parser, fragments->flags);
    bool fixed_encoding = option != '\0' && option != 'n';
    nk_prism_fragments_result_t result = nk_prism_parse_regexp_fragments(fragments->fragments, fragments->size, fragments->encoding->naraku, options, fixed_encoding, option == 'n', &callbacks);

    return result.error == NK_SUCCESS;
}

/**
 * The pattern that the parts of a regular expression whose value is known join
 * to, along with the encoding that it is read in.
 */
typedef struct {
    /** The parser that the regular expression is in. */
    const pm_parser_t *parser;

    /** The bytes of the pattern. */
    pm_buffer_t buffer;

    /**
     * The encoding of the parts with a byte that is not ASCII, or NULL while
     * there is none.
     */
    const pm_encoding_t *encoding;

    /**
     * The encoding of the first part with a byte that is not ASCII in another
     * encoding than the parts before it, or NULL if there is none.
     */
    const pm_encoding_t *incompatible;
} pm_regexp_joined_t;

/**
 * Join a part, in the given encoding, to the pattern so far. Only a part with a
 * byte that is not ASCII counts toward the encoding of the pattern.
 */
static void
pm_regexp_join(pm_regexp_joined_t *joined, const uint8_t *source, size_t size, const pm_encoding_t *encoding) {
    pm_string_t content;
    pm_string_shared_init(&content, source, source + size);

    if (joined->incompatible == NULL && !pm_string_ascii_only_p(&content)) {
        if (joined->encoding == NULL) {
            joined->encoding = encoding;
        } else if (joined->encoding != encoding) {
            joined->incompatible = encoding;
        }
    }

    pm_buffer_append_string(&joined->buffer, (const char *) source, size);
}

/**
 * Join the value of an interpolation that is known while parsing, as the
 * processed bytes of its strings, each in its own encoding.
 */
static void
pm_regexp_join_value(pm_regexp_joined_t *joined, const pm_node_t *value) {
    switch (PM_NODE_TYPE(value)) {
        case PM_STRING_NODE: {
            const pm_string_node_t *string = (const pm_string_node_t *) value;
            pm_regexp_join(joined, pm_string_source(&string->unescaped), pm_string_length(&string->unescaped), pm_string_node_encoding(string, joined->parser->encoding));
            break;
        }
        case PM_INTERPOLATED_STRING_NODE: {
            const pm_node_list_t *parts = &((const pm_interpolated_string_node_t *) value)->parts;

            for (size_t index = 0; index < parts->size; index++) {
                const pm_node_t *part = parts->nodes[index];

                if (PM_NODE_TYPE_P(part, PM_EMBEDDED_STATEMENTS_NODE)) {
                    const pm_statements_node_t *statements = ((const pm_embedded_statements_node_t *) part)->statements;
                    PRISM_ASSERT(pm_statements_node_single_expression_p(statements));
                    part = statements->body.nodes[0];
                }

                pm_regexp_join_value(joined, part);
            }
            break;
        }
        default:
            PRISM_ASSERT(false && "unexpected part of a string whose value is known");
            break;
    }
}

/**
 * Check the encoding option of a regular expression with interpolation against
 * each part of the text written in it, as that of a regular expression without
 * interpolation is checked against its text. A part with characters that are
 * not ASCII in another encoding than the option is an error at that part.
 * Returns whether there is none.
 */
static bool
pm_regexp_written_text_option_p(pm_parser_t *parser, const pm_interpolated_regular_expression_node_t *node, char option, const pm_encoding_t *option_encoding) {
    if (option_encoding == parser->encoding) return true;

    const pm_node_list_t *parts = &node->parts;
    bool valid = true;

    for (size_t index = 0; index < parts->size; index++) {
        const pm_node_t *part = parts->nodes[index];
        if (!PM_NODE_TYPE_P(part, PM_STRING_NODE)) continue;

        const pm_string_t *unescaped = &((const pm_string_node_t *) part)->unescaped;
        const pm_regexp_t regexp = {
            .parser = parser,
            .source = pm_string_source(unescaped),
            .size = pm_string_length(unescaped),
            .encoding = parser->encoding,
            .flags = PM_NODE_FLAGS(node),
            .location = part->location,
            .unlexed = false
        };

        if (pm_regexp_check_option(&regexp, option, option_encoding) != option_encoding) valid = false;
    }

    return valid;
}

/**
 * Validate a regular expression with interpolation.
 *
 * Without /o, a regular expression that interpolates a string which interpolates
 * a value itself constructs a fresh regexp each time, so it is not a static
 * literal. Then the text written in the regular expression is checked by
 * Naraku, with every interpolation as a cut between its fragments, whether its
 * value is known or not. The values are not checked.
 *
 * Before that, a part of the written text with characters that are not ASCII
 * must be in the encoding of an encoding option, as the text of a regular
 * expression without interpolation must.
 *
 * When the value of the whole regular expression is known while parsing, as
 * that of a static literal is, and the written text has no error, its written
 * text and the processed bytes of its values are joined and validated as one
 * regular expression, whose encoding Naraku decides. It is read in the
 * encoding of the parts with bytes that are not ASCII, which must agree, or
 * else in the encoding of /e, /s, or /u, or else in the source encoding. The
 * written text counts as in that encoding of the option or the source.
 */
void
pm_regexp_parse_interpolated(pm_parser_t *parser, pm_interpolated_regular_expression_node_t *node, const pm_regexp_parts_offsets_t *parts_offsets) {
    const pm_node_list_t *parts = &node->parts;
    PRISM_ASSERT(parts_offsets->size == parts->size);

    for (size_t index = 0; index < parts->size; index++) {
        const pm_node_t *value = pm_regexp_known_value(parts->nodes[index]);

        if (value != NULL && PM_NODE_TYPE_P(value, PM_INTERPOLATED_STRING_NODE) && pm_regexp_nested_interpolation_p((const pm_interpolated_string_node_t *) value)) {
            node->base.flags &= (pm_node_flags_t) ~PM_NODE_FLAG_STATIC_LITERAL;
            break;
        }
    }

    pm_node_flags_t flags = PM_NODE_FLAGS(node);
    const pm_encoding_t *option_encoding;
    char option = pm_regexp_encoding_option(flags, &option_encoding);

    if (option_encoding != NULL && !pm_regexp_written_text_option_p(parser, node, option, option_encoding)) return;

    /* The written text, with a fragment after the last interpolation so that
     * Naraku knows of it. */
    pm_regexp_fragments_t fragments = {
        .parser = parser,
        .fragments = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, nk_fragment_t, parts->size + 1),
        .locations = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_location_t, parts->size + 1),
        .offsets = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, const pm_regexp_offsets_t *, parts->size + 1),
        .size = 0,
        .encoding = (option_encoding != NULL) ? option_encoding : parser->encoding,
        .flags = flags,
        .location = node->base.location,
        .quoted_errors = 0
    };

    bool after_interpolation = false;
    for (size_t index = 0; index < parts->size; index++) {
        const pm_node_t *part = parts->nodes[index];

        if (PM_NODE_TYPE_P(part, PM_STRING_NODE)) {
            const pm_string_t *unescaped = &((const pm_string_node_t *) part)->unescaped;
            pm_regexp_fragments_append(&fragments, pm_string_source(unescaped), pm_string_length(unescaped), part->location, &parts_offsets->values[index], after_interpolation);
            after_interpolation = false;
        } else {
            after_interpolation = true;
        }
    }

    if (fragments.size > 0 && after_interpolation) {
        const pm_location_t end = { .start = PM_LOCATION_END(&parts->nodes[parts->size - 1]->location), .length = 0 };
        pm_regexp_fragments_append(&fragments, NULL, 0, end, &pm_regexp_offsets_none, true);
    }

    if (fragments.size > 0 && !pm_regexp_fragments_check(&fragments, option)) return;
    if (!PM_NODE_FLAG_P(node, PM_NODE_FLAG_STATIC_LITERAL)) return;

    /* A heredoc can split a regexp into several literal tokens. Those can
     * still introduce locals, unlike a regexp with actual interpolation. */
    const pm_node_t *match_receiver = PM_NODE_FLAG_P(node, PM_REGULAR_EXPRESSION_FLAGS_CONTAINS_INTERPOLATION) ? NULL : (const pm_node_t *) node;
    pm_regexp_joined_t joined = { .parser = parser };

    /* The encoding that /e, /s, or /u gives the written text and the values
     * that are ASCII, as when the values are interpolated while running. */
    const pm_encoding_t *base_encoding = (option_encoding != NULL && option != 'n') ? option_encoding : parser->encoding;

    for (size_t index = 0; index < parts->size; index++) {
        const pm_node_t *part = parts->nodes[index];

        if (PM_NODE_TYPE_P(part, PM_STRING_NODE)) {
            const pm_string_t *unescaped = &((const pm_string_node_t *) part)->unescaped;
            pm_regexp_join(&joined, pm_string_source(unescaped), pm_string_length(unescaped), base_encoding);
        } else {
            const pm_node_t *value = pm_regexp_known_value(part);
            PRISM_ASSERT(value != NULL);
            pm_regexp_join_value(&joined, value);
        }
    }

    if (joined.incompatible != NULL) {
        pm_diagnostic_list_append_slice_slice(
            &parser->metadata_arena,
            &parser->error_list,
            node->base.location.start,
            node->base.location.length,
            PM_ERR_REGEXP_INTERPOLATION_ENCODING,
            pm_encoding_string(joined.encoding),
            pm_encoding_string(joined.incompatible)
        );
    } else {
        /* The joined pattern does not line up with the source, so its errors
         * are reported at the whole regular expression. It holds the values of
         * strings, whose characters nothing checked. */
        const pm_regexp_t regexp = {
            .parser = parser,
            .source = (const uint8_t *) pm_buffer_value(&joined.buffer),
            .size = pm_buffer_length(&joined.buffer),
            .encoding = (joined.encoding != NULL) ? joined.encoding : base_encoding,
            .flags = flags,
            .location = node->base.location,
            .unlexed = true
        };

        node->base.flags |= pm_regexp_validate(&regexp, NULL, 0, match_receiver);
    }

    pm_buffer_cleanup(&joined.buffer);
}

/**
 * The switches of the patterns of regular expressions that the
 * regexp_feature_set magic comment can turn on and off, by their names.
 */
static const struct {
    /** The name of the switch. */
    const char *name;

    /** The bit of the switch. */
    uint32_t feature;
} pm_regexp_features[] = {
    { "class_sets", PM_REGEXP_FEATURE_CLASS_SETS },
    { "string_escapes", PM_REGEXP_FEATURE_STRING_ESCAPES },
    { "unicode_consistent", PM_REGEXP_FEATURE_UNICODE_CONSISTENT },
    { "strict_escapes", PM_REGEXP_FEATURE_STRICT_ESCAPES },
    { "grapheme_cluster_boundaries", PM_REGEXP_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES },
    { "strict_assertion_quantifiers", PM_REGEXP_FEATURE_STRICT_ASSERTION_QUANTIFIERS },
    { "character_names", PM_REGEXP_FEATURE_CHARACTER_NAMES },
    { "possessive_intervals", PM_REGEXP_FEATURE_POSSESSIVE_INTERVALS },
    { "strict_class_ranges", PM_REGEXP_FEATURE_STRICT_CLASS_RANGES }
};

/**
 * The presets of the regexp_feature_set magic comment. A version turns on the
 * switches that Ruby of that version has, and none turns on nothing.
 */
static const struct {
    /** The name of the preset. */
    const char *name;

    /** The bits of the switches that the preset turns on. */
    uint32_t features;
} pm_regexp_feature_presets[] = {
    { "none", 0 },
    {
        "4.1",
        PM_REGEXP_FEATURE_CLASS_SETS | PM_REGEXP_FEATURE_STRING_ESCAPES | PM_REGEXP_FEATURE_UNICODE_CONSISTENT |
        PM_REGEXP_FEATURE_STRICT_ESCAPES | PM_REGEXP_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES |
        PM_REGEXP_FEATURE_STRICT_ASSERTION_QUANTIFIERS | PM_REGEXP_FEATURE_CHARACTER_NAMES |
        PM_REGEXP_FEATURE_POSSESSIVE_INTERVALS | PM_REGEXP_FEATURE_STRICT_CLASS_RANGES
    }
};

/**
 * Returns true if the given item of the value of the regexp_feature_set magic
 * comment is the given name, which matches only exactly.
 */
static bool
pm_regexp_feature_name_p(const uint8_t *item, size_t item_length, const char *name) {
    return strlen(name) == item_length && memcmp(item, name, item_length) == 0;
}

/**
 * Read the value of the regexp_feature_set magic comment into the given
 * switches. The value is presets and names of switches separated by commas,
 * applied from left to right: a preset turns on its switches, a name turns on
 * its switch, and a name after a dash turns off its switch. If any item is
 * unknown or empty, this returns false and leaves the switches alone.
 */
bool
pm_regexp_feature_set_read(const uint8_t *value_start, uint32_t value_length, uint32_t *features) {
    const uint8_t *cursor = value_start;
    const uint8_t *end = value_start + value_length;
    uint32_t result = 0;

    while (true) {
        const uint8_t *item_end = pm_memchr(cursor, ',', (size_t) (end - cursor));
        if (item_end == NULL) item_end = end;

        bool off = cursor < item_end && *cursor == '-';
        const uint8_t *name = off ? cursor + 1 : cursor;
        size_t name_length = (size_t) (item_end - name);
        bool found = false;

        for (size_t index = 0; !found && index < sizeof(pm_regexp_features) / sizeof(pm_regexp_features[0]); index++) {
            if (pm_regexp_feature_name_p(name, name_length, pm_regexp_features[index].name)) {
                if (off) {
                    result &= ~pm_regexp_features[index].feature;
                } else {
                    result |= pm_regexp_features[index].feature;
                }
                found = true;
            }
        }

        for (size_t index = 0; !found && !off && index < sizeof(pm_regexp_feature_presets) / sizeof(pm_regexp_feature_presets[0]); index++) {
            if (pm_regexp_feature_name_p(name, name_length, pm_regexp_feature_presets[index].name)) {
                result |= pm_regexp_feature_presets[index].features;
                found = true;
            }
        }

        if (!found) return false;
        if (item_end == end) break;
        cursor = item_end + 1;
    }

    *features = result;
    return true;
}

/**
 * Returns the switches of the patterns of regular expressions that the
 * regexp_feature_set magic comment turns on.
 */
uint32_t
pm_parser_regexp_feature_set(const pm_parser_t *parser) {
    return parser->regexp_feature_set;
}

#endif
