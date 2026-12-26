#include "psych_parser.h"

#ifdef PSYCH_USE_LIBFYAML

/*
 * The parser API on top of libfyaml.  No Ruby in this file.  Experimental:
 * only compiled when psych is built with --enable-libfyaml.  It reports the
 * same events as the libyaml backend in psych_parser.c.
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <libfyaml.h>

struct psych_parser {
    struct fy_parser *fyp;
    struct fy_event *event;
    size_t mark_line;
    size_t mark_column;
    size_t mark_index;
    psych_read_function_t *read;
    void *read_data;
};

static const struct fy_parse_cfg psych_parse_cfg = {
    /* Keep libfyaml's strict YAML 1.2 flow-indentation checks.  This backend
     * exists to follow the 1.2 spec, so we reject malformed flow indentation
     * (e.g. wrongly indented flow sequences) rather than relaxing to libyaml's
     * 1.1-era leniency with FYPCF_SLOPPY_FLOW_INDENTATION. */
    .flags = FYPCF_QUIET | FYPCF_DEFAULT_VERSION_AUTO,
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#endif
static void out_of_memory(void)
{
    fputs("psych: libfyaml could not allocate memory\n", stderr);
    abort();
}

psych_parser_t *psych_parser_new(void)
{
    psych_parser_t *parser = calloc(1, sizeof(psych_parser_t));

    if (!parser) {
        out_of_memory();
    }
    return parser;
}

static void destroy_parser(psych_parser_t *parser)
{
    if (parser->fyp) {
        if (parser->event) {
            fy_parser_event_free(parser->fyp, parser->event);
        }
        fy_parser_destroy(parser->fyp);
    }
    parser->event = NULL;
    parser->fyp = NULL;
}

void psych_parser_free(psych_parser_t *parser)
{
    destroy_parser(parser);
    free(parser);
}

/* Use a pristine parser for each parse, like fy-tool does.  Reusing a
 * parser across documents via fy_parser_reset() left the default tag
 * handles unset for bare (no "---") tag-led documents. */
static void fresh_parser(psych_parser_t *parser)
{
    struct fy_diag *diag;

    destroy_parser(parser);
    parser->mark_line = parser->mark_column = parser->mark_index = 0;

    parser->fyp = fy_parser_create(&psych_parse_cfg);
    if (!parser->fyp) {
        out_of_memory();
    }

    /* Make the parser's own diagnostic object collect errors instead of
     * printing them to stderr, so the error readers can recover the message.
     * Replacing the diag with a freshly created one crashes libfyaml 0.9.6,
     * so mutate the existing default diag in place. */
    diag = fy_parser_get_diag(parser->fyp);
    if (diag) {
        fy_diag_set_collect_errors(diag, true);
        fy_diag_unref(diag);
    }
}

/* libfyaml only consumes UTF-8. */
int psych_parser_set_string(psych_parser_t *parser, const char *string, size_t length, int encoding)
{
    if (encoding != PSYCH_UTF8_ENCODING) {
        return PSYCH_INPUT_UNSUPPORTED;
    }

    fresh_parser(parser);
    if (fy_parser_set_string(parser->fyp, string, length) != 0) {
        destroy_parser(parser);
        return PSYCH_INPUT_FAILED;
    }

    return PSYCH_INPUT_ACCEPTED;
}

static ssize_t read_callback(void *user, void *buf, size_t count)
{
    psych_parser_t *parser = user;

    return (ssize_t)parser->read(parser->read_data, buf, count);
}

int psych_parser_set_reader(psych_parser_t *parser, psych_read_function_t *read, void *data, int encoding)
{
    /* A UTF-16 stream cannot be fed through the chunked reader because a
     * 2-byte unit may straddle a read boundary.  Any other non-UTF-8 external
     * encoding is left raw and libfyaml will reject it, matching psych's
     * "UTF-8/UTF-16 only" IO contract. */
    if (encoding == PSYCH_UTF16LE_ENCODING || encoding == PSYCH_UTF16BE_ENCODING) {
        return PSYCH_INPUT_UNSUPPORTED;
    }

    fresh_parser(parser);
    parser->read = read;
    parser->read_data = data;
    if (fy_parser_set_input_callback(parser->fyp, parser, read_callback) != 0) {
        destroy_parser(parser);
        return PSYCH_INPUT_FAILED;
    }

    return PSYCH_INPUT_ACCEPTED;
}

static int event_type(enum fy_event_type type)
{
    switch (type) {
        case FYET_STREAM_START:   return PSYCH_STREAM_START_EVENT;
        case FYET_STREAM_END:     return PSYCH_STREAM_END_EVENT;
        case FYET_DOCUMENT_START: return PSYCH_DOCUMENT_START_EVENT;
        case FYET_DOCUMENT_END:   return PSYCH_DOCUMENT_END_EVENT;
        case FYET_ALIAS:          return PSYCH_ALIAS_EVENT;
        case FYET_SCALAR:         return PSYCH_SCALAR_EVENT;
        case FYET_SEQUENCE_START: return PSYCH_SEQUENCE_START_EVENT;
        case FYET_SEQUENCE_END:   return PSYCH_SEQUENCE_END_EVENT;
        case FYET_MAPPING_START:  return PSYCH_MAPPING_START_EVENT;
        case FYET_MAPPING_END:    return PSYCH_MAPPING_END_EVENT;
        default:                  return PSYCH_NO_EVENT;
    }
}

int psych_parser_next_event(psych_parser_t *parser)
{
    const struct fy_mark *start;

    assert(parser->fyp);

    /* Clear the event before parsing: the read function may not return, and
     * must not leave a freed event behind. */
    if (parser->event) {
        fy_parser_event_free(parser->fyp, parser->event);
        parser->event = NULL;
    }
    parser->event = fy_parser_parse(parser->fyp);

    if (!parser->event) {
        return PSYCH_SYNTAX_ERROR;
    }

    start = fy_event_start_mark(parser->event);
    if (start) {
        parser->mark_line = (size_t)start->line;
        parser->mark_column = (size_t)start->column;
        parser->mark_index = start->input_pos;
    }

    return event_type(parser->event->type);
}

size_t psych_parser_start_line(const psych_parser_t *parser)
{
    const struct fy_mark *mark = parser->event ? fy_event_start_mark(parser->event) : NULL;

    return mark ? (size_t)mark->line : 0;
}

size_t psych_parser_start_column(const psych_parser_t *parser)
{
    const struct fy_mark *mark = parser->event ? fy_event_start_mark(parser->event) : NULL;

    return mark ? (size_t)mark->column : 0;
}

size_t psych_parser_end_line(const psych_parser_t *parser)
{
    const struct fy_mark *mark = parser->event ? fy_event_end_mark(parser->event) : NULL;

    return mark ? (size_t)mark->line : 0;
}

size_t psych_parser_end_column(const psych_parser_t *parser)
{
    const struct fy_mark *mark = parser->event ? fy_event_end_mark(parser->event) : NULL;

    return mark ? (size_t)mark->column : 0;
}

size_t psych_parser_mark_index(const psych_parser_t *parser)
{
    return parser->mark_index;
}

size_t psych_parser_mark_line(const psych_parser_t *parser)
{
    return parser->mark_line;
}

size_t psych_parser_mark_column(const psych_parser_t *parser)
{
    return parser->mark_column;
}

/* The parser's diag was switched to collect mode in fresh_parser(), so the
 * first collected error gives us the message and position. */
static struct fy_diag_error *first_error(const psych_parser_t *parser)
{
    struct fy_diag *diag = parser->fyp ? fy_parser_get_diag(parser->fyp) : NULL;
    struct fy_diag_error *error = NULL;

    if (diag) {
        void *iter = NULL;
        error = fy_diag_errors_iterate(diag, &iter);
        fy_diag_unref(diag);
    }
    return error;
}

size_t psych_parser_error_line(const psych_parser_t *parser)
{
    struct fy_diag_error *error = first_error(parser);

    return error && error->line >= 0 ? (size_t)error->line : parser->mark_line;
}

size_t psych_parser_error_column(const psych_parser_t *parser)
{
    struct fy_diag_error *error = first_error(parser);

    return error && error->column >= 0 ? (size_t)error->column : parser->mark_column;
}

size_t psych_parser_error_offset(const psych_parser_t *parser)
{
    return parser->mark_index;
}

const char *psych_parser_error_problem(const psych_parser_t *parser)
{
    struct fy_diag_error *error = first_error(parser);

    return error && error->msg ? error->msg : "could not parse YAML";
}

const char *psych_parser_error_context(const psych_parser_t *parser)
{
    (void)parser;
    return NULL;
}

/* The event data is a union, so a reader only answers for its own event. */
#define EVENT(_type) \
    (assert(parser->event && parser->event->type == (_type)), parser->event)

/* libyaml's style numbers, which the Ruby layer knows. */
static int scalar_style(enum fy_scalar_style style)
{
    switch (style) {
        case FYSS_PLAIN:         return 1;
        case FYSS_SINGLE_QUOTED: return 2;
        case FYSS_DOUBLE_QUOTED: return 3;
        case FYSS_LITERAL:       return 4;
        case FYSS_FOLDED:        return 5;
        default:                 return 0; /* FYSS_ANY */
    }
}

static int node_style(enum fy_node_style style)
{
    switch (style) {
        case FYNS_FLOW:  return 2;
        case FYNS_BLOCK: return 1;
        default:         return 0; /* FYNS_ANY */
    }
}

static const char *token_text(struct fy_token *token)
{
    return token ? fy_token_get_text0(token) : NULL;
}

int psych_parser_stream_encoding(const psych_parser_t *parser)
{
    (void)EVENT(FYET_STREAM_START);
    return PSYCH_UTF8_ENCODING;
}

static const struct fy_version *explicit_version(const psych_parser_t *parser)
{
    struct fy_document_state *state = EVENT(FYET_DOCUMENT_START)->document_start.document_state;

    if (state && fy_document_state_version_explicit(state)) {
        return fy_document_state_version(state);
    }
    return NULL;
}

int psych_parser_document_has_version(const psych_parser_t *parser)
{
    return explicit_version(parser) != NULL;
}

int psych_parser_document_version_major(const psych_parser_t *parser)
{
    return explicit_version(parser)->major;
}

int psych_parser_document_version_minor(const psych_parser_t *parser)
{
    return explicit_version(parser)->minor;
}

/* Returns the explicit tag directive at index, or NULL past the last one, so
 * the count is the first index that has none. */
static const struct fy_tag *tag_directive(const psych_parser_t *parser, size_t index)
{
    struct fy_document_state *state = EVENT(FYET_DOCUMENT_START)->document_start.document_state;
    void *iter = NULL;
    const struct fy_tag *tag;

    if (!state || !fy_document_state_tags_explicit(state)) {
        return NULL;
    }

    while ((tag = fy_document_state_tag_directive_iterate(state, &iter)) != NULL) {
        /* skip the implicit defaults ("!", "!!" and the empty primary
         * handle libfyaml reports) */
        if (!tag->handle || tag->handle[0] == '\0') {
            continue;
        }
        if (tag->prefix) {
            if ((strcmp(tag->handle, "!") == 0 && strcmp(tag->prefix, "!") == 0) ||
                (strcmp(tag->handle, "!!") == 0 &&
                 strcmp(tag->prefix, "tag:yaml.org,2002:") == 0)) {
                continue;
            }
        }
        if (index-- == 0) {
            return tag;
        }
    }
    return NULL;
}

size_t psych_parser_document_tag_directive_count(const psych_parser_t *parser)
{
    size_t count = 0;

    while (tag_directive(parser, count)) {
        count++;
    }
    return count;
}

const char *psych_parser_document_tag_directive_handle(const psych_parser_t *parser, size_t index)
{
    const struct fy_tag *tag = tag_directive(parser, index);

    assert(tag);
    return tag->handle;
}

const char *psych_parser_document_tag_directive_prefix(const psych_parser_t *parser, size_t index)
{
    const struct fy_tag *tag = tag_directive(parser, index);

    assert(tag);
    return tag->prefix;
}

int psych_parser_document_start_implicit(const psych_parser_t *parser)
{
    return EVENT(FYET_DOCUMENT_START)->document_start.implicit;
}

int psych_parser_document_end_implicit(const psych_parser_t *parser)
{
    return EVENT(FYET_DOCUMENT_END)->document_end.implicit;
}

const char *psych_parser_alias_anchor(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_ALIAS)->alias.anchor);
}

const char *psych_parser_scalar_value(const psych_parser_t *parser)
{
    struct fy_token *token = EVENT(FYET_SCALAR)->scalar.value;
    size_t length = 0;
    const char *text = token ? fy_token_get_text(token, &length) : NULL;

    return text ? text : "";
}

size_t psych_parser_scalar_length(const psych_parser_t *parser)
{
    struct fy_token *token = EVENT(FYET_SCALAR)->scalar.value;
    size_t length = 0;
    const char *text = token ? fy_token_get_text(token, &length) : NULL;

    return text ? length : 0;
}

const char *psych_parser_scalar_anchor(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_SCALAR)->scalar.anchor);
}

const char *psych_parser_scalar_tag(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_SCALAR)->scalar.tag);
}

/* libfyaml does not expose libyaml's plain_implicit / quoted_implicit pair, so
 * reconstruct them from the explicit tag presence and the scalar style,
 * matching libyaml:
 *   plain, untagged   -> (plain=1, quoted=0)
 *   quoted, untagged  -> (plain=0, quoted=1)
 *   tagged            -> (plain=0, quoted=0) */
int psych_parser_scalar_plain_implicit(const psych_parser_t *parser)
{
    struct fy_event *event = EVENT(FYET_SCALAR);

    return !event->scalar.tag && fy_token_scalar_style(event->scalar.value) == FYSS_PLAIN;
}

int psych_parser_scalar_quoted_implicit(const psych_parser_t *parser)
{
    struct fy_event *event = EVENT(FYET_SCALAR);

    return !event->scalar.tag && fy_token_scalar_style(event->scalar.value) != FYSS_PLAIN;
}

int psych_parser_scalar_style(const psych_parser_t *parser)
{
    return scalar_style(fy_token_scalar_style(EVENT(FYET_SCALAR)->scalar.value));
}

const char *psych_parser_sequence_anchor(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_SEQUENCE_START)->sequence_start.anchor);
}

const char *psych_parser_sequence_tag(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_SEQUENCE_START)->sequence_start.tag);
}

int psych_parser_sequence_implicit(const psych_parser_t *parser)
{
    return EVENT(FYET_SEQUENCE_START)->sequence_start.tag == NULL;
}

int psych_parser_sequence_style(const psych_parser_t *parser)
{
    return node_style(fy_event_get_node_style(EVENT(FYET_SEQUENCE_START)));
}

const char *psych_parser_mapping_anchor(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_MAPPING_START)->mapping_start.anchor);
}

const char *psych_parser_mapping_tag(const psych_parser_t *parser)
{
    return token_text(EVENT(FYET_MAPPING_START)->mapping_start.tag);
}

int psych_parser_mapping_implicit(const psych_parser_t *parser)
{
    return EVENT(FYET_MAPPING_START)->mapping_start.tag == NULL;
}

int psych_parser_mapping_style(const psych_parser_t *parser)
{
    return node_style(fy_event_get_node_style(EVENT(FYET_MAPPING_START)));
}

#endif /* PSYCH_USE_LIBFYAML */
