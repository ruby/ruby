#include "psych_emitter.h"

#ifndef PSYCH_USE_LIBFYAML

/* The emitter API on top of libyaml.  No Ruby in this file. */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <yaml.h>

/* Encodings and styles are handed through as they are, as in psych_parser.c. */
struct psych_emitter {
    yaml_emitter_t yaml_emitter;
    psych_write_function_t *write;
    void *write_data;
    const char *problem;
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#endif
static void out_of_memory(void)
{
    fputs("psych: libyaml could not allocate memory\n", stderr);
    abort();
}

psych_emitter_t *psych_emitter_new(void)
{
    psych_emitter_t *emitter = calloc(1, sizeof(psych_emitter_t));

    if (!emitter || !yaml_emitter_initialize(&emitter->yaml_emitter)) {
        out_of_memory();
    }
    yaml_emitter_set_unicode(&emitter->yaml_emitter, 1);
    yaml_emitter_set_indent(&emitter->yaml_emitter, 2);

    return emitter;
}

void psych_emitter_free(psych_emitter_t *emitter)
{
    yaml_emitter_delete(&emitter->yaml_emitter);
    free(emitter);
}

static int write_handler(void *data, unsigned char *buffer, size_t size)
{
    psych_emitter_t *emitter = data;

    return emitter->write(emitter->write_data, (const char *)buffer, size);
}

void psych_emitter_set_output(psych_emitter_t *emitter, psych_write_function_t *write, void *data)
{
    emitter->write = write;
    emitter->write_data = data;
    yaml_emitter_set_output(&emitter->yaml_emitter, write_handler, emitter);
}

int psych_emitter_line_width(const psych_emitter_t *emitter)
{
    return emitter->yaml_emitter.best_width;
}

void psych_emitter_set_line_width(psych_emitter_t *emitter, int width)
{
    yaml_emitter_set_width(&emitter->yaml_emitter, width);
}

int psych_emitter_indentation(const psych_emitter_t *emitter)
{
    return emitter->yaml_emitter.best_indent;
}

void psych_emitter_set_indentation(psych_emitter_t *emitter, int indentation)
{
    yaml_emitter_set_indent(&emitter->yaml_emitter, indentation);
}

int psych_emitter_canonical(const psych_emitter_t *emitter)
{
    return emitter->yaml_emitter.canonical != 0;
}

int psych_emitter_set_canonical(psych_emitter_t *emitter, int canonical)
{
    yaml_emitter_set_canonical(&emitter->yaml_emitter, canonical);
    return 1;
}

/* libyaml takes ownership of the event, and frees it on failure too. */
static int emit(psych_emitter_t *emitter, int initialized, yaml_event_t *event, const char *problem)
{
    if (!initialized) {
        emitter->problem = problem;
        return 0;
    }
    if (!yaml_emitter_emit(&emitter->yaml_emitter, event)) {
        if (emitter->yaml_emitter.error == YAML_MEMORY_ERROR) {
            out_of_memory();
        }
        emitter->problem = emitter->yaml_emitter.problem;
        return 0;
    }
    return 1;
}

int psych_emitter_stream_start(psych_emitter_t *emitter, int encoding)
{
    yaml_event_t event;

    return emit(emitter,
            yaml_stream_start_event_initialize(&event, (yaml_encoding_t)encoding),
            &event, "failed to initialize stream start event");
}

int psych_emitter_stream_end(psych_emitter_t *emitter)
{
    yaml_event_t event;

    return emit(emitter, yaml_stream_end_event_initialize(&event),
            &event, "failed to initialize stream end event");
}

int psych_emitter_document_start(psych_emitter_t *emitter, const int *version,
        const psych_tag_directive_t *tags, size_t tag_count, int implicit)
{
    yaml_event_t event;
    yaml_version_directive_t version_directive;
    yaml_tag_directive_t *directives = NULL;
    size_t i;
    int initialized;

    if (version) {
        version_directive.major = version[0];
        version_directive.minor = version[1];
    }

    if (tag_count > 0) {
        directives = calloc(tag_count, sizeof(yaml_tag_directive_t));
        if (!directives) {
            out_of_memory();
        }
        for (i = 0; i < tag_count; i++) {
            directives[i].handle = (yaml_char_t *)tags[i].handle;
            directives[i].prefix = (yaml_char_t *)tags[i].prefix;
        }
    }

    /* The event copies the directives. */
    initialized = yaml_document_start_event_initialize(&event,
            version ? &version_directive : NULL,
            directives, directives ? directives + tag_count : NULL,
            implicit);
    free(directives);

    return emit(emitter, initialized, &event, "failed to initialize document start event");
}

int psych_emitter_document_end(psych_emitter_t *emitter, int implicit)
{
    yaml_event_t event;

    return emit(emitter, yaml_document_end_event_initialize(&event, implicit),
            &event, "failed to initialize document end event");
}

int psych_emitter_scalar(psych_emitter_t *emitter, const char *value, size_t length,
        const char *anchor, const char *tag, int plain_implicit, int quoted_implicit, int style)
{
    yaml_event_t event;

    if (length > INT_MAX) {
        emitter->problem = "scalar is too long for libyaml";
        return 0;
    }

    return emit(emitter,
            yaml_scalar_event_initialize(&event,
                (yaml_char_t *)anchor, (yaml_char_t *)tag,
                (yaml_char_t *)value, (int)length,
                plain_implicit, quoted_implicit, (yaml_scalar_style_t)style),
            &event, "failed to initialize scalar event");
}

int psych_emitter_sequence_start(psych_emitter_t *emitter, const char *anchor,
        const char *tag, int implicit, int style)
{
    yaml_event_t event;

    return emit(emitter,
            yaml_sequence_start_event_initialize(&event,
                (yaml_char_t *)anchor, (yaml_char_t *)tag,
                implicit, (yaml_sequence_style_t)style),
            &event, "failed to initialize sequence start event");
}

int psych_emitter_sequence_end(psych_emitter_t *emitter)
{
    yaml_event_t event;

    return emit(emitter, yaml_sequence_end_event_initialize(&event),
            &event, "failed to initialize sequence end event");
}

int psych_emitter_mapping_start(psych_emitter_t *emitter, const char *anchor,
        const char *tag, int implicit, int style)
{
    yaml_event_t event;

    return emit(emitter,
            yaml_mapping_start_event_initialize(&event,
                (yaml_char_t *)anchor, (yaml_char_t *)tag,
                implicit, (yaml_mapping_style_t)style),
            &event, "failed to initialize mapping start event");
}

int psych_emitter_mapping_end(psych_emitter_t *emitter)
{
    yaml_event_t event;

    return emit(emitter, yaml_mapping_end_event_initialize(&event),
            &event, "failed to initialize mapping end event");
}

int psych_emitter_alias(psych_emitter_t *emitter, const char *anchor)
{
    yaml_event_t event;

    return emit(emitter, yaml_alias_event_initialize(&event, (yaml_char_t *)anchor),
            &event, "failed to initialize alias event");
}

const char *psych_emitter_error_problem(const psych_emitter_t *emitter)
{
    return emitter->problem;
}

#endif /* PSYCH_USE_LIBFYAML */
