/**
 * @file naraku/internal/lex.h
 */

#ifndef NARAKU_INTERNAL_LEX_H
#define NARAKU_INTERNAL_LEX_H

#include <naraku/syntax.h>
#include <naraku/internal/syntax.h>

#define INK_MAX_CAPTURE_NUM 65535u

typedef enum {
  TK_END,
  TK_LITERAL,
  TK_CODE,
  TK_CHAR_CLASS_OPEN,
  TK_CHAR_PROP,
  TK_CHAR_NAME,
  TK_CHAR_TYPE,
  TK_DOT,
  TK_NEWLINE,
  TK_GRAPHEME_CLUSTER,
  TK_KEEP,
  TK_BACK_REF,
  TK_CALL,
  TK_ASSERTION,
  TK_GROUP_OPEN,
  TK_FLAG_GROUP_OPEN,
  TK_INLINE_FLAGS,
  TK_SWITCH,
  TK_NAMED_GROUP_OPEN,
  TK_LOOKAROUND_OPEN,
  TK_ATOMIC_OPEN,
  TK_ABSENCE_OPEN,
  TK_CONDITIONAL_OPEN,
  TK_GROUP_CLOSE,
  TK_QUANTIFIER,
  TK_ALT,

  TK_CHAR_CLASS_LITERAL_CODE,
  TK_CHAR_CLASS_NEGATION,
  TK_CHAR_CLASS_LITERAL_HYPHEN,
  TK_CHAR_CLASS_RANGE_HYPHEN,
  TK_CHAR_CLASS_CLOSE,
  TK_CHAR_CLASS_INTERSECTION,
  TK_CHAR_CLASS_DIFFERENCE,
  TK_CHAR_CLASS_SYMMETRIC_DIFFERENCE,
  TK_POSIX_BRACKET,
  TK_STRING_DISJUNCTION_OPEN,

  TK_STRING_DISJUNCTION_ALT,
  TK_STRING_DISJUNCTION_CLOSE,
} token_type_t;

typedef enum {
  SWITCH_CLASS_SETS,
  SWITCH_STRING_ESCAPES,
  SWITCH_UNICODE_CONSISTENT,
  SWITCH_STRICT_ESCAPES,
  SWITCH_GRAPHEME_CLUSTER_BOUNDARIES,
  SWITCH_STRICT_ASSERTION_QUANTIFIERS,
  SWITCH_CHARACTER_NAMES,
  SWITCH_POSSESSIVE_INTERVALS,
  SWITCH_STRICT_CLASS_RANGES,
  SWITCH_CASE_FOLD,
  SWITCH_CASE_FOLD_LOCALE,
  SWITCH_SETTING,
  SWITCH_UNKNOWN_SETTING,
  // Given up after an error, when the parser recovers from errors.
  SWITCH_UNDEFINED,
} switch_kind_t;

typedef struct {
  token_type_t type;
  const uint8_t* span_bytes;
  const uint8_t* span_bytes_end;
  union {
    struct {
      const uint8_t* bytes;
      const uint8_t* bytes_end;
    } literal;
    struct {
      uint32_t value;
      // Then `value` is no code.
      bool is_given_up;
      const uint8_t* code_bytes;
      const uint8_t* code_bytes_end;
    } code;
    struct {
      bool is_positive;
      nk_char_type_t type;
    } char_type;
    struct {
      bool is_positive;
      ink_pbuf_t name_buf;
      const uint8_t* name_bytes;
      const uint8_t* name_bytes_end;
    } char_prop;
    struct {
      ink_pbuf_t name_buf;
      const uint8_t* name_bytes;
      const uint8_t* name_bytes_end;
    } char_name;
    struct {
      nk_ref_target_kind_t target_kind;
      ink_pbuf_t name_buf;
      uint32_t capture_num;
      bool has_depth;
      int32_t depth;
    } back_ref;
    struct {
      nk_assertion_type_t type;
    } assertion;
    struct {
      uint32_t min;
      bool has_max;
      uint32_t max;
      nk_quantifier_type_t type;
    } quantifier;
    struct {
      bool extended_mode;
      bool ignore_case;
      bool dot_allows_newline;
      bool char_type_is_ascii_only;
      bool posix_bracket_is_ascii_only;
      bool has_flags;
    } flags;
    struct {
      switch_kind_t kind;
      bool is_on;
      nk_case_fold_kind_t case_fold_kind;
      nk_case_fold_locale_t case_fold_locale;
      nk_execution_setting_t setting;
      uint64_t setting_value;  // in nanoseconds for `(*timeout=...)`
    } switch_;
    struct {
      ink_pbuf_t name_buf;
      const uint8_t* name_bytes;  // the name as written, with its escapes
      const uint8_t* name_bytes_end;
    } named_group;
    struct {
      nk_call_target_kind_t target_kind;
      ink_pbuf_t name_buf;
      uint32_t capture_num;
    } call;
    struct {
      bool is_first;
      bool is_last;
    } literal_hyphen;
    struct {
      bool is_positive;
      nk_posix_bracket_t char_class;
    } posix_bracket;
  } data;
} token_t;

typedef enum lex_cc_state {
  CC_STATE_BEGIN,
  CC_STATE_BEGIN_AFTER_NEGATION,
  CC_STATE_WAIT_RANGE_BEGIN,
  CC_STATE_HAS_RANGE_BEGIN,
  CC_STATE_WAIT_RANGE_END,
  CC_STATE_AFTER_LEADING_NESTED_CLASSES,
} lex_cc_state_t;

// As in Onigmo, `-` after nested classes is a character, unless a character is before them.
static inline lex_cc_state_t char_class_state_after_item(
  const ink_parser_t* parser,
  token_type_t item_type,
  bool* hyphen_after_class_is_char,
  bool* is_leading
) {
  if (item_type != TK_CHAR_CLASS_OPEN) {
    *hyphen_after_class_is_char = false;
    *is_leading = false;
    return CC_STATE_HAS_RANGE_BEGIN;
  }
  if (!*hyphen_after_class_is_char || parser->strict_class_ranges) {
    return CC_STATE_HAS_RANGE_BEGIN;
  }
  return *is_leading ? CC_STATE_AFTER_LEADING_NESTED_CLASSES : CC_STATE_WAIT_RANGE_BEGIN;
}

static inline nk_charset_mode_t current_charset_mode(const ink_parser_t* parser) {
  return parser->unicode_consistent ? NK_CHARSET_CONSISTENT : NK_CHARSET_COMPAT;
}

static inline nk_char_settings_t current_char_settings(const ink_parser_t* parser) {
  return (nk_char_settings_t){
    .ignore_case = parser->ignore_case,
    .case_fold = parser->case_fold,
    .charset_mode = current_charset_mode(parser),
  };
}

static inline void set_error_span(ink_parser_t* parser, const uint8_t* error_bytes, const uint8_t* error_bytes_end) {
  parser->error_bytes = error_bytes;
  parser->error_bytes_end = error_bytes_end;
}

static inline void set_error_span_to_current(ink_parser_t* parser, const uint8_t* error_bytes) {
  set_error_span(parser, error_bytes, parser->pattern_bytes);
}

static inline const uint8_t* invalid_char_end(nk_scheme_t scheme, const uint8_t* bytes, const uint8_t* end) {
  size_t len = 1;
  while (len < (size_t)(end - bytes) && nk_scheme_next(scheme, bytes, len + 1).status == NK_CHAR_INCOMPLETE) {
    len++;
  }
  return bytes + len;
}

static inline void set_error_span_to_char_at(ink_parser_t* parser, const uint8_t* bytes) {
  const uint8_t* end = parser->parts == NULL ? parser->pattern_bytes_end : ink_parser_parts_end_of(parser, bytes);
  nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(end - bytes));
  set_error_span(
    parser,
    bytes,
    r.status == NK_CHAR_VALID ? bytes + r.len : invalid_char_end(parser->scheme, bytes, end)
  );
}

// An error in recording the warning is returned at the end of parsing.
static inline void report_warning(
  ink_parser_t* parser,
  nk_warning_t warning,
  const uint8_t* warning_bytes,
  const uint8_t* warning_bytes_end
) {
  size_t offset = ink_parser_offset(parser, warning_bytes);
  nk_error_t err =
    ink_parser_add_warning(parser, warning, offset, ink_parser_offset(parser, warning_bytes_end) - offset);
  if (err != NK_SUCCESS && parser->warnings_error == NK_SUCCESS) {
    parser->warnings_error = err;
  }
}

// Only for an error that keeps the structure of the pattern: a parser that
// recovers goes on as if the construct were right.
static inline nk_error_t recover_from_error(ink_parser_t* parser, nk_error_t err) {
  if (!parser->recovers_errors) {
    return err;
  }
  size_t offset = ink_parser_offset(parser, parser->error_bytes != NULL ? parser->error_bytes : parser->pattern_bytes);
  size_t offset_end = parser->error_bytes_end != NULL ? ink_parser_offset(parser, parser->error_bytes_end) : offset;
  parser->error_bytes = NULL;
  parser->error_bytes_end = NULL;
  return ink_parser_add_error(parser, err, offset, offset_end >= offset ? offset_end - offset : 0);
}

// Memoization needs backtracking, which `(**no_backtrack)` takes away.
#define CONFLICTING_SETTINGS \
  ((uint32_t)NK_EXECUTION_SETTING_NO_BACKTRACK | (uint32_t)NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE)

static inline nk_error_t read_setting_switch(ink_parser_t* parser, const token_t* tok, bool at_pattern_head) {
  nk_error_t err;
  uint32_t setting = (uint32_t)tok->data.switch_.setting;
  nk_execution_setting_t specified = parser->execution_settings.specified;
  if (!at_pattern_head) {
    err = NK_ERR_MISPLACED_SWITCH;
  } else if (tok->data.switch_.kind == SWITCH_UNKNOWN_SETTING) {
    report_warning(parser, NK_WARN_UNKNOWN_IMPLEMENTATION_SETTING, tok->span_bytes, tok->span_bytes_end);
    return NK_SUCCESS;
  } else if (((specified | setting) & CONFLICTING_SETTINGS) == CONFLICTING_SETTINGS) {
    err = NK_ERR_CONFLICTING_EXECUTION_SETTINGS;
  } else {
    ink_parser_write_setting(parser, tok->data.switch_.setting, tok->data.switch_.setting_value);
    return NK_SUCCESS;
  }
  set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
  return recover_from_error(parser, err);
}

typedef enum {
  SIMPLE_QUANTIFIER_NONE,
  SIMPLE_QUANTIFIER_OPTIONAL,
  SIMPLE_QUANTIFIER_STAR,
  SIMPLE_QUANTIFIER_PLUS,
  SIMPLE_QUANTIFIER_RELUCTANT_OPTIONAL,
  SIMPLE_QUANTIFIER_RELUCTANT_STAR,
  SIMPLE_QUANTIFIER_RELUCTANT_PLUS,
} simple_quantifier_t;

// A possessive quantifier is none: it is an atomic group around the greedy one.
static inline simple_quantifier_t
simple_quantifier_of(uint32_t min, bool has_max, uint32_t max, nk_quantifier_type_t type) {
  simple_quantifier_t greedy;
  if (min == 0 && has_max && max == 1) {
    greedy = SIMPLE_QUANTIFIER_OPTIONAL;
  } else if (min == 0 && !has_max) {
    greedy = SIMPLE_QUANTIFIER_STAR;
  } else if (min == 1 && !has_max) {
    greedy = SIMPLE_QUANTIFIER_PLUS;
  } else {
    return SIMPLE_QUANTIFIER_NONE;
  }

  switch (type) {
    case NK_QUANTIFIER_TYPE_GREEDY:
      return greedy;
    case NK_QUANTIFIER_TYPE_RELUCTANT:
      return greedy + (SIMPLE_QUANTIFIER_RELUCTANT_OPTIONAL - SIMPLE_QUANTIFIER_OPTIONAL);
    case NK_QUANTIFIER_TYPE_POSSESSIVE:
      break;
  }
  return SIMPLE_QUANTIFIER_NONE;
}

// The pairs of NOT_REDUNDANT try the matches in an order that no single
// quantifier does: `(?:a+)??` tries the empty string first, then the most `a`s.
static inline void warn_nested_quantifier(ink_parser_t* parser, simple_quantifier_t inner, const token_t* tok) {
  if (inner == SIMPLE_QUANTIFIER_NONE) {
    return;
  }
  nk_quantifier_type_t type = tok->data.quantifier.type;
  simple_quantifier_t outer = simple_quantifier_of(
    tok->data.quantifier.min,
    tok->data.quantifier.has_max,
    tok->data.quantifier.max,
    type == NK_QUANTIFIER_TYPE_POSSESSIVE ? NK_QUANTIFIER_TYPE_GREEDY : type
  );
  if (outer == SIMPLE_QUANTIFIER_NONE) {
    return;
  }

  static const uint8_t NOT_REDUNDANT[] = {
    [SIMPLE_QUANTIFIER_OPTIONAL] = 1u << SIMPLE_QUANTIFIER_RELUCTANT_PLUS,
    [SIMPLE_QUANTIFIER_PLUS] = 1u << SIMPLE_QUANTIFIER_RELUCTANT_OPTIONAL,
    [SIMPLE_QUANTIFIER_RELUCTANT_PLUS] =
      (1u << SIMPLE_QUANTIFIER_OPTIONAL) | (1u << SIMPLE_QUANTIFIER_STAR) | (1u << SIMPLE_QUANTIFIER_PLUS),
  };
  if ((NOT_REDUNDANT[inner] >> outer) & 1u) {
    return;
  }
  report_warning(parser, NK_WARN_REDUNDANT_NESTED_QUANTIFIER, tok->span_bytes, tok->span_bytes_end);
}

/** On an error, the place of the error is set. */
nk_error_t ink_lex(ink_parser_t* parser, token_t* out_token);

/**
 * Passes over the literals that `ink_lex` would read next one by one, each a
 * character of ASCII, and returns whether there were any.
 */
bool ink_lex_skip_literals(ink_parser_t* parser);

/**
 * Extends `tok`, a literal of a character of ASCII, by the literals that
 * `ink_lex` would read next one by one, but the last of them when a token
 * after it may repeat it.
 */
void ink_lex_join_literals(ink_parser_t* parser, token_t* tok);

nk_error_t ink_lex_in_char_class(ink_parser_t* parser, token_t* out_token, lex_cc_state_t state);

/** `TK_END` at the end of the pattern, where the string disjunction is not closed. */
nk_error_t ink_lex_in_string_disjunction(ink_parser_t* parser, token_t* out_token);

/** Only while `parser->code_escape_brace_bytes` is not `NULL`. */
nk_error_t ink_lex_code_in_brace(ink_parser_t* parser, token_t* out_token);

#endif  // NARAKU_INTERNAL_LEX_H
