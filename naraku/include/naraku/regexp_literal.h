/**
 * @file naraku/regexp_literal.h
 * @group parse.fragments
 */

#ifndef NARAKU_REGEXP_LITERAL_H
#define NARAKU_REGEXP_LITERAL_H

#include <naraku/common.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The encoding of a pattern that `nk_parse_light` decides, as `nk_pattern_new` does.
 * @group parse.light
 */
typedef enum {
  /** US-ASCII, to which the encoding is not fixed. */
  NK_PARSE_LIGHT_ENCODING_NOT_FIXED = 0,
  NK_PARSE_LIGHT_ENCODING_GIVEN,
  NK_PARSE_LIGHT_ENCODING_UTF_8,
  NK_PARSE_LIGHT_ENCODING_ASCII_8BIT,
} nk_parse_light_encoding_t;

/** A part of a regexp literal between its interpolations, as it is written. */
typedef struct {
  const uint8_t* bytes;
  size_t bytes_len;
  /** Otherwise, the fragment goes on from the one before it, as the rest of a part split in two. */
  bool after_interpolation;
} nk_fragment_t;

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_REGEXP_LITERAL_H
