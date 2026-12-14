// The state of a parser (`ink_parser_t`), shared by the parser and the light
// parser.

#include <naraku/syntax.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/syntax.h>

#include <stdint.h>

nk_error_t ink_parser_init(
  const uint8_t* pattern_bytes,
  const uint8_t* pattern_bytes_end,
  const nk_encoding_t* enc,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  ink_parser_t* out_parser
) {
  if (!nk_case_fold_valid(options.case_fold)) {
    return NK_ERR_INVALID_CASE_FOLD;
  }
  out_parser->enc = enc;
  out_parser->scheme = scheme;
  out_parser->ascii_compatible = (nk_scheme_info(scheme)->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  out_parser->pattern_bytes_begin = pattern_bytes;
  out_parser->pattern_bytes_end = pattern_bytes_end;

  out_parser->limits = options.limits;
  out_parser->stack_base = options.stack_base;
  out_parser->execution_settings = (nk_execution_settings_t){0};
  ink_arena_init(&out_parser->arena, options.limits.max_parse_arena_size);

  out_parser->pattern_bytes = pattern_bytes;

  out_parser->extended_mode = options.extended_mode;
  out_parser->ignore_case = options.ignore_case;
  out_parser->dot_allows_newline = options.dot_allows_newline;
  out_parser->char_type_is_ascii_only = options.char_type_is_ascii_only;
  out_parser->posix_char_class_is_ascii_only = options.posix_char_class_is_ascii_only;
  out_parser->case_fold = options.case_fold;
  out_parser->class_sets = options.class_sets;
  out_parser->string_escapes = options.string_escapes;
  out_parser->unicode_consistent = options.unicode_consistent;
  out_parser->strict_escapes = options.strict_escapes;
  out_parser->grapheme_cluster_boundaries = options.grapheme_cluster_boundaries;
  out_parser->strict_assertion_quantifiers = options.strict_assertion_quantifiers;
  out_parser->character_names = options.character_names;
  out_parser->possessive_intervals = options.possessive_intervals;
  out_parser->strict_class_ranges = options.strict_class_ranges;

  out_parser->code_escape_brace_bytes = NULL;
  out_parser->code_escape_brace_bytes_end = NULL;
  out_parser->code_escape_max_digits = 0;
  out_parser->code_escape_is_unicode = false;
  out_parser->line_continuations_bytes = NULL;
  out_parser->parts = NULL;
  out_parser->parts_len = 0;
  out_parser->next_parts = NULL;
  out_parser->next_parts_len = 0;
  out_parser->last_interpolation_bytes = NULL;
  out_parser->has_non_ascii_literal = false;
  out_parser->num_capture_groups = 0;
  out_parser->parse_depth = 0;
  out_parser->lookaround_depth = 0;
  out_parser->nodes = NULL;
  out_parser->nodes_len = 0;
  out_parser->nodes_cap = 0;
  out_parser->class_exprs = NULL;
  out_parser->class_exprs_len = 0;
  out_parser->class_exprs_cap = 0;
  out_parser->has_named_captures = false;
  out_parser->capture_entries = NULL;
  out_parser->capture_entries_len = 0;
  out_parser->capture_entries_cap = 0;
  out_parser->capture_names_map = NULL;

  out_parser->warnings = NULL;
  out_parser->warnings_len = 0;
  out_parser->warnings_cap = 0;
  out_parser->warnings_error = NK_SUCCESS;

  out_parser->error_bytes = NULL;
  out_parser->error_bytes_end = NULL;
  out_parser->recovers_errors = false;
  out_parser->has_given_up_code = false;
  out_parser->errors = NULL;
  out_parser->errors_len = 0;
  out_parser->errors_cap = 0;

  return NK_SUCCESS;
}

bool ink_is_fragment_error(nk_error_t err) {
  switch (nk_error_category(err)) {
    case NK_ERROR_CATEGORY_PATTERN:
      break;
    case NK_ERROR_CATEGORY_LIMIT:
      return err == NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED || err == NK_ERR_ARENA_SIZE_LIMIT_EXCEEDED ||
             err == NK_ERR_STACK_LIMIT_EXCEEDED;
    default:
      return true;
  }
  switch (err) {
    case NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN:
    case NK_ERR_INCOMPLETE_ESCAPE:
    case NK_ERR_UNKNOWN_ESCAPE:
    case NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE:
    case NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE:
    case NK_ERR_INCOMPLETE_HEX_ESCAPE:
    case NK_ERR_INCOMPLETE_META_ESCAPE:
    case NK_ERR_INCOMPLETE_CONTROL_ESCAPE:
    case NK_ERR_INVALID_META_ESCAPE_CODE:
    case NK_ERR_INVALID_CONTROL_ESCAPE_CODE:
    case NK_ERR_DUPLICATE_META_ESCAPE:
    case NK_ERR_DUPLICATE_CONTROL_ESCAPE:
    case NK_ERR_TOO_LARGE_OCTAL_ESCAPE:
    case NK_ERR_INCOMPLETE_UNICODE_ESCAPE:
    case NK_ERR_EMPTY_CODE_ESCAPE_BRACE:
    case NK_ERR_INVALID_CODE_ESCAPE:
    case NK_ERR_UNTERMINATED_CODE_ESCAPE:
    case NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING:
    case NK_ERR_INVALID_CODE_POINT:
    case NK_ERR_CODE_POINT_OUT_OF_RANGE:
      return true;
    default:
      return false;
  }
}

void ink_parser_set_parts(ink_parser_t* parser, const ink_parts_t* parts) {
  parser->parts = parts->len > 1 ? parts->parts : NULL;
  parser->parts_len = parts->len;
  parser->next_parts = parts->parts + 1;
  parser->next_parts_len = parts->len - 1;
  parser->pattern_bytes_begin = parts->parts[0].bytes;
  parser->pattern_bytes = parts->parts[0].bytes;
  parser->pattern_bytes_end = parts->parts[0].bytes_end;
}

// The last part that begins at or before `bytes`, or the first part.
static const ink_part_t* last_part_from(const ink_parser_t* parser, const uint8_t* bytes) {
  size_t lo = 0;
  size_t hi = parser->parts_len;
  while (hi - lo > 1) {
    size_t mid = lo + (hi - lo) / 2;
    if ((uintptr_t)parser->parts[mid].bytes <= (uintptr_t)bytes) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return &parser->parts[lo];
}

size_t ink_parser_parts_offset(const ink_parser_t* parser, const uint8_t* bytes) {
  const ink_part_t* part = last_part_from(parser, bytes);
  if ((uintptr_t)bytes >= (uintptr_t)part->bytes && (uintptr_t)bytes <= (uintptr_t)part->bytes_end) {
    return part->offset + (size_t)(bytes - part->bytes);
  }
  const ink_part_t* last = &parser->parts[parser->parts_len - 1];
  return last->offset + (size_t)(last->bytes_end - last->bytes);
}

const uint8_t* ink_parser_parts_bytes_at(const ink_parser_t* parser, size_t offset) {
  size_t lo = 0;
  size_t hi = parser->parts_len - 1;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (parser->parts[mid + 1].offset >= offset) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  const ink_part_t* part = &parser->parts[lo];
  if (offset - part->offset > (size_t)(part->bytes_end - part->bytes)) {
    return part->bytes_end;
  }
  return part->bytes + (offset - part->offset);
}

const uint8_t* ink_parser_parts_end_of(const ink_parser_t* parser, const uint8_t* bytes) {
  const ink_part_t* part = last_part_from(parser, bytes);
  if ((uintptr_t)bytes >= (uintptr_t)part->bytes && (uintptr_t)bytes < (uintptr_t)part->bytes_end) {
    return part->bytes_end;
  }
  return parser->pattern_bytes_end;
}

nk_error_t ink_parser_add_warning(ink_parser_t* parser, nk_warning_t warning, size_t offset, size_t length) {
  if (parser->warnings_len >= parser->warnings_cap) {
    size_t new_cap = parser->warnings_cap == 0 ? 4 : parser->warnings_cap * 2;
    if (new_cap > SIZE_MAX / sizeof(nk_parser_warning_t)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    nk_error_t err = ink_arena_grow(
      &parser->arena,
      (void**)&parser->warnings,
      parser->warnings_cap * sizeof(nk_parser_warning_t),
      new_cap * sizeof(nk_parser_warning_t)
    );
    if (err != NK_SUCCESS) {
      return err;
    }
    parser->warnings_cap = new_cap;
  }

  parser->warnings[parser->warnings_len++] = (nk_parser_warning_t){
    .warning = warning,
    .offset = offset,
    .length = length,
  };
  return NK_SUCCESS;
}

nk_error_t ink_parser_add_error(ink_parser_t* parser, nk_error_t error, size_t offset, size_t length) {
  if (parser->errors_len >= parser->errors_cap) {
    size_t new_cap = parser->errors_cap == 0 ? 4 : parser->errors_cap * 2;
    if (new_cap > SIZE_MAX / sizeof(nk_parser_error_t)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    nk_error_t err = ink_arena_grow(
      &parser->arena,
      (void**)&parser->errors,
      parser->errors_cap * sizeof(nk_parser_error_t),
      new_cap * sizeof(nk_parser_error_t)
    );
    if (err != NK_SUCCESS) {
      return err;
    }
    parser->errors_cap = new_cap;
  }

  parser->errors[parser->errors_len++] = (nk_parser_error_t){
    .error = error,
    .offset = offset,
    .length = length,
  };
  return NK_SUCCESS;
}

static inline void lower_uint32(uint32_t* limit, uint32_t value) {
  if (value < *limit) {
    *limit = value;
  }
}

// The limit of the arena for the limit of all, as the arrays of the nodes and
// the expressions take their bytes out of it.
static inline size_t arena_limit_of(const ink_parser_t* parser, size_t limit) {
  size_t heap = ink_parser_heap_arrays_size(parser);
  return limit > heap ? limit - heap : 0;
}

static inline void lower_size(size_t* limit, size_t value) {
  if (value < *limit) {
    *limit = value;
  }
}

static inline uint64_t written_limit(bool again, uint64_t previous, uint64_t value) {
  return again && previous < value ? previous : value;
}

void ink_parser_write_setting(ink_parser_t* parser, nk_execution_setting_t setting, uint64_t value) {
  nk_execution_settings_t* settings = &parser->execution_settings;
  nk_pattern_limits_t* specified = &settings->pattern_limits;
  nk_match_limits_t* match_limits = &settings->match_limits;
  nk_pattern_limits_t* limits = &parser->limits;
  bool again = (settings->specified & setting) != 0;
  settings->specified |= setting;
  switch (setting) {
    case NK_EXECUTION_SETTING_MAX_INTERVAL_BOUND:
      specified->max_interval_bound = (uint32_t)written_limit(again, specified->max_interval_bound, value);
      lower_uint32(&limits->max_interval_bound, (uint32_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_PARSE_DEPTH:
      specified->max_parse_depth = (uint32_t)written_limit(again, specified->max_parse_depth, value);
      lower_uint32(&limits->max_parse_depth, (uint32_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_PARSE_ARENA_SIZE:
      specified->max_parse_arena_size = (size_t)written_limit(again, specified->max_parse_arena_size, value);
      lower_size(&limits->max_parse_arena_size, (size_t)value);
      lower_size(&parser->arena.size_limit, arena_limit_of(parser, (size_t)value));
      break;
    case NK_EXECUTION_SETTING_MAX_PARSE_STACK_SIZE:
      specified->max_parse_stack_size = (size_t)written_limit(again, specified->max_parse_stack_size, value);
      lower_size(&limits->max_parse_stack_size, (size_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_NFA_SIZE:
      specified->max_nfa_size = (size_t)written_limit(again, specified->max_nfa_size, value);
      lower_size(&limits->max_nfa_size, (size_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_DFA_CACHE_SIZE:
      specified->max_dfa_cache_size = (size_t)written_limit(again, specified->max_dfa_cache_size, value);
      lower_size(&limits->max_dfa_cache_size, (size_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_PIKE_CACHE_SIZE:
      specified->max_pike_cache_size = (size_t)written_limit(again, specified->max_pike_cache_size, value);
      lower_size(&limits->max_pike_cache_size, (size_t)value);
      break;
    case NK_EXECUTION_SETTING_MAX_MATCH_STACK_SIZE:
      match_limits->max_match_stack_size = (size_t)written_limit(again, match_limits->max_match_stack_size, value);
      break;
    case NK_EXECUTION_SETTING_MAX_MEMO_TABLE_SIZE:
      match_limits->max_memo_table_size = (size_t)written_limit(again, match_limits->max_memo_table_size, value);
      break;
    case NK_EXECUTION_SETTING_MATCH_TIMEOUT_NS:
      match_limits->match_timeout_ns = written_limit(again, match_limits->match_timeout_ns, value);
      break;
    case NK_EXECUTION_SETTING_MEMO_TABLE:
      settings->match_options.memo_table = (nk_memo_table_strategy_t)value;
      break;
    case NK_EXECUTION_SETTING_UPGRADE_LEN:
      settings->match_options.upgrade_len = (size_t)value;
      break;
    case NK_EXECUTION_SETTING_UPGRADE_TICKS:
      settings->match_options.upgrade_ticks = (size_t)value;
      break;
    case NK_EXECUTION_SETTING_NO_BACKTRACK:
    case NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE:
      break;
  }
}

const nk_parser_warning_t* ink_parser_warnings(const ink_parser_t* parser, size_t* out_len) {
  *out_len = parser->warnings_len;
  return parser->warnings;
}

const nk_execution_settings_t* ink_parser_execution_settings(const ink_parser_t* parser) {
  return &parser->execution_settings;
}

void ink_parser_free_nodes(ink_parser_t* parser) {
  size_t heap = ink_parser_heap_arrays_size(parser);
  parser->arena.size_limit = parser->arena.size_limit > SIZE_MAX - heap ? SIZE_MAX : parser->arena.size_limit + heap;
  if (parser->nodes != parser->inline_nodes) {
    NARAKU_XFREE_SIZED(parser->nodes, parser->nodes_cap * sizeof(ink_parse_node_t));
  }
  if (parser->class_exprs != parser->inline_class_exprs) {
    NARAKU_XFREE_SIZED(parser->class_exprs, parser->class_exprs_cap * sizeof(ink_parse_class_expr_t));
  }
  parser->nodes = NULL;
  parser->nodes_len = 0;
  parser->nodes_cap = 0;
  parser->class_exprs = NULL;
  parser->class_exprs_len = 0;
  parser->class_exprs_cap = 0;
}

void ink_parser_free(ink_parser_t* parser) {
  ink_parser_free_nodes(parser);
  ink_arena_free(&parser->arena);
  parser->capture_entries = NULL;
  parser->capture_entries_len = 0;
  parser->capture_entries_cap = 0;
  parser->capture_names_map = NULL;
}
