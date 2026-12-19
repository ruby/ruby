/**
 * @file naraku/syntax.h
 */

#ifndef NARAKU_SYNTAX_H
#define NARAKU_SYNTAX_H

#include <naraku/common.h>
#include <naraku/encoding.h>
#include <naraku/error.h>
#include <naraku/limits.h>
#include <naraku/match_options.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
//
// Node types:
//
// ============================================================================

/** @kikyo free: nk_node_free */
typedef struct nk_node nk_node_t;
typedef struct nk_literal_node nk_literal_node_t;
typedef struct nk_char_class_node nk_char_class_node_t;
typedef struct nk_char_type_node nk_char_type_node_t;
typedef struct nk_char_prop_node nk_char_prop_node_t;
typedef struct nk_char_name_node nk_char_name_node_t;
typedef struct nk_dot_node nk_dot_node_t;
typedef struct nk_newline_node nk_newline_node_t;
typedef struct nk_grapheme_cluster_node nk_grapheme_cluster_node_t;
typedef struct nk_keep_node nk_keep_node_t;
typedef struct nk_back_ref_node nk_back_ref_node_t;
typedef struct nk_call_node nk_call_node_t;
typedef struct nk_assertion_node nk_assertion_node_t;
typedef struct nk_quantifier_node nk_quantifier_node_t;
typedef struct nk_capture_node nk_capture_node_t;
typedef struct nk_group_node nk_group_node_t;
typedef struct nk_atomic_node nk_atomic_node_t;
typedef struct nk_absence_node nk_absence_node_t;
typedef struct nk_conditional_node nk_conditional_node_t;
typedef struct nk_concat_node nk_concat_node_t;
typedef struct nk_alt_node nk_alt_node_t;

/** Enumeration of node types. */
typedef enum {
  NK_NODE_TYPE_UNKNOWN = 0,
  NK_NODE_TYPE_LITERAL,
  NK_NODE_TYPE_CHAR_CLASS,
  NK_NODE_TYPE_CHAR_TYPE,
  NK_NODE_TYPE_CHAR_PROP,
  NK_NODE_TYPE_CHAR_NAME,
  NK_NODE_TYPE_DOT,
  NK_NODE_TYPE_NEWLINE,
  NK_NODE_TYPE_GRAPHEME_CLUSTER,
  NK_NODE_TYPE_KEEP,
  NK_NODE_TYPE_BACK_REF,
  NK_NODE_TYPE_CALL,
  NK_NODE_TYPE_ASSERTION,
  NK_NODE_TYPE_QUANTIFIER,
  NK_NODE_TYPE_CAPTURE,
  NK_NODE_TYPE_GROUP,
  NK_NODE_TYPE_ATOMIC,
  NK_NODE_TYPE_ABSENCE,
  NK_NODE_TYPE_CONDITIONAL,
  NK_NODE_TYPE_CONCAT,
  NK_NODE_TYPE_ALT
} nk_node_type_t;

/**
 * Structure of the part common to all regex AST nodes: the first member `base`
 * of the struct of each type, to which a `nk_node_t*` is cast by its `type`.
 */
struct nk_node {
  nk_node_type_t type;
  size_t span_offset;
  size_t span_length;
};

/**
 * Structure representing how a node that reads characters reads them, by the
 * settings at its position.
 */
typedef struct {
  bool ignore_case;
  nk_case_fold_t case_fold;
  nk_charset_mode_t charset_mode;  // `NK_CHARSET_CONSISTENT` under `(*unicode_consistent)`
} nk_char_settings_t;

/**
 * Structure representing a literal node in the regex AST: the characters
 * written in a row, without a quantifier. Under `(*string_escapes)`, a
 * quantifier repeats the codes of one `\u{...}` or `\x{...}` as a whole.
 */
struct nk_literal_node {
  nk_node_t base;
  const uint8_t* bytes;
  size_t bytes_len;
  nk_char_settings_t char_settings;
};

/** Enumeration of character types. */
typedef enum {
  NK_CHAR_TYPE_WORD = 0,
  NK_CHAR_TYPE_DIGIT,
  NK_CHAR_TYPE_SPACE,
  NK_CHAR_TYPE_HEX_DIGIT,
} nk_char_type_t;

/** Enumeration of POSIX character classes. */
typedef enum {
  NK_POSIX_CHAR_CLASS_ALNUM = 0,
  NK_POSIX_CHAR_CLASS_ALPHA,
  NK_POSIX_CHAR_CLASS_BLANK,
  NK_POSIX_CHAR_CLASS_CNTRL,
  NK_POSIX_CHAR_CLASS_DIGIT,
  NK_POSIX_CHAR_CLASS_GRAPH,
  NK_POSIX_CHAR_CLASS_LOWER,
  NK_POSIX_CHAR_CLASS_PRINT,
  NK_POSIX_CHAR_CLASS_PUNCT,
  NK_POSIX_CHAR_CLASS_SPACE,
  NK_POSIX_CHAR_CLASS_UPPER,
  NK_POSIX_CHAR_CLASS_XDIGIT,
  NK_POSIX_CHAR_CLASS_ASCII,
  NK_POSIX_CHAR_CLASS_WORD,
} nk_posix_char_class_t;

/**
 * Structure representing a name of `\N{...}` under `(*character_names)`, as it
 * is written: the parser does not look it up.
 */
typedef struct {
  const uint8_t* name_bytes;
  size_t name_bytes_len;
  size_t name_offset;
  size_t name_length;
} nk_char_name_ref_t;

/**
 * Enumeration of the kinds of the expressions in a character class: the
 * leaves are the items, and the inner nodes are the operations.
 */
typedef enum {
  NK_CLASS_EXPR_CODE = 0,
  NK_CLASS_EXPR_RANGE,
  NK_CLASS_EXPR_CHAR_TYPE,
  NK_CLASS_EXPR_POSIX_CLASS,
  NK_CLASS_EXPR_CHAR_PROP,
  NK_CLASS_EXPR_CHAR_NAME,
  // Under `(*string_escapes)`, of its characters as children: none or two or more.
  NK_CLASS_EXPR_STRING,
  NK_CLASS_EXPR_UNION,                 // the items written in a row; two or more children
  NK_CLASS_EXPR_INTERSECTION,          // two or more children
  NK_CLASS_EXPR_DIFFERENCE,            // two or more children, folded from the left
  NK_CLASS_EXPR_SYMMETRIC_DIFFERENCE,  // two or more children
  NK_CLASS_EXPR_COMPLEMENT,
} nk_class_expr_type_t;

typedef struct nk_class_expr nk_class_expr_t;

/**
 * Structure representing an expression in a character class. A nested class is
 * the expression of its contents, whose span is widened to the brackets.
 */
struct nk_class_expr {
  nk_class_expr_type_t type;
  size_t span_offset;
  size_t span_length;
  union {
    struct {
      uint32_t code;
    } code;
    // An end written as `\N{...}` has its name and the code 0.
    struct {
      uint32_t begin_code;
      uint32_t end_code;
      const nk_char_name_ref_t* begin_name;
      const nk_char_name_ref_t* end_name;
    } range;
    struct {
      bool is_positive;
      bool is_ascii_only;
      nk_char_type_t char_type;
    } char_type;
    struct {
      bool is_positive;
      bool is_ascii_only;
      nk_posix_char_class_t posix_class;
    } posix_class;
    struct {
      bool is_positive;
      const uint8_t* name_bytes;  // without `^`
      size_t name_bytes_len;
      size_t name_offset;
      size_t name_length;
    } char_prop;
    nk_char_name_ref_t char_name;
    // STRING, UNION, INTERSECTION, DIFFERENCE and SYMMETRIC_DIFFERENCE
    struct {
      size_t children_len;
      nk_class_expr_t** children;
    } nary;
    struct {
      nk_class_expr_t* child;
    } complement;
  } data;
};

/** Structure representing a character class node in the regex AST. */
struct nk_char_class_node {
  nk_node_t base;
  nk_char_settings_t char_settings;
  bool class_sets;
  bool string_escapes;
  nk_class_expr_t* expr;
};

/** Structure representing a character type node in the regex AST. */
struct nk_char_type_node {
  nk_node_t base;
  nk_char_settings_t char_settings;
  bool is_positive;
  bool is_ascii_only;
  nk_char_type_t char_type;
};

/**
 * Structure representing a property node in the regex AST, with its name as
 * it is written. The name may be of a property of strings.
 */
struct nk_char_prop_node {
  nk_node_t base;
  nk_char_settings_t char_settings;
  bool class_sets;
  bool string_escapes;
  bool is_positive;
  const uint8_t* name_bytes;  // without `^`
  size_t name_bytes_len;
  size_t name_offset;
  size_t name_length;
};

/**
 * Structure representing a name of a character in the regex AST, with the
 * name as it is written. The name may be of a named character sequence, which
 * a quantifier repeats as a whole.
 */
struct nk_char_name_node {
  nk_node_t base;
  nk_char_settings_t char_settings;
  bool string_escapes;
  nk_char_name_ref_t name;
};

/** Structure representing a dot node in the regex AST (`.`). */
struct nk_dot_node {
  nk_node_t base;
  bool allows_newline;
};

/** Structure representing a newline node in the regex AST (`\R`). */
struct nk_newline_node {
  nk_node_t base;
};

/** Structure representing a grapheme cluster node in the regex AST (`\X`). */
struct nk_grapheme_cluster_node {
  nk_node_t base;
  nk_charset_mode_t charset_mode;
};

/** Structure representing a keep node in the regex AST (`\K`). */
struct nk_keep_node {
  nk_node_t base;
};

/** Enumeration of reference target kinds used by back references and conditionals. */
typedef enum {
  NK_REF_TARGET_KIND_CAPTURE_NUM = 0,
  NK_REF_TARGET_KIND_NAME,
} nk_ref_target_kind_t;

/** Structure representing a back reference node in the regex AST. */
struct nk_back_ref_node {
  nk_node_t base;
  nk_char_settings_t char_settings;
  nk_ref_target_kind_t target_kind;
  const uint8_t* name_bytes;
  size_t name_bytes_len;
  uint32_t capture_num;
  size_t resolved_capture_name_map_entry_index;
  size_t resolved_capture_num_count;
  bool has_depth;
  int32_t depth;
};

/** Enumeration of the targets of a call (`\g<...>`). */
typedef enum {
  NK_CALL_TARGET_KIND_ROOT = 0,  // `\g<0>`
  NK_CALL_TARGET_KIND_CAPTURE_NUM,
  NK_CALL_TARGET_KIND_NAME,
} nk_call_target_kind_t;

struct nk_call_node {
  nk_node_t base;
  nk_call_target_kind_t target_kind;
  const uint8_t* name_bytes;
  size_t name_bytes_len;
  uint32_t capture_num;
  uint32_t resolved_capture_num;  // `0` means root
};

/** Enumeration of assertion types. */
typedef enum {
  NK_ASSERTION_TYPE_BEGIN_OF_LINE = 0,
  NK_ASSERTION_TYPE_END_OF_LINE,
  NK_ASSERTION_TYPE_BEGIN_OF_STRING,
  NK_ASSERTION_TYPE_END_OF_STRING_STRICT,  // `\z`
  NK_ASSERTION_TYPE_END_OF_STRING_LOOSE,   // `\Z`
  NK_ASSERTION_TYPE_BEGIN_OF_MATCHING,     // `\G`
  NK_ASSERTION_TYPE_WORD_BOUNDARY,
  NK_ASSERTION_TYPE_NON_WORD_BOUNDARY,
  NK_ASSERTION_TYPE_GRAPHEME_BOUNDARY,      // `\y`
  NK_ASSERTION_TYPE_NON_GRAPHEME_BOUNDARY,  // `\Y`
  NK_ASSERTION_TYPE_POSITIVE_LOOKAHEAD,
  NK_ASSERTION_TYPE_NEGATIVE_LOOKAHEAD,
  NK_ASSERTION_TYPE_POSITIVE_LOOKBEHIND,
  NK_ASSERTION_TYPE_NEGATIVE_LOOKBEHIND,
} nk_assertion_type_t;

/** Structure representing an assertion node in the regex AST. */
struct nk_assertion_node {
  nk_node_t base;
  nk_assertion_type_t type;
  // Only for the boundaries, and `is_ascii_only` only for `\b` and `\B`.
  nk_charset_mode_t charset_mode;
  bool is_ascii_only;
  nk_node_t* child;  // only for lookarounds
};

/** Enumeration of quantifier types. */
typedef enum {
  NK_QUANTIFIER_TYPE_GREEDY = 0,
  NK_QUANTIFIER_TYPE_RELUCTANT,
  NK_QUANTIFIER_TYPE_POSSESSIVE,
} nk_quantifier_type_t;

/** Structure representing a quantifier node in the regex AST. */
struct nk_quantifier_node {
  nk_node_t base;
  nk_node_t* child;
  uint32_t min;
  bool has_max;
  uint32_t max;
  nk_quantifier_type_t type;
};

/** Structure representing a capturing group node in the regex AST. */
struct nk_capture_node {
  nk_node_t base;
  bool has_name;
  const uint8_t* name_bytes;
  size_t name_bytes_len;
  size_t name_offset;
  size_t name_length;
  uint32_t capture_num;  // 0 for an unnumbered capture
  nk_node_t* child;
};

/** Structure representing a non-capturing group node in the regex AST. */
struct nk_group_node {
  nk_node_t base;
  bool has_flags;
  nk_node_t* child;
};

/** Structure representing an atomic group node in the regex AST (`(?>...)`). */
struct nk_atomic_node {
  nk_node_t base;
  nk_node_t* child;
};

/** Structure representing an absence node in the regex AST (`(?~...)`). */
struct nk_absence_node {
  nk_node_t base;
  nk_node_t* child;
};

/** Structure representing a conditional node in the regex AST. */
struct nk_conditional_node {
  nk_node_t base;
  nk_ref_target_kind_t target_kind;
  const uint8_t* name_bytes;
  size_t name_bytes_len;
  uint32_t capture_num;
  size_t resolved_capture_name_map_entry_index;
  size_t resolved_capture_num_count;
  bool has_depth;
  int32_t depth;
  nk_node_t* yes_child;
  nk_node_t* no_child;  // nullable
};

/** Structure representing a concatenation node in the regex AST. */
struct nk_concat_node {
  nk_node_t base;
  size_t children_len;
  nk_node_t** children;
};

/** Structure representing an alternation node in the regex AST. */
struct nk_alt_node {
  nk_node_t base;
  size_t children_len;
  nk_node_t** children;
};

// ==========================================================================
//
// Parser:
//
// ==========================================================================

/** Structure representing a warning of the parser and its place in the pattern. */
typedef struct {
  nk_warning_t warning;
  size_t offset;
  size_t length;
} nk_parser_warning_t;

/** Structure representing an error of the parser and its place in the pattern. */
typedef struct {
  nk_error_t error;
  size_t offset;
  size_t length;
} nk_parser_error_t;

/**
 * Enumeration of the execution settings that the switches at the head of a
 * pattern write, one bit for each. A setting of the implementation, `(**...)`,
 * is one of Naraku's engine, which another engine may ignore.
 */
typedef enum {
  /** `(*max_interval_bound=...)`. */
  NK_EXECUTION_SETTING_MAX_INTERVAL_BOUND = 1 << 0,
  /** `(*max_parse_depth=...)`. */
  NK_EXECUTION_SETTING_MAX_PARSE_DEPTH = 1 << 1,
  /** `(*timeout=...)`. */
  NK_EXECUTION_SETTING_MATCH_TIMEOUT_NS = 1 << 2,
  /** `(**max_parse_arena_size=...)`. */
  NK_EXECUTION_SETTING_MAX_PARSE_ARENA_SIZE = 1 << 3,
  /** `(**max_parse_stack_size=...)`. */
  NK_EXECUTION_SETTING_MAX_PARSE_STACK_SIZE = 1 << 4,
  /** `(**max_match_stack_size=...)`. */
  NK_EXECUTION_SETTING_MAX_MATCH_STACK_SIZE = 1 << 5,
  /** `(**max_memo_table_size=...)`. */
  NK_EXECUTION_SETTING_MAX_MEMO_TABLE_SIZE = 1 << 6,
  /** `(**max_dfa_cache_size=...)`. */
  NK_EXECUTION_SETTING_MAX_DFA_CACHE_SIZE = 1 << 7,
  /** `(**no_backtrack)`. */
  NK_EXECUTION_SETTING_NO_BACKTRACK = 1 << 8,
  /** `(**must_be_memoizable)`: compiling fails unless `Regexp.linear_time?` would be true. */
  NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE = 1 << 9,
  /** `(**memo_table=...)`. */
  NK_EXECUTION_SETTING_MEMO_TABLE = 1 << 10,
  /** `(**max_nfa_size=...)`. */
  NK_EXECUTION_SETTING_MAX_NFA_SIZE = 1 << 11,
  /** `(**upgrade_len=...)`. */
  NK_EXECUTION_SETTING_UPGRADE_LEN = 1 << 12,
  /** `(**upgrade_ticks=...)`. */
  NK_EXECUTION_SETTING_UPGRADE_TICKS = 1 << 13,
  /** `(**max_pike_cache_size=...)`. */
  NK_EXECUTION_SETTING_MAX_PIKE_CACHE_SIZE = 1 << 14,
} nk_execution_setting_t;

/**
 * Structure representing the execution settings specified at the head of a
 * pattern, a setting written again giving the smaller limit or the later way of
 * matching; the fields of the settings not in `specified` are 0. A limit
 * specified there can only lower the limit given to the pattern.
 */
typedef struct {
  nk_execution_setting_t specified;
  nk_pattern_limits_t pattern_limits;
  nk_match_limits_t match_limits;
  nk_match_options_t match_options;
} nk_execution_settings_t;

/** Structure representing the options for a regex parser. */
typedef struct {
  bool extended_mode;
  bool ignore_case;
  bool dot_allows_newline;
  bool char_type_is_ascii_only;
  bool posix_char_class_is_ascii_only;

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
 * @kikyo skip: Ruby default arguments
 */
static inline nk_parser_options_t nk_parser_options_default(void) {
  return (nk_parser_options_t){
    .extended_mode = false,
    .ignore_case = false,
    .dot_allows_newline = false,
    .char_type_is_ascii_only = true,
    .posix_char_class_is_ascii_only = false,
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

/** The tree of a parsed pattern and what the parser read of the pattern. */
typedef struct nk_parse_result nk_parse_result_t;

/**
 * An entry of the captures of a parsed pattern: the numbers of the groups of a
 * name or, in a pattern without names, the number of a group.
 */
typedef struct {
  const uint8_t* name_bytes;  // NULL in a pattern without names
  size_t name_bytes_len;
  // In the first group of the name.
  size_t name_offset;
  size_t name_length;
  const uint32_t* capture_nums;
  size_t capture_nums_len;
} nk_capture_entry_t;

/**
 * Parses the pattern, numbering the captures and resolving the references,
 * into `*out_result`, with the error and its place in `*out_error` (if not
 * NULL). The result is NULL only on an error before parsing, and the pattern
 * must live as long as it.
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_parse(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  nk_parser_error_t* out_error,
  nk_parse_result_t** out_result
);

/**
 * Makes a new tree of the result at each call, which the caller frees with
 * `nk_node_free` before the result. `NK_ERR_INVALID_PARSE_RESULT` after an
 * error in parsing.
 * @kikyo owned: out_root
 * @kikyo keep: out_root, result
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_parse_result_root(const nk_parse_result_t* result, nk_node_t** out_root);

/**
 * Releases a tree of `nk_parse_result_root`, which may be NULL.
 * @kikyo skip: released by the Ruby GC
 */
NARAKU_EXPORTED_FUNCTION
void nk_node_free(nk_node_t* root);

/** The warnings live until the result is freed. */
NARAKU_EXPORTED_FUNCTION
const nk_parser_warning_t* nk_parse_result_warnings(const nk_parse_result_t* result, size_t* out_len);

/** The settings live until the result is freed. */
NARAKU_EXPORTED_FUNCTION
const nk_execution_settings_t* nk_parse_result_execution_settings(const nk_parse_result_t* result);

/** The limits of the options, lowered by the head of the pattern, live until the result is freed. */
NARAKU_EXPORTED_FUNCTION
const nk_pattern_limits_t* nk_parse_result_limits(const nk_parse_result_t* result);

/** With a named group, the groups without a name do not capture, and are not counted. */
NARAKU_EXPORTED_FUNCTION
uint32_t nk_parse_result_num_capture_groups(const nk_parse_result_t* result);

NARAKU_EXPORTED_FUNCTION
bool nk_parse_result_has_named_captures(const nk_parse_result_t* result);

/** The entries live until the result is freed; after an error in parsing, there are none. */
NARAKU_EXPORTED_FUNCTION
const nk_capture_entry_t* nk_parse_result_capture_entries(const nk_parse_result_t* result, size_t* out_len);

/**
 * Copies resolved capture numbers for a resolved reference node into `out_capture_nums`.
 * @kikyo skip: used by the node reader
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t
nk_node_get_resolved_capture_nums(const nk_parse_result_t* result, const nk_node_t* node, uint32_t* out_capture_nums);

/** Releases the result, but the trees of `nk_parse_result_root`. */
NARAKU_EXPORTED_FUNCTION
void nk_parse_result_free(nk_parse_result_t* result);

// ============================================================================
//
// Light parser:
//
// ============================================================================

/**
 * The callbacks of `nk_parse_light`, each of which may be NULL. The bytes given
 * to a callback live only during the call.
 */
typedef struct {
  void* data;
  /** Called also before an error. */
  void (*warning)(void* data, nk_warning_t warning, size_t offset, size_t length);
  /**
   * On success only, in the order of the first groups of the names, with the
   * unescaped name and its offset in its first group.
   */
  void (*named_capture)(
    void* data,
    const uint8_t* name_bytes,
    size_t name_bytes_len,
    size_t name_offset,
    size_t name_length,
    const uint32_t* capture_nums,
    size_t capture_nums_len
  );
  /**
   * With this callback, parsing goes on after an error that keeps the structure
   * of the pattern; without it, parsing stops at the first error.
   */
  void (*error)(void* data, nk_error_t error, size_t offset, size_t length);
} nk_parse_light_callbacks_t;

/** The encoding of a pattern that `nk_parse_light` decides, as `nk_pattern_new` does. */
typedef enum {
  /** US-ASCII, to which the encoding is not fixed. */
  NK_PARSE_LIGHT_ENCODING_NOT_FIXED = 0,
  NK_PARSE_LIGHT_ENCODING_GIVEN,
  NK_PARSE_LIGHT_ENCODING_UTF_8,
  NK_PARSE_LIGHT_ENCODING_ASCII_8BIT,
} nk_parse_light_encoding_t;

/** The result of `nk_parse_light`. */
typedef struct {
  /** Not always the first error in the pattern. */
  nk_error_t error;
  size_t error_offset;
  size_t error_length;
  uint32_t num_capture_groups;
  bool has_named_captures;
  /** With an error, the encoding that the pattern was read in. */
  nk_parse_light_encoding_t encoding;
} nk_parse_light_result_t;

/**
 * Parses a pattern without building the tree, deciding as `nk_parse` does, and
 * decides its encoding as `nk_pattern_new` does with `fixed_encoding` and
 * `no_encoding` of its options. Nothing is left to free.
 */
NARAKU_EXPORTED_FUNCTION
nk_parse_light_result_t nk_parse_light(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_light_callbacks_t* callbacks
);

// ============================================================================
//
// Fragments of a regexp literal:
//
// ============================================================================

/** A part of a regexp literal between its interpolations, as it is written. */
typedef struct {
  const uint8_t* bytes;
  size_t bytes_len;
  /** Otherwise, the fragment goes on from the one before it, as the rest of a part split in two. */
  bool after_interpolation;
} nk_fragment_t;

/** The callbacks of `nk_parse_fragments`, which may be NULL. */
typedef struct {
  void* data;
  /** Called for every error in the order of the places; the span may run into the fragments that go on from it. */
  void (*error)(void* data, nk_error_t error, size_t fragment_index, size_t offset, size_t length);
} nk_parse_fragments_callbacks_t;

/** The result of `nk_parse_fragments`. */
typedef struct {
  /** The first error in the fragments. */
  nk_error_t error;
  size_t error_fragment_index;
  size_t error_offset;
  size_t error_length;
} nk_parse_fragments_result_t;

/**
 * Checks the fragments of a regexp literal, read as one pattern with the options
 * of the literal, only for the errors of the escapes and of mixed encodings, even
 * across the fragments, and those that stop the reading. An interpolation is
 * taken to cut an escape but to change no other context, such as a comment, the
 * options or a class.
 */
NARAKU_EXPORTED_FUNCTION
nk_parse_fragments_result_t nk_parse_fragments(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_fragments_callbacks_t* callbacks
);

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_SYNTAX_H
