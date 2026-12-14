/**
 * @file naraku/error.h
 * @group errors
 */

#ifndef NARAKU_ERROR_H
#define NARAKU_ERROR_H

#include <naraku/common.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** An error code, whose range tells its category (`nk_error_category_t`). */
typedef enum nk_error {
  NK_SUCCESS = 0,

  // ============================================================================
  //
  // Resources (1..99):
  //
  // ============================================================================

  /** Also when the size overflows `size_t`. */
  NK_ERR_MEMORY_ALLOCATION_FAILED = 1,
  NK_ERR_MATCH_INTERRUPTED = 2,

  // ============================================================================
  //
  // Internal errors (100..199):
  //
  // ============================================================================

  NK_ERR_INTERNAL_ERROR = 100,
  NK_ERR_PARSER_BUG = 101,

  // ============================================================================
  //
  // Misuses of the API (200..299):
  //
  // ============================================================================

  NK_ERR_INVALID_CASE_MAP_LOCALE = 200,
  NK_ERR_INVALID_CASE_FOLD = 201,
  NK_ERR_INVALID_NORMALIZATION_FORM = 202,
  NK_ERR_INVALID_PROGRAM = 203,
  /** The result of a parse that failed, which has no nodes. */
  NK_ERR_INVALID_PARSE_RESULT = 204,

  // ============================================================================
  //
  // Errors of the pattern (300..699):
  //
  // ============================================================================

  /** Also one cut by the end of the pattern. */
  NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN = 300,

  NK_ERR_INCOMPLETE_ESCAPE = 310,
  /** Under `(*strict_escapes)`; otherwise `NK_WARN_UNKNOWN_ESCAPE`. */
  NK_ERR_UNKNOWN_ESCAPE = 312,

  /** The bytes of the escapes are not a character of the encoding (e.g., `\xFF` in UTF-8). */
  NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE = 320,
  /** The bytes of the escapes end in the middle of a character (e.g., `\xED` in UTF-8). */
  NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE = 321,
  NK_ERR_INCOMPLETE_HEX_ESCAPE = 322,
  /** `\M` without `-` and a character after it. */
  NK_ERR_INCOMPLETE_META_ESCAPE = 323,
  /** `\c` without a character after it, or `\C` without `-` and a character. */
  NK_ERR_INCOMPLETE_CONTROL_ESCAPE = 324,
  /** The character after `\M-` is out of ASCII or a control other than the spaces. */
  NK_ERR_INVALID_META_ESCAPE_CODE = 325,
  /** The character after `\c` or `\C-` is out of ASCII or a control other than the spaces. */
  NK_ERR_INVALID_CONTROL_ESCAPE_CODE = 326,
  NK_ERR_DUPLICATE_META_ESCAPE = 327,
  NK_ERR_DUPLICATE_CONTROL_ESCAPE = 328,
  NK_ERR_TOO_LARGE_OCTAL_ESCAPE = 329,

  /** `\u` without four hexadecimal digits or `{` after it. */
  NK_ERR_INCOMPLETE_UNICODE_ESCAPE = 330,
  NK_ERR_EMPTY_CODE_ESCAPE_BRACE = 331,
  NK_ERR_INVALID_CODE_ESCAPE = 332,
  NK_ERR_UNTERMINATED_CODE_ESCAPE = 333,
  /**
   * A pattern whose encoding is not fixed, and that writes no other character out of ASCII, is to be parsed again in
   * UTF-8, as Ruby makes a literal with a Unicode escape one of UTF-8.
   */
  NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING = 334,
  /** E.g., a surrogate in a Unicode encoding. */
  NK_ERR_INVALID_CODE_POINT = 335,
  /** Also a code of more than 8 digits. */
  NK_ERR_CODE_POINT_OUT_OF_RANGE = 336,

  NK_ERR_UNTERMINATED_CHAR_PROP = 340,
  NK_ERR_EMPTY_CHAR_PROP_NAME = 341,
  NK_ERR_INVALID_CHAR_PROP_NAME_IN_PATTERN = 342,
  NK_ERR_UNSUPPORTED_CHAR_PROPERTY_IN_PATTERN = 343,

  NK_ERR_NUMBERS_OUT_OF_ORDER_IN_QUANTIFIER = 350,
  NK_ERR_NOTHING_TO_REPEAT = 351,
  /** Under `(*strict_assertion_quantifiers)`. */
  NK_ERR_QUANTIFIED_ASSERTION = 352,

  NK_ERR_UNMATCHED_CLOSE_PARENTHESIS = 360,
  NK_ERR_UNDEFINED_INLINE_FLAG = 362,
  NK_ERR_UNTERMINATED_GROUP = 363,
  /** A flag that is not boolean is negated (e.g., `(?-d)`). */
  NK_ERR_NON_BOOLEAN_INLINE_FLAG = 366,
  /** The condition of a conditional group is not a number or a name. */
  NK_ERR_INVALID_CONDITION = 367,
  NK_ERR_TOO_MANY_CONDITIONAL_BRANCHES = 368,

  // The groups and the references to them are not told apart.
  /**
   * A name that begins as a number but is not one (e.g., `\k<1x>`), or a
   * number in place of the name of a group (e.g., `(?<1>a)`).
   */
  NK_ERR_INVALID_GROUP_NAME = 370,
  NK_ERR_EMPTY_GROUP_NAME = 371,
  NK_ERR_UNTERMINATED_GROUP_NAME = 373,
  /** A number that cannot refer to a group (e.g., `\k<0>`). */
  NK_ERR_INVALID_GROUP_NUMBER = 374,
  NK_ERR_UNDEFINED_GROUP = 380,
  NK_ERR_NUMBERED_REF_WITH_NAMED_GROUPS = 381,
  NK_ERR_AMBIGUOUS_SUBEXP_CALL = 382,
  /**
   * Calls that may enter a group again at the same position and in the same
   * direction (e.g., `(a|\g<1>)`).
   */
  NK_ERR_RECURSION_AT_SAME_POSITION = 383,

  /** Also one reached through a call. */
  NK_ERR_KEEP_IN_LOOKAROUND = 410,

  /** E.g., `[]a`. */
  NK_ERR_UNTERMINATED_CHAR_CLASS = 420,
  /** An end of a range is not a character (e.g., `[a-\w]`). */
  NK_ERR_INVALID_CHAR_CLASS_RANGE = 421,
  NK_ERR_CHAR_CLASS_RANGE_OUT_OF_ORDER = 422,
  /** `[]` or `[^]` at the end of the pattern. */
  NK_ERR_EMPTY_CHAR_CLASS = 423,
  NK_ERR_EMPTY_CHAR_CLASS_OPERAND = 424,
  /** E.g., `[a--b&&c]` under `(*class_sets)`. */
  NK_ERR_MIXED_CHAR_CLASS_OPERATORS = 425,
  /**
   * A negated set that has strings under `(*class_sets)`, counting the strings
   * that the case folding adds (e.g., `[^ß]` under `i`).
   */
  NK_ERR_COMPLEMENT_OF_STRINGS = 426,
  /** A property of strings without `(*class_sets)`. */
  NK_ERR_CLASS_SETS_REQUIRED = 427,
  /** A named character sequence or a property of strings without `(*string_escapes)`. */
  NK_ERR_STRING_ESCAPES_REQUIRED = 428,

  NK_ERR_EMPTY_POSIX_BRACKET_NAME = 430,
  NK_ERR_INVALID_POSIX_BRACKET_NAME = 431,
  /** A collating element or an equivalence class. */
  NK_ERR_UNSUPPORTED_POSIX_BRACKET = 432,

  NK_ERR_UNTERMINATED_SWITCH = 440,
  /** Also a name of a setting of the implementation that is not ASCII letters, digits and `_`. */
  NK_ERR_UNDEFINED_SWITCH = 441,
  NK_ERR_INVALID_SWITCH_VALUE = 442,
  /** A switch not at the head of the pattern or a group, or an execution setting not at the head of the pattern. */
  NK_ERR_MISPLACED_SWITCH = 443,
  /** A switch written as a setting of the implementation (e.g., `(**class_sets)`), or the reverse. */
  NK_ERR_WRONG_SWITCH_FORM = 445,
  /** `(**no_backtrack)` and `(**must_be_memoizable)` together. The span is the second one. */
  NK_ERR_CONFLICTING_EXECUTION_SETTINGS = 446,
  /** `(**no_backtrack)` on a pattern that needs backtracking. An error of compiling; the span is the whole pattern. */
  NK_ERR_BACKTRACKING_REQUIRED = 447,
  /**
   * `(**must_be_memoizable)` on a pattern for which `Regexp.linear_time?` is not true. An error of compiling; the
   * span is the whole pattern.
   */
  NK_ERR_NOT_MEMOIZABLE = 448,

  NK_ERR_UNTERMINATED_CHAR_NAME = 450,
  NK_ERR_EMPTY_CHAR_NAME = 451,
  NK_ERR_INVALID_CHAR_NAME_IN_PATTERN = 452,
  NK_ERR_CHAR_NAME_NOT_IN_ENCODING_IN_PATTERN = 453,
  /** The charset has no names of characters. */
  NK_ERR_UNSUPPORTED_CHAR_NAME_IN_PATTERN = 454,

  /** E.g., `[\q{ab]`, whose `]` is a character of it. */
  NK_ERR_UNTERMINATED_STRING_DISJUNCTION = 460,
  /** A character type, a property, or another `\q{` in `\q{...}`. */
  NK_ERR_SET_IN_STRING_DISJUNCTION = 461,

  // ============================================================================
  //
  // Limits of the resources exceeded (700..799):
  //
  // ============================================================================

  /** Over `max_interval_bound`. */
  NK_ERR_TOO_LARGE_NUMBER_IN_QUANTIFIER = 700,
  /** More than 65535. */
  NK_ERR_TOO_MANY_CAPTURE_GROUPS = 701,
  /** More than 65535. */
  NK_ERR_TOO_LARGE_CAPTURE_NUMBER = 702,
  /** The level of a back reference does not fit `int32_t`. */
  NK_ERR_TOO_LARGE_CAPTURE_DEPTH = 703,
  NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED = 704,
  NK_ERR_ARENA_SIZE_LIMIT_EXCEEDED = 705,
  /** Over `max_parse_stack_size`. */
  NK_ERR_STACK_LIMIT_EXCEEDED = 706,
  NK_ERR_MATCH_STACK_LIMIT_EXCEEDED = 707,
  /** Only when the memo table keeps all its records. */
  NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED = 708,
  NK_ERR_MATCH_TIMEOUT = 709,
  /** Only with `(**no_backtrack)`. An error of compiling; the span is the whole pattern. */
  NK_ERR_NFA_SIZE_LIMIT_EXCEEDED = 710,
  /**
   * More than 2^24 of one of the parts that the instructions refer to by their indices. An error of compiling; the
   * span is the whole pattern.
   */
  NK_ERR_PROGRAM_TOO_LARGE = 711,

  // ============================================================================
  //
  // Errors of the input (800..899):
  //
  // ============================================================================

  NK_ERR_INVALID_BYTE_SEQUENCE = 800,
  /** The encoding does not have the operation in the mode. */
  NK_ERR_UNSUPPORTED_ENCODING = 801,
  /** A pattern cannot match a string in its encoding, as Ruby's `Encoding::CompatibilityError`. */
  NK_ERR_INCOMPATIBLE_ENCODING = 802,

  NK_ERR_INVALID_CHAR_PROP_NAME = 810,
  /** Also a number that is not a property. */
  NK_ERR_UNSUPPORTED_CHAR_PROPERTY = 811,

  NK_ERR_INVALID_CHAR_NAME = 820,
  NK_ERR_CHAR_NAME_NOT_IN_ENCODING = 821,
} nk_error_t;

/** The categories of the errors. */
typedef enum {
  NK_ERROR_CATEGORY_SUCCESS = 0,
  NK_ERROR_CATEGORY_RESOURCE,
  NK_ERROR_CATEGORY_INTERNAL,
  NK_ERROR_CATEGORY_API_MISUSE,
  NK_ERROR_CATEGORY_PATTERN,
  NK_ERROR_CATEGORY_LIMIT,
  NK_ERROR_CATEGORY_INPUT,
} nk_error_category_t;

/** Returns the category of `err`. */
static inline nk_error_category_t nk_error_category(nk_error_t err) {
  int code = (int)err;
  if (code == 0) {
    return NK_ERROR_CATEGORY_SUCCESS;
  }
  if (code < 100) {
    return NK_ERROR_CATEGORY_RESOURCE;
  }
  if (code < 200) {
    return NK_ERROR_CATEGORY_INTERNAL;
  }
  if (code < 300) {
    return NK_ERROR_CATEGORY_API_MISUSE;
  }
  if (code < 700) {
    return NK_ERROR_CATEGORY_PATTERN;
  }
  if (code < 800) {
    return NK_ERROR_CATEGORY_LIMIT;
  }
  return NK_ERROR_CATEGORY_INPUT;
}

/** A warning code. */
typedef enum nk_warning {
  /** An escape of an ASCII letter or digit that has no meaning, read as the letter itself. */
  NK_WARN_UNKNOWN_ESCAPE,
  NK_WARN_LITERAL_RIGHT_BRACKET_OUTSIDE_CHAR_CLASS,
  /** E.g., `[a-b-c]`. */
  NK_WARN_LITERAL_HYPHEN_IN_CHAR_CLASS,
  /** `]` just after `[` or `[^`. */
  NK_WARN_LITERAL_RIGHT_BRACKET_IN_CHAR_CLASS,
  /** E.g., `[--/]`. */
  NK_WARN_LITERAL_HYPHEN_AT_BEGINNING_OF_CHAR_CLASS,
  /** E.g., `[!--]`. */
  NK_WARN_LITERAL_HYPHEN_AT_END_OF_CHAR_CLASS,
  /** E.g., `(?i--m)`. */
  NK_WARN_REDUNDANT_INLINE_FLAG_MINUS,
  /** E.g., `(?:a+)?` as `a*`. */
  NK_WARN_REDUNDANT_NESTED_QUANTIFIER,
  /** Ignored. */
  NK_WARN_UNKNOWN_IMPLEMENTATION_SETTING,
  /** An item of a character class with characters of an item before it, e.g. `b` of `[a-cb]`. */
  NK_WARN_DUPLICATE_RANGE_IN_CHAR_CLASS,
  /**
   * A complement of a set with strings without `(*class_sets)`, which takes
   * the characters only, e.g. `[^\q{ab|c}]`.
   */
  NK_WARN_NEGATED_CLASS_IGNORES_STRINGS,
} nk_warning_t;

/**
 * Returns the message of `err`.
 * @kikyo return: cstring, nullable
 */
NARAKU_EXPORTED_FUNCTION
const uint8_t* nk_error_message(nk_error_t err);

/**
 * Returns the message of `warning`.
 * @kikyo return: cstring, nullable
 */
NARAKU_EXPORTED_FUNCTION
const uint8_t* nk_warning_message(nk_warning_t warning);

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_ERROR_H
