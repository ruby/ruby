#include "psych_parser.h"

#ifndef PSYCH_USE_LIBFYAML

/* The parser API on top of libyaml.  No Ruby in this file. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <yaml.h>

struct psych_parser {
    yaml_parser_t yaml_parser;
    yaml_event_t event;
    psych_read_function_t *read;
    void *read_data;
};

/* The encodings and event types are handed through as they are. */
typedef char psych_encodings_match[
    ((int)YAML_ANY_ENCODING == PSYCH_ANY_ENCODING &&
     (int)YAML_UTF16BE_ENCODING == PSYCH_UTF16BE_ENCODING) ? 1 : -1];
typedef char psych_event_types_match[
    ((int)YAML_NO_EVENT == PSYCH_NO_EVENT &&
     (int)YAML_STREAM_END_EVENT == PSYCH_STREAM_END_EVENT &&
     (int)YAML_DOCUMENT_END_EVENT == PSYCH_DOCUMENT_END_EVENT &&
     (int)YAML_ALIAS_EVENT == PSYCH_ALIAS_EVENT &&
     (int)YAML_SCALAR_EVENT == PSYCH_SCALAR_EVENT &&
     (int)YAML_SEQUENCE_END_EVENT == PSYCH_SEQUENCE_END_EVENT &&
     (int)YAML_MAPPING_END_EVENT == PSYCH_MAPPING_END_EVENT) ? 1 : -1];

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#endif
static void out_of_memory(void)
{
    fputs("psych: libyaml could not allocate memory\n", stderr);
    abort();
}

psych_parser_t *psych_parser_new(void)
{
    psych_parser_t *parser = calloc(1, sizeof(psych_parser_t));

    if (!parser || !yaml_parser_initialize(&parser->yaml_parser)) {
        out_of_memory();
    }
    return parser;
}

void psych_parser_free(psych_parser_t *parser)
{
    yaml_event_delete(&parser->event);
    yaml_parser_delete(&parser->yaml_parser);
    free(parser);
}

static void reset(psych_parser_t *parser, int encoding)
{
    assert(encoding >= PSYCH_ANY_ENCODING && encoding <= PSYCH_UTF16BE_ENCODING);

    yaml_event_delete(&parser->event);
    yaml_parser_delete(&parser->yaml_parser);
    if (!yaml_parser_initialize(&parser->yaml_parser)) {
        out_of_memory();
    }
    yaml_parser_set_encoding(&parser->yaml_parser, (yaml_encoding_t)encoding);
}

int psych_parser_set_string(psych_parser_t *parser, const char *string, size_t length, int encoding)
{
    reset(parser, encoding);
    yaml_parser_set_input_string(&parser->yaml_parser, (const unsigned char *)string, length);

    return PSYCH_INPUT_ACCEPTED;
}

static int read_handler(void *data, unsigned char *buffer, size_t size, size_t *size_read)
{
    psych_parser_t *parser = data;

    *size_read = parser->read(parser->read_data, buffer, size);
    return 1;
}

int psych_parser_set_reader(psych_parser_t *parser, psych_read_function_t *read, void *data, int encoding)
{
    reset(parser, encoding);
    parser->read = read;
    parser->read_data = data;
    yaml_parser_set_input(&parser->yaml_parser, read_handler, parser);

    return PSYCH_INPUT_ACCEPTED;
}

int psych_parser_next_event(psych_parser_t *parser)
{
    yaml_parser_t *yaml_parser = &parser->yaml_parser;

    assert(yaml_parser->read_handler);

    yaml_event_delete(&parser->event);

    if (yaml_parser->error || !yaml_parser_parse(yaml_parser, &parser->event)) {
        if (yaml_parser->error == YAML_MEMORY_ERROR) {
            out_of_memory();
        }
        return PSYCH_SYNTAX_ERROR;
    }

    return (int)parser->event.type;
}

size_t psych_parser_start_line(const psych_parser_t *parser)
{
    return parser->event.start_mark.line;
}

size_t psych_parser_start_column(const psych_parser_t *parser)
{
    return parser->event.start_mark.column;
}

size_t psych_parser_end_line(const psych_parser_t *parser)
{
    return parser->event.end_mark.line;
}

size_t psych_parser_end_column(const psych_parser_t *parser)
{
    return parser->event.end_mark.column;
}

size_t psych_parser_mark_index(const psych_parser_t *parser)
{
    return parser->yaml_parser.mark.index;
}

size_t psych_parser_mark_line(const psych_parser_t *parser)
{
    return parser->yaml_parser.mark.line;
}

size_t psych_parser_mark_column(const psych_parser_t *parser)
{
    return parser->yaml_parser.mark.column;
}

size_t psych_parser_error_line(const psych_parser_t *parser)
{
    return parser->yaml_parser.context_mark.line + 1;
}

size_t psych_parser_error_column(const psych_parser_t *parser)
{
    return parser->yaml_parser.context_mark.column + 1;
}

size_t psych_parser_error_offset(const psych_parser_t *parser)
{
    return parser->yaml_parser.problem_offset;
}

const char *psych_parser_error_problem(const psych_parser_t *parser)
{
    return parser->yaml_parser.problem;
}

const char *psych_parser_error_context(const psych_parser_t *parser)
{
    return parser->yaml_parser.context;
}

/* The event data is a union, so a reader only answers for its own event. */
#define EVENT_DATA(_type, _member) \
    (assert(parser->event.type == (_type)), &parser->event.data._member)

int psych_parser_stream_encoding(const psych_parser_t *parser)
{
    return (int)EVENT_DATA(YAML_STREAM_START_EVENT, stream_start)->encoding;
}

int psych_parser_document_has_version(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->version_directive != NULL;
}

int psych_parser_document_version_major(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->version_directive->major;
}

int psych_parser_document_version_minor(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->version_directive->minor;
}

size_t psych_parser_document_tag_directive_count(const psych_parser_t *parser)
{
    const yaml_tag_directive_t *start = EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->tag_directives.start;
    const yaml_tag_directive_t *end = EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->tag_directives.end;

    return (size_t)(end - start);
}

static const yaml_tag_directive_t *tag_directive(const psych_parser_t *parser, size_t index)
{
    assert(index < psych_parser_document_tag_directive_count(parser));

    return EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->tag_directives.start + index;
}

const char *psych_parser_document_tag_directive_handle(const psych_parser_t *parser, size_t index)
{
    return (const char *)tag_directive(parser, index)->handle;
}

const char *psych_parser_document_tag_directive_prefix(const psych_parser_t *parser, size_t index)
{
    return (const char *)tag_directive(parser, index)->prefix;
}

int psych_parser_document_start_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_DOCUMENT_START_EVENT, document_start)->implicit == 1;
}

int psych_parser_document_end_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_DOCUMENT_END_EVENT, document_end)->implicit == 1;
}

const char *psych_parser_alias_anchor(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_ALIAS_EVENT, alias)->anchor;
}

const char *psych_parser_scalar_value(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_SCALAR_EVENT, scalar)->value;
}

size_t psych_parser_scalar_length(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_SCALAR_EVENT, scalar)->length;
}

const char *psych_parser_scalar_anchor(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_SCALAR_EVENT, scalar)->anchor;
}

const char *psych_parser_scalar_tag(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_SCALAR_EVENT, scalar)->tag;
}

int psych_parser_scalar_plain_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_SCALAR_EVENT, scalar)->plain_implicit != 0;
}

int psych_parser_scalar_quoted_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_SCALAR_EVENT, scalar)->quoted_implicit != 0;
}

int psych_parser_scalar_style(const psych_parser_t *parser)
{
    return (int)EVENT_DATA(YAML_SCALAR_EVENT, scalar)->style;
}

const char *psych_parser_sequence_anchor(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_SEQUENCE_START_EVENT, sequence_start)->anchor;
}

const char *psych_parser_sequence_tag(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_SEQUENCE_START_EVENT, sequence_start)->tag;
}

int psych_parser_sequence_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_SEQUENCE_START_EVENT, sequence_start)->implicit != 0;
}

int psych_parser_sequence_style(const psych_parser_t *parser)
{
    return (int)EVENT_DATA(YAML_SEQUENCE_START_EVENT, sequence_start)->style;
}

const char *psych_parser_mapping_anchor(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_MAPPING_START_EVENT, mapping_start)->anchor;
}

const char *psych_parser_mapping_tag(const psych_parser_t *parser)
{
    return (const char *)EVENT_DATA(YAML_MAPPING_START_EVENT, mapping_start)->tag;
}

int psych_parser_mapping_implicit(const psych_parser_t *parser)
{
    return EVENT_DATA(YAML_MAPPING_START_EVENT, mapping_start)->implicit != 0;
}

int psych_parser_mapping_style(const psych_parser_t *parser)
{
    return (int)EVENT_DATA(YAML_MAPPING_START_EVENT, mapping_start)->style;
}

#endif /* PSYCH_USE_LIBFYAML */
