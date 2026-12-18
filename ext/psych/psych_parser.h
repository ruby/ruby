#ifndef PSYCH_PARSER_H
#define PSYCH_PARSER_H

#include <stddef.h>

/*
 * The parser API.  Nothing here knows about Ruby: it takes and returns plain C
 * types, and is implemented once per YAML library (psych_parser.c for libyaml,
 * psych_parser_fy.c for libfyaml).  psych_parser_binding.c exposes it to Ruby.
 *
 * The parser is a cursor.  psych_parser_next_event moves it to the next event,
 * which stays current, along with every pointer read from it, until the
 * following call.  A reader named after a kind of event may only be called
 * while the cursor is on that kind of event.
 */

typedef struct psych_parser psych_parser_t;

enum psych_encoding {
    PSYCH_ANY_ENCODING,
    PSYCH_UTF8_ENCODING,
    PSYCH_UTF16LE_ENCODING,
    PSYCH_UTF16BE_ENCODING
};

enum psych_event_type {
    PSYCH_SYNTAX_ERROR = -1,
    PSYCH_NO_EVENT,
    PSYCH_STREAM_START_EVENT,
    PSYCH_STREAM_END_EVENT,
    PSYCH_DOCUMENT_START_EVENT,
    PSYCH_DOCUMENT_END_EVENT,
    PSYCH_ALIAS_EVENT,
    PSYCH_SCALAR_EVENT,
    PSYCH_SEQUENCE_START_EVENT,
    PSYCH_SEQUENCE_END_EVENT,
    PSYCH_MAPPING_START_EVENT,
    PSYCH_MAPPING_END_EVENT
};

enum psych_input_status {
    PSYCH_INPUT_FAILED = -1,
    /* The library cannot read that encoding. */
    PSYCH_INPUT_UNSUPPORTED,
    PSYCH_INPUT_ACCEPTED
};

/* Copies up to size bytes into buffer and returns how many, 0 at the end of
 * the input. */
typedef size_t psych_read_function_t(void *data, void *buffer, size_t size);

/* Running out of memory aborts the process. */
psych_parser_t *psych_parser_new(void);
void psych_parser_free(psych_parser_t *parser);

/* The parser reads from string, which must stay where it is and unchanged
 * until the input is set again or the parser is freed. */
int psych_parser_set_string(psych_parser_t *parser, const char *string, size_t length, int encoding);
int psych_parser_set_reader(psych_parser_t *parser, psych_read_function_t *read, void *data, int encoding);

/* Returns an enum psych_event_type. */
int psych_parser_next_event(psych_parser_t *parser);

size_t psych_parser_start_line(const psych_parser_t *parser);
size_t psych_parser_start_column(const psych_parser_t *parser);
size_t psych_parser_end_line(const psych_parser_t *parser);
size_t psych_parser_end_column(const psych_parser_t *parser);

size_t psych_parser_mark_index(const psych_parser_t *parser);
size_t psych_parser_mark_line(const psych_parser_t *parser);
size_t psych_parser_mark_column(const psych_parser_t *parser);

/* After PSYCH_SYNTAX_ERROR.  The context may be NULL. */
size_t psych_parser_error_line(const psych_parser_t *parser);
size_t psych_parser_error_column(const psych_parser_t *parser);
size_t psych_parser_error_offset(const psych_parser_t *parser);
const char *psych_parser_error_problem(const psych_parser_t *parser);
const char *psych_parser_error_context(const psych_parser_t *parser);

int psych_parser_stream_encoding(const psych_parser_t *parser);

int psych_parser_document_has_version(const psych_parser_t *parser);
int psych_parser_document_version_major(const psych_parser_t *parser);
int psych_parser_document_version_minor(const psych_parser_t *parser);
size_t psych_parser_document_tag_directive_count(const psych_parser_t *parser);
const char *psych_parser_document_tag_directive_handle(const psych_parser_t *parser, size_t index);
const char *psych_parser_document_tag_directive_prefix(const psych_parser_t *parser, size_t index);
int psych_parser_document_start_implicit(const psych_parser_t *parser);
int psych_parser_document_end_implicit(const psych_parser_t *parser);

/* Anchors and tags are NULL when the event has none. */
const char *psych_parser_alias_anchor(const psych_parser_t *parser);

/* The value may hold NUL bytes, so it comes with a length. */
const char *psych_parser_scalar_value(const psych_parser_t *parser);
size_t psych_parser_scalar_length(const psych_parser_t *parser);
const char *psych_parser_scalar_anchor(const psych_parser_t *parser);
const char *psych_parser_scalar_tag(const psych_parser_t *parser);
int psych_parser_scalar_plain_implicit(const psych_parser_t *parser);
int psych_parser_scalar_quoted_implicit(const psych_parser_t *parser);
int psych_parser_scalar_style(const psych_parser_t *parser);

const char *psych_parser_sequence_anchor(const psych_parser_t *parser);
const char *psych_parser_sequence_tag(const psych_parser_t *parser);
int psych_parser_sequence_implicit(const psych_parser_t *parser);
int psych_parser_sequence_style(const psych_parser_t *parser);

const char *psych_parser_mapping_anchor(const psych_parser_t *parser);
const char *psych_parser_mapping_tag(const psych_parser_t *parser);
int psych_parser_mapping_implicit(const psych_parser_t *parser);
int psych_parser_mapping_style(const psych_parser_t *parser);

void Init_psych_parser(void);

#endif
