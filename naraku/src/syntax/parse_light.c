#include <naraku/syntax.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/lex.h>
#include <naraku/internal/char_name.h>
#include <naraku/internal/syntax.h>

#include <stdint.h>
#include <string.h>

// The light parser decides as the parser and the resolution of the references
// do, without building the tree. It follows the same steps of parsing, so that
// the errors and the warnings are the same.

// ==========================================================================
//
// The references
//
// ==========================================================================

typedef enum {
  REF_BACK_REF,
  REF_CONDITIONAL,
  REF_CALL,
} ref_kind_t;

typedef struct {
  ref_kind_t kind;
  // `nk_ref_target_kind_t` for a back reference and a condition,
  // `nk_call_target_kind_t` for a call.
  int target_kind;
  ink_pbuf_t name_buf;
  uint32_t capture_num;
  const uint8_t* span_bytes;
  const uint8_t* span_bytes_end;
} ref_t;

typedef struct {
  ink_pbuf_t name_buf;
  const uint8_t* name_bytes;
  const uint8_t* name_bytes_end;
} group_name_t;

typedef struct {
  ink_parser_t* parser;
  // Besides the characters read as they are written and the names of the groups.
  bool fixes_encoding;

  // In the order of the resolution.
  ref_t* refs;
  size_t refs_len;
  size_t refs_cap;

  group_name_t* group_names;
  size_t group_names_len;
  size_t group_names_cap;
} light_parser_t;

static nk_error_t arena_array_reserve(ink_parser_t* parser, void** elems, size_t len, size_t* cap, size_t elem_size) {
  if (len < *cap) {
    return NK_SUCCESS;
  }

  size_t new_cap = *cap == 0 ? 4 : *cap * 2;
  if (new_cap > SIZE_MAX / elem_size) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  nk_error_t err = ink_arena_grow(&parser->arena, elems, *cap * elem_size, new_cap * elem_size);
  if (err != NK_SUCCESS) {
    return err;
  }
  *cap = new_cap;
  return NK_SUCCESS;
}

// `*out_index` is SIZE_MAX if the reference is not recorded.
static nk_error_t add_ref(light_parser_t* light, ref_t ref, size_t* out_index) {
  if (out_index != NULL) {
    *out_index = SIZE_MAX;
  }
  int name_kind = ref.kind == REF_CALL ? (int)NK_CALL_TARGET_KIND_NAME : (int)NK_REF_TARGET_KIND_NAME;
  if (ref.target_kind == name_kind && ref.name_buf.bytes_len == 0) {
    return NK_SUCCESS;  // the target was an error, after recovering
  }
  nk_error_t err =
    arena_array_reserve(light->parser, (void**)&light->refs, light->refs_len, &light->refs_cap, sizeof(ref_t));
  if (err != NK_SUCCESS) {
    return err;
  }
  if (out_index != NULL) {
    *out_index = light->refs_len;
  }
  light->refs[light->refs_len++] = ref;
  return NK_SUCCESS;
}

static nk_error_t add_group_name(light_parser_t* light, const token_t* tok) {
  if (tok->data.named_group.name_buf.bytes_len == 0) {
    return NK_SUCCESS;  // the name was an error, after recovering
  }
  nk_error_t err = arena_array_reserve(
    light->parser,
    (void**)&light->group_names,
    light->group_names_len,
    &light->group_names_cap,
    sizeof(group_name_t)
  );
  if (err != NK_SUCCESS) {
    return err;
  }
  light->group_names[light->group_names_len++] = (group_name_t){
    .name_buf = tok->data.named_group.name_buf,
    .name_bytes = tok->data.named_group.name_bytes,
    .name_bytes_end = tok->data.named_group.name_bytes_end,
  };
  return NK_SUCCESS;
}

// ==========================================================================
//
// What fixes the encoding
//
// ==========================================================================

// The names of `\p{...}` that the compat charset of US-ASCII has, normalized as
// the lookup of the names does.
static const char* const POSIX_PROP_NAMES[] = {
  "alpha",
  "blank",
  "cntrl",
  "digit",
  "graph",
  "lower",
  "print",
  "space",
  "upper",
  "xdigit",
  "word",
  "alnum",
  "ascii",
  "punct",
};

static bool is_posix_prop_name(const ink_pbuf_t* name_buf) {
  char normalized[8];
  size_t len = 0;
  for (size_t i = 0; i < name_buf->bytes_len; i++) {
    uint8_t c = name_buf->bytes[i];
    if (c == '_' || c == '-' || c == ' ' || (c >= '\t' && c <= '\r')) {
      continue;
    }
    if (c >= 0x80 || len == sizeof(normalized)) {
      return false;
    }
    normalized[len++] = (char)(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
  }
  for (size_t i = 0; i < sizeof(POSIX_PROP_NAMES) / sizeof(POSIX_PROP_NAMES[0]); i++) {
    if (strlen(POSIX_PROP_NAMES[i]) == len && memcmp(POSIX_PROP_NAMES[i], normalized, len) == 0) {
      return true;
    }
  }
  return false;
}

static inline void read_code(light_parser_t* light, uint32_t code) {
  if (code >= 0x80) {
    light->fixes_encoding = true;
  }
}

static void read_char_prop(light_parser_t* light, const token_t* tok) {
  if (!light->parser->unicode_consistent && !is_posix_prop_name(&tok->data.char_prop.name_buf)) {
    light->fixes_encoding = true;
  }
}

static void read_char_name(light_parser_t* light, const token_t* tok) {
  const ink_pbuf_t* name = &tok->data.char_name.name_buf;
  if (
    !light->fixes_encoding &&
    (!light->parser->unicode_consistent || !ink_char_name_in_ascii(name->bytes, name->bytes_len))
  ) {
    light->fixes_encoding = true;
  }
}

bool ink_group_names_in_ascii(const ink_parser_t* parser) {
  for (size_t i = 0; i < parser->capture_entries_len; i++) {
    const ink_pbuf_t* name = &parser->capture_entries[i].name_buf;
    for (size_t k = 0; k < name->bytes_len; k++) {
      if (name->bytes[k] >= 0x80) {
        return false;
      }
    }
  }
  return true;
}

// ==========================================================================
//
// Parsing
//
// ==========================================================================

static inline nk_error_t enter_parse_depth(ink_parser_t* parser) {
  if (parser->parse_depth >= parser->limits.max_parse_depth) {
    return NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED;
  }
  if (ink_stack_exhausted(parser)) {
    return NK_ERR_STACK_LIMIT_EXCEEDED;
  }
  parser->parse_depth++;
  return NK_SUCCESS;
}

static inline void leave_parse_depth(ink_parser_t* parser) {
  parser->parse_depth--;
}

static inline bool is_char_class_operator(token_type_t type) {
  return type == TK_CHAR_CLASS_INTERSECTION || type == TK_CHAR_CLASS_DIFFERENCE ||
         type == TK_CHAR_CLASS_SYMMETRIC_DIFFERENCE;
}

static inline bool ends_char_class_operand(const token_t* tok) {
  return tok->type == TK_CHAR_CLASS_CLOSE || tok->type == TK_END || is_char_class_operator(tok->type);
}

static inline bool is_char_class_range_end_token(token_type_t type) {
  return type == TK_CODE || type == TK_CHAR_CLASS_LITERAL_CODE || type == TK_CHAR_CLASS_LITERAL_HYPHEN ||
         type == TK_CHAR_NAME;
}

static nk_error_t light_check_code(light_parser_t* light, const token_t* tok, bool* out_is_valid) {
  ink_parser_t* parser = light->parser;
  *out_is_valid = false;
  if (tok->data.code.is_given_up) {
    return NK_SUCCESS;
  }
  nk_error_t err = ink_encode_code_check(parser->scheme, tok->data.code.value);
  if (err != NK_SUCCESS) {
    set_error_span(parser, tok->data.code.code_bytes, tok->data.code.code_bytes_end);
    // After recovering, the code is not an end of a range to check.
    return recover_from_error(parser, err);
  }
  read_code(light, tok->data.code.value);
  *out_is_valid = true;
  return NK_SUCCESS;
}

// Under `(*string_escapes)`, the codes in the braces of the same `\u{...}` or
// `\x{...}` are one string. `*out_is_valid` is of the first code.
static nk_error_t light_parse_codes(light_parser_t* light, token_t* tok, bool* out_is_valid, bool* out_is_string) {
  ink_parser_t* parser = light->parser;
  *out_is_string = false;
  nk_error_t err = light_check_code(light, tok, out_is_valid);
  while (err == NK_SUCCESS && parser->string_escapes && parser->code_escape_brace_bytes != NULL) {
    *out_is_string = true;
    err = ink_lex_code_in_brace(parser, tok);
    if (err == NK_SUCCESS) {
      bool is_valid;
      err = light_check_code(light, tok, &is_valid);
    }
  }
  return err;
}

typedef struct {
  const uint8_t* span_bytes;
  const uint8_t* span_bytes_end;
  bool has_code;
  uint32_t code;
  bool is_string;
} class_item_t;

static inline bool is_char_class_range_end(token_type_t first_tok_type, const class_item_t* item) {
  return is_char_class_range_end_token(first_tok_type) && !item->is_string;
}

// An escape of a set in a string disjunction is given up.
static nk_error_t light_parse_string_disjunction(light_parser_t* light, const token_t* open_tok) {
  ink_parser_t* parser = light->parser;
  token_t tok;
  while (true) {
    nk_error_t err = ink_lex_in_string_disjunction(parser, &tok);
    if (err != NK_SUCCESS) {
      return err;
    }

    switch (tok.type) {
      case TK_END:
        set_error_span(parser, open_tok->span_bytes, open_tok->span_bytes_end);
        return NK_ERR_UNTERMINATED_STRING_DISJUNCTION;
      case TK_CHAR_TYPE:
      case TK_CHAR_PROP:
      case TK_STRING_DISJUNCTION_OPEN:
        set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
        err = recover_from_error(parser, NK_ERR_SET_IN_STRING_DISJUNCTION);
        break;
      case TK_CODE:
      {
        bool is_valid;
        bool is_string;
        err = light_parse_codes(light, &tok, &is_valid, &is_string);
        break;
      }
      case TK_CHAR_CLASS_LITERAL_CODE:
        read_code(light, tok.data.code.value);
        break;
      case TK_CHAR_NAME:
        read_char_name(light, &tok);
        break;
      case TK_STRING_DISJUNCTION_ALT:
        break;
      case TK_STRING_DISJUNCTION_CLOSE:
        return NK_SUCCESS;
      default:
        return NK_ERR_PARSER_BUG;
    }
    if (err != NK_SUCCESS) {
      return err;
    }
  }
}

static nk_error_t light_parse_char_class_item(light_parser_t* light, token_t* tok, class_item_t* out_item);
static nk_error_t
light_parse_char_class_operand(light_parser_t* light, token_t* tok, bool is_first_operand, bool* out_is_empty);
static nk_error_t light_parse_char_class_body(light_parser_t* light, const uint8_t* char_class_open_span_bytes);

static nk_error_t light_parse_char_class_item(light_parser_t* light, token_t* tok, class_item_t* out_item) {
  ink_parser_t* parser = light->parser;
  out_item->span_bytes = tok->span_bytes;
  out_item->span_bytes_end = tok->span_bytes_end;
  out_item->has_code = false;
  out_item->code = 0;
  out_item->is_string = false;

  switch (tok->type) {
    case TK_CHAR_CLASS_OPEN:
    {
      nk_error_t err = light_parse_char_class_body(light, tok->span_bytes);
      if (err != NK_SUCCESS) {
        return err;
      }
      out_item->span_bytes_end = parser->pattern_bytes;
      return NK_SUCCESS;
    }
    case TK_CODE:
    {
      uint32_t code = tok->data.code.value;
      bool is_valid;
      nk_error_t err = light_parse_codes(light, tok, &is_valid, &out_item->is_string);
      if (err != NK_SUCCESS) {
        return err;
      }
      out_item->span_bytes_end = tok->span_bytes_end;
      out_item->has_code = is_valid && !out_item->is_string;
      out_item->code = code;
      return NK_SUCCESS;
    }
    case TK_STRING_DISJUNCTION_OPEN:
    {
      nk_error_t err = light_parse_string_disjunction(light, tok);
      if (err != NK_SUCCESS) {
        return err;
      }
      out_item->span_bytes_end = parser->pattern_bytes;
      out_item->is_string = true;
      return NK_SUCCESS;
    }
    case TK_CHAR_CLASS_LITERAL_CODE:
      read_code(light, tok->data.code.value);
      out_item->has_code = true;
      out_item->code = tok->data.code.value;
      return NK_SUCCESS;
    case TK_CHAR_CLASS_LITERAL_HYPHEN:
      out_item->has_code = true;
      out_item->code = '-';
      return NK_SUCCESS;
    case TK_CHAR_NAME:
      read_char_name(light, tok);
      return NK_SUCCESS;
    case TK_CHAR_PROP:
      read_char_prop(light, tok);
      return NK_SUCCESS;
    case TK_CHAR_TYPE:
    case TK_POSIX_CHAR_CLASS:
      return NK_SUCCESS;
    default:
      return NK_ERR_PARSER_BUG;
  }
}

static nk_error_t
light_parse_char_class_operand(light_parser_t* light, token_t* tok, bool is_first_operand, bool* out_is_empty) {
  ink_parser_t* parser = light->parser;
  *out_is_empty = true;

  bool hyphen_after_class_is_char = true;
  bool is_leading = is_first_operand;

  while (!ends_char_class_operand(tok)) {
    token_t begin_tok = *tok;
    class_item_t item;
    nk_error_t err = light_parse_char_class_item(light, tok, &item);
    if (err != NK_SUCCESS) {
      return err;
    }

    err = ink_lex_in_char_class(
      parser,
      tok,
      char_class_state_after_item(parser, begin_tok.type, &hyphen_after_class_is_char, &is_leading)
    );
    if (err != NK_SUCCESS) {
      return err;
    }

    if (tok->type == TK_CHAR_CLASS_RANGE_HYPHEN) {
      if (begin_tok.type == TK_CHAR_CLASS_LITERAL_HYPHEN && begin_tok.data.literal_hyphen.is_first) {
        report_warning(
          parser,
          NK_WARN_LITERAL_HYPHEN_AT_BEGINNING_OF_CHAR_CLASS,
          begin_tok.span_bytes,
          begin_tok.span_bytes_end
        );
      }

      err = ink_lex_in_char_class(parser, tok, CC_STATE_WAIT_RANGE_END);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (tok->type == TK_CHAR_CLASS_LITERAL_HYPHEN && tok->data.literal_hyphen.is_last) {
        report_warning(parser, NK_WARN_LITERAL_HYPHEN_AT_END_OF_CHAR_CLASS, tok->span_bytes, tok->span_bytes_end);
      }

      if (!is_char_class_range_end(begin_tok.type, &item)) {
        set_error_span(parser, item.span_bytes, item.span_bytes_end);
        err = recover_from_error(parser, NK_ERR_INVALID_CHAR_CLASS_RANGE);
        if (err != NK_SUCCESS) {
          return err;
        }
      }

      token_type_t end_tok_type = tok->type;
      class_item_t end_item;
      err = light_parse_char_class_item(light, tok, &end_item);
      if (err != NK_SUCCESS) {
        return err;
      }

      // One error for a range: an end is not checked after the beginning is
      // wrong.
      if (is_char_class_range_end(begin_tok.type, &item) && !is_char_class_range_end(end_tok_type, &end_item)) {
        set_error_span(parser, end_item.span_bytes, end_item.span_bytes_end);
        err = recover_from_error(parser, NK_ERR_INVALID_CHAR_CLASS_RANGE);
        if (err != NK_SUCCESS) {
          return err;
        }
      }

      // The order of an end given by a name is not decided by the parser.
      if (item.has_code && end_item.has_code && item.code > end_item.code) {
        set_error_span(parser, item.span_bytes, end_item.span_bytes_end);
        err = recover_from_error(parser, NK_ERR_CHAR_CLASS_RANGE_OUT_OF_ORDER);
        if (err != NK_SUCCESS) {
          return err;
        }
      }
      hyphen_after_class_is_char = true;

      err = ink_lex_in_char_class(parser, tok, CC_STATE_WAIT_RANGE_BEGIN);
      if (err != NK_SUCCESS) {
        return err;
      }
    }

    *out_is_empty = false;
  }

  return NK_SUCCESS;
}

static nk_error_t light_parse_char_class_body_impl(light_parser_t* light, const uint8_t* char_class_open_span_bytes) {
  ink_parser_t* parser = light->parser;

  token_t tok;
  nk_error_t err = ink_lex_in_char_class(parser, &tok, CC_STATE_BEGIN);
  if (err != NK_SUCCESS) {
    return err;
  }

  if (tok.type == TK_CHAR_CLASS_NEGATION) {
    err = ink_lex_in_char_class(parser, &tok, CC_STATE_BEGIN_AFTER_NEGATION);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  if (tok.type == TK_CHAR_CLASS_CLOSE) {
    set_error_span(parser, char_class_open_span_bytes, tok.span_bytes_end);
    return recover_from_error(parser, NK_ERR_EMPTY_CHAR_CLASS);
  }

  bool is_empty = true;
  err = light_parse_char_class_operand(light, &tok, true, &is_empty);
  if (err != NK_SUCCESS) {
    return err;
  }

  size_t operands_len = 0;
  token_type_t operator_type = TK_CHAR_CLASS_INTERSECTION;

  while (is_char_class_operator(tok.type)) {
    if (is_empty) {
      set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
      err = recover_from_error(parser, NK_ERR_EMPTY_CHAR_CLASS_OPERAND);
      if (err != NK_SUCCESS) {
        return err;
      }
    }
    if (operands_len > 0 && tok.type != operator_type) {
      set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
      err = recover_from_error(parser, NK_ERR_MIXED_CHAR_CLASS_OPERATORS);
      if (err != NK_SUCCESS) {
        return err;
      }
    }
    operator_type = tok.type;
    operands_len++;

    token_t operator_tok = tok;
    err = ink_lex_in_char_class(parser, &tok, CC_STATE_WAIT_RANGE_BEGIN);
    if (err != NK_SUCCESS) {
      return err;
    }

    err = light_parse_char_class_operand(light, &tok, false, &is_empty);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (is_empty) {
      set_error_span(parser, operator_tok.span_bytes, operator_tok.span_bytes_end);
      err = recover_from_error(parser, NK_ERR_EMPTY_CHAR_CLASS_OPERAND);
      if (err != NK_SUCCESS) {
        return err;
      }
      is_empty = false;
    }
  }

  if (tok.type != TK_CHAR_CLASS_CLOSE) {
    set_error_span_to_char_at(parser, char_class_open_span_bytes);
    return NK_ERR_UNTERMINATED_CHAR_CLASS;
  }
  if (is_empty) {
    return NK_ERR_PARSER_BUG;
  }
  return NK_SUCCESS;
}

static nk_error_t light_parse_char_class_body(light_parser_t* light, const uint8_t* char_class_open_span_bytes) {
  nk_error_t err = enter_parse_depth(light->parser);
  if (err != NK_SUCCESS) {
    set_error_span_to_char_at(light->parser, char_class_open_span_bytes);
    return err;
  }
  err = light_parse_char_class_body_impl(light, char_class_open_span_bytes);
  leave_parse_depth(light->parser);
  return err;
}

// The shape of what a step parsed, as far as the parser looks at its node when
// parsing.
typedef struct {
  bool is_assertion;
  simple_quantifier_t quantifier;
} light_shape_t;

#define LIGHT_SHAPE_OTHER ((light_shape_t){.is_assertion = false, .quantifier = SIMPLE_QUANTIFIER_NONE})

static inline light_shape_t light_shape_of_quantifier(const token_t* tok) {
  return (light_shape_t){
    .is_assertion = false,
    .quantifier = simple_quantifier_of(
      tok->data.quantifier.min,
      tok->data.quantifier.has_max,
      tok->data.quantifier.max,
      tok->data.quantifier.type
    ),
  };
}

static nk_error_t light_parse_alt(light_parser_t* light, token_t* tok, light_shape_t* out_shape);
static nk_error_t light_parse_concat(light_parser_t* light, token_t* tok, light_shape_t* out_shape);
static nk_error_t light_parse_group_alt_body(light_parser_t* light, token_t* tok, light_shape_t* out_shape);
static nk_error_t light_parse_quantifier(light_parser_t* light, token_t* tok, light_shape_t* out_shape);

typedef struct {
  bool extended_mode;
  bool ignore_case;
  bool dot_allows_newline;
  bool char_type_is_ascii_only;
  bool posix_char_class_is_ascii_only;
  nk_case_fold_t case_fold;
  bool class_sets;
  bool string_escapes;
  bool unicode_consistent;
  bool strict_escapes;
  bool grapheme_cluster_boundaries;
  bool strict_assertion_quantifiers;
  bool character_names;
  bool possessive_intervals;
  bool strict_class_ranges;
} parser_state_t;

static inline void parser_state_save(const ink_parser_t* parser, parser_state_t* out_state) {
  out_state->extended_mode = parser->extended_mode;
  out_state->ignore_case = parser->ignore_case;
  out_state->dot_allows_newline = parser->dot_allows_newline;
  out_state->class_sets = parser->class_sets;
  out_state->string_escapes = parser->string_escapes;
  out_state->unicode_consistent = parser->unicode_consistent;
  out_state->strict_escapes = parser->strict_escapes;
  out_state->grapheme_cluster_boundaries = parser->grapheme_cluster_boundaries;
  out_state->strict_assertion_quantifiers = parser->strict_assertion_quantifiers;
  out_state->character_names = parser->character_names;
  out_state->possessive_intervals = parser->possessive_intervals;
  out_state->strict_class_ranges = parser->strict_class_ranges;
  out_state->char_type_is_ascii_only = parser->char_type_is_ascii_only;
  out_state->posix_char_class_is_ascii_only = parser->posix_char_class_is_ascii_only;
  out_state->case_fold = parser->case_fold;
}

static inline void parser_state_apply_option(ink_parser_t* parser, const token_t* tok) {
  parser->extended_mode = tok->data.option.extended_mode;
  parser->ignore_case = tok->data.option.ignore_case;
  parser->dot_allows_newline = tok->data.option.dot_allows_newline;
  parser->char_type_is_ascii_only = tok->data.option.char_type_is_ascii_only;
  parser->posix_char_class_is_ascii_only = tok->data.option.posix_char_class_is_ascii_only;
}

static inline void parser_state_restore(ink_parser_t* parser, const parser_state_t* state) {
  parser->extended_mode = state->extended_mode;
  parser->ignore_case = state->ignore_case;
  parser->dot_allows_newline = state->dot_allows_newline;
  parser->class_sets = state->class_sets;
  parser->string_escapes = state->string_escapes;
  parser->unicode_consistent = state->unicode_consistent;
  parser->strict_escapes = state->strict_escapes;
  parser->grapheme_cluster_boundaries = state->grapheme_cluster_boundaries;
  parser->strict_assertion_quantifiers = state->strict_assertion_quantifiers;
  parser->character_names = state->character_names;
  parser->possessive_intervals = state->possessive_intervals;
  parser->strict_class_ranges = state->strict_class_ranges;
  parser->char_type_is_ascii_only = state->char_type_is_ascii_only;
  parser->posix_char_class_is_ascii_only = state->posix_char_class_is_ascii_only;
  parser->case_fold = state->case_fold;
}

static nk_error_t light_parse_switches(ink_parser_t* parser, token_t* tok, bool at_pattern_head) {
  while (tok->type == TK_SWITCH) {
    bool is_on = tok->data.switch_.is_on;
    switch (tok->data.switch_.kind) {
      case SWITCH_SETTING:
      case SWITCH_UNKNOWN_SETTING:
      {
        nk_error_t err = read_setting_switch(parser, tok, at_pattern_head);
        if (err != NK_SUCCESS) {
          return err;
        }
        break;
      }
      case SWITCH_CLASS_SETS:
        parser->class_sets = is_on;
        break;
      case SWITCH_STRING_ESCAPES:
        parser->string_escapes = is_on;
        break;
      case SWITCH_UNICODE_CONSISTENT:
        parser->unicode_consistent = is_on;
        break;
      case SWITCH_STRICT_ESCAPES:
        parser->strict_escapes = is_on;
        break;
      case SWITCH_GRAPHEME_CLUSTER_BOUNDARIES:
        parser->grapheme_cluster_boundaries = is_on;
        break;
      case SWITCH_STRICT_ASSERTION_QUANTIFIERS:
        parser->strict_assertion_quantifiers = is_on;
        break;
      case SWITCH_CHARACTER_NAMES:
        parser->character_names = is_on;
        break;
      case SWITCH_POSSESSIVE_INTERVALS:
        parser->possessive_intervals = is_on;
        break;
      case SWITCH_STRICT_CLASS_RANGES:
        parser->strict_class_ranges = is_on;
        break;
      case SWITCH_CASE_FOLD:
        parser->case_fold.kind = tok->data.switch_.case_fold_kind;
        break;
      case SWITCH_CASE_FOLD_LOCALE:
        parser->case_fold.locale = tok->data.switch_.case_fold_locale;
        break;
      case SWITCH_UNDEFINED:
        break;
    }

    nk_error_t err = ink_lex(parser, tok);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

static nk_error_t light_parse_group_alt_body_impl(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  ink_parser_t* parser = light->parser;
  const uint8_t* open_bytes = tok->span_bytes;
  const uint8_t* open_bytes_end = tok->span_bytes_end;
  parser_state_t saved_state;
  parser_state_save(parser, &saved_state);

  nk_error_t err = ink_lex(parser, tok);
  if (err == NK_SUCCESS) {
    err = light_parse_switches(parser, tok, false);
  }
  if (err == NK_SUCCESS) {
    err = light_parse_alt(light, tok, out_shape);
  }
  parser_state_restore(parser, &saved_state);
  if (err != NK_SUCCESS) {
    return err;
  }

  if (tok->type != TK_GROUP_CLOSE) {
    set_error_span(parser, open_bytes, open_bytes_end);
    return NK_ERR_UNTERMINATED_GROUP;
  }
  return NK_SUCCESS;
}

// Inlined so that an element of a sequence is one call.
NARAKU_INLINE nk_error_t light_parse_atom(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  ink_parser_t* parser = light->parser;
  const uint8_t* atom_span_bytes = tok->span_bytes;
  *out_shape = LIGHT_SHAPE_OTHER;

  switch (tok->type) {
    case TK_LITERAL:
    case TK_DOT:
    case TK_CHAR_TYPE:
    case TK_GRAPHEME_CLUSTER:
    case TK_NEWLINE:
      break;
    case TK_CHAR_PROP:
      read_char_prop(light, tok);
      break;
    case TK_CHAR_NAME:
      read_char_name(light, tok);
      break;
    case TK_CODE:
    {
      bool is_valid;
      bool is_string;
      nk_error_t err = light_parse_codes(light, tok, &is_valid, &is_string);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_CHAR_CLASS_OPEN:
    {
      nk_error_t err = light_parse_char_class_body(light, tok->span_bytes);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_ASSERTION:
      *out_shape = (light_shape_t){.is_assertion = true, .quantifier = SIMPLE_QUANTIFIER_NONE};
      break;
    case TK_QUANTIFIER:
    {
      set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
      nk_error_t err = recover_from_error(parser, NK_ERR_NOTHING_TO_REPEAT);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_KEEP:
      if (parser->lookaround_depth > 0) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        nk_error_t err = recover_from_error(parser, NK_ERR_KEEP_IN_LOOKAROUND);
        if (err != NK_SUCCESS) {
          return err;
        }
      }
      break;
    case TK_BACK_REF:
    {
      ref_t ref = {
        .kind = REF_BACK_REF,
        .target_kind = (int)tok->data.back_ref.target_kind,
        .name_buf = tok->data.back_ref.name_buf,
        .capture_num = tok->data.back_ref.capture_num,
        .span_bytes = tok->span_bytes,
        .span_bytes_end = tok->span_bytes_end,
      };
      nk_error_t err = add_ref(light, ref, NULL);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_CALL:
    {
      ref_t ref = {
        .kind = REF_CALL,
        .target_kind = (int)tok->data.call.target_kind,
        .name_buf = tok->data.call.name_buf,
        .capture_num = tok->data.call.capture_num,
        .span_bytes = tok->span_bytes,
        .span_bytes_end = tok->span_bytes_end,
      };
      nk_error_t err = add_ref(light, ref, NULL);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_GROUP_OPEN:
    {
      parser->num_capture_groups++;
      if (parser->num_capture_groups > INK_MAX_CAPTURE_NUM) {
        return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
      }
      light_shape_t shape = LIGHT_SHAPE_OTHER;
      nk_error_t err = light_parse_group_alt_body(light, tok, &shape);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_NAMED_GROUP_OPEN:
    {
      parser->has_named_captures = true;
      parser->num_capture_groups++;
      if (parser->num_capture_groups > INK_MAX_CAPTURE_NUM) {
        return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
      }
      nk_error_t err = add_group_name(light, tok);
      if (err != NK_SUCCESS) {
        return err;
      }
      light_shape_t shape = LIGHT_SHAPE_OTHER;
      err = light_parse_group_alt_body(light, tok, &shape);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_LOOKAROUND_OPEN:
    {
      parser->lookaround_depth++;
      light_shape_t shape = LIGHT_SHAPE_OTHER;
      nk_error_t err = light_parse_group_alt_body(light, tok, &shape);
      parser->lookaround_depth--;
      if (err != NK_SUCCESS) {
        return err;
      }
      *out_shape = (light_shape_t){.is_assertion = true, .quantifier = SIMPLE_QUANTIFIER_NONE};
      break;
    }
    case TK_ATOMIC_OPEN:
    case TK_ABSENCE_OPEN:
    {
      light_shape_t shape = LIGHT_SHAPE_OTHER;
      nk_error_t err = light_parse_group_alt_body(light, tok, &shape);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_OPTION_GROUP_OPEN:
    {
      bool has_flags = tok->data.option.has_flags;
      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);
      parser_state_apply_option(parser, tok);
      nk_error_t err = light_parse_group_alt_body(light, tok, out_shape);
      parser_state_restore(parser, &saved_state);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (has_flags) {
        out_shape->quantifier = SIMPLE_QUANTIFIER_NONE;
      }
      break;
    }
    case TK_OPTION:
    {
      // The rest of the enclosing group is nested in the option.
      nk_error_t err = enter_parse_depth(parser);
      if (err != NK_SUCCESS) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        return err;
      }

      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);
      parser_state_apply_option(parser, tok);

      err = ink_lex(parser, tok);
      if (err == NK_SUCCESS) {
        err = light_parse_alt(light, tok, out_shape);
      }
      parser_state_restore(parser, &saved_state);
      leave_parse_depth(parser);
      return err;
    }
    case TK_CONDITIONAL_OPEN:
    {
      // The condition is resolved before the references in its branches.
      ref_t ref = {
        .kind = REF_CONDITIONAL,
        .target_kind = (int)tok->data.back_ref.target_kind,
        .name_buf = tok->data.back_ref.name_buf,
        .capture_num = tok->data.back_ref.capture_num,
        .span_bytes = atom_span_bytes,
        .span_bytes_end = NULL,
      };
      size_t ref_index = 0;
      nk_error_t err = add_ref(light, ref, &ref_index);
      if (err != NK_SUCCESS) {
        return err;
      }
      const uint8_t* open_bytes = tok->span_bytes;
      const uint8_t* open_bytes_end = tok->span_bytes_end;

      err = enter_parse_depth(parser);
      if (err != NK_SUCCESS) {
        set_error_span(parser, open_bytes, open_bytes_end);
        return err;
      }

      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);

      err = ink_lex(parser, tok);
      if (err == NK_SUCCESS) {
        err = light_parse_switches(parser, tok, false);
      }
      light_shape_t shape = LIGHT_SHAPE_OTHER;
      if (err == NK_SUCCESS) {
        err = light_parse_concat(light, tok, &shape);
      }
      if (err == NK_SUCCESS && tok->type == TK_ALT) {
        err = ink_lex(parser, tok);
        if (err == NK_SUCCESS) {
          err = light_parse_concat(light, tok, &shape);
        }
      }
      while (err == NK_SUCCESS && tok->type == TK_ALT) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        err = recover_from_error(parser, NK_ERR_TOO_MANY_CONDITIONAL_BRANCHES);
        if (err == NK_SUCCESS) {
          err = ink_lex(parser, tok);
        }
        if (err == NK_SUCCESS) {
          err = light_parse_concat(light, tok, &shape);
        }
      }
      parser_state_restore(parser, &saved_state);
      leave_parse_depth(parser);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (tok->type != TK_GROUP_CLOSE) {
        set_error_span(parser, open_bytes, open_bytes_end);
        return NK_ERR_UNTERMINATED_GROUP;
      }
      if (ref_index != SIZE_MAX) {
        light->refs[ref_index].span_bytes_end = tok->span_bytes_end;
      }
      break;
    }
    case TK_GROUP_CLOSE:
      return NK_ERR_UNMATCHED_CLOSE_PARENTHESIS;
    case TK_END:
      return NK_ERR_PARSER_BUG;
    case TK_SWITCH:
    {
      set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
      nk_error_t err = recover_from_error(parser, NK_ERR_MISPLACED_SWITCH);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    default:
      return NK_ERR_PARSER_BUG;
  }

  return ink_lex(parser, tok);
}

static nk_error_t light_parse_quantifier(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  nk_error_t err = light_parse_atom(light, tok, out_shape);
  if (err != NK_SUCCESS) {
    return err;
  }

  while (tok->type == TK_QUANTIFIER) {
    if (light->parser->strict_assertion_quantifiers && out_shape->is_assertion) {
      set_error_span(light->parser, tok->span_bytes, tok->span_bytes_end);
      err = recover_from_error(light->parser, NK_ERR_QUANTIFIED_ASSERTION);
      if (err != NK_SUCCESS) {
        return err;
      }
    }
    warn_nested_quantifier(light->parser, out_shape->quantifier, tok);
    // A repeated assertion is not an assertion.
    *out_shape = light_shape_of_quantifier(tok);

    err = ink_lex(light->parser, tok);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  return NK_SUCCESS;
}

static inline bool ends_concat(const token_t* tok) {
  return tok->type == TK_ALT || tok->type == TK_GROUP_CLOSE || tok->type == TK_END;
}

// A literal, most of a pattern, is read here without the steps of a
// quantifier and an atom.
NARAKU_INLINE nk_error_t light_parse_element(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  ink_parser_t* parser = light->parser;
  if (tok->type != TK_LITERAL) {
    return light_parse_quantifier(light, tok, out_shape);
  }

  *out_shape = LIGHT_SHAPE_OTHER;
  nk_error_t err = ink_lex(parser, tok);
  while (err == NK_SUCCESS && tok->type == TK_QUANTIFIER) {
    warn_nested_quantifier(parser, out_shape->quantifier, tok);
    *out_shape = light_shape_of_quantifier(tok);
    err = ink_lex(parser, tok);
  }
  return err;
}

static nk_error_t light_parse_concat(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  *out_shape = LIGHT_SHAPE_OTHER;
  if (ends_concat(tok)) {
    return NK_SUCCESS;
  }

  // A sequence of more elements is neither an assertion nor a quantifier.
  bool is_first = true;
  while (true) {
    // A quantifier after a literal looks at no more than that it repeats a
    // literal, so the token of the first literal of a run stands for the last.
    if (tok->type == TK_LITERAL && ink_lex_skip_literals(light->parser)) {
      is_first = false;
    }
    light_shape_t shape = LIGHT_SHAPE_OTHER;
    nk_error_t err = light_parse_element(light, tok, &shape);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (ends_concat(tok)) {
      *out_shape = is_first ? shape : LIGHT_SHAPE_OTHER;
      return NK_SUCCESS;
    }
    is_first = false;
  }
}

static nk_error_t light_parse_alt(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  nk_error_t err = light_parse_concat(light, tok, out_shape);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (tok->type != TK_ALT) {
    return NK_SUCCESS;
  }

  *out_shape = LIGHT_SHAPE_OTHER;
  while (tok->type == TK_ALT) {
    err = ink_lex(light->parser, tok);
    if (err != NK_SUCCESS) {
      return err;
    }
    light_shape_t shape = LIGHT_SHAPE_OTHER;
    err = light_parse_concat(light, tok, &shape);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

static nk_error_t light_parse_group_alt_body(light_parser_t* light, token_t* tok, light_shape_t* out_shape) {
  nk_error_t err = enter_parse_depth(light->parser);
  if (err != NK_SUCCESS) {
    set_error_span(light->parser, tok->span_bytes, tok->span_bytes_end);
    return err;
  }
  err = light_parse_group_alt_body_impl(light, tok, out_shape);
  leave_parse_depth(light->parser);
  return err;
}

// ==========================================================================
//
// The resolution of the references
//
// ==========================================================================

static nk_error_t build_capture_entries(light_parser_t* light) {
  ink_parser_t* parser = light->parser;
  if (parser->has_named_captures) {
    for (size_t i = 0; i < light->group_names_len; i++) {
      size_t entry_index = SIZE_MAX;
      const group_name_t* group_name = &light->group_names[i];
      nk_error_t err = ink_capture_entry_for_name(parser, &group_name->name_buf, &entry_index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_capture_entry_t* entry = &parser->capture_entries[entry_index];
      if (entry->capture_nums_len == 0) {
        entry->name_offset = ink_parser_offset(parser, group_name->name_bytes);
        entry->name_length = ink_parser_offset(parser, group_name->name_bytes_end) - entry->name_offset;
      }
      err = ink_append_capture_num(&parser->arena, entry, (uint32_t)(i + 1));
      if (err != NK_SUCCESS) {
        return err;
      }
    }
    parser->num_capture_groups = (uint32_t)light->group_names_len;
  }
  return NK_SUCCESS;
}

static nk_error_t ref_error(ink_parser_t* parser, const ref_t* ref, nk_error_t err) {
  set_error_span(parser, ref->span_bytes, ref->span_bytes_end);
  return recover_from_error(parser, err);
}

static nk_error_t resolve_ref(ink_parser_t* parser, const ref_t* ref) {
  bool by_name = false;
  bool by_capture_num = false;
  switch (ref->kind) {
    case REF_BACK_REF:
    case REF_CONDITIONAL:
      by_name = ref->target_kind == (int)NK_REF_TARGET_KIND_NAME;
      by_capture_num = ref->target_kind == (int)NK_REF_TARGET_KIND_CAPTURE_NUM;
      break;
    case REF_CALL:
      if (ref->target_kind == (int)NK_CALL_TARGET_KIND_ROOT) {
        return NK_SUCCESS;
      }
      by_name = ref->target_kind == (int)NK_CALL_TARGET_KIND_NAME;
      by_capture_num = ref->target_kind == (int)NK_CALL_TARGET_KIND_CAPTURE_NUM;
      break;
  }

  if (parser->has_named_captures) {
    if (!by_name) {
      return ref_error(parser, ref, NK_ERR_NUMBERED_REF_WITH_NAMED_GROUPS);
    }
    size_t entry_index = SIZE_MAX;
    if (ink_find_capture_entry(parser, &ref->name_buf, &entry_index) != NK_SUCCESS) {
      return ref_error(parser, ref, NK_ERR_UNDEFINED_GROUP);
    }
    if (ref->kind == REF_CALL && parser->capture_entries[entry_index].capture_nums_len != 1) {
      return ref_error(parser, ref, NK_ERR_AMBIGUOUS_SUBEXP_CALL);
    }
    return NK_SUCCESS;
  }

  if (!by_capture_num || ref->capture_num == 0 || ref->capture_num > parser->num_capture_groups) {
    return ref_error(parser, ref, NK_ERR_UNDEFINED_GROUP);
  }
  return NK_SUCCESS;
}

static nk_error_t resolve_refs(light_parser_t* light) {
  ink_parser_t* parser = light->parser;
  ink_clear_capture_data(parser);
  parser->error_bytes = NULL;
  parser->error_bytes_end = NULL;

  nk_error_t err = build_capture_entries(light);
  if (err != NK_SUCCESS) {
    return err;
  }
  for (size_t i = 0; i < light->refs_len; i++) {
    err = resolve_ref(parser, &light->refs[i]);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

// ==========================================================================
//
// The entry
//
// ==========================================================================

static nk_error_t parse_light(light_parser_t* light) {
  ink_parser_t* parser = light->parser;

  token_t tok;
  nk_error_t err = ink_lex(parser, &tok);
  if (err != NK_SUCCESS) {
    return err;
  }

  light_shape_t shape = LIGHT_SHAPE_OTHER;
  err = light_parse_switches(parser, &tok, true);
  if (err == NK_SUCCESS) {
    err = light_parse_alt(light, &tok, &shape);
  }
  while (err == NK_SUCCESS && tok.type == TK_GROUP_CLOSE && parser->code_escape_brace_bytes == NULL) {
    set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
    err = recover_from_error(parser, NK_ERR_UNMATCHED_CLOSE_PARENTHESIS);
    if (err == NK_SUCCESS) {
      err = ink_lex(parser, &tok);
    }
    if (err == NK_SUCCESS) {
      err = light_parse_alt(light, &tok, &shape);
    }
  }
  if (err != NK_SUCCESS) {
    if (parser->error_bytes == NULL) {
      parser->error_bytes = tok.span_bytes;
      parser->error_bytes_end = tok.span_bytes_end;
    }
    return err;
  }

  if (parser->code_escape_brace_bytes != NULL) {
    set_error_span(parser, parser->code_escape_brace_bytes, parser->code_escape_brace_bytes_end);
    return NK_ERR_UNTERMINATED_CODE_ESCAPE;
  }
  if (tok.type != TK_END) {
    return NK_ERR_PARSER_BUG;
  }
  if (parser->warnings_error != NK_SUCCESS) {
    return parser->warnings_error;
  }

  err = resolve_refs(light);
  if (err != NK_SUCCESS) {
    return err;
  }
  return parser->warnings_error;
}

// A stable sort: the errors are found out of order when an error is reported
// at the end of what it is about, and the errors of the references are found
// after parsing.
static nk_error_t sort_errors_by_offset(ink_parser_t* parser) {
  size_t n = parser->errors_len;
  bool is_sorted = true;
  for (size_t i = 1; is_sorted && i < n; i++) {
    is_sorted = parser->errors[i - 1].offset <= parser->errors[i].offset;
  }
  if (is_sorted) {
    return NK_SUCCESS;
  }

  if (n > SIZE_MAX / sizeof(nk_parser_error_t)) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  nk_parser_error_t* buffer = NULL;
  nk_error_t err = ink_arena_alloc(&parser->arena, n * sizeof(nk_parser_error_t), (void**)&buffer);
  if (err != NK_SUCCESS) {
    return err;
  }
  nk_parser_error_t* src = parser->errors;
  nk_parser_error_t* dst = buffer;
  for (size_t width = 1; width < n; width *= 2) {
    for (size_t lo = 0; lo < n; lo += 2 * width) {
      size_t mid = n - lo > width ? lo + width : n;
      size_t hi = n - mid > width ? mid + width : n;
      size_t i = lo;
      size_t j = mid;
      size_t k = lo;
      while (i < mid && j < hi) {
        dst[k++] = src[j].offset < src[i].offset ? src[j++] : src[i++];
      }
      while (i < mid) {
        dst[k++] = src[i++];
      }
      while (j < hi) {
        dst[k++] = src[j++];
      }
    }
    nk_parser_error_t* tmp = src;
    src = dst;
    dst = tmp;
  }
  if (src != parser->errors) {
    for (size_t i = 0; i < n; i++) {
      parser->errors[i] = src[i];
    }
  }
  return NK_SUCCESS;
}

static nk_error_t parse_light_by(light_parser_t* light) {
  ink_parser_t* parser = light->parser;
  ink_stack_base_init(parser);

  nk_error_t err = parse_light(light);
  nk_error_category_t category = nk_error_category(err);
  if (!parser->recovers_errors || category == NK_ERROR_CATEGORY_RESOURCE || category == NK_ERROR_CATEGORY_INTERNAL) {
    return err;
  }

  // The error that stops parsing is the last of the errors.
  if (err != NK_SUCCESS) {
    size_t offset =
      ink_parser_offset(parser, parser->error_bytes != NULL ? parser->error_bytes : parser->pattern_bytes);
    size_t offset_end = parser->error_bytes_end != NULL ? ink_parser_offset(parser, parser->error_bytes_end) : offset;
    nk_error_t add_err = ink_parser_add_error(parser, err, offset, offset_end >= offset ? offset_end - offset : 0);
    if (add_err != NK_SUCCESS) {
      return add_err;
    }
  }
  if (parser->errors_len == 0) {
    return NK_SUCCESS;
  }

  // The first error found is the one of the parser.
  nk_parser_error_t first = parser->errors[0];
  parser->error_bytes = ink_parser_bytes_at(parser, first.offset);
  parser->error_bytes_end = ink_parser_bytes_at(parser, first.offset + first.length);
  nk_error_t sort_err = sort_errors_by_offset(parser);
  if (sort_err != NK_SUCCESS) {
    return sort_err;
  }
  return first.error;
}

nk_error_t ink_parse_light(ink_parser_t* parser) {
  light_parser_t light = {.parser = parser};
  return parse_light_by(&light);
}

// As Ruby makes a string literal of a Unicode escape one of UTF-8, unless the
// pattern writes other characters out of ASCII, and a regexp literal of an
// escape of a byte out of ASCII in a source of US-ASCII one of ASCII-8BIT.
nk_error_t ink_switched_encoding(
  const uint8_t* pattern_bytes,
  const uint8_t* pattern_bytes_end,
  nk_scheme_t scheme,
  nk_error_t error,
  nk_parser_options_t options,
  const ink_parts_t* parts,
  nk_parse_light_encoding_t* out_encoding
) {
  *out_encoding = NK_PARSE_LIGHT_ENCODING_GIVEN;
  if (
    error != NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING &&
    (scheme != NK_SCHEME_US_ASCII || nk_error_category(error) != NK_ERROR_CATEGORY_PATTERN)
  ) {
    return NK_SUCCESS;
  }
  const ink_part_t whole = {.bytes = pattern_bytes, .bytes_end = pattern_bytes_end};
  const ink_parts_t whole_parts = {.parts = &whole, .len = 1};
  const ink_parts_t* read_parts = parts != NULL ? parts : &whole_parts;
  for (size_t i = 0; i < read_parts->len; i++) {
    for (const uint8_t* p = read_parts->parts[i].bytes; p < read_parts->parts[i].bytes_end; p++) {
      if (*p >= 0x80) {
        return NK_SUCCESS;
      }
    }
  }
  ink_parser_t parser;
  nk_error_t err = ink_parser_init(pattern_bytes, pattern_bytes_end, NULL, NK_SCHEME_US_ASCII, options, &parser);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (parts != NULL) {
    ink_parser_set_parts(&parser, parts);
  }
  parser.recovers_errors = true;
  err = ink_parse_light(&parser);
  nk_error_category_t category = nk_error_category(err);
  if (category == NK_ERROR_CATEGORY_RESOURCE || category == NK_ERROR_CATEGORY_INTERNAL) {
    ink_parser_free(&parser);
    return err;
  }
  bool byte_escapes = false;
  bool code_escapes = false;
  for (size_t i = 0; i < parser.errors_len; i++) {
    switch (parser.errors[i].error) {
      case NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE:
      case NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE:
        byte_escapes = true;
        break;
      case NK_ERR_INVALID_CODE_POINT:
      case NK_ERR_CODE_POINT_OUT_OF_RANGE:
        code_escapes = true;
        break;
      default:
        break;
    }
  }
  ink_parser_free(&parser);
  if (byte_escapes && scheme == NK_SCHEME_US_ASCII) {
    *out_encoding = NK_PARSE_LIGHT_ENCODING_ASCII_8BIT;
  } else if (!byte_escapes && !code_escapes && error == NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING) {
    *out_encoding = NK_PARSE_LIGHT_ENCODING_UTF_8;
  }
  return NK_SUCCESS;
}

static nk_error_t parse_light_with(light_parser_t* light, const ink_parts_t* parts, bool recovers_errors) {
  ink_parser_t* parser = light->parser;
  if (parts == NULL) {
    parser->recovers_errors = recovers_errors;
    return parse_light_by(light);
  }

  ink_parser_set_parts(parser, parts);
  parser->recovers_errors = true;
  nk_error_t err = parse_light_by(light);
  nk_error_category_t category = nk_error_category(err);
  if (category == NK_ERROR_CATEGORY_RESOURCE || category == NK_ERROR_CATEGORY_INTERNAL) {
    return err;
  }
  for (size_t i = 0; i < parser->errors_len; i++) {
    const nk_parser_error_t* e = &parser->errors[i];
    if (ink_is_fragment_error(e->error)) {
      parser->error_bytes = ink_parser_bytes_at(parser, e->offset);
      parser->error_bytes_end = ink_parser_bytes_at(parser, e->offset + e->length);
      return e->error;
    }
  }
  return NK_SUCCESS;
}

nk_parse_light_result_t ink_parse_light_by_scheme(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const ink_parts_t* parts,
  const nk_parse_light_callbacks_t* callbacks
) {
  const uint8_t* pattern_bytes_end = ink_bytes_end(pattern_bytes, pattern_bytes_len);
  nk_parse_light_result_t result = {.encoding = NK_PARSE_LIGHT_ENCODING_GIVEN};
  ink_parser_t parser;
  light_parser_t light = {.parser = &parser};
  bool recovers_errors = callbacks != NULL && callbacks->error != NULL;
  result.error = ink_parser_init(pattern_bytes, pattern_bytes_end, NULL, scheme, options, &parser);
  if (result.error != NK_SUCCESS) {
    return result;
  }
  result.error = parse_light_with(&light, parts, recovers_errors);

  if (!fixed_encoding && !no_encoding && result.error != NK_SUCCESS) {
    nk_parse_light_encoding_t switched;
    nk_error_t err =
      ink_switched_encoding(pattern_bytes, pattern_bytes_end, scheme, result.error, options, parts, &switched);
    if (err != NK_SUCCESS) {
      result.error = err;
    } else if (switched != NK_PARSE_LIGHT_ENCODING_GIVEN) {
      ink_parser_free(&parser);
      result.encoding = switched;
      light = (light_parser_t){.parser = &parser};
      nk_scheme_t switched_scheme = switched == NK_PARSE_LIGHT_ENCODING_UTF_8 ? NK_SCHEME_UTF_8 : NK_SCHEME_SINGLE_BYTE;
      result.error = ink_parser_init(pattern_bytes, pattern_bytes_end, NULL, switched_scheme, options, &parser);
      if (result.error != NK_SUCCESS) {
        return result;
      }
      result.error = parse_light_with(&light, parts, recovers_errors);
    }
  }

  if (result.error != NK_SUCCESS) {
    if (parser.error_bytes != NULL && (parser.parts != NULL || parser.error_bytes >= parser.pattern_bytes_begin)) {
      result.error_offset = ink_parser_offset(&parser, parser.error_bytes);
      size_t offset_end =
        parser.error_bytes_end != NULL ? ink_parser_offset(&parser, parser.error_bytes_end) : result.error_offset;
      if (offset_end >= result.error_offset) {
        result.error_length = offset_end - result.error_offset;
      }
    }
  } else {
    result.num_capture_groups = parser.num_capture_groups;
    result.has_named_captures = parser.has_named_captures;
    if (
      result.encoding == NK_PARSE_LIGHT_ENCODING_GIVEN && !fixed_encoding && parser.ascii_compatible &&
      !light.fixes_encoding && !parser.has_non_ascii_literal && ink_group_names_in_ascii(&parser)
    ) {
      result.encoding = NK_PARSE_LIGHT_ENCODING_NOT_FIXED;
    }
  }

  if (recovers_errors) {
    for (size_t i = 0; i < parser.errors_len; i++) {
      const nk_parser_error_t* e = &parser.errors[i];
      if (parts == NULL || ink_is_fragment_error(e->error)) {
        callbacks->error(callbacks->data, e->error, e->offset, e->length);
      }
    }
  }
  if (callbacks != NULL && callbacks->warning != NULL) {
    for (size_t i = 0; i < parser.warnings_len; i++) {
      const nk_parser_warning_t* w = &parser.warnings[i];
      callbacks->warning(callbacks->data, w->warning, w->offset, w->length);
    }
  }
  if (result.error == NK_SUCCESS && callbacks != NULL && callbacks->named_capture != NULL) {
    for (size_t i = 0; i < parser.capture_entries_len; i++) {
      const ink_capture_entry_t* entry = &parser.capture_entries[i];
      callbacks->named_capture(
        callbacks->data,
        entry->name_buf.bytes,
        entry->name_buf.bytes_len,
        entry->name_offset,
        entry->name_length,
        entry->capture_nums,
        entry->capture_nums_len
      );
    }
  }

  ink_parser_free(&parser);
  return result;
}

nk_parse_light_result_t nk_parse_light(
  const uint8_t* pattern_bytes,
  size_t pattern_bytes_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_light_callbacks_t* callbacks
) {
  return ink_parse_light_by_scheme(
    pattern_bytes,
    pattern_bytes_len,
    enc->scheme,
    options,
    fixed_encoding,
    no_encoding,
    NULL,
    callbacks
  );
}

typedef struct {
  const nk_fragment_t* fragments;
  const size_t* fragment_offsets;  // where each fragment begins among the fragments joined
  size_t fragments_len;
  const nk_parse_fragments_callbacks_t* callbacks;
} fragment_errors_t;

static void
place_in_fragments(const fragment_errors_t* errors, size_t offset, size_t* out_fragment_index, size_t* out_offset) {
  if (errors->fragments_len == 0) {
    *out_fragment_index = 0;
    *out_offset = offset;
    return;
  }
  size_t lo = 0;
  size_t hi = errors->fragments_len - 1;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (offset < errors->fragment_offsets[mid] + errors->fragments[mid].bytes_len) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  *out_fragment_index = lo;
  *out_offset = offset - errors->fragment_offsets[lo];
}

static void report_fragment_error(void* data, nk_error_t error, size_t offset, size_t length) {
  const fragment_errors_t* errors = data;
  size_t fragment_index;
  size_t fragment_offset;
  place_in_fragments(errors, offset, &fragment_index, &fragment_offset);
  errors->callbacks->error(errors->callbacks->data, error, fragment_index, fragment_offset, length);
}

// The fragments joined, and the places of the interpolations in them, are
// counted against the limit of the arena whether or not they are joined, so
// that the result does not depend on how the fragments lie in memory.
static nk_error_t check_joined_size(size_t len, size_t interpolations_len, size_t size_limit) {
  size_t margin = 2 * INK_ARENA_ALIGN;
  if (
    len <= SIZE_MAX - 1 - margin && interpolations_len <= (SIZE_MAX - 1 - len - margin) / sizeof(const uint8_t*) &&
    len + 1 + interpolations_len * sizeof(const uint8_t*) + margin <= size_limit
  ) {
    return NK_SUCCESS;
  }

  ink_arena_t arena;
  ink_arena_init(&arena, size_limit);
  void* bytes = NULL;
  nk_error_t err = ink_arena_alloc(&arena, len + 1, &bytes);
  if (err == NK_SUCCESS && interpolations_len > SIZE_MAX / sizeof(const uint8_t*)) {
    err = NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  if (err == NK_SUCCESS && interpolations_len > 0) {
    void* interpolations = NULL;
    err = ink_arena_alloc(&arena, interpolations_len * sizeof(const uint8_t*), &interpolations);
  }
  ink_arena_free(&arena);
  return err;
}

nk_parse_fragments_result_t ink_parse_fragments_by_scheme(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  nk_scheme_t scheme,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_fragments_callbacks_t* callbacks
) {
  nk_parse_fragments_result_t result = {0};

  // A part is read in place unless it has the bytes of more than one fragment,
  // or the parts are not one after another in memory, which the offsets of
  // the places in them need.
  size_t len = 0;
  size_t parts_len = 1;
  size_t interpolations_len = 0;
  bool joins = false;
  bool part_has_bytes = false;
  const uint8_t* first_bytes = NULL;
  const uint8_t* last_bytes_end = NULL;
  for (size_t i = 0; i < fragments_len; i++) {
    size_t fragment_len = fragments[i].bytes_len;
    if (fragment_len >= SIZE_MAX - len) {
      result.error = NK_ERR_MEMORY_ALLOCATION_FAILED;
      return result;
    }
    len += fragment_len;
    if (fragments[i].after_interpolation) {
      parts_len++;
      interpolations_len++;
      part_has_bytes = false;
    }
    if (fragment_len == 0) {
      continue;
    }
    if (part_has_bytes || (last_bytes_end != NULL && (uintptr_t)fragments[i].bytes < (uintptr_t)last_bytes_end)) {
      joins = true;
    }
    part_has_bytes = true;
    if (first_bytes == NULL) {
      first_bytes = fragments[i].bytes;
    }
    last_bytes_end = fragments[i].bytes + fragment_len;
  }

  result.error = check_joined_size(len, interpolations_len, options.limits.max_parse_arena_size);
  if (result.error != NK_SUCCESS) {
    return result;
  }

  ink_arena_t arena;
  ink_arena_init(&arena, SIZE_MAX);
  ink_part_t inline_parts[8];
  ink_part_t* parts = inline_parts;
  if (parts_len > sizeof(inline_parts) / sizeof(inline_parts[0])) {
    result.error = parts_len > SIZE_MAX / sizeof(ink_part_t)
                     ? NK_ERR_MEMORY_ALLOCATION_FAILED
                     : ink_arena_alloc(&arena, parts_len * sizeof(ink_part_t), (void**)&parts);
  }
  size_t inline_fragment_offsets[8];
  size_t* fragment_offsets = inline_fragment_offsets;
  if (
    result.error == NK_SUCCESS && fragments_len > sizeof(inline_fragment_offsets) / sizeof(inline_fragment_offsets[0])
  ) {
    result.error = fragments_len > SIZE_MAX / sizeof(size_t)
                     ? NK_ERR_MEMORY_ALLOCATION_FAILED
                     : ink_arena_alloc(&arena, fragments_len * sizeof(size_t), (void**)&fragment_offsets);
  }
  uint8_t* joined = NULL;
  if (result.error == NK_SUCCESS && joins) {
    result.error = ink_arena_alloc(&arena, len + 1, (void**)&joined);
  }
  if (result.error != NK_SUCCESS) {
    ink_arena_free(&arena);
    return result;
  }

  // An empty part is put where the part before it ends.
  static const uint8_t no_bytes[1] = {0};
  const uint8_t* p = joins ? joined : first_bytes != NULL ? first_bytes : no_bytes;
  size_t k = 0;
  size_t offset = 0;
  parts[0] = (ink_part_t){.bytes = p, .bytes_end = p, .offset = 0};
  for (size_t i = 0; i < fragments_len; i++) {
    if (fragments[i].after_interpolation) {
      p = parts[k].bytes_end;
      parts[++k] = (ink_part_t){.bytes = p, .bytes_end = p, .offset = offset};
    }
    fragment_offsets[i] = offset;
    size_t fragment_len = fragments[i].bytes_len;
    offset += fragment_len;
    if (fragment_len == 0) {
      continue;
    }
    if (joins) {
      memcpy((uint8_t*)parts[k].bytes_end, fragments[i].bytes, fragment_len);
      parts[k].bytes_end += fragment_len;
    } else {
      parts[k].bytes = fragments[i].bytes;
      parts[k].bytes_end = fragments[i].bytes + fragment_len;
    }
  }

  const ink_parts_t fragment_parts = {.parts = parts, .len = parts_len};
  fragment_errors_t errors = {
    .fragments = fragments,
    .fragment_offsets = fragment_offsets,
    .fragments_len = fragments_len,
    .callbacks = callbacks,
  };
  const nk_parse_light_callbacks_t light_callbacks = {
    .data = &errors,
    .error = callbacks != NULL && callbacks->error != NULL ? report_fragment_error : NULL,
  };
  nk_parse_light_result_t light =
    ink_parse_light_by_scheme(NULL, 0, scheme, options, fixed_encoding, no_encoding, &fragment_parts, &light_callbacks);

  result.error = light.error;
  if (light.error != NK_SUCCESS) {
    place_in_fragments(&errors, light.error_offset, &result.error_fragment_index, &result.error_offset);
    result.error_length = light.error_length;
  }
  ink_arena_free(&arena);
  return result;
}

nk_parse_fragments_result_t nk_parse_fragments(
  const nk_fragment_t* fragments,
  size_t fragments_len,
  const nk_encoding_t* enc,
  nk_parser_options_t options,
  bool fixed_encoding,
  bool no_encoding,
  const nk_parse_fragments_callbacks_t* callbacks
) {
  return ink_parse_fragments_by_scheme(
    fragments,
    fragments_len,
    enc->scheme,
    options,
    fixed_encoding,
    no_encoding,
    callbacks
  );
}
