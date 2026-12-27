#include "psych_emitter.h"

#ifdef PSYCH_USE_LIBFYAML

/*
 * Experimental emitter API on top of libfyaml.  Only compiled when psych is
 * built with --enable-libfyaml.  No Ruby in this file.
 */

#include <stdio.h>
#include <stdlib.h>
#include <libfyaml.h>

struct psych_emitter {
    struct fy_emitter *emit;
    struct fy_emitter_cfg cfg;
    int indent;
    int width;
    psych_write_function_t *write;
    void *write_data;
    const char *problem;
};

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#endif
static void out_of_memory(void)
{
    fputs("psych: libfyaml could not allocate memory\n", stderr);
    abort();
}

psych_emitter_t *psych_emitter_new(void)
{
    psych_emitter_t *e = calloc(1, sizeof(psych_emitter_t));

    if (!e) {
        out_of_memory();
    }
    e->indent = 2;
    e->width = -1;

    return e;
}

void psych_emitter_free(psych_emitter_t *e)
{
    if (e->emit) {
        fy_emitter_destroy(e->emit);
    }
    free(e);
}

/* The return value of write is ignored, as libfyaml has always done here. */
static int emitter_output(struct fy_emitter *emit, enum fy_emitter_write_type type,
        const char *str, int len, void *userdata)
{
    psych_emitter_t *e = userdata;

    e->write(e->write_data, str, (size_t)len);
    return len;
}

static unsigned int build_flags(psych_emitter_t *e)
{
    unsigned int flags = FYECF_MODE_ORIGINAL |
                         FYECF_DOC_START_MARK_AUTO | FYECF_DOC_END_MARK_AUTO;
    int indent = (e->indent >= 1 && e->indent <= 9) ? e->indent : 2;
    flags |= FYECF_INDENT(indent);
    if (e->width <= 0) {
        flags |= FYECF_WIDTH_INF;
    } else {
        flags |= FYECF_WIDTH(e->width > 255 ? 255 : e->width);
    }
    return flags;
}

/* libfyaml takes its options when the emitter is created, so changing one
 * creates it again.  Safe before any event has been emitted. */
static void rebuild_emitter(psych_emitter_t *e)
{
    if (e->emit) {
        fy_emitter_destroy(e->emit);
        e->emit = NULL;
    }
    e->cfg.flags = build_flags(e);
    e->cfg.output = emitter_output;
    e->cfg.userdata = e;
    e->cfg.diag = NULL;
    e->emit = fy_emitter_create(&e->cfg);
    if (!e->emit) {
        out_of_memory();
    }
}

void psych_emitter_set_output(psych_emitter_t *e, psych_write_function_t *write, void *data)
{
    e->write = write;
    e->write_data = data;
    rebuild_emitter(e);
}

int psych_emitter_line_width(const psych_emitter_t *e)
{
    return e->width;
}

void psych_emitter_set_line_width(psych_emitter_t *e, int width)
{
    e->width = width;
    if (e->emit) rebuild_emitter(e);
}

int psych_emitter_indentation(const psych_emitter_t *e)
{
    return e->indent;
}

void psych_emitter_set_indentation(psych_emitter_t *e, int indentation)
{
    e->indent = indentation;
    if (e->emit) rebuild_emitter(e);
}

int psych_emitter_canonical(const psych_emitter_t *e)
{
    return 0;
}

/* libfyaml has no canonical emit mode, so enabling it fails instead of
 * silently producing non-canonical output. */
int psych_emitter_set_canonical(psych_emitter_t *e, int canonical)
{
    if (canonical) {
        e->problem = "canonical output is not supported by the libfyaml backend";
        return 0;
    }
    return 1;
}

static int emit(psych_emitter_t *e, struct fy_event *event)
{
    if (!event) {
        e->problem = "libfyaml: could not create event";
        return 0;
    }
    if (fy_emit_event(e->emit, event) != 0) {
        e->problem = "libfyaml: emit failed";
        return 0;
    }
    return 1;
}

int psych_emitter_stream_start(psych_emitter_t *e, int encoding)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_STREAM_START));
}

int psych_emitter_stream_end(psych_emitter_t *e)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_STREAM_END));
}

int psych_emitter_document_start(psych_emitter_t *e, const int *version,
        const psych_tag_directive_t *tags, size_t tag_count, int implicit)
{
    struct fy_version ver;
    struct fy_tag *tag_storage = NULL;
    const struct fy_tag **tag_ptrs = NULL;
    size_t i;
    int ok;

    if (version) {
        ver.major = version[0];
        ver.minor = version[1];
    }

    if (tag_count > 0) {
        tag_storage = calloc(tag_count, sizeof(struct fy_tag));
        tag_ptrs = calloc(tag_count + 1, sizeof(struct fy_tag *));
        if (!tag_storage || !tag_ptrs) {
            out_of_memory();
        }
        for (i = 0; i < tag_count; i++) {
            tag_storage[i].handle = tags[i].handle;
            tag_storage[i].prefix = tags[i].prefix;
            tag_ptrs[i] = &tag_storage[i];
        }
    }

    ok = emit(e, fy_emit_event_create(e->emit, FYET_DOCUMENT_START,
                implicit, version ? &ver : NULL, tag_ptrs));
    free(tag_storage);
    free(tag_ptrs);

    return ok;
}

int psych_emitter_document_end(psych_emitter_t *e, int implicit)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_DOCUMENT_END, implicit));
}

static enum fy_scalar_style psych_to_fyss(int style, int plain, int quoted)
{
    switch (style) {
        case 1: return FYSS_PLAIN;
        case 2: return FYSS_SINGLE_QUOTED;
        case 3: return FYSS_DOUBLE_QUOTED;
        case 4: return FYSS_LITERAL;
        case 5: return FYSS_FOLDED;
        default:
            /* style ANY: honour psych's plain/quoted hints.  Forcing a plain
             * scalar plain keeps libfyaml from tagging empty scalars (nil) as
             * explicit nulls; the quoted hint keeps number-like strings from
             * being re-typed on reload. */
            if (quoted) return FYSS_DOUBLE_QUOTED;
            if (plain)  return FYSS_PLAIN;
            return FYSS_ANY;
    }
}

static enum fy_node_style psych_to_fyns(int style)
{
    switch (style) {
        case 1:  return FYNS_BLOCK;
        case 2:  return FYNS_FLOW;
        default: return FYNS_ANY;
    }
}

int psych_emitter_scalar(psych_emitter_t *e, const char *value, size_t length,
        const char *anchor, const char *tag, int plain_implicit, int quoted_implicit, int style)
{
    /* libyaml omits the tag when plain_implicit (or quoted_implicit) is set,
     * since the value resolves to that tag on reload.  fy_emit_event_create()
     * has no implicit flag and would always print the tag (e.g. nil as
     * "!<tag:yaml.org,2002:null>"), so drop it here to match. */
    int emit_tag = tag && !plain_implicit && !quoted_implicit;

    return emit(e, fy_emit_event_create(e->emit, FYET_SCALAR,
                psych_to_fyss(style, plain_implicit, quoted_implicit),
                value, length, anchor, emit_tag ? tag : NULL));
}

/* An implicit tag can be omitted, matching libyaml; emitting it anyway would
 * print a redundant (often verbose) tag. */
int psych_emitter_sequence_start(psych_emitter_t *e, const char *anchor,
        const char *tag, int implicit, int style)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_SEQUENCE_START,
                psych_to_fyns(style), anchor, implicit ? NULL : tag));
}

int psych_emitter_sequence_end(psych_emitter_t *e)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_SEQUENCE_END));
}

int psych_emitter_mapping_start(psych_emitter_t *e, const char *anchor,
        const char *tag, int implicit, int style)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_MAPPING_START,
                psych_to_fyns(style), anchor, implicit ? NULL : tag));
}

int psych_emitter_mapping_end(psych_emitter_t *e)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_MAPPING_END));
}

int psych_emitter_alias(psych_emitter_t *e, const char *anchor)
{
    return emit(e, fy_emit_event_create(e->emit, FYET_ALIAS, anchor));
}

const char *psych_emitter_error_problem(const psych_emitter_t *e)
{
    return e->problem;
}

#endif /* PSYCH_USE_LIBFYAML */
