/**
 * @file naraku/parser_options.h
 * @group parse
 */

#ifndef NARAKU_PARSER_OPTIONS_H
#define NARAKU_PARSER_OPTIONS_H

#include <naraku/case_fold.h>
#include <naraku/common.h>
#include <naraku/limits.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Structure representing the options for a regex parser. */
typedef struct {
  bool extended_mode;
  bool ignore_case;
  bool dot_allows_newline;
  bool char_type_is_ascii_only;
  bool posix_bracket_is_ascii_only;

  // The switches, as if the pattern began with them.
  bool class_sets;
  bool string_escapes;
  bool unicode_consistent;
  bool strict_escapes;
  bool grapheme_cluster_boundaries;
  bool strict_assertion_quantifiers;
  bool character_names;
  bool possessive_intervals;
  bool strict_class_ranges;
  nk_case_fold_t case_fold;

  nk_pattern_limits_t limits;

  // The address from which `limits.max_parse_stack_size` counts, or 0 for where parsing begins.
  uintptr_t stack_base;
} nk_parser_options_t;

/**
 * @memberof nk_parser_options_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_parser_options_t nk_parser_options_default(void) {
  return (nk_parser_options_t){
    .extended_mode = false,
    .ignore_case = false,
    .dot_allows_newline = false,
    .char_type_is_ascii_only = true,
    .posix_bracket_is_ascii_only = false,
    .class_sets = false,
    .string_escapes = false,
    .unicode_consistent = false,
    .strict_escapes = false,
    .grapheme_cluster_boundaries = false,
    .strict_assertion_quantifiers = false,
    .character_names = false,
    .possessive_intervals = false,
    .strict_class_ranges = false,
    .case_fold = {NK_CASE_FOLD_FULL, NK_CASE_FOLD_LOCALE_NONE},
    .limits = nk_pattern_limits_default(),
    .stack_base = 0,
  };
}

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_PARSER_OPTIONS_H
