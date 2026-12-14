/**
 * @file naraku/internal/syntax.h
 */

#ifndef NARAKU_INTERNAL_SYNTAX_H
#define NARAKU_INTERNAL_SYNTAX_H

#include <naraku/encoding.h>
#include <naraku/internal/arena.h>
#include <naraku/syntax.h>

#include <stdint.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

typedef enum {
  INK_PBUF_VIEW,
  INK_PBUF_OWNED,
} ink_pbuf_type_t;

typedef struct {
  ink_pbuf_type_t type;
  size_t cap;
  const uint8_t* bytes;
  size_t bytes_len;
} ink_pbuf_t;

typedef struct ink_capture_names_map ink_capture_names_map_t;

/**
 * An entry of the table of the captures: the numbers of the groups of a name,
 * or the number of a group without the names.
 */
typedef struct {
  ink_pbuf_t name_buf;  // empty without the names
  // In the first group of the name.
  size_t name_offset;
  size_t name_length;
  uint32_t* capture_nums;
  size_t capture_nums_len;
  size_t capture_nums_cap;
} ink_capture_entry_t;

#define INK_CAPTURE_NAME_MAP_ENTRY_INDEX_UNRESOLVED SIZE_MAX

typedef uint8_t nk_node_type_value_t;
typedef uint8_t nk_assertion_type_value_t;
typedef uint8_t nk_charset_mode_value_t;
typedef uint8_t nk_quantifier_type_value_t;
typedef uint8_t nk_ref_target_kind_value_t;
typedef uint8_t nk_call_target_kind_value_t;
typedef uint8_t nk_class_expr_type_value_t;
typedef uint8_t nk_char_type_value_t;
typedef uint8_t nk_posix_char_class_value_t;

typedef enum {
  INK_FLAT_NODE_FLAG_HAS_EMPTY_STRING = 1 << 0,
  // Whether a back reference or a condition has a level.
  INK_FLAT_NODE_FLAG_HAS_DEPTH = 1 << 1,
  INK_FLAT_NODE_FLAG_HAS_UPPER_BOUND = 1 << 2,
  INK_FLAT_NODE_FLAG_IGNORE_CASE = 1 << 3,
  INK_FLAT_NODE_FLAG_STRING_ESCAPES = 1 << 4,
  INK_FLAT_NODE_FLAG_CLASS_SETS = 1 << 5,
  INK_FLAT_NODE_FLAG_ALLOWS_NEWLINE = 1 << 6,
  INK_FLAT_NODE_FLAG_IS_ASCII_ONLY = 1 << 7,
} ink_flat_node_flag_t;

typedef uint8_t ink_flat_node_flag_set_t;

/**
 * A node of a parsed pattern, in pre-order, followed by its descendants up to
 * `subtree_end`. The expressions of the character classes, and the items of
 * the sets out of a class, are in the class expressions.
 */
typedef struct {
  size_t subtree_end;
  const uint8_t* buf;
  size_t buf_len;
  const uint32_t* capture_nums;
  size_t capture_nums_len;
  // The index in the class expressions.
  size_t expr;
  size_t span_offset;
  size_t span_length;
  // The name of a group, or the one that a reference or a call is written with.
  const uint8_t* name;
  size_t name_len;
  size_t name_offset;
  size_t name_length;
  uint32_t lower_bound;
  // 0 for the whole pattern.
  uint32_t capture_num;
  uint32_t upper_bound;
  int32_t depth;
  nk_case_fold_t case_fold;
  nk_node_type_value_t type;
  nk_assertion_type_value_t assertion_type;
  nk_charset_mode_value_t charset_mode;
  nk_quantifier_type_value_t quantifier_type;
  ink_flat_node_flag_set_t flags;
} ink_flat_node_t;

/** The fields of a node that only the AST reads, at the index of the node. */
typedef struct {
  size_t capture_entry_index;
  // The number that a reference or a call is written with.
  uint32_t target_capture_num;
  nk_ref_target_kind_value_t ref_target_kind;
  nk_call_target_kind_value_t call_target_kind;
  bool has_name;
  bool has_flags;
} ink_flat_node_ast_t;

typedef enum {
  INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE = 1 << 0,
  INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY = 1 << 1,
} ink_flat_class_expr_flag_t;

typedef uint8_t ink_flat_class_expr_flag_set_t;

/** An expression of a character class, in pre-order as `ink_flat_node_t`. */
typedef struct {
  size_t subtree_end;
  const uint8_t* name;
  size_t name_len;
  size_t name_offset;
  size_t name_length;
  size_t span_offset;
  size_t span_length;
  uint32_t code;
  nk_class_expr_type_value_t type;
  nk_char_type_value_t char_type;
  nk_posix_char_class_value_t posix_class;
  ink_flat_class_expr_flag_set_t flags;
} ink_flat_class_expr_t;

static inline bool ink_flat_node_has(const ink_flat_node_t* node, ink_flat_node_flag_t flag) {
  return (node->flags & flag) != 0;
}

static inline void ink_flat_node_set(ink_flat_node_t* node, ink_flat_node_flag_t flag, bool on) {
  node->flags = (ink_flat_node_flag_set_t)(on ? node->flags | flag : node->flags & ~(unsigned)flag);
}

static inline bool ink_flat_class_expr_has(const ink_flat_class_expr_t* expr, ink_flat_class_expr_flag_t flag) {
  return (expr->flags & flag) != 0;
}

static inline void ink_flat_class_expr_set(ink_flat_class_expr_t* expr, ink_flat_class_expr_flag_t flag, bool on) {
  expr->flags = (ink_flat_class_expr_flag_set_t)(on ? expr->flags | flag : expr->flags & ~(unsigned)flag);
}

/**
 * A node while parsing, in post-order: its `subtree_end` is the number of the
 * nodes of its subtree, which ends with it.
 */
typedef struct {
  ink_flat_node_t flat;
  ink_flat_node_ast_t ast;
  ink_pbuf_t buf;
} ink_parse_node_t;

/** An expression while parsing, in post-order as `ink_parse_node_t`. */
typedef struct {
  ink_flat_class_expr_t flat;
  bool has_empty_string;
} ink_parse_class_expr_t;

/** The nodes and the expressions in the parser before the first array of the heap, counted as it would be. */
#define INK_PARSER_INLINE_ITEMS 16

typedef struct ink_parser {
  const nk_encoding_t* enc;  // `NULL` in the light parser
  nk_scheme_t scheme;
  bool ascii_compatible;
  const uint8_t* pattern_bytes_begin;
  const uint8_t* pattern_bytes_end;

  const uint8_t* pattern_bytes;

  bool extended_mode;
  bool ignore_case;
  bool dot_allows_newline;
  bool char_type_is_ascii_only;
  bool posix_char_class_is_ascii_only;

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

  // Those of the options, lowered by the head of the pattern.
  nk_pattern_limits_t limits;
  uintptr_t stack_base;  // 0 until parsing begins, without the one of the options
  nk_execution_settings_t execution_settings;

  ink_arena_t arena;

  // The opening `\u{` or `\x{` with more codes to read, or NULL.
  const uint8_t* code_escape_brace_bytes;
  const uint8_t* code_escape_brace_bytes_end;
  int code_escape_max_digits;
  // An encoding without the codes of Unicode takes code points only up to 0x7F.
  bool code_escape_is_unicode;
  // Where the line continuations that the lexer passed over last begin, or NULL.
  const uint8_t* line_continuations_bytes;
  // In the fragments of a literal, its parts between the interpolations, the
  // first of which begins at `pattern_bytes_begin`, and those ahead of the one
  // read. The offsets go on across the parts as if they were joined.
  const struct ink_part* parts;  // NULL for a pattern of one part
  size_t parts_len;
  const struct ink_part* next_parts;
  size_t next_parts_len;
  const uint8_t* last_interpolation_bytes;  // NULL until one is passed
  // Whether a character out of ASCII has been read as it is written, out of a class.
  bool has_non_ascii_literal;
  uint32_t num_capture_groups;
  uint32_t parse_depth;
  uint32_t lookaround_depth;

  // `inline_nodes` and `inline_class_exprs` until they grow out of them.
  ink_parse_node_t* nodes;
  size_t nodes_len;
  size_t nodes_cap;
  ink_parse_class_expr_t* class_exprs;
  size_t class_exprs_len;
  size_t class_exprs_cap;
  ink_parse_node_t inline_nodes[INK_PARSER_INLINE_ITEMS];
  ink_parse_class_expr_t inline_class_exprs[INK_PARSER_INLINE_ITEMS];

  bool has_named_captures;
  ink_capture_entry_t* capture_entries;
  size_t capture_entries_len;
  size_t capture_entries_cap;
  ink_capture_names_map_t* capture_names_map;

  nk_parser_warning_t* warnings;
  size_t warnings_len;
  size_t warnings_cap;
  // An error in recording a warning, returned at the end of parsing.
  nk_error_t warnings_error;

  const uint8_t* error_bytes;
  const uint8_t* error_bytes_end;
  // Only from an error that keeps the structure of the pattern.
  bool recovers_errors;
  // Whether the code just read is of an escape given up after an error.
  bool has_given_up_code;
  nk_parser_error_t* errors;
  size_t errors_len;
  size_t errors_cap;
} ink_parser_t;

static inline uintptr_t ink_stack_address(void) {
#if defined(__GNUC__) || defined(__clang__)
  return (uintptr_t)__builtin_frame_address(0);
#elif defined(_MSC_VER)
  return (uintptr_t)_AddressOfReturnAddress();
#else
  volatile char here = 0;
  return (uintptr_t)&here;
#endif
}

/** Also without a limit of the stack, which the head of the pattern may write. */
static inline void ink_stack_base_init(ink_parser_t* parser) {
  if (parser->stack_base == 0) {
    parser->stack_base = ink_stack_address();
  }
}

static inline bool ink_stack_exhausted(const ink_parser_t* parser) {
  if (parser->limits.max_parse_stack_size == SIZE_MAX) {
    return false;
  }
  uintptr_t here = ink_stack_address();
  uintptr_t used = here < parser->stack_base ? parser->stack_base - here : here - parser->stack_base;
  return used > parser->limits.max_parse_stack_size;
}

/** A new buffer, if needed, is allocated from `arena`. */
nk_error_t ink_pbuf_append(ink_arena_t* arena, ink_pbuf_t* buf1, const ink_pbuf_t* buf2);

nk_error_t ink_pbuf_append_code(ink_arena_t* arena, ink_pbuf_t* buf, nk_scheme_t scheme, uint32_t code);

nk_error_t ink_encode_code_check(nk_scheme_t scheme, uint32_t code);

nk_error_t ink_encode_code(nk_scheme_t scheme, uint32_t code, uint8_t* buf, size_t cap, size_t* out_len);

nk_error_t ink_parser_add_warning(ink_parser_t* parser, nk_warning_t warning, size_t offset, size_t length);

nk_error_t ink_parser_add_error(ink_parser_t* parser, nk_error_t error, size_t offset, size_t length);

/** A limit only lowers the limits of parsing and of the arena. */
void ink_parser_write_setting(ink_parser_t* parser, nk_execution_setting_t setting, uint64_t value);

typedef struct {
  bool in_use;
  ink_pbuf_t name_buf;  // a view, which lives as long as the parser
  size_t capture_entry_index;
} ink_capture_names_map_bucket_t;

struct ink_capture_names_map {
  ink_capture_names_map_bucket_t* buckets;
  size_t buckets_len;
  size_t buckets_used;
};

static inline const uint8_t* ink_bytes_end(const uint8_t* bytes, size_t len) {
  return bytes == NULL ? NULL : bytes + len;
}

/** By `scheme` alone with `enc` NULL, for the light parser. */
nk_error_t ink_parser_init(
  const uint8_t* pattern_bytes,
  const uint8_t* pattern_bytes_end,
  const nk_encoding_t* enc,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  ink_parser_t* out_parser
);

/** A part of the fragments of a literal between its interpolations. */
typedef struct ink_part {
  const uint8_t* bytes;
  const uint8_t* bytes_end;
  size_t offset;  // where the part begins among the parts joined
} ink_part_t;

typedef struct {
  // In memory, each part begins at or after the end of the one before it.
  const ink_part_t* parts;
  size_t len;  // at least 1
} ink_parts_t;

bool ink_is_fragment_error(nk_error_t err);

/** The pattern of the parser is the parts, after an interpolation each but the first. */
void ink_parser_set_parts(ink_parser_t* parser, const ink_parts_t* parts);

/** Where `bytes` in a part is, among the parts joined. */
size_t ink_parser_parts_offset(const ink_parser_t* parser, const uint8_t* bytes);

/** The bytes at `offset` among the parts joined. */
const uint8_t* ink_parser_parts_bytes_at(const ink_parser_t* parser, size_t offset);

/** The end of the part that `bytes` is in. */
const uint8_t* ink_parser_parts_end_of(const ink_parser_t* parser, const uint8_t* bytes);

static inline size_t ink_parser_offset(const ink_parser_t* parser, const uint8_t* bytes) {
  return parser->parts == NULL ? (size_t)(bytes - parser->pattern_bytes_begin) : ink_parser_parts_offset(parser, bytes);
}

static inline const uint8_t* ink_parser_bytes_at(const ink_parser_t* parser, size_t offset) {
  return parser->parts == NULL ? parser->pattern_bytes_begin + offset : ink_parser_parts_bytes_at(parser, offset);
}

/** The nodes, in post-order, live until `ink_parser_free` is called. */
nk_error_t ink_parser_parse(ink_parser_t* parser);

const nk_parser_warning_t* ink_parser_warnings(const ink_parser_t* parser, size_t* out_len);

const nk_execution_settings_t* ink_parser_execution_settings(const ink_parser_t* parser);

void ink_parser_free(ink_parser_t* parser);

/** The bytes of the arrays of the nodes and the expressions, which are out of the arena. */
static inline size_t ink_parser_heap_arrays_size(const ink_parser_t* parser) {
  return parser->nodes_cap * sizeof(ink_parse_node_t) + parser->class_exprs_cap * sizeof(ink_parse_class_expr_t);
}

/** Frees the arrays of the nodes and the expressions. */
void ink_parser_free_nodes(ink_parser_t* parser);

/** `NK_ERR_INVALID_PARSE_RESULT` after an error in parsing. */
nk_error_t ink_parse_result_flat_nodes(
  const nk_parse_result_t* result,
  const ink_flat_node_t** out_flat_nodes,
  size_t* out_flat_nodes_len
);

/** The fields that only the AST reads, beside `ink_parse_result_flat_nodes`; NULL after an error in parsing. */
const ink_flat_node_ast_t* ink_parse_result_flat_node_asts(const nk_parse_result_t* result);

/** `NK_ERR_INVALID_PARSE_RESULT` after an error in parsing. */
nk_error_t ink_parse_result_flat_class_exprs(
  const nk_parse_result_t* result,
  const ink_flat_class_expr_t** out_flat_class_exprs,
  size_t* out_flat_class_exprs_len
);

/** The encoding that the pattern is parsed in. */
const nk_encoding_t* ink_parse_result_encoding(const nk_parse_result_t* result);

size_t ink_parse_result_pattern_length(const nk_parse_result_t* result);

/** The bytes that the result has allocated. */
size_t ink_parse_result_memory_size(const nk_parse_result_t* result);

/** When recovering from the errors, the error is the first one found. */
nk_error_t ink_parse_light(ink_parser_t* parser);

/**
 * `nk_parse_light` by `scheme` alone. With `parts`, the pattern is the parts
 * of fragments in place of `pattern_bytes`, of which only the errors of the
 * fragments are reported.
 */
nk_parse_light_result_t ink_parse_light_by_scheme(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const ink_parts_t* parts,
  const nk_parse_light_callbacks_t* callbacks
);

nk_parse_fragments_result_t ink_parse_fragments_by_scheme(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_fragments_callbacks_t* callbacks
);

/**
 * The encoding that a pattern whose encoding is neither fixed nor none
 * switches to after `error` of reading it in `scheme`, or
 * `NK_PARSE_LIGHT_ENCODING_GIVEN`.
 */
nk_error_t ink_switched_encoding(
  const uint8_t* pattern_bytes,
  const uint8_t* pattern_bytes_end,
  nk_scheme_t scheme,
  nk_error_t error,
  nk_parser_options_t options,
  const ink_parts_t* parts,
  nk_parse_light_encoding_t* out_encoding
);

bool ink_group_names_in_ascii(const ink_parser_t* parser);

void ink_clear_capture_data(ink_parser_t* parser);

nk_error_t ink_append_capture_entry(ink_parser_t* parser, size_t* out_index);

nk_error_t ink_append_capture_num(ink_arena_t* arena, ink_capture_entry_t* entry, uint32_t capture_num);

nk_error_t ink_capture_entry_for_name(ink_parser_t* parser, const ink_pbuf_t* name_buf, size_t* out_index);

/** `NK_ERR_UNDEFINED_GROUP` if none. */
nk_error_t ink_find_capture_entry(ink_parser_t* parser, const ink_pbuf_t* name_buf, size_t* out_index);

#endif  // NARAKU_INTERNAL_SYNTAX_H
