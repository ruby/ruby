/**
 * @file naraku.h
 *
 * The switches of the patterns of regular expressions that the
 * regexp_feature_set magic comment turns on, in the build of prism with Naraku
 * (PRISM_BUILD_NARAKU).
 */
#ifndef PRISM_NARAKU_H
#define PRISM_NARAKU_H

#ifdef PRISM_BUILD_NARAKU

#include "prism/compiler/nonnull.h"

#include "prism/parser.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The switches of the patterns of regular expressions that the
 * regexp_feature_set magic comment turns on, one bit for each. A switch works
 * as if every pattern of the file began with it.
 */
typedef enum {
    /** As `(*class_sets)`. */
    PM_REGEXP_FEATURE_CLASS_SETS = 1 << 0,

    /** As `(*string_escapes)`. */
    PM_REGEXP_FEATURE_STRING_ESCAPES = 1 << 1,

    /** As `(*unicode_consistent)`. */
    PM_REGEXP_FEATURE_UNICODE_CONSISTENT = 1 << 2,

    /** As `(*strict_escapes)`. */
    PM_REGEXP_FEATURE_STRICT_ESCAPES = 1 << 3,

    /** As `(*grapheme_cluster_boundaries)`. */
    PM_REGEXP_FEATURE_GRAPHEME_CLUSTER_BOUNDARIES = 1 << 4,

    /** As `(*strict_assertion_quantifiers)`. */
    PM_REGEXP_FEATURE_STRICT_ASSERTION_QUANTIFIERS = 1 << 5,

    /** As `(*character_names)`. */
    PM_REGEXP_FEATURE_CHARACTER_NAMES = 1 << 6,

    /** As `(*possessive_intervals)`. */
    PM_REGEXP_FEATURE_POSSESSIVE_INTERVALS = 1 << 7,

    /** As `(*strict_class_ranges)`. */
    PM_REGEXP_FEATURE_STRICT_CLASS_RANGES = 1 << 8
} pm_regexp_feature_t;

/**
 * Returns the switches of the patterns of regular expressions that the
 * regexp_feature_set magic comment of the source turns on. They are none if
 * the source has no valid such comment before its first token.
 *
 * @param parser the parser whose switches of the patterns we want to get
 * @returns the switches, as the bits of pm_regexp_feature_t
 */
PRISM_EXPORTED_FUNCTION uint32_t pm_parser_regexp_feature_set(const pm_parser_t *parser) PRISM_NONNULL(1);

#ifdef __cplusplus
}
#endif

#endif

#endif
