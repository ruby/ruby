/**
 * @file naraku/internal/error_messages.h
 *
 * Split so that prism compiles only the messages of the parsers.
 */

#ifndef NARAKU_INTERNAL_ERROR_MESSAGES_H
#define NARAKU_INTERNAL_ERROR_MESSAGES_H

#include <naraku/error.h>

// clang-format off
#define INK_PARSER_ERROR_MESSAGES(X)                                                                          \
  X(NK_ERR_MEMORY_ALLOCATION_FAILED, "memory allocation failed")                                             \
  X(NK_ERR_INTERNAL_ERROR, "BUG: internal error")                                                            \
  X(NK_ERR_PARSER_BUG, "BUG: parser")                                                                        \
  X(NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN, "invalid byte sequence")                                        \
  X(NK_ERR_INCOMPLETE_ESCAPE, "incomplete escape sequence")                                                  \
  X(NK_ERR_UNKNOWN_ESCAPE, "unknown escape sequence")                                                        \
  X(NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE, "invalid escaped byte sequence")                                   \
  X(NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE, "incomplete escaped byte sequence")                             \
  X(NK_ERR_INCOMPLETE_HEX_ESCAPE, "incomplete \\x escape sequence")                                          \
  X(NK_ERR_INCOMPLETE_META_ESCAPE, "incomplete \\M- escape sequence")                                        \
  X(NK_ERR_INCOMPLETE_CONTROL_ESCAPE, "incomplete \\c/\\C- escape sequence")                                 \
  X(NK_ERR_INVALID_META_ESCAPE_CODE, "invalid code in \\M- escape sequence")                                 \
  X(NK_ERR_INVALID_CONTROL_ESCAPE_CODE, "invalid code in \\c/\\C- escape sequence")                          \
  X(NK_ERR_DUPLICATE_META_ESCAPE, "duplicate \\M- escape sequence")                                          \
  X(NK_ERR_DUPLICATE_CONTROL_ESCAPE, "duplicate \\c/\\C- escape sequence")                                   \
  X(NK_ERR_TOO_LARGE_OCTAL_ESCAPE, "too large octal escape sequence")                                        \
  X(NK_ERR_INCOMPLETE_UNICODE_ESCAPE, "incomplete Unicode escape sequence")                                  \
  X(NK_ERR_EMPTY_CODE_ESCAPE_BRACE, "empty braces of escape sequence")                                       \
  X(NK_ERR_INVALID_CODE_ESCAPE, "invalid hexadecimal digit in escape sequence")                              \
  X(NK_ERR_UNTERMINATED_CODE_ESCAPE, "unterminated escape sequence of codes")                                \
  X(NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING, "non-ASCII Unicode escape sequence in non-Unicode encoding")        \
  X(NK_ERR_INVALID_CODE_POINT, "invalid code point")                                                         \
  X(NK_ERR_CODE_POINT_OUT_OF_RANGE, "code point is out of range")                                            \
  X(NK_ERR_UNTERMINATED_CHAR_PROP, "unterminated character property")                                        \
  X(NK_ERR_EMPTY_CHAR_PROP_NAME, "empty character property name")                                            \
  X(NK_ERR_INVALID_CHAR_PROP_NAME_IN_PATTERN, "invalid character property name")                             \
  X(NK_ERR_UNSUPPORTED_CHAR_PROPERTY_IN_PATTERN, "unsupported character property")                           \
  X(NK_ERR_NUMBERS_OUT_OF_ORDER_IN_QUANTIFIER, "numbers in quantifier are out of order")                     \
  X(NK_ERR_NOTHING_TO_REPEAT, "nothing to repeat")                                                           \
  X(NK_ERR_QUANTIFIED_ASSERTION, "an anchor or a look-around cannot be repeated")                            \
  X(NK_ERR_UNMATCHED_CLOSE_PARENTHESIS, "unmatched close parenthesis")                                       \
  X(NK_ERR_UNDEFINED_INLINE_FLAG, "undefined inline flag")                                                   \
  X(NK_ERR_UNTERMINATED_GROUP, "unterminated group")                                                         \
  X(NK_ERR_NON_BOOLEAN_INLINE_FLAG, "inline flag after '-' is not boolean")                                  \
  X(NK_ERR_INVALID_CONDITION, "invalid condition of conditional group")                                      \
  X(NK_ERR_TOO_MANY_CONDITIONAL_BRANCHES, "too many branches in conditional group")                          \
  X(NK_ERR_INVALID_GROUP_NAME, "invalid group name")                                                         \
  X(NK_ERR_EMPTY_GROUP_NAME, "empty group name")                                                             \
  X(NK_ERR_UNTERMINATED_GROUP_NAME, "unterminated group name")                                               \
  X(NK_ERR_INVALID_GROUP_NUMBER, "invalid group number")                                                     \
  X(NK_ERR_UNDEFINED_GROUP, "undefined group")                                                               \
  X(NK_ERR_NUMBERED_REF_WITH_NAMED_GROUPS, "group number in a pattern with named groups")                    \
  X(NK_ERR_AMBIGUOUS_SUBEXP_CALL, "call of a name of more than one group")                                   \
  X(NK_ERR_RECURSION_AT_SAME_POSITION, "recursion may come back to the same position")                       \
  X(NK_ERR_KEEP_IN_LOOKAROUND, "\\K cannot be used in a look-around, even through a call")                   \
  X(NK_ERR_UNTERMINATED_CHAR_CLASS, "unterminated character class")                                          \
  X(NK_ERR_INVALID_CHAR_CLASS_RANGE, "invalid character class range")                                        \
  X(NK_ERR_CHAR_CLASS_RANGE_OUT_OF_ORDER, "character class range out of order")                              \
  X(NK_ERR_EMPTY_CHAR_CLASS, "empty character class")                                                        \
  X(NK_ERR_EMPTY_CHAR_CLASS_OPERAND, "empty operand in character class")                                     \
  X(NK_ERR_MIXED_CHAR_CLASS_OPERATORS, "mixed operators in character class")                                 \
  X(NK_ERR_COMPLEMENT_OF_STRINGS, "negated character class may contain strings")                             \
  X(NK_ERR_CLASS_SETS_REQUIRED, "strings without (*class_sets)")                                             \
  X(NK_ERR_STRING_ESCAPES_REQUIRED, "strings without (*string_escapes)")                                     \
  X(NK_ERR_EMPTY_POSIX_BRACKET_NAME, "empty POSIX bracket name")                                             \
  X(NK_ERR_INVALID_POSIX_BRACKET_NAME, "invalid POSIX bracket name")                                         \
  X(NK_ERR_UNSUPPORTED_POSIX_BRACKET, "unsupported POSIX bracket expression")                                \
  X(NK_ERR_UNTERMINATED_SWITCH, "unterminated switch")                                                       \
  X(NK_ERR_UNDEFINED_SWITCH, "undefined switch")                                                             \
  X(NK_ERR_INVALID_SWITCH_VALUE, "invalid switch value")                                                     \
  X(NK_ERR_MISPLACED_SWITCH,                                                                                 \
    "misplaced switch: a feature switch goes at the head of the pattern or a group; "                        \
    "a limit or a `(**name)` setting only at the head of the whole pattern")                                 \
  X(NK_ERR_WRONG_SWITCH_FORM,                                                                                \
    "switch in the wrong form: `(*name)` for the specification, `(**name)` for the implementation")          \
  X(NK_ERR_CONFLICTING_EXECUTION_SETTINGS,                                                                   \
    "(**no_backtrack) and (**must_be_memoizable) cannot be used together")                                   \
  X(NK_ERR_BACKTRACKING_REQUIRED, "the pattern needs backtracking, which (**no_backtrack) forbids")          \
  X(NK_ERR_NOT_MEMOIZABLE,                                                                                   \
    "the pattern cannot be memoized so that linear_time? is true, as (**must_be_memoizable) requires")       \
  X(NK_ERR_UNTERMINATED_CHAR_NAME, "unterminated character name")                                            \
  X(NK_ERR_EMPTY_CHAR_NAME, "empty character name")                                                          \
  X(NK_ERR_INVALID_CHAR_NAME_IN_PATTERN, "invalid character name")                                           \
  X(NK_ERR_CHAR_NAME_NOT_IN_ENCODING_IN_PATTERN, "character name not in the encoding")                       \
  X(NK_ERR_UNSUPPORTED_CHAR_NAME_IN_PATTERN, "unsupported character name")                                   \
  X(NK_ERR_UNTERMINATED_STRING_DISJUNCTION, "unterminated string disjunction \\q{...}")                      \
  X(NK_ERR_SET_IN_STRING_DISJUNCTION, "escape of a set in string disjunction \\q{...}")                      \
  X(NK_ERR_TOO_LARGE_NUMBER_IN_QUANTIFIER, "number in quantifier is too large")                              \
  X(NK_ERR_TOO_MANY_CAPTURE_GROUPS, "too many capture groups")                                               \
  X(NK_ERR_TOO_LARGE_CAPTURE_NUMBER, "capture number is too large")                                          \
  X(NK_ERR_TOO_LARGE_CAPTURE_DEPTH, "capture depth is too large")                                            \
  X(NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED, "parse depth limit exceeded")                                         \
  X(NK_ERR_ARENA_SIZE_LIMIT_EXCEEDED, "memory limit exceeded")                                               \
  X(NK_ERR_STACK_LIMIT_EXCEEDED, "stack limit exceeded")                                                     \
  X(NK_ERR_NFA_SIZE_LIMIT_EXCEEDED, "NFA size limit exceeded under (**no_backtrack)")                         \
  X(NK_ERR_PROGRAM_TOO_LARGE, "too many strings, sets or other parts of the program")

#define INK_NON_PARSER_ERROR_MESSAGES(X)                                                                     \
  X(NK_ERR_INVALID_CASE_MAP_LOCALE, "invalid locale for this case mapping")                                  \
  X(NK_ERR_INVALID_CASE_FOLD, "invalid mode or locale of case folding")                                      \
  X(NK_ERR_INVALID_NORMALIZATION_FORM, "invalid normalization form")                                         \
  X(NK_ERR_INVALID_PROGRAM, "invalid program of the matching")                                               \
  X(NK_ERR_INVALID_PARSE_RESULT, "parse result of a failed parse")                                           \
  X(NK_ERR_MATCH_STACK_LIMIT_EXCEEDED, "the matching used more stack than its limit")                        \
  X(NK_ERR_MATCH_MEMO_LIMIT_EXCEEDED, "the matching used more memo table than its limit")                    \
  X(NK_ERR_MATCH_TIMEOUT, "the matching ran longer than its timeout")                                        \
  X(NK_ERR_MATCH_INTERRUPTED, "the matching was interrupted")                                                \
  X(NK_ERR_INVALID_BYTE_SEQUENCE, "invalid byte sequence")                                                   \
  X(NK_ERR_UNSUPPORTED_ENCODING, "the operation is not available for the encoding")                          \
  X(NK_ERR_INCOMPATIBLE_ENCODING, "the pattern cannot match a string in the encoding")                      \
  X(NK_ERR_INVALID_CHAR_PROP_NAME, "invalid character property name")                                        \
  X(NK_ERR_UNSUPPORTED_CHAR_PROPERTY, "unsupported character property")                                      \
  X(NK_ERR_INVALID_CHAR_NAME, "invalid character name")                                                      \
  X(NK_ERR_CHAR_NAME_NOT_IN_ENCODING, "the character of the name is not in the encoding")

#define INK_WARNING_MESSAGES(X)                                                                              \
  X(NK_WARN_UNKNOWN_ESCAPE, "unknown escape sequence")                                                       \
  X(NK_WARN_LITERAL_RIGHT_BRACKET_OUTSIDE_CHAR_CLASS, "literal `]` outside character class")                 \
  X(NK_WARN_LITERAL_HYPHEN_IN_CHAR_CLASS, "literal `-` in character class")                                  \
  X(NK_WARN_LITERAL_RIGHT_BRACKET_IN_CHAR_CLASS, "literal `]` in character class")                           \
  X(NK_WARN_LITERAL_HYPHEN_AT_BEGINNING_OF_CHAR_CLASS, "literal `-` at beginning of character class")        \
  X(NK_WARN_LITERAL_HYPHEN_AT_END_OF_CHAR_CLASS, "literal `-` at end of character class")                    \
  X(NK_WARN_REDUNDANT_INLINE_FLAG_MINUS, "redundant '-' in inline flags")                                    \
  X(NK_WARN_REDUNDANT_NESTED_QUANTIFIER, "redundant nested quantifier")                                      \
  X(NK_WARN_UNKNOWN_IMPLEMENTATION_SETTING, "unknown implementation setting ignored")                        \
  X(NK_WARN_DUPLICATE_RANGE_IN_CHAR_CLASS, "character class has duplicated range")                          \
  X(NK_WARN_NEGATED_CLASS_IGNORES_STRINGS, "strings in negated character class ignored")
// clang-format on

#endif  // NARAKU_INTERNAL_ERROR_MESSAGES_H
