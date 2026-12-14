#include <naraku/syntax.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/lex.h>
#include <naraku/internal/syntax.h>

#include <string.h>
#include <stdint.h>

static inline size_t span_offset_from_bytes(ink_parser_t* parser, const uint8_t* span_bytes) {
  return (size_t)(span_bytes - parser->pattern_bytes_begin);
}

static inline size_t span_length_from_bytes(const uint8_t* span_bytes, const uint8_t* span_bytes_end) {
  return (size_t)(span_bytes_end - span_bytes);
}

// The nodes and the expressions grow out of the arena, which keeps no old arrays, but within its limit, which
// counts the items in the parser as those of the heap.
static nk_error_t
heap_array_reserve(ink_parser_t* parser, void** elems, void* inline_elems, size_t len, size_t* cap, size_t elem_size) {
  if (len < *cap) {
    return NK_SUCCESS;
  }

  size_t new_cap = *cap == 0 ? INK_PARSER_INLINE_ITEMS : *cap * 2;
  if (new_cap > SIZE_MAX / elem_size) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  size_t added = (new_cap - *cap) * elem_size;
  // The limit of the arena leaves out the bytes of these arrays.
  ink_arena_t* arena = &parser->arena;
  if (arena->size > arena->size_limit || added > arena->size_limit - arena->size) {
    return NK_ERR_ARENA_SIZE_LIMIT_EXCEEDED;
  }
  void* grown;
  if (*cap == 0) {
    grown = inline_elems;
  } else if (*elems == inline_elems) {
    grown = NARAKU_XMALLOC(new_cap * elem_size);
    if (grown != NULL) {
      memcpy(grown, inline_elems, *cap * elem_size);
    }
  } else {
    grown = NARAKU_XREALLOC_SIZED(*elems, new_cap * elem_size, *cap * elem_size);
  }
  if (grown == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  *elems = grown;
  *cap = new_cap;
  arena->size_limit -= added;
  return NK_SUCCESS;
}

/**
 * The depth of parsing is the nesting of groups and classes, as the recursion
 * of the parser in one of them is bounded.
 */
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

#define NO_INDEX SIZE_MAX

static nk_error_t parse_char_class_item(ink_parser_t* parser, token_t* tok, size_t* out_index);
static nk_error_t
parse_char_class_operand(ink_parser_t* parser, token_t* tok, bool is_first_operand, size_t* out_index);
static nk_error_t
parse_char_class_body(ink_parser_t* parser, const uint8_t* char_class_open_span_bytes, size_t* out_index);

static inline ink_flat_class_expr_t* class_expr_at(ink_parser_t* parser, size_t index) {
  return &parser->class_exprs[index].flat;
}

static inline size_t class_expr_start(const ink_parser_t* parser, size_t index) {
  return index + 1 - parser->class_exprs[index].flat.subtree_end;
}

// The children of the expression at `index` are the subtrees from `start` to it.
static bool
class_expr_has_empty_string(const ink_parser_t* parser, nk_class_expr_type_t type, size_t start, size_t index) {
  size_t count = 0;
  size_t found = 0;
  bool first = false;
  for (size_t child = index; child > start;) {
    child--;
    first = parser->class_exprs[child].has_empty_string;
    count++;
    found += first ? 1 : 0;
    child = class_expr_start(parser, child);
  }
  switch (type) {
    case NK_CLASS_EXPR_STRING:
      return count == 0;
    case NK_CLASS_EXPR_UNION:
      return found > 0;
    case NK_CLASS_EXPR_INTERSECTION:
      return found == count;
    case NK_CLASS_EXPR_DIFFERENCE:
      return first && found == 1;
    case NK_CLASS_EXPR_SYMMETRIC_DIFFERENCE:
      return found % 2 != 0;
    default:
      return false;
  }
}

// The subtree of the expression begins at `start`, after which its children are.
static nk_error_t push_class_expr(
  ink_parser_t* parser,
  nk_class_expr_type_t type,
  const uint8_t* span_bytes,
  const uint8_t* span_bytes_end,
  size_t start,
  size_t* out_index
) {
  nk_error_t err = heap_array_reserve(
    parser,
    (void**)&parser->class_exprs,
    parser->inline_class_exprs,
    parser->class_exprs_len,
    &parser->class_exprs_cap,
    sizeof(ink_parse_class_expr_t)
  );
  if (err != NK_SUCCESS) {
    return err;
  }
  size_t index = parser->class_exprs_len++;
  parser->class_exprs[index] = (ink_parse_class_expr_t){
    .flat =
      {
        .type = (nk_class_expr_type_value_t)type,
        .subtree_end = index + 1 - start,
        .code = 0,
        .char_type = NK_CHAR_TYPE_WORD,
        .posix_bracket = NK_POSIX_BRACKET_ALNUM,
        .flags = INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE,
        .name = NULL,
        .name_len = 0,
        .name_offset = 0,
        .name_length = 0,
        .span_offset = span_offset_from_bytes(parser, span_bytes),
        .span_length = span_length_from_bytes(span_bytes, span_bytes_end),
      },
    .has_empty_string = class_expr_has_empty_string(parser, type, start, index),
  };
  *out_index = index;
  return NK_SUCCESS;
}

static inline void set_class_expr_name(
  ink_parser_t* parser,
  ink_flat_class_expr_t* expr,
  const ink_pbuf_t* name_buf,
  const uint8_t* name_bytes,
  const uint8_t* name_bytes_end
) {
  expr->name = name_buf->bytes;
  expr->name_len = name_buf->bytes_len;
  expr->name_offset = span_offset_from_bytes(parser, name_bytes);
  expr->name_length = span_length_from_bytes(name_bytes, name_bytes_end);
}

static inline const uint8_t* class_expr_span_bytes(ink_parser_t* parser, size_t index) {
  return parser->pattern_bytes_begin + class_expr_at(parser, index)->span_offset;
}

static inline const uint8_t* class_expr_span_end_bytes(ink_parser_t* parser, size_t index) {
  const ink_flat_class_expr_t* expr = class_expr_at(parser, index);
  return parser->pattern_bytes_begin + expr->span_offset + expr->span_length;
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

// A named character sequence is decided after parsing.
static inline bool is_char_class_range_end(ink_parser_t* parser, token_type_t first_tok_type, size_t item) {
  return is_char_class_range_end_token(first_tok_type) && class_expr_at(parser, item)->type != NK_CLASS_EXPR_STRING;
}

// Under `(*string_escapes)`, the codes in the braces of the same `\u{...}` or
// `\x{...}` are one string.
static inline bool has_more_codes_of_string(const ink_parser_t* parser, const token_t* tok) {
  return tok->type == TK_CODE && parser->string_escapes && parser->code_escape_brace_bytes != NULL;
}

// The `count` children, the first of which is `first`, are the subtrees from `start`.
static nk_error_t make_class_nary_expr(
  ink_parser_t* parser,
  nk_class_expr_type_t type,
  size_t start,
  size_t first,
  size_t count,
  size_t* out_index
) {
  if (count == 1) {
    *out_index = first;
    return NK_SUCCESS;
  }
  return push_class_expr(
    parser,
    type,
    class_expr_span_bytes(parser, first),
    class_expr_span_end_bytes(parser, parser->class_exprs_len - 1),
    start,
    out_index
  );
}

static nk_error_t parse_char_class_char(ink_parser_t* parser, const token_t* tok, size_t* out_index) {
  if (tok->type == TK_CODE) {
    nk_error_t err = ink_encode_code_check(parser->scheme, tok->data.code.value);
    if (err != NK_SUCCESS) {
      set_error_span(parser, tok->data.code.code_bytes, tok->data.code.code_bytes_end);
      return err;
    }
  }

  size_t index = NO_INDEX;
  nk_error_t err =
    push_class_expr(parser, NK_CLASS_EXPR_CODE, tok->span_bytes, tok->span_bytes_end, parser->class_exprs_len, &index);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_flat_class_expr_t* expr = class_expr_at(parser, index);
  switch (tok->type) {
    case TK_CODE:
    case TK_CHAR_CLASS_LITERAL_CODE:
      expr->code = tok->data.code.value;
      break;
    case TK_CHAR_CLASS_LITERAL_HYPHEN:
      expr->code = '-';
      break;
    case TK_CHAR_NAME:
      expr->type = NK_CLASS_EXPR_CHAR_NAME;
      set_class_expr_name(
        parser,
        expr,
        &tok->data.char_name.name_buf,
        tok->data.char_name.name_bytes,
        tok->data.char_name.name_bytes_end
      );
      break;
    default:
      return NK_ERR_PARSER_BUG;
  }
  *out_index = index;
  return NK_SUCCESS;
}

// `tok` is left at the token of the last code of the string.
static nk_error_t append_class_pieces(ink_parser_t* parser, token_t* tok, size_t* count, size_t* first) {
  while (true) {
    size_t piece = NO_INDEX;
    nk_error_t err = parse_char_class_char(parser, tok, &piece);
    if (err == NK_SUCCESS) {
      if (*count == 0) {
        *first = piece;
      }
      *count += 1;
    }
    if (err != NK_SUCCESS || !has_more_codes_of_string(parser, tok)) {
      return err;
    }
    err = ink_lex_code_in_brace(parser, tok);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
}

// The `count` pieces are the leaves from `start`.
static nk_error_t make_class_string(
  ink_parser_t* parser,
  size_t start,
  size_t count,
  const uint8_t* span_bytes,
  const uint8_t* span_bytes_end,
  size_t* out_index
) {
  if (count == 1) {
    *out_index = start;
    return NK_SUCCESS;
  }
  return push_class_expr(parser, NK_CLASS_EXPR_STRING, span_bytes, span_bytes_end, start, out_index);
}

// An alternative alone is itself, with the span widened to `\q{...}`.
static nk_error_t parse_string_disjunction(ink_parser_t* parser, const token_t* open_tok, size_t* out_index) {
  size_t alternatives_start = parser->class_exprs_len;
  size_t alternatives_count = 0;
  size_t alternatives_first = NO_INDEX;
  size_t pieces_start = parser->class_exprs_len;
  size_t pieces_count = 0;
  size_t pieces_first = NO_INDEX;

  token_t tok;
  do {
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
        return NK_ERR_SET_IN_STRING_DISJUNCTION;
      case TK_CODE:
      case TK_CHAR_CLASS_LITERAL_CODE:
      case TK_CHAR_NAME:
        err = append_class_pieces(parser, &tok, &pieces_count, &pieces_first);
        break;
      case TK_STRING_DISJUNCTION_ALT:
      case TK_STRING_DISJUNCTION_CLOSE:
      {
        const uint8_t* span_bytes = pieces_count == 0 ? tok.span_bytes : class_expr_span_bytes(parser, pieces_first);
        const uint8_t* span_bytes_end =
          pieces_count == 0 ? tok.span_bytes : class_expr_span_end_bytes(parser, parser->class_exprs_len - 1);
        size_t alternative = NO_INDEX;
        err = make_class_string(parser, pieces_start, pieces_count, span_bytes, span_bytes_end, &alternative);
        if (err == NK_SUCCESS) {
          if (alternatives_count == 0) {
            alternatives_first = alternative;
          }
          alternatives_count++;
        }
        pieces_start = parser->class_exprs_len;
        pieces_count = 0;
        break;
      }
      default:
        return NK_ERR_PARSER_BUG;
    }
    if (err != NK_SUCCESS) {
      return err;
    }
  } while (tok.type != TK_STRING_DISJUNCTION_CLOSE);

  size_t index = NO_INDEX;
  nk_error_t err = make_class_nary_expr(
    parser,
    NK_CLASS_EXPR_UNION,
    alternatives_start,
    alternatives_first,
    alternatives_count,
    &index
  );
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_flat_class_expr_t* expr = class_expr_at(parser, index);
  expr->span_offset = span_offset_from_bytes(parser, open_tok->span_bytes);
  expr->span_length = span_length_from_bytes(open_tok->span_bytes, parser->pattern_bytes);
  *out_index = index;
  return NK_SUCCESS;
}

static nk_error_t parse_char_class_item(ink_parser_t* parser, token_t* tok, size_t* out_index) {
  *out_index = NO_INDEX;

  if (tok->type == TK_CHAR_CLASS_OPEN) {
    size_t index = NO_INDEX;
    nk_error_t err = parse_char_class_body(parser, tok->span_bytes, &index);
    if (err != NK_SUCCESS) {
      return err;
    }
    ink_flat_class_expr_t* expr = class_expr_at(parser, index);
    expr->span_offset = span_offset_from_bytes(parser, tok->span_bytes);
    expr->span_length = span_length_from_bytes(tok->span_bytes, parser->pattern_bytes);
    *out_index = index;
    return NK_SUCCESS;
  }

  if (tok->type == TK_STRING_DISJUNCTION_OPEN) {
    return parse_string_disjunction(parser, tok, out_index);
  }

  if (is_char_class_range_end_token(tok->type)) {
    size_t start = parser->class_exprs_len;
    size_t index = NO_INDEX;
    nk_error_t err = parse_char_class_char(parser, tok, &index);
    if (err != NK_SUCCESS || !has_more_codes_of_string(parser, tok)) {
      *out_index = index;
      return err;
    }
    const uint8_t* span_bytes = tok->span_bytes;
    size_t count = 1;
    size_t first = index;
    err = ink_lex_code_in_brace(parser, tok);
    if (err == NK_SUCCESS) {
      err = append_class_pieces(parser, tok, &count, &first);
    }
    if (err != NK_SUCCESS) {
      return err;
    }
    return make_class_string(parser, start, count, span_bytes, tok->span_bytes_end, out_index);
  }

  size_t index = NO_INDEX;
  nk_error_t err =
    push_class_expr(parser, NK_CLASS_EXPR_CODE, tok->span_bytes, tok->span_bytes_end, parser->class_exprs_len, &index);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_flat_class_expr_t* expr = class_expr_at(parser, index);

  switch (tok->type) {
    case TK_CHAR_TYPE:
      expr->type = NK_CLASS_EXPR_CHAR_TYPE;
      expr->char_type = (nk_char_type_value_t)tok->data.char_type.type;
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE, tok->data.char_type.is_positive);
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY, parser->char_type_is_ascii_only);
      break;
    case TK_CHAR_PROP:
      expr->type = NK_CLASS_EXPR_CHAR_PROP;
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE, tok->data.char_prop.is_positive);
      set_class_expr_name(
        parser,
        expr,
        &tok->data.char_prop.name_buf,
        tok->data.char_prop.name_bytes,
        tok->data.char_prop.name_bytes_end
      );
      break;
    case TK_POSIX_BRACKET:
      expr->type = NK_CLASS_EXPR_POSIX_BRACKET;
      expr->posix_bracket = (nk_posix_bracket_value_t)tok->data.posix_bracket.char_class;
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE, tok->data.posix_bracket.is_positive);
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY, parser->posix_bracket_is_ascii_only);
      break;
    default:
      return NK_ERR_PARSER_BUG;
  }

  *out_index = index;
  return NK_SUCCESS;
}

// The end of a range is a child of it, without a span.
static void make_range_end(ink_parser_t* parser, size_t index) {
  ink_flat_class_expr_t* end = class_expr_at(parser, index);
  end->span_offset = 0;
  end->span_length = 0;
}

// `*out_index` is `NO_INDEX` if there is no item.
static nk_error_t
parse_char_class_operand(ink_parser_t* parser, token_t* tok, bool is_first_operand, size_t* out_index) {
  *out_index = NO_INDEX;
  const uint8_t* span_bytes = tok->span_bytes;

  size_t start = parser->class_exprs_len;
  size_t items_count = 0;
  size_t items_first = NO_INDEX;

  bool hyphen_after_class_is_char = true;
  bool is_leading = is_first_operand;

  while (!ends_char_class_operand(tok)) {
    token_t begin_tok = *tok;
    size_t item = NO_INDEX;
    nk_error_t err = parse_char_class_item(parser, tok, &item);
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

      if (!is_char_class_range_end(parser, begin_tok.type, item)) {
        set_error_span(parser, class_expr_span_bytes(parser, item), class_expr_span_end_bytes(parser, item));
        return NK_ERR_INVALID_CHAR_CLASS_RANGE;
      }

      token_type_t end_tok_type = tok->type;
      size_t end_item = NO_INDEX;
      err = parse_char_class_item(parser, tok, &end_item);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (!is_char_class_range_end(parser, end_tok_type, end_item)) {
        set_error_span(parser, class_expr_span_bytes(parser, end_item), class_expr_span_end_bytes(parser, end_item));
        return NK_ERR_INVALID_CHAR_CLASS_RANGE;
      }

      // An end of `\N{...}` keeps its name: what it names, and the order of
      // the ends, are decided after parsing.
      const ink_flat_class_expr_t* begin = class_expr_at(parser, item);
      const ink_flat_class_expr_t* end = class_expr_at(parser, end_item);
      if (begin->type != NK_CLASS_EXPR_CHAR_NAME && end->type != NK_CLASS_EXPR_CHAR_NAME && begin->code > end->code) {
        set_error_span(parser, class_expr_span_bytes(parser, item), class_expr_span_end_bytes(parser, end_item));
        return NK_ERR_CHAR_CLASS_RANGE_OUT_OF_ORDER;
      }

      make_range_end(parser, item);
      make_range_end(parser, end_item);
      size_t range = NO_INDEX;
      err = push_class_expr(parser, NK_CLASS_EXPR_RANGE, begin_tok.span_bytes, tok->span_bytes_end, item, &range);
      if (err != NK_SUCCESS) {
        return err;
      }
      item = range;
      hyphen_after_class_is_char = true;

      err = ink_lex_in_char_class(parser, tok, CC_STATE_WAIT_RANGE_BEGIN);
      if (err != NK_SUCCESS) {
        return err;
      }
    }

    if (items_count == 0) {
      items_first = item;
    }
    items_count++;
  }

  if (items_count == 0) {
    return NK_SUCCESS;
  }
  if (items_count == 1) {
    *out_index = items_first;
    return NK_SUCCESS;
  }

  return push_class_expr(parser, NK_CLASS_EXPR_UNION, span_bytes, tok->span_bytes, start, out_index);
}

static nk_class_expr_type_t class_expr_type_of_operator(token_type_t type) {
  switch (type) {
    case TK_CHAR_CLASS_DIFFERENCE:
      return NK_CLASS_EXPR_DIFFERENCE;
    case TK_CHAR_CLASS_SYMMETRIC_DIFFERENCE:
      return NK_CLASS_EXPR_SYMMETRIC_DIFFERENCE;
    default:
      return NK_CLASS_EXPR_INTERSECTION;
  }
}

static nk_error_t
parse_char_class_body_impl(ink_parser_t* parser, const uint8_t* char_class_open_span_bytes, size_t* out_index) {
  *out_index = NO_INDEX;

  token_t tok;
  nk_error_t err = ink_lex_in_char_class(parser, &tok, CC_STATE_BEGIN);
  if (err != NK_SUCCESS) {
    return err;
  }

  bool is_negated = false;
  if (tok.type == TK_CHAR_CLASS_NEGATION) {
    is_negated = true;

    err = ink_lex_in_char_class(parser, &tok, CC_STATE_BEGIN_AFTER_NEGATION);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  if (tok.type == TK_CHAR_CLASS_CLOSE) {
    set_error_span(parser, char_class_open_span_bytes, tok.span_bytes_end);
    return NK_ERR_EMPTY_CHAR_CLASS;
  }

  size_t start = parser->class_exprs_len;
  size_t operand = NO_INDEX;
  err = parse_char_class_operand(parser, &tok, true, &operand);
  if (err != NK_SUCCESS) {
    return err;
  }

  size_t operands_count = 0;
  size_t operands_first = NO_INDEX;
  token_type_t operator_type = TK_CHAR_CLASS_INTERSECTION;

  while (is_char_class_operator(tok.type)) {
    if (operand == NO_INDEX) {
      set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
      return NK_ERR_EMPTY_CHAR_CLASS_OPERAND;
    }
    if (operands_count > 0 && tok.type != operator_type) {
      set_error_span(parser, tok.span_bytes, tok.span_bytes_end);
      return NK_ERR_MIXED_CHAR_CLASS_OPERATORS;
    }
    operator_type = tok.type;

    if (operands_count == 0) {
      operands_first = operand;
    }
    operands_count++;

    token_t operator_tok = tok;
    err = ink_lex_in_char_class(parser, &tok, CC_STATE_WAIT_RANGE_BEGIN);
    if (err != NK_SUCCESS) {
      return err;
    }

    err = parse_char_class_operand(parser, &tok, false, &operand);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (operand == NO_INDEX) {
      set_error_span(parser, operator_tok.span_bytes, operator_tok.span_bytes_end);
      return NK_ERR_EMPTY_CHAR_CLASS_OPERAND;
    }
  }

  if (tok.type != TK_CHAR_CLASS_CLOSE) {
    set_error_span_to_char_at(parser, char_class_open_span_bytes);
    return NK_ERR_UNTERMINATED_CHAR_CLASS;
  }
  if (operand == NO_INDEX) {
    return NK_ERR_PARSER_BUG;
  }

  if (operands_count == 0) {
    operands_first = operand;
  }
  operands_count++;

  size_t index = NO_INDEX;
  err = make_class_nary_expr(
    parser,
    class_expr_type_of_operator(operator_type),
    start,
    operands_first,
    operands_count,
    &index
  );
  if (err != NK_SUCCESS) {
    return err;
  }

  if (is_negated) {
    err = push_class_expr(
      parser,
      NK_CLASS_EXPR_COMPLEMENT,
      char_class_open_span_bytes,
      parser->pattern_bytes,
      start,
      &index
    );
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  *out_index = index;
  return NK_SUCCESS;
}

static nk_error_t
parse_char_class_body(ink_parser_t* parser, const uint8_t* char_class_open_span_bytes, size_t* out_index) {
  nk_error_t err = enter_parse_depth(parser);
  if (err != NK_SUCCESS) {
    set_error_span_to_char_at(parser, char_class_open_span_bytes);
    return err;
  }

  err = parse_char_class_body_impl(parser, char_class_open_span_bytes, out_index);
  leave_parse_depth(parser);
  return err;
}

static inline ink_flat_node_t* node_at(ink_parser_t* parser, size_t index) {
  return &parser->nodes[index].flat;
}

static inline ink_flat_node_ast_t* ast_at(ink_parser_t* parser, size_t index) {
  return &parser->nodes[index].ast;
}

static inline size_t node_start(const ink_parser_t* parser, size_t index) {
  return index + 1 - parser->nodes[index].flat.subtree_end;
}

static inline const uint8_t* node_span_end_bytes(ink_parser_t* parser, size_t index) {
  const ink_flat_node_t* node = node_at(parser, index);
  return parser->pattern_bytes_begin + node->span_offset + node->span_length;
}

static inline const uint8_t* node_span_begin_bytes(ink_parser_t* parser, size_t index) {
  return parser->pattern_bytes_begin + node_at(parser, index)->span_offset;
}

// The subtree of the node begins at `start`, after which its children are.
static nk_error_t push_node(
  ink_parser_t* parser,
  nk_node_type_t type,
  const uint8_t* span_bytes,
  const uint8_t* span_bytes_end,
  size_t start,
  size_t* out_index
) {
  nk_error_t err = heap_array_reserve(
    parser,
    (void**)&parser->nodes,
    parser->inline_nodes,
    parser->nodes_len,
    &parser->nodes_cap,
    sizeof(ink_parse_node_t)
  );
  if (err != NK_SUCCESS) {
    return err;
  }
  size_t index = parser->nodes_len++;
  parser->nodes[index] = (ink_parse_node_t){
    .flat =
      {
        .type = (nk_node_type_value_t)type,
        .subtree_end = index + 1 - start,
        .buf = NULL,
        .buf_len = 0,
        .lower_bound = 0,
        .capture_num = 0,
        .capture_nums = NULL,
        .capture_nums_len = 0,
        .upper_bound = 0,
        .assertion_type = NK_ASSERTION_TYPE_BEGIN_OF_LINE,
        .expr = 0,
        .case_fold = {.kind = NK_CASE_FOLD_FULL, .locale = NK_CASE_FOLD_LOCALE_NONE},
        .charset_mode = NK_CHARSET_COMPAT,
        .quantifier_type = NK_QUANTIFIER_TYPE_GREEDY,
        .flags = 0,
        .depth = 0,
        .span_offset = span_offset_from_bytes(parser, span_bytes),
        .span_length = span_length_from_bytes(span_bytes, span_bytes_end),
        .name = NULL,
        .name_len = 0,
        .name_offset = 0,
        .name_length = 0,
      },
    .ast =
      {
        .capture_entry_index = INK_CAPTURE_NAME_MAP_ENTRY_INDEX_UNRESOLVED,
        .target_capture_num = 0,
        .ref_target_kind = NK_REF_TARGET_KIND_CAPTURE_NUM,
        .call_target_kind = NK_CALL_TARGET_KIND_ROOT,
        .has_name = false,
        .has_flags = false,
      },
    .buf = {.type = INK_PBUF_VIEW, .cap = 0, .bytes = NULL, .bytes_len = 0},
  };
  *out_index = index;
  return NK_SUCCESS;
}

static inline nk_error_t
push_leaf_from_token(ink_parser_t* parser, nk_node_type_t type, const token_t* tok, size_t* out_index) {
  return push_node(parser, type, tok->span_bytes, tok->span_bytes_end, parser->nodes_len, out_index);
}

static inline void set_char_settings(ink_flat_node_t* node, nk_char_settings_t settings) {
  ink_flat_node_set(node, INK_FLAT_NODE_FLAG_IGNORE_CASE, settings.ignore_case);
  node->case_fold = settings.case_fold;
  node->charset_mode = (nk_charset_mode_value_t)settings.charset_mode;
}

static inline void set_node_name(ink_flat_node_t* node, const ink_pbuf_t* name_buf) {
  node->name = name_buf->bytes;
  node->name_len = name_buf->bytes_len;
}

static inline void set_literal_buf(ink_parser_t* parser, size_t index, ink_pbuf_t buf) {
  parser->nodes[index].buf = buf;
  ink_flat_node_t* node = node_at(parser, index);
  node->buf = buf.bytes;
  node->buf_len = buf.bytes_len;
}

// A character type, property or name out of a class is a class item of its own.
static nk_error_t
push_class_item(ink_parser_t* parser, size_t node_index, nk_class_expr_type_t type, size_t* out_index) {
  const ink_flat_node_t* node = node_at(parser, node_index);
  const uint8_t* span_bytes = parser->pattern_bytes_begin + node->span_offset;
  nk_error_t err =
    push_class_expr(parser, type, span_bytes, span_bytes + node->span_length, parser->class_exprs_len, out_index);
  if (err != NK_SUCCESS) {
    return err;
  }
  node_at(parser, node_index)->expr = *out_index;
  return NK_SUCCESS;
}

static nk_error_t parse_alt(ink_parser_t* parser, token_t* tok, size_t* out_index);
static nk_error_t parse_concat(ink_parser_t* parser, token_t* tok, size_t* out_index);
static nk_error_t parse_group_alt_body(ink_parser_t* parser, token_t* tok);
static nk_error_t parse_atom(ink_parser_t* parser, token_t* tok, size_t* out_index);
static nk_error_t parse_quantifier(ink_parser_t* parser, token_t* tok, size_t* out_index);

typedef struct {
  bool extended_mode;
  bool ignore_case;
  bool dot_allows_newline;
  bool char_type_is_ascii_only;
  bool posix_bracket_is_ascii_only;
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

static inline void parser_state_save(ink_parser_t* parser, parser_state_t* out_state) {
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
  out_state->posix_bracket_is_ascii_only = parser->posix_bracket_is_ascii_only;
  out_state->case_fold = parser->case_fold;
}

static inline void parser_state_apply_flags(ink_parser_t* parser, const token_t* tok) {
  parser->extended_mode = tok->data.flags.extended_mode;
  parser->ignore_case = tok->data.flags.ignore_case;
  parser->dot_allows_newline = tok->data.flags.dot_allows_newline;
  parser->char_type_is_ascii_only = tok->data.flags.char_type_is_ascii_only;
  parser->posix_bracket_is_ascii_only = tok->data.flags.posix_bracket_is_ascii_only;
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
  parser->posix_bracket_is_ascii_only = state->posix_bracket_is_ascii_only;
  parser->case_fold = state->case_fold;
}

// The caller restores the state at the end of the group. The switches of the
// execution settings are only at the head of the pattern.
static nk_error_t parse_switches(ink_parser_t* parser, token_t* tok, bool at_pattern_head) {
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

// The child is the last node.
static nk_error_t parse_group_alt_body_impl(ink_parser_t* parser, token_t* tok) {
  const uint8_t* open_bytes = tok->span_bytes;
  const uint8_t* open_bytes_end = tok->span_bytes_end;

  // The switches at the head of the group last until its end.
  parser_state_t saved_state;
  parser_state_save(parser, &saved_state);

  nk_error_t err = ink_lex(parser, tok);
  if (err == NK_SUCCESS) {
    err = parse_switches(parser, tok, false);
  }

  size_t child = NO_INDEX;
  if (err == NK_SUCCESS) {
    err = parse_alt(parser, tok, &child);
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

static nk_error_t append_code_to_literal(ink_parser_t* parser, const token_t* tok, ink_pbuf_t* buf) {
  uint8_t bytes[NK_SCHEME_MAX_CHAR_LEN];
  size_t width;
  nk_error_t err = ink_encode_code(parser->scheme, tok->data.code.value, bytes, sizeof(bytes), &width);
  if (err != NK_SUCCESS) {
    set_error_span(parser, tok->data.code.code_bytes, tok->data.code.code_bytes_end);
    return err;
  }
  ink_pbuf_t code_buf = {.type = INK_PBUF_VIEW, .bytes = bytes, .bytes_len = width};
  return ink_pbuf_append(&parser->arena, buf, &code_buf);
}

static nk_error_t parse_atom(ink_parser_t* parser, token_t* tok, size_t* out_index) {
  const uint8_t* atom_span_bytes = tok->span_bytes;
  size_t start = parser->nodes_len;

  switch (tok->type) {
    case TK_LITERAL:
    {
      ink_lex_join_literals(parser, tok);
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_LITERAL, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      const uint8_t* bytes = tok->data.literal.bytes;
      size_t bytes_len = (size_t)(tok->data.literal.bytes_end - bytes);
      set_literal_buf(parser, index, (ink_pbuf_t){.type = INK_PBUF_VIEW, .bytes = bytes, .bytes_len = bytes_len});
      set_char_settings(node_at(parser, index), current_char_settings(parser));
      *out_index = index;
      break;
    }
    case TK_CODE:
    {
      // Under `(*string_escapes)`, a quantifier repeats the string of the
      // codes as a whole.
      ink_pbuf_t buf = {.type = INK_PBUF_VIEW, .bytes = NULL, .bytes_len = 0};
      nk_error_t err = append_code_to_literal(parser, tok, &buf);
      while (err == NK_SUCCESS && has_more_codes_of_string(parser, tok)) {
        err = ink_lex_code_in_brace(parser, tok);
        if (err == NK_SUCCESS) {
          err = append_code_to_literal(parser, tok, &buf);
        }
      }
      if (err != NK_SUCCESS) {
        return err;
      }

      size_t index = NO_INDEX;
      err = push_node(parser, NK_NODE_TYPE_LITERAL, atom_span_bytes, tok->span_bytes_end, start, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      set_literal_buf(parser, index, buf);
      set_char_settings(node_at(parser, index), current_char_settings(parser));
      *out_index = index;
      break;
    }
    case TK_CHAR_CLASS_OPEN:
    {
      size_t expr = NO_INDEX;
      nk_error_t err = parse_char_class_body(parser, tok->span_bytes, &expr);
      if (err != NK_SUCCESS) {
        return err;
      }

      size_t index = NO_INDEX;
      err = push_node(parser, NK_NODE_TYPE_CHAR_CLASS, atom_span_bytes, parser->pattern_bytes, start, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* char_class = node_at(parser, index);
      ink_flat_node_set(char_class, INK_FLAT_NODE_FLAG_CLASS_SETS, parser->class_sets);
      ink_flat_node_set(char_class, INK_FLAT_NODE_FLAG_STRING_ESCAPES, parser->string_escapes);
      set_char_settings(char_class, current_char_settings(parser));
      char_class->expr = class_expr_start(parser, expr);
      ink_flat_node_set(char_class, INK_FLAT_NODE_FLAG_HAS_EMPTY_STRING, parser->class_exprs[expr].has_empty_string);
      *out_index = index;
      break;
    }
    case TK_DOT:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_DOT, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_set(node_at(parser, index), INK_FLAT_NODE_FLAG_ALLOWS_NEWLINE, parser->dot_allows_newline);
      *out_index = index;
      break;
    }
    case TK_ASSERTION:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_ASSERTION, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* assertion = node_at(parser, index);
      nk_assertion_type_t type = tok->data.assertion.type;
      assertion->assertion_type = (nk_assertion_type_value_t)type;
      assertion->charset_mode = (nk_charset_mode_value_t)current_charset_mode(parser);
      // The word characters of `\b` follow `a`, as the POSIX brackets.
      ink_flat_node_set(
        assertion,
        INK_FLAT_NODE_FLAG_IS_ASCII_ONLY,
        (type == NK_ASSERTION_TYPE_WORD_BOUNDARY || type == NK_ASSERTION_TYPE_NON_WORD_BOUNDARY) &&
          parser->posix_bracket_is_ascii_only
      );
      *out_index = index;
      break;
    }
    case TK_QUANTIFIER:
      return NK_ERR_NOTHING_TO_REPEAT;
    case TK_CHAR_TYPE:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_CHAR_TYPE, tok, &index);
      size_t item = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_class_item(parser, index, NK_CLASS_EXPR_CHAR_TYPE, &item);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_class_expr_t* expr = class_expr_at(parser, item);
      expr->char_type = (nk_char_type_value_t)tok->data.char_type.type;
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE, tok->data.char_type.is_positive);
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_ASCII_ONLY, parser->char_type_is_ascii_only);
      ink_flat_node_t* char_type = node_at(parser, index);
      ink_flat_node_set(char_type, INK_FLAT_NODE_FLAG_IS_ASCII_ONLY, parser->char_type_is_ascii_only);
      set_char_settings(char_type, current_char_settings(parser));
      *out_index = index;
      break;
    }
    case TK_CHAR_PROP:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_CHAR_PROP, tok, &index);
      size_t item = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_class_item(parser, index, NK_CLASS_EXPR_CHAR_PROP, &item);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_class_expr_t* expr = class_expr_at(parser, item);
      ink_flat_class_expr_set(expr, INK_FLAT_CLASS_EXPR_FLAG_IS_POSITIVE, tok->data.char_prop.is_positive);
      set_class_expr_name(
        parser,
        expr,
        &tok->data.char_prop.name_buf,
        tok->data.char_prop.name_bytes,
        tok->data.char_prop.name_bytes_end
      );
      ink_flat_node_t* char_prop = node_at(parser, index);
      set_char_settings(char_prop, current_char_settings(parser));
      ink_flat_node_set(char_prop, INK_FLAT_NODE_FLAG_CLASS_SETS, parser->class_sets);
      ink_flat_node_set(char_prop, INK_FLAT_NODE_FLAG_STRING_ESCAPES, parser->string_escapes);
      *out_index = index;
      break;
    }
    case TK_CHAR_NAME:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_CHAR_NAME, tok, &index);
      size_t item = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_class_item(parser, index, NK_CLASS_EXPR_CHAR_NAME, &item);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      set_class_expr_name(
        parser,
        class_expr_at(parser, item),
        &tok->data.char_name.name_buf,
        tok->data.char_name.name_bytes,
        tok->data.char_name.name_bytes_end
      );
      ink_flat_node_t* char_name = node_at(parser, index);
      set_char_settings(char_name, current_char_settings(parser));
      ink_flat_node_set(char_name, INK_FLAT_NODE_FLAG_STRING_ESCAPES, parser->string_escapes);
      *out_index = index;
      break;
    }
    case TK_GRAPHEME_CLUSTER:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_GRAPHEME_CLUSTER, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      node_at(parser, index)->charset_mode = (nk_charset_mode_value_t)current_charset_mode(parser);
      *out_index = index;
      break;
    }
    case TK_KEEP:
    {
      // `\K` reached through a call is not the parser's to find.
      if (parser->lookaround_depth > 0) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        return NK_ERR_KEEP_IN_LOOKAROUND;
      }

      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_KEEP, tok, out_index);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_NEWLINE:
    {
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_NEWLINE, tok, out_index);
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_BACK_REF:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_BACK_REF, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* back_ref = node_at(parser, index);
      set_char_settings(back_ref, current_char_settings(parser));
      ast_at(parser, index)->ref_target_kind = (nk_ref_target_kind_value_t)tok->data.back_ref.target_kind;
      if (tok->data.back_ref.target_kind == NK_REF_TARGET_KIND_NAME) {
        set_node_name(back_ref, &tok->data.back_ref.name_buf);
      }
      ast_at(parser, index)->target_capture_num = tok->data.back_ref.capture_num;
      ink_flat_node_set(back_ref, INK_FLAT_NODE_FLAG_HAS_DEPTH, tok->data.back_ref.has_depth);
      back_ref->depth = tok->data.back_ref.depth;
      *out_index = index;
      break;
    }
    case TK_CALL:
    {
      size_t index = NO_INDEX;
      nk_error_t err = push_leaf_from_token(parser, NK_NODE_TYPE_CALL, tok, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* call = node_at(parser, index);
      ast_at(parser, index)->call_target_kind = (nk_call_target_kind_value_t)tok->data.call.target_kind;
      if (tok->data.call.target_kind == NK_CALL_TARGET_KIND_NAME) {
        set_node_name(call, &tok->data.call.name_buf);
      }
      ast_at(parser, index)->target_capture_num = tok->data.call.capture_num;
      *out_index = index;
      break;
    }
    case TK_GROUP_OPEN:
    {
      parser->num_capture_groups++;
      if (parser->num_capture_groups > INK_MAX_CAPTURE_NUM) {
        return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
      }

      uint32_t capture_num = parser->num_capture_groups;

      nk_error_t err = parse_group_alt_body(parser, tok);
      size_t index = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_node(parser, NK_NODE_TYPE_CAPTURE, atom_span_bytes, tok->span_bytes_end, start, &index);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      node_at(parser, index)->capture_num = capture_num;
      *out_index = index;
      break;
    }
    case TK_NAMED_GROUP_OPEN:
    {
      parser->has_named_captures = true;
      parser->num_capture_groups++;
      if (parser->num_capture_groups > INK_MAX_CAPTURE_NUM) {
        return NK_ERR_TOO_MANY_CAPTURE_GROUPS;
      }

      ink_pbuf_t name_buf = tok->data.named_group.name_buf;
      size_t name_offset = span_offset_from_bytes(parser, tok->data.named_group.name_bytes);
      size_t name_length =
        span_length_from_bytes(tok->data.named_group.name_bytes, tok->data.named_group.name_bytes_end);

      nk_error_t err = parse_group_alt_body(parser, tok);
      size_t index = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_node(parser, NK_NODE_TYPE_CAPTURE, atom_span_bytes, tok->span_bytes_end, start, &index);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* capture = node_at(parser, index);
      ast_at(parser, index)->has_name = true;
      set_node_name(capture, &name_buf);
      capture->name_offset = name_offset;
      capture->name_length = name_length;
      capture->capture_num = 0;
      *out_index = index;
      break;
    }
    case TK_LOOKAROUND_OPEN:
    {
      nk_assertion_type_t type = tok->data.assertion.type;
      parser->lookaround_depth++;
      nk_error_t err = parse_group_alt_body(parser, tok);
      parser->lookaround_depth--;
      size_t index = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_node(parser, NK_NODE_TYPE_ASSERTION, atom_span_bytes, tok->span_bytes_end, start, &index);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* lookaround = node_at(parser, index);
      lookaround->assertion_type = (nk_assertion_type_value_t)type;
      lookaround->charset_mode = (nk_charset_mode_value_t)current_charset_mode(parser);
      ink_flat_node_set(lookaround, INK_FLAT_NODE_FLAG_IS_ASCII_ONLY, false);
      *out_index = index;
      break;
    }
    case TK_ATOMIC_OPEN:
    case TK_ABSENCE_OPEN:
    {
      nk_node_type_t type = tok->type == TK_ATOMIC_OPEN ? NK_NODE_TYPE_ATOMIC : NK_NODE_TYPE_ABSENCE;
      nk_error_t err = parse_group_alt_body(parser, tok);
      if (err == NK_SUCCESS) {
        err = push_node(parser, type, atom_span_bytes, tok->span_bytes_end, start, out_index);
      }
      if (err != NK_SUCCESS) {
        return err;
      }
      break;
    }
    case TK_FLAG_GROUP_OPEN:
    {
      bool has_flags = tok->data.flags.has_flags;
      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);
      parser_state_apply_flags(parser, tok);

      nk_error_t err = parse_group_alt_body(parser, tok);
      size_t index = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = push_node(parser, NK_NODE_TYPE_GROUP, atom_span_bytes, tok->span_bytes_end, start, &index);
      }
      parser_state_restore(parser, &saved_state);
      if (err != NK_SUCCESS) {
        return err;
      }
      ast_at(parser, index)->has_flags = has_flags;
      *out_index = index;
      break;
    }
    case TK_INLINE_FLAGS:
    {
      // The rest of the enclosing group is nested in the option.
      nk_error_t err = enter_parse_depth(parser);
      if (err != NK_SUCCESS) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        return err;
      }

      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);
      parser_state_apply_flags(parser, tok);

      err = ink_lex(parser, tok);
      if (err != NK_SUCCESS) {
        parser_state_restore(parser, &saved_state);
        leave_parse_depth(parser);
        return err;
      }

      size_t child = NO_INDEX;
      err = parse_alt(parser, tok, &child);
      leave_parse_depth(parser);
      if (err == NK_SUCCESS) {
        err =
          push_node(parser, NK_NODE_TYPE_GROUP, atom_span_bytes, node_span_end_bytes(parser, child), start, out_index);
      }
      parser_state_restore(parser, &saved_state);
      if (err != NK_SUCCESS) {
        return err;
      }

      // The next token is already lexed in `parse_alt`.
      return NK_SUCCESS;
    }
    case TK_CONDITIONAL_OPEN:
    {
      uint32_t capture_num = tok->data.back_ref.capture_num;
      nk_ref_target_kind_t target_kind = tok->data.back_ref.target_kind;
      ink_pbuf_t name_buf = tok->data.back_ref.name_buf;
      bool has_depth = tok->data.back_ref.has_depth;
      int32_t depth = tok->data.back_ref.depth;
      const uint8_t* open_bytes = tok->span_bytes;
      const uint8_t* open_bytes_end = tok->span_bytes_end;

      nk_error_t err = enter_parse_depth(parser);
      if (err != NK_SUCCESS) {
        set_error_span(parser, open_bytes, open_bytes_end);
        return err;
      }

      parser_state_t saved_state;
      parser_state_save(parser, &saved_state);

      err = ink_lex(parser, tok);
      if (err == NK_SUCCESS) {
        err = parse_switches(parser, tok, false);
      }

      size_t branch = NO_INDEX;
      if (err == NK_SUCCESS) {
        err = parse_concat(parser, tok, &branch);
      }

      if (err == NK_SUCCESS && tok->type == TK_ALT) {
        err = ink_lex(parser, tok);
        if (err == NK_SUCCESS) {
          err = parse_concat(parser, tok, &branch);
        }
      }
      parser_state_restore(parser, &saved_state);
      leave_parse_depth(parser);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (tok->type == TK_ALT) {
        set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
        return NK_ERR_TOO_MANY_CONDITIONAL_BRANCHES;
      }
      if (tok->type != TK_GROUP_CLOSE) {
        set_error_span(parser, open_bytes, open_bytes_end);
        return NK_ERR_UNTERMINATED_GROUP;
      }

      size_t index = NO_INDEX;
      err = push_node(parser, NK_NODE_TYPE_CONDITIONAL, atom_span_bytes, tok->span_bytes_end, start, &index);
      if (err != NK_SUCCESS) {
        return err;
      }
      ink_flat_node_t* conditional = node_at(parser, index);
      ast_at(parser, index)->ref_target_kind = (nk_ref_target_kind_value_t)target_kind;
      if (target_kind == NK_REF_TARGET_KIND_NAME) {
        set_node_name(conditional, &name_buf);
      }
      ast_at(parser, index)->target_capture_num = capture_num;
      ink_flat_node_set(conditional, INK_FLAT_NODE_FLAG_HAS_DEPTH, has_depth);
      conditional->depth = depth;
      *out_index = index;
      break;
    }
    case TK_GROUP_CLOSE:
      return NK_ERR_UNMATCHED_CLOSE_PARENTHESIS;
    case TK_END:
      return NK_ERR_PARSER_BUG;
    case TK_SWITCH:
      set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
      return NK_ERR_MISPLACED_SWITCH;
    default:
      return NK_ERR_PARSER_BUG;
  }

  return ink_lex(parser, tok);
}

static nk_error_t parse_quantifier(ink_parser_t* parser, token_t* tok, size_t* out_index) {
  nk_error_t err = parse_atom(parser, tok, out_index);
  if (err != NK_SUCCESS) {
    return err;
  }

  while (tok->type == TK_QUANTIFIER) {
    // The child of a group is the node before it.
    size_t target = *out_index;
    bool is_in_group_with_flags = false;
    while (node_at(parser, target)->type == NK_NODE_TYPE_GROUP) {
      is_in_group_with_flags |= ast_at(parser, target)->has_flags;
      target--;
    }
    const ink_flat_node_t* inner = node_at(parser, target);
    if (parser->strict_assertion_quantifiers && inner->type == NK_NODE_TYPE_ASSERTION) {
      set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
      return NK_ERR_QUANTIFIED_ASSERTION;
    }
    if (inner->type == NK_NODE_TYPE_QUANTIFIER && !is_in_group_with_flags) {
      warn_nested_quantifier(
        parser,
        simple_quantifier_of(
          inner->lower_bound,
          ink_flat_node_has(inner, INK_FLAT_NODE_FLAG_HAS_UPPER_BOUND),
          inner->upper_bound,
          inner->quantifier_type
        ),
        tok
      );
    }

    size_t index = NO_INDEX;
    err = push_node(
      parser,
      NK_NODE_TYPE_QUANTIFIER,
      node_span_begin_bytes(parser, *out_index),
      tok->span_bytes_end,
      node_start(parser, *out_index),
      &index
    );
    if (err != NK_SUCCESS) {
      return err;
    }
    ink_flat_node_t* quantifier = node_at(parser, index);
    quantifier->lower_bound = tok->data.quantifier.min;
    ink_flat_node_set(quantifier, INK_FLAT_NODE_FLAG_HAS_UPPER_BOUND, tok->data.quantifier.has_max);
    quantifier->upper_bound = tok->data.quantifier.max;
    quantifier->quantifier_type = (nk_quantifier_type_value_t)tok->data.quantifier.type;
    *out_index = index;

    err = ink_lex(parser, tok);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  return NK_SUCCESS;
}

static inline bool ends_concat(const token_t* tok) {
  return tok->type == TK_ALT || tok->type == TK_GROUP_CLOSE || tok->type == TK_END;
}

// The literals written in a row are one.
static nk_error_t parse_concat(ink_parser_t* parser, token_t* tok, size_t* out_index) {
  size_t start = parser->nodes_len;
  if (ends_concat(tok)) {
    return push_node(parser, NK_NODE_TYPE_CONCAT, tok->span_bytes, tok->span_bytes, start, out_index);
  }

  size_t first = NO_INDEX;
  nk_error_t err = parse_quantifier(parser, tok, &first);
  if (err != NK_SUCCESS || ends_concat(tok)) {
    *out_index = first;
    return err;
  }

  size_t count = 1;
  size_t last = first;
  while (true) {
    bool last_is_literal = node_at(parser, last)->type == NK_NODE_TYPE_LITERAL;
    size_t child = NO_INDEX;
    err = parse_quantifier(parser, tok, &child);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (last_is_literal && node_at(parser, child)->type == NK_NODE_TYPE_LITERAL) {
      // Both are leaves, the last two nodes.
      ink_pbuf_t buf = parser->nodes[last].buf;
      err = ink_pbuf_append(&parser->arena, &buf, &parser->nodes[child].buf);
      if (err != NK_SUCCESS) {
        return err;
      }
      set_literal_buf(parser, last, buf);
      ink_flat_node_t* literal = node_at(parser, last);
      literal->span_length =
        span_length_from_bytes(node_span_begin_bytes(parser, last), node_span_end_bytes(parser, child));
      parser->nodes_len--;
    } else {
      count++;
      last = child;
    }

    if (ends_concat(tok)) {
      break;
    }
  }

  if (count == 1) {
    *out_index = first;
    return NK_SUCCESS;
  }

  return push_node(
    parser,
    NK_NODE_TYPE_CONCAT,
    node_span_begin_bytes(parser, first),
    node_span_end_bytes(parser, last),
    start,
    out_index
  );
}

static nk_error_t parse_alt(ink_parser_t* parser, token_t* tok, size_t* out_index) {
  size_t start = parser->nodes_len;
  size_t first = NO_INDEX;
  nk_error_t err = parse_concat(parser, tok, &first);
  if (err != NK_SUCCESS || tok->type != TK_ALT) {
    *out_index = first;
    return err;
  }

  size_t last = first;
  while (tok->type == TK_ALT) {
    err = ink_lex(parser, tok);
    if (err == NK_SUCCESS) {
      err = parse_concat(parser, tok, &last);
    }
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  return push_node(
    parser,
    NK_NODE_TYPE_ALT,
    node_span_begin_bytes(parser, first),
    node_span_end_bytes(parser, last),
    start,
    out_index
  );
}

static nk_error_t parse_group_alt_body(ink_parser_t* parser, token_t* tok) {
  nk_error_t err = enter_parse_depth(parser);
  if (err != NK_SUCCESS) {
    set_error_span(parser, tok->span_bytes, tok->span_bytes_end);
    return err;
  }

  err = parse_group_alt_body_impl(parser, tok);
  leave_parse_depth(parser);
  return err;
}

nk_error_t ink_parser_parse(ink_parser_t* parser) {
  ink_stack_base_init(parser);

  token_t tok;
  nk_error_t err = ink_lex(parser, &tok);
  if (err != NK_SUCCESS) {
    return err;
  }

  size_t root = NO_INDEX;
  err = parse_switches(parser, &tok, true);
  if (err == NK_SUCCESS) {
    err = parse_alt(parser, &tok, &root);
  }
  if (err != NK_SUCCESS) {
    if (parser->error_bytes == NULL) {
      parser->error_bytes = tok.span_bytes;
      parser->error_bytes_end = tok.span_bytes_end;
    }

    return err;
  }

  if (parser->code_escape_brace_bytes != NULL || tok.type != TK_END) {
    if (parser->code_escape_brace_bytes != NULL) {
      set_error_span(parser, parser->code_escape_brace_bytes, parser->code_escape_brace_bytes_end);
      return NK_ERR_UNTERMINATED_CODE_ESCAPE;
    }

    if (tok.type == TK_GROUP_CLOSE) {
      parser->error_bytes = tok.span_bytes;
      parser->error_bytes_end = tok.span_bytes_end;
      return NK_ERR_UNMATCHED_CLOSE_PARENTHESIS;
    }

    return NK_ERR_PARSER_BUG;
  }

  if (root + 1 != parser->nodes_len || node_start(parser, root) != 0) {
    return NK_ERR_PARSER_BUG;
  }

  return parser->warnings_error;
}
