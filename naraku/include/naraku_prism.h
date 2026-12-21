/**
 * @file naraku_prism.h
 *
 * What prism needs of Naraku: the encodings and the parse of the regexp
 * literals, without the charsets.
 * @group prism
 */

/**
 * @defgroup prism For prism
 * The encodings of prism and the parse of its regexp literals, which link
 * without the charsets and the compiler.
 */

/** @defgroup prism.encodings Encodings for prism */

/** @defgroup prism.regexps Regexp literals */

#ifndef NARAKU_PRISM_H
#define NARAKU_PRISM_H

#include <stdbool.h>
#include <stdint.h>

#include <naraku/common.h>
#include <naraku/error.h>
#include <naraku/parser_options.h>
#include <naraku/regexp_literal.h>
#include <naraku/scheme.h>
#include <naraku/unicode_versions.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @addtogroup prism.encodings @{ */

/**
 * An encoding for prism: the scheme of the encoding of Naraku of the same name.
 * @kikyo opaque
 */
typedef struct {
  nk_scheme_t scheme;
  /** NULL for Unicode. */
  const struct ink_constant_start_set* constant_start;
} nk_prism_encoding_t;

/**
 * Returns whether `code` begins a constant name of Ruby in the version
 * `unicode_version` of Unicode, as `nk_encoding_starts_constant` with the
 * compat charset of the same encoding. A version without data is answered as
 * the newest version of the data not after it, or the oldest.
 */
NARAKU_EXPORTED_FUNCTION
bool nk_prism_encoding_starts_constant(const nk_prism_encoding_t* enc, uint32_t code, uint32_t unicode_version);

/** @} */

/** @addtogroup prism.regexps @{ */

/** The callbacks of `nk_prism_parse_regexp`, as those of `nk_parse_light`. */
typedef struct {
  void* data;
  void (*warning)(void* data, nk_warning_t warning, size_t offset, size_t length);
  void (*named_capture)(
    void* data,
    const uint8_t* name_bytes,
    size_t name_bytes_len,
    size_t name_offset,
    size_t name_length,
    const uint32_t* capture_nums,
    size_t capture_nums_len
  );
  void (*error)(void* data, nk_error_t error, size_t offset, size_t length);
} nk_prism_regexp_callbacks_t;

/** The result of `nk_prism_parse_regexp`, as that of `nk_parse_light`. */
typedef struct {
  nk_error_t error;
  size_t error_offset;
  size_t error_length;
  uint32_t num_capture_groups;
  bool has_named_captures;
  nk_parse_light_encoding_t encoding;
} nk_prism_regexp_result_t;

/** Parses the pattern of a regexp literal as `nk_parse_light` does, in an encoding for prism. */
NARAKU_EXPORTED_FUNCTION
nk_prism_regexp_result_t nk_prism_parse_regexp(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_prism_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_prism_regexp_callbacks_t* callbacks
);

/** The callbacks of `nk_prism_parse_regexp_fragments`, as those of `nk_parse_fragments`. */
typedef struct {
  void* data;
  void (*error)(void* data, nk_error_t error, size_t fragment_index, size_t offset, size_t length);
} nk_prism_fragments_callbacks_t;

/** The result of `nk_prism_parse_regexp_fragments`, as that of `nk_parse_fragments`. */
typedef struct {
  nk_error_t error;
  size_t error_fragment_index;
  size_t error_offset;
  size_t error_length;
} nk_prism_fragments_result_t;

/** Checks the fragments of a regexp literal as `nk_parse_fragments` does, in an encoding for prism. */
NARAKU_EXPORTED_FUNCTION
nk_prism_fragments_result_t nk_prism_parse_regexp_fragments(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  const nk_prism_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_prism_fragments_callbacks_t* callbacks
);

/**
 * Returns the message of an error that `nk_prism_parse_regexp` returns, or NULL
 * for `NK_SUCCESS`.
 * @kikyo return: cstring, nullable
 */
NARAKU_EXPORTED_FUNCTION
const uint8_t* nk_prism_error_message(nk_error_t err);

/** @} */

#include <naraku/prism_encodings.h>

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_PRISM_H
