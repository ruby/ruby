#ifndef PSYCH_EMITTER_H
#define PSYCH_EMITTER_H

#include <stddef.h>

/*
 * The emitter API.  Nothing here knows about Ruby: it takes plain C types, and
 * is implemented once per YAML library (psych_emitter.c for libyaml,
 * psych_emitter_fy.c for libfyaml).  psych_emitter_binding.c exposes it to
 * Ruby.
 *
 * Each event function emits one event and returns nonzero on success.  On
 * failure psych_emitter_error_problem says what went wrong.  Strings are
 * UTF-8, and anchors and tags are NULL when the event has none.
 */

typedef struct psych_emitter psych_emitter_t;

typedef struct {
    const char *handle;
    const char *prefix;
} psych_tag_directive_t;

/* Writes size bytes from buffer and returns nonzero on success.  The library
 * calls it whenever it flushes, which may be in the middle of any event. */
typedef int psych_write_function_t(void *data, const char *buffer, size_t size);

/* Running out of memory aborts the process. */
psych_emitter_t *psych_emitter_new(void);
void psych_emitter_free(psych_emitter_t *emitter);

/* Must be called before the first event. */
void psych_emitter_set_output(psych_emitter_t *emitter, psych_write_function_t *write, void *data);

int psych_emitter_line_width(const psych_emitter_t *emitter);
void psych_emitter_set_line_width(psych_emitter_t *emitter, int width);
int psych_emitter_indentation(const psych_emitter_t *emitter);
void psych_emitter_set_indentation(psych_emitter_t *emitter, int indentation);
int psych_emitter_canonical(const psych_emitter_t *emitter);
/* Fails when the library has no canonical mode and canonical is set. */
int psych_emitter_set_canonical(psych_emitter_t *emitter, int canonical);

/* The encoding is an enum psych_encoding from psych_parser.h. */
int psych_emitter_stream_start(psych_emitter_t *emitter, int encoding);
int psych_emitter_stream_end(psych_emitter_t *emitter);

/* version is NULL for no version directive, or the major and minor numbers. */
int psych_emitter_document_start(psych_emitter_t *emitter, const int *version,
        const psych_tag_directive_t *tags, size_t tag_count, int implicit);
int psych_emitter_document_end(psych_emitter_t *emitter, int implicit);

/* The value may hold NUL bytes, so it comes with a length.  Styles are the
 * numbers of Psych::Nodes::Scalar, Sequence and Mapping. */
int psych_emitter_scalar(psych_emitter_t *emitter, const char *value, size_t length,
        const char *anchor, const char *tag, int plain_implicit, int quoted_implicit, int style);
int psych_emitter_sequence_start(psych_emitter_t *emitter, const char *anchor,
        const char *tag, int implicit, int style);
int psych_emitter_sequence_end(psych_emitter_t *emitter);
int psych_emitter_mapping_start(psych_emitter_t *emitter, const char *anchor,
        const char *tag, int implicit, int style);
int psych_emitter_mapping_end(psych_emitter_t *emitter);
/* The anchor may not be NULL. */
int psych_emitter_alias(psych_emitter_t *emitter, const char *anchor);

const char *psych_emitter_error_problem(const psych_emitter_t *emitter);

void Init_psych_emitter(void);

#endif
