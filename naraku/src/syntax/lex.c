#include <naraku/syntax.h>
#include <naraku/internal/arena.h>
#include <naraku/internal/lex.h>
#include <naraku/internal/syntax.h>

#include <string.h>
#include <stdint.h>

static inline bool is_decimal_digit(uint32_t code) {
  return '0' <= code && code <= '9';
}

static inline bool is_hexdecimal_digit(uint32_t code) {
  return ('0' <= code && code <= '9') || ('A' <= code && code <= 'F') || ('a' <= code && code <= 'f');
}

static inline bool is_octal_digit(uint32_t code) {
  return '0' <= code && code <= '7';
}

static inline bool is_ascii_printable(uint32_t code) {
  return ('\t' <= code && code <= '\r') || (' ' <= code && code <= '~');
}

// A line continuation, `\` followed by a newline, is dropped wherever it is
// written. Only the character right after the `\` of an escape is read as it
// is written. A span over a line continuation takes it in.

static const uint8_t* skip_line_continuations(const ink_parser_t* parser, const uint8_t* bytes) {
  const uint8_t* end = parser->pattern_bytes_end;
  if (parser->ascii_compatible) {
    // A byte 0x5C after the first byte of a character, as in Shift_JIS, is
    // not `\`.
    while (bytes < end && *bytes == '\\') {
      const uint8_t* next = bytes + 1;
      if (next < end && *next == '\r') {
        next++;
      }
      if (next >= end || *next != '\n') {
        break;
      }
      bytes = next + 1;
    }
    return bytes;
  }

  while (bytes < end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(end - bytes));
    if (r.status != NK_CHAR_VALID || r.code != '\\') {
      return bytes;
    }
    const uint8_t* next = bytes + r.len;
    if (next >= end) {
      return bytes;
    }
    r = nk_scheme_next(parser->scheme, next, (size_t)(end - next));
    if (r.status == NK_CHAR_VALID && r.code == '\r') {
      next += r.len;
      if (next >= end) {
        return bytes;
      }
      r = nk_scheme_next(parser->scheme, next, (size_t)(end - next));
    }
    if (r.status != NK_CHAR_VALID || r.code != '\n') {
      return bytes;
    }
    bytes = next + r.len;
  }
  return bytes;
}

static inline void skip_line_continuations_here(ink_parser_t* parser) {
  if (parser->ascii_compatible && *parser->pattern_bytes != '\\') {
    return;
  }
  const uint8_t* bytes = skip_line_continuations(parser, parser->pattern_bytes);
  if (bytes != parser->pattern_bytes) {
    parser->line_continuations_bytes = parser->pattern_bytes;
    parser->pattern_bytes = bytes;
  }
}

static inline bool is_at_end(ink_parser_t* parser) {
  if (parser->pattern_bytes >= parser->pattern_bytes_end) {
    return true;
  }
  skip_line_continuations_here(parser);
  return parser->pattern_bytes >= parser->pattern_bytes_end;
}

static bool pass_interpolations(ink_parser_t* parser) {
  while (is_at_end(parser)) {
    if (parser->next_parts_len == 0) {
      return false;
    }
    parser->pattern_bytes = parser->next_parts->bytes;
    parser->pattern_bytes_end = parser->next_parts->bytes_end;
    parser->last_interpolation_bytes = parser->pattern_bytes;
    parser->next_parts++;
    parser->next_parts_len--;
  }
  return true;
}

static inline bool is_at_end_of_pattern(ink_parser_t* parser) {
  return is_at_end(parser) && (parser->next_parts_len == 0 || !pass_interpolations(parser));
}

static inline bool is_after_interpolation(const ink_parser_t* parser, const token_t* token) {
  return token->span_bytes == parser->last_interpolation_bytes;
}

/**
 * Only for the character right after the `\` of an escape. The caller checks
 * the bounds.
 */
static inline nk_error_t peek_raw(ink_parser_t* parser, int8_t* out_width, uint32_t* out_code) {
  if (parser->pattern_bytes >= parser->pattern_bytes_end) {
    return NK_ERR_PARSER_BUG;
  }

  if (parser->ascii_compatible && *parser->pattern_bytes < 0x80) {
    *out_width = 1;
    *out_code = *parser->pattern_bytes;
    return NK_SUCCESS;
  }

  nk_char_t r =
    nk_scheme_next(parser->scheme, parser->pattern_bytes, (size_t)(parser->pattern_bytes_end - parser->pattern_bytes));
  if (r.status != NK_CHAR_VALID) {
    set_error_span(
      parser,
      parser->pattern_bytes,
      invalid_char_end(parser->scheme, parser->pattern_bytes, parser->pattern_bytes_end)
    );
    return NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN;
  }

  *out_width = (int8_t)r.len;
  *out_code = r.code;
  return NK_SUCCESS;
}

/**
 * The caller checks the bounds.
 */
static inline nk_error_t peek(ink_parser_t* parser, int8_t* out_width, uint32_t* out_code) {
  if (parser->pattern_bytes < parser->pattern_bytes_end) {
    skip_line_continuations_here(parser);
  }
  return peek_raw(parser, out_width, out_code);
}

/**
 * The caller should check that `!is_at_end(parser)`.
 */
static inline nk_error_t consume(ink_parser_t* parser, int8_t* out_width, uint32_t* out_code) {
  nk_error_t err = peek(parser, out_width, out_code);
  if (err != NK_SUCCESS) {
    return err;
  }

  parser->pattern_bytes += *out_width;
  return NK_SUCCESS;
}

static inline nk_error_t consume_raw(ink_parser_t* parser, int8_t* out_width, uint32_t* out_code) {
  nk_error_t err = peek_raw(parser, out_width, out_code);
  if (err != NK_SUCCESS) {
    return err;
  }

  parser->pattern_bytes += *out_width;
  return NK_SUCCESS;
}

/**
 * Returns whether the pattern ends there.
 */
static inline bool begin_token(ink_parser_t* parser, token_t* out_token) {
  bool is_end = is_at_end_of_pattern(parser);
  out_token->span_bytes = parser->pattern_bytes;
  out_token->span_bytes_end = NULL;
  return is_end;
}

/**
 * The line continuations that a look-ahead of the token passed over are left
 * to the next token.
 */
static inline void end_token(ink_parser_t* parser, token_t* out_token) {
  const uint8_t* continuations_bytes = parser->line_continuations_bytes;
  if (
    continuations_bytes != NULL && continuations_bytes >= out_token->span_bytes &&
    continuations_bytes < parser->pattern_bytes &&
    skip_line_continuations(parser, continuations_bytes) == parser->pattern_bytes
  ) {
    parser->pattern_bytes = continuations_bytes;
  }
  out_token->span_bytes_end = parser->pattern_bytes;
}

static inline void consume_contiguous_hex_digits(ink_parser_t* parser) {
  while (!is_at_end(parser)) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS || !is_hexdecimal_digit(code)) {
      return;
    }
    parser->pattern_bytes += width;
  }
}

static nk_error_t
lex_decimal_number(ink_parser_t* parser, uint32_t* out_value, uint32_t max_value, nk_error_t overflow_error) {
  *out_value = 0;
  const uint8_t* num_begin = parser->pattern_bytes;

  while (!is_at_end(parser)) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (!is_decimal_digit(code)) {
      break;
    }

    uint32_t digit_value = code - '0';

    if (*out_value > max_value / 10 || (*out_value == max_value / 10 && digit_value > max_value % 10)) {
      if (overflow_error != NK_ERR_INTERNAL_ERROR) {
        const uint8_t* overflow_bytes = parser->pattern_bytes;
        while (!is_at_end(parser)) {
          err = peek(parser, &width, &code);
          if (err != NK_SUCCESS || !is_decimal_digit(code)) {
            break;
          }
          parser->pattern_bytes += width;
        }
        parser->error_bytes = num_begin;
        parser->error_bytes_end = parser->pattern_bytes;
        parser->pattern_bytes = overflow_bytes;
      }
      return overflow_error;
    }

    *out_value = *out_value * 10 + digit_value;
    parser->pattern_bytes += width;
  }

  return NK_SUCCESS;
}

static nk_error_t
recover_from_too_large_number(ink_parser_t* parser, nk_error_t err, uint32_t max_value, uint32_t* out_value) {
  if (err != NK_ERR_TOO_LARGE_NUMBER_IN_QUANTIFIER || !parser->recovers_errors) {
    return err;
  }
  const uint8_t* digits_end = parser->error_bytes_end;
  err = recover_from_error(parser, err);
  if (err != NK_SUCCESS) {
    return err;
  }
  parser->pattern_bytes = digits_end;
  *out_value = max_value;
  return NK_SUCCESS;
}

static nk_error_t lex_bounded_quantifier(
  ink_parser_t* parser,
  const uint8_t* quantifier_begin,
  uint32_t* out_min,
  bool* out_has_max,
  uint32_t* out_max,
  bool* out_is_incomplete,
  bool* out_allows_reluctant
) {
  *out_min = *out_max = 0;
  *out_has_max = false;
  *out_is_incomplete = *out_allows_reluctant = true;

  if (is_at_end(parser)) {
    return NK_SUCCESS;
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }

  bool has_explicit_min = false;
  if ('0' <= code && code <= '9') {
    nk_error_t err =
      lex_decimal_number(parser, out_min, parser->limits.max_interval_bound, NK_ERR_TOO_LARGE_NUMBER_IN_QUANTIFIER);
    err = recover_from_too_large_number(parser, err, parser->limits.max_interval_bound, out_min);
    if (err != NK_SUCCESS) {
      return err;
    }
    has_explicit_min = true;

    if (is_at_end(parser)) {
      return NK_SUCCESS;
    }

    err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }
  } else if (code == ',') {
    *out_min = 0;
  } else {
    return NK_SUCCESS;
  }

  if (code == ',') {
    parser->pattern_bytes += width;

    if (is_at_end(parser)) {
      return NK_SUCCESS;
    }

    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if ('0' <= code && code <= '9') {
      nk_error_t err =
        lex_decimal_number(parser, out_max, parser->limits.max_interval_bound, NK_ERR_TOO_LARGE_NUMBER_IN_QUANTIFIER);
      err = recover_from_too_large_number(parser, err, parser->limits.max_interval_bound, out_max);
      if (err != NK_SUCCESS) {
        return err;
      }
      *out_has_max = true;

      if (is_at_end(parser)) {
        return NK_SUCCESS;
      }

      err = peek(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }
    } else {
      if (!has_explicit_min) {
        return NK_SUCCESS;
      }
      *out_has_max = false;
    }
  } else {
    if (!has_explicit_min) {
      return NK_SUCCESS;
    }
    *out_allows_reluctant = false;
    *out_has_max = true;
    *out_max = *out_min;
  }

  if (code != '}') {
    return NK_SUCCESS;  // incomplete quantifier, read as literal characters
  }

  parser->pattern_bytes += width;

  // The order of the numbers is checked only for a complete quantifier.
  if (*out_has_max && *out_min > *out_max) {
    set_error_span_to_current(parser, quantifier_begin);
    err = recover_from_error(parser, NK_ERR_NUMBERS_OUT_OF_ORDER_IN_QUANTIFIER);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  *out_is_incomplete = false;
  return NK_SUCCESS;
}

// A mark that is not allowed is left for the next token (`a{2}?` is
// `(?:a{2})?`).
static nk_error_t lex_quantifier_type(
  ink_parser_t* parser,
  nk_quantifier_type_t* out_type,
  bool allows_reluctant,
  bool allows_possessive
) {
  *out_type = NK_QUANTIFIER_TYPE_GREEDY;

  if (is_at_end(parser)) {
    return NK_SUCCESS;
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (allows_reluctant && code == '?') {
    *out_type = NK_QUANTIFIER_TYPE_RELUCTANT;
    parser->pattern_bytes += width;
  } else if (allows_possessive && code == '+') {
    *out_type = NK_QUANTIFIER_TYPE_POSSESSIVE;
    parser->pattern_bytes += width;
  }

  return NK_SUCCESS;
}

static nk_error_t lex_hexdecimal_number(
  ink_parser_t* parser,
  uint32_t* out_code,
  int min_digits,
  int max_digits,
  nk_error_t incomplete_error
) {
  *out_code = 0;
  int digits = 0;

  while (!is_at_end(parser) && digits < max_digits) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    uint32_t digit_value;
    if (is_decimal_digit(code)) {
      digit_value = code - '0';
    } else if (is_hexdecimal_digit(code)) {
      digit_value = (code & 0x0F) + 9;
    } else {
      break;
    }

    *out_code = (*out_code << 4) | digit_value;
    parser->pattern_bytes += width;
    digits++;
  }

  if (digits < min_digits) {
    return incomplete_error;
  }

  return NK_SUCCESS;
}

static inline void skip_whitespace_in_unicode_brace(ink_parser_t* parser) {
  while (!is_at_end(parser)) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return;
    }

    bool is_space = (code == ' ' || ('\t' <= code && code <= '\r')) && code != '\n';
    if (!is_space) {
      break;
    }

    parser->pattern_bytes += width;
  }
}

static void set_error_span_to_next_char(ink_parser_t* parser) {
  int8_t width;
  uint32_t code;
  if (peek(parser, &width, &code) == NK_SUCCESS) {
    set_error_span(parser, parser->pattern_bytes, parser->pattern_bytes + width);
  } else {
    set_error_span(parser, parser->pattern_bytes, parser->pattern_bytes_end);
  }
}

/**
 * Every value of 32 bits can be the code of `\x{...}`, so no value marks a
 * code given up.
 */
static inline void give_up_code(ink_parser_t* parser, uint32_t* out_code) {
  *out_code = 0;
  parser->has_given_up_code = true;
}

static inline bool take_given_up_code(ink_parser_t* parser) {
  bool has_given_up_code = parser->has_given_up_code;
  parser->has_given_up_code = false;
  return has_given_up_code;
}

#define UNICODE_ESCAPE_MAX_DIGITS 6
#define HEX_ESCAPE_MAX_DIGITS 8

/**
 * Not in the braces of `\u{...}` or `\x{...}`, which are left by their reader.
 */
static nk_error_t recover_from_escape_error(ink_parser_t* parser, nk_error_t err, uint32_t* out_code) {
  if (!parser->recovers_errors || parser->code_escape_brace_bytes != NULL) {
    return err;
  }
  switch (err) {
    case NK_ERR_INCOMPLETE_ESCAPE:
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
      break;
    default:
      return err;
  }
  const uint8_t* error_bytes_end = parser->error_bytes_end;
  err = recover_from_error(parser, err);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (error_bytes_end != NULL && error_bytes_end > parser->pattern_bytes) {
    parser->pattern_bytes = error_bytes_end;
  }
  give_up_code(parser, out_code);
  return NK_SUCCESS;
}

static nk_error_t skip_code_escape_brace(ink_parser_t* parser, bool* out_is_skipped) {
  *out_is_skipped = false;
  const uint8_t* bytes = parser->pattern_bytes;
  while (bytes < parser->pattern_bytes_end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
    if (r.status != NK_CHAR_VALID || r.code == ')') {
      return NK_SUCCESS;
    }
    bytes += r.len;
    if (r.code == '}') {
      parser->pattern_bytes = bytes;
      parser->code_escape_brace_bytes = NULL;
      parser->code_escape_brace_bytes_end = NULL;
      *out_is_skipped = true;
      return NK_SUCCESS;
    }
  }
  return NK_SUCCESS;
}

static nk_error_t recover_from_code_escape_brace_error(
  ink_parser_t* parser,
  nk_error_t err,
  uint32_t* out_code,
  bool* out_is_unclosed_brace
) {
  if (!parser->recovers_errors) {
    return err;
  }
  const uint8_t* pattern_bytes = parser->pattern_bytes;
  const uint8_t* brace_bytes = parser->code_escape_brace_bytes;
  const uint8_t* brace_bytes_end = parser->code_escape_brace_bytes_end;
  bool is_skipped;
  nk_error_t skip_err = skip_code_escape_brace(parser, &is_skipped);
  if (skip_err != NK_SUCCESS || !is_skipped) {
    parser->pattern_bytes = pattern_bytes;
    parser->code_escape_brace_bytes = brace_bytes;
    parser->code_escape_brace_bytes_end = brace_bytes_end;
    return err;
  }
  err = recover_from_error(parser, err);
  if (err != NK_SUCCESS) {
    return err;
  }
  give_up_code(parser, out_code);
  *out_is_unclosed_brace = false;
  return NK_SUCCESS;
}

static nk_error_t unterminated_code_escape(ink_parser_t* parser) {
  set_error_span(parser, parser->code_escape_brace_bytes, parser->code_escape_brace_bytes_end);
  return NK_ERR_UNTERMINATED_CODE_ESCAPE;
}

/**
 * An encoding without the codes of Unicode takes only the ones up to 0x7F.
 */
static nk_error_t check_unicode_escape_code(
  ink_parser_t* parser,
  uint32_t* out_code,
  const uint8_t* code_bytes,
  const uint8_t* code_bytes_end
) {
  if ((nk_scheme_info(parser->scheme)->flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0 || *out_code <= 0x7F) {
    return NK_SUCCESS;
  }
  set_error_span(parser, code_bytes, code_bytes_end);
  nk_error_t err = recover_from_error(parser, NK_ERR_UNICODE_ESCAPE_IN_NON_UNICODE_ENCODING);
  if (err != NK_SUCCESS) {
    return err;
  }
  give_up_code(parser, out_code);
  return NK_SUCCESS;
}

/**
 * The codes are separated by spaces; after the last one, `}` is consumed and
 * the opening is cleared.
 */
static nk_error_t lex_code_escape_in_brace(
  ink_parser_t* parser,
  uint32_t* out_code,
  bool* out_is_unclosed_brace,
  const uint8_t** out_code_bytes,
  const uint8_t** out_code_bytes_end
) {
  *out_code = 0;
  *out_is_unclosed_brace = true;
  *out_code_bytes = NULL;
  *out_code_bytes_end = NULL;

  skip_whitespace_in_unicode_brace(parser);
  if (is_at_end(parser)) {
    return unterminated_code_escape(parser);
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (code == '}') {
    // Only before the first code.
    set_error_span(parser, parser->code_escape_brace_bytes, parser->pattern_bytes + width);
    return recover_from_code_escape_brace_error(
      parser,
      NK_ERR_EMPTY_CODE_ESCAPE_BRACE,
      out_code,
      out_is_unclosed_brace
    );
  }

  const uint8_t* code_begin = parser->pattern_bytes;
  err = lex_hexdecimal_number(parser, out_code, 1, parser->code_escape_max_digits, NK_ERR_INVALID_CODE_ESCAPE);
  if (err != NK_SUCCESS) {
    if (err == NK_ERR_INVALID_CODE_ESCAPE) {
      set_error_span_to_next_char(parser);
      return recover_from_code_escape_brace_error(parser, err, out_code, out_is_unclosed_brace);
    }
    return err;
  }

  if (is_at_end(parser)) {
    return unterminated_code_escape(parser);
  }

  err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (is_hexdecimal_digit(code)) {
    consume_contiguous_hex_digits(parser);
    set_error_span_to_current(parser, code_begin);
    err = recover_from_error(parser, NK_ERR_CODE_POINT_OUT_OF_RANGE);
    if (err != NK_SUCCESS) {
      return err;
    }
    give_up_code(parser, out_code);
  }
  *out_code_bytes = code_begin;
  *out_code_bytes_end = parser->pattern_bytes;
  if (parser->code_escape_is_unicode) {
    err = check_unicode_escape_code(parser, out_code, code_begin, parser->pattern_bytes);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  skip_whitespace_in_unicode_brace(parser);
  if (is_at_end(parser)) {
    return unterminated_code_escape(parser);
  }

  err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (code == '}') {
    parser->pattern_bytes += width;
    *out_is_unclosed_brace = false;
    parser->code_escape_brace_bytes = NULL;
    parser->code_escape_brace_bytes_end = NULL;
  }

  return NK_SUCCESS;
}

static nk_error_t lex_code_escape_brace(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  int max_digits,
  bool is_unicode,
  uint32_t* out_code,
  bool* out_is_unclosed_brace,
  const uint8_t** out_code_bytes,
  const uint8_t** out_code_bytes_end
) {
  parser->code_escape_brace_bytes = escape_bytes;
  parser->code_escape_brace_bytes_end = parser->pattern_bytes;
  parser->code_escape_max_digits = max_digits;
  parser->code_escape_is_unicode = is_unicode;
  return lex_code_escape_in_brace(parser, out_code, out_is_unclosed_brace, out_code_bytes, out_code_bytes_end);
}

static nk_error_t lex_unicode_escape_impl(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  uint32_t* out_code,
  bool* out_is_unclosed_brace,
  const uint8_t** out_code_bytes,
  const uint8_t** out_code_bytes_end
);

static nk_error_t lex_unicode_escape(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  uint32_t* out_code,
  bool* out_is_unclosed_brace,
  const uint8_t** out_code_bytes,
  const uint8_t** out_code_bytes_end
) {
  nk_error_t err =
    lex_unicode_escape_impl(parser, escape_bytes, out_code, out_is_unclosed_brace, out_code_bytes, out_code_bytes_end);
  return recover_from_escape_error(parser, err, out_code);
}

static nk_error_t lex_unicode_escape_impl(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  uint32_t* out_code,
  bool* out_is_unclosed_brace,
  const uint8_t** out_code_bytes,
  const uint8_t** out_code_bytes_end
) {
  *out_code = 0;
  *out_is_unclosed_brace = false;
  *out_code_bytes = NULL;
  *out_code_bytes_end = NULL;

  if (is_at_end(parser)) {
    set_error_span_to_current(parser, escape_bytes);
    return NK_ERR_INCOMPLETE_UNICODE_ESCAPE;
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }

  if (is_hexdecimal_digit(code)) {
    const uint8_t* codepoint_begin = parser->pattern_bytes;
    nk_error_t err = lex_hexdecimal_number(parser, out_code, 4, 4, NK_ERR_INCOMPLETE_UNICODE_ESCAPE);
    if (err != NK_SUCCESS) {
      if (err == NK_ERR_INCOMPLETE_UNICODE_ESCAPE) {
        set_error_span_to_current(parser, escape_bytes);
      }
      return err;
    }

    *out_code_bytes = codepoint_begin;
    *out_code_bytes_end = parser->pattern_bytes;
    return check_unicode_escape_code(parser, out_code, codepoint_begin, parser->pattern_bytes);
  } else if (code == '{') {
    parser->pattern_bytes += width;
    return lex_code_escape_brace(
      parser,
      escape_bytes,
      UNICODE_ESCAPE_MAX_DIGITS,
      true,
      out_code,
      out_is_unclosed_brace,
      out_code_bytes,
      out_code_bytes_end
    );
  }

  set_error_span_to_current(parser, escape_bytes);
  return NK_ERR_INCOMPLETE_UNICODE_ESCAPE;
}

/**
 * Without `{`, nothing is consumed, also no line continuation: the caller may
 * put back the letter.
 */
static nk_error_t consume_escape_brace(ink_parser_t* parser, bool* out_has_brace) {
  *out_has_brace = false;
  const uint8_t* letter_end = parser->pattern_bytes;
  int8_t width;
  uint32_t code = 0;
  if (!is_at_end(parser)) {
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  if (code != '{') {
    parser->pattern_bytes = letter_end;
    return NK_SUCCESS;
  }
  parser->pattern_bytes += width;
  *out_has_brace = true;
  return NK_SUCCESS;
}

static nk_error_t
lex_octal_number(ink_parser_t* parser, uint32_t* out_code, int max_digits, nk_error_t incomplete_error) {
  *out_code = 0;
  int digits = 0;

  while (!is_at_end(parser) && digits < max_digits) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (!is_octal_digit(code)) {
      break;
    }

    *out_code = (*out_code << 3) | (code - '0');
    parser->pattern_bytes += width;
    digits++;
  }

  if (digits == 0) {
    return incomplete_error;
  }

  return NK_SUCCESS;
}

/**
 * A larger number is not a back reference even when its group exists.
 */
#define BARE_BACK_REF_MAX_NUM 1000u

/**
 * `\1`..`\9`, and a larger number when there are as many groups before it. If
 * the digits are not one, nothing is consumed.
 */
static nk_error_t lex_bare_back_ref_num(ink_parser_t* parser, bool* out_is_back_ref, uint32_t* out_num) {
  *out_is_back_ref = false;
  const uint8_t* digits_bytes = parser->pattern_bytes;
  uint32_t num;
  nk_error_t err = lex_decimal_number(parser, &num, BARE_BACK_REF_MAX_NUM, NK_ERR_INTERNAL_ERROR);
  if (err != NK_SUCCESS && err != NK_ERR_INTERNAL_ERROR) {
    return err;
  }
  if (err == NK_SUCCESS && (num <= 9 || num <= parser->num_capture_groups)) {
    *out_is_back_ref = true;
    *out_num = num;
    return NK_SUCCESS;
  }
  parser->pattern_bytes = digits_bytes;
  return NK_SUCCESS;
}

/**
 * `\x{...}` and the back references are not escapes of bytes: the caller
 * tells them apart.
 */
static inline bool is_byte_escape_letter(uint32_t code) {
  return is_octal_digit(code) || code == 'x' || code == 'c' || code == 'C' || code == 'M';
}

/**
 * An escape of an ASCII character, as the `X` of `\cX`, `\C-X` and `\M-X` and
 * alone, is its byte.
 */
static nk_error_t lex_escape_single_byte(ink_parser_t* parser, const uint8_t* escape_bytes, uint8_t* out_byte) {
  bool retry = true;
  bool control_prefix = false;
  bool meta_prefix = false;
  // The error of a code that `\M-` or `\c` cannot take.
  nk_error_t invalid_code_error = NK_ERR_PARSER_BUG;

  while (retry) {
    retry = false;

    if (parser->pattern_bytes >= parser->pattern_bytes_end) {
      set_error_span_to_current(parser, escape_bytes);
      return NK_ERR_INCOMPLETE_ESCAPE;
    }

    int8_t width;
    uint32_t code;
    nk_error_t err = peek_raw(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    switch (code) {
      case '\\':
        parser->pattern_bytes += width;
        *out_byte = '\\';
        break;
      case 'n':
        parser->pattern_bytes += width;
        *out_byte = '\n';
        break;
      case 't':
        parser->pattern_bytes += width;
        *out_byte = '\t';
        break;
      case 'r':
        parser->pattern_bytes += width;
        *out_byte = '\r';
        break;
      case 'f':
        parser->pattern_bytes += width;
        *out_byte = '\f';
        break;
      case 'v':
        parser->pattern_bytes += width;
        *out_byte = '\v';
        break;
      case 'a':
        parser->pattern_bytes += width;
        *out_byte = '\a';
        break;
      case 'e':
        parser->pattern_bytes += width;
        *out_byte = '\x1B';
        break;
      case 'b':
        parser->pattern_bytes += width;
        *out_byte = '\b';
        break;
      case 's':
        parser->pattern_bytes += width;
        *out_byte = ' ';
        break;

      case 'x':
      {
        parser->pattern_bytes += width;

        uint32_t hex_code;
        nk_error_t err = lex_hexdecimal_number(parser, &hex_code, 1, 2, NK_ERR_INCOMPLETE_HEX_ESCAPE);
        if (err != NK_SUCCESS) {
          if (err == NK_ERR_INCOMPLETE_HEX_ESCAPE) {
            set_error_span_to_current(parser, escape_bytes);
          }
          return err;
        }
        *out_byte = (uint8_t)hex_code;
        break;
      }

      case '0':
      case '1':
      case '2':
      case '3':
      case '4':
      case '5':
      case '6':
      case '7':
      {
        uint32_t octal_code;
        nk_error_t err = lex_octal_number(parser, &octal_code, 3, NK_ERR_PARSER_BUG);
        if (err != NK_SUCCESS) {
          return err;
        }
        if (octal_code > 0xFF) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_TOO_LARGE_OCTAL_ESCAPE;
        }
        *out_byte = (uint8_t)octal_code;
        break;
      }

      case 'M':
      {
        parser->pattern_bytes += width;
        if (meta_prefix) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_DUPLICATE_META_ESCAPE;
        }
        meta_prefix = true;
        if (is_at_end(parser)) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INCOMPLETE_META_ESCAPE;
        }

        int8_t width;
        uint32_t code;
        nk_error_t err = consume(parser, &width, &code);
        if (err != NK_SUCCESS) {
          return err;
        }

        if (code != '-' || is_at_end(parser)) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INCOMPLETE_META_ESCAPE;
        }

        err = consume(parser, &width, &code);
        if (err != NK_SUCCESS) {
          return err;
        }

        if (code == '\\') {
          retry = true;
          invalid_code_error = NK_ERR_INVALID_META_ESCAPE_CODE;
          continue;
        }
        if (!is_ascii_printable(code)) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INVALID_META_ESCAPE_CODE;
        }

        *out_byte = (uint8_t)code;
        break;
      }

      case 'c':
      case 'C':
      {
        bool needs_hyphen = code == 'C';
        parser->pattern_bytes += width;
        if (control_prefix) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_DUPLICATE_CONTROL_ESCAPE;
        }
        control_prefix = true;

        if (is_at_end(parser)) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INCOMPLETE_CONTROL_ESCAPE;
        }

        int8_t width;
        uint32_t code;
        nk_error_t err = consume(parser, &width, &code);
        if (err != NK_SUCCESS) {
          return err;
        }

        if (needs_hyphen) {
          if (code != '-' || is_at_end(parser)) {
            set_error_span_to_current(parser, escape_bytes);
            return NK_ERR_INCOMPLETE_CONTROL_ESCAPE;
          }

          err = consume(parser, &width, &code);
          if (err != NK_SUCCESS) {
            return err;
          }
        }

        if (code == '\\') {
          retry = true;
          invalid_code_error = NK_ERR_INVALID_CONTROL_ESCAPE_CODE;
          continue;
        }
        if (!is_ascii_printable(code)) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INVALID_CONTROL_ESCAPE_CODE;
        }
        if (code == '?') {
          control_prefix = false;
          code = 0x7F;
        }
        *out_byte = (uint8_t)code;
        break;
      }

      default:
        if (!is_ascii_printable(code)) {
          set_error_span(parser, escape_bytes, parser->pattern_bytes + width);
          return invalid_code_error;
        }

        parser->pattern_bytes += width;
        *out_byte = (uint8_t)code;
        break;
    }
  }

  // As Ruby's literals: `\C-x` and `\cx` keep the bit 0x80 of `x`, and `\C-?`
  // is 0x7F.
  if (control_prefix) {
    *out_byte &= 0x9F;
  }
  if (meta_prefix) {
    *out_byte |= 0x80;
  }

  return NK_SUCCESS;
}

static nk_error_t
lex_char_escape_impl(ink_parser_t* parser, const uint8_t* escape_bytes, bool reads_back_refs, uint32_t* out_code);
static nk_error_t
lex_escape_bytes(ink_parser_t* parser, const uint8_t* escape_bytes, bool reads_back_refs, uint32_t* out_code);
static nk_error_t lex_continued_escape_bytes(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  bool reads_back_refs,
  uint8_t* bytes,
  size_t len,
  int count
);

/**
 * An escape of a byte begins a run of them, of which the first character is
 * read; another escape is its ASCII character, of the same code in every
 * encoding. `reads_back_refs` tells whether the digits after `\` may be a back
 * reference there, which ends a run.
 */
static nk_error_t
lex_char_escape(ink_parser_t* parser, const uint8_t* escape_bytes, bool reads_back_refs, uint32_t* out_code) {
  nk_error_t err = lex_char_escape_impl(parser, escape_bytes, reads_back_refs, out_code);
  return recover_from_escape_error(parser, err, out_code);
}

static nk_error_t
lex_char_escape_impl(ink_parser_t* parser, const uint8_t* escape_bytes, bool reads_back_refs, uint32_t* out_code) {
  int8_t width;
  uint32_t code;
  nk_error_t err = peek_raw(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (is_byte_escape_letter(code)) {
    return lex_escape_bytes(parser, escape_bytes, reads_back_refs, out_code);
  }

  uint8_t byte;
  err = lex_escape_single_byte(parser, escape_bytes, &byte);
  if (err != NK_SUCCESS) {
    return err;
  }
  *out_code = byte;
  return NK_SUCCESS;
}

static nk_error_t
lex_escape_bytes(ink_parser_t* parser, const uint8_t* escape_bytes, bool reads_back_refs, uint32_t* out_code) {
  uint8_t first_byte;
  nk_error_t err = lex_escape_single_byte(parser, escape_bytes, &first_byte);
  if (err != NK_SUCCESS) {
    return err;
  }

  uint8_t bytes[NK_SCHEME_MAX_CHAR_LEN];
  bytes[0] = first_byte;
  size_t len = 1;

  // A scheme may tell only some of the missing bytes at a time: read them,
  // and ask again.
  nk_char_t r = nk_scheme_next(parser->scheme, bytes, len);
  while (r.status == NK_CHAR_INCOMPLETE) {
    if (r.missing == 0 || len + r.missing > NK_SCHEME_MAX_CHAR_LEN) {
      set_error_span_to_current(parser, escape_bytes);
      return NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE;
    }
    nk_error_t err = lex_continued_escape_bytes(parser, escape_bytes, reads_back_refs, bytes, len, r.missing);
    if (err != NK_SUCCESS) {
      return err;
    }
    len += r.missing;
    r = nk_scheme_next(parser->scheme, bytes, len);
  }

  if (r.status != NK_CHAR_VALID || r.len != len) {
    set_error_span_to_current(parser, escape_bytes);
    return NK_ERR_INVALID_ESCAPED_BYTE_SEQUENCE;
  }

  *out_code = r.code;
  return NK_SUCCESS;
}

/**
 * Nothing is consumed.
 */
static nk_error_t peek_byte_escape(ink_parser_t* parser, bool reads_back_refs, bool* out_is_byte_escape) {
  *out_is_byte_escape = false;
  const uint8_t* letter_bytes = parser->pattern_bytes;
  int8_t width;
  uint32_t code;
  nk_error_t err = peek_raw(parser, &width, &code);
  if (err != NK_SUCCESS || !is_byte_escape_letter(code)) {
    return err;
  }
  if (code == 'x') {
    parser->pattern_bytes += width;
    bool has_brace = false;
    err = consume_escape_brace(parser, &has_brace);
    parser->pattern_bytes = letter_bytes;
    if (err != NK_SUCCESS || has_brace) {
      return err;
    }
  }
  if (reads_back_refs && '1' <= code && code <= '7') {
    bool is_back_ref;
    uint32_t num;
    err = lex_bare_back_ref_num(parser, &is_back_ref, &num);
    parser->pattern_bytes = letter_bytes;
    if (err != NK_SUCCESS || is_back_ref) {
      return err;
    }
  }
  *out_is_byte_escape = true;
  return NK_SUCCESS;
}

/**
 * The run of escapes of bytes ends at anything else, also at another escape,
 * which is a character, and at a back reference.
 */
static nk_error_t lex_continued_escape_bytes(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  bool reads_back_refs,
  uint8_t* bytes,
  size_t len,
  int count
) {
  for (size_t i = len; i < len + (size_t)count; i++) {
    if (is_at_end(parser)) {
      set_error_span_to_current(parser, escape_bytes);
      return NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE;
    }

    int8_t backslash_width;
    uint32_t backslash_code;
    nk_error_t err = peek(parser, &backslash_width, &backslash_code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (backslash_code != '\\') {
      set_error_span_to_current(parser, escape_bytes);
      return NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE;
    }
    const uint8_t* continued_escape_bytes = parser->pattern_bytes;
    parser->pattern_bytes += backslash_width;

    // The escape after the run is left to be read again when the parser
    // recovers from the error.
    if (parser->pattern_bytes < parser->pattern_bytes_end) {
      bool is_byte_escape;
      err = peek_byte_escape(parser, reads_back_refs, &is_byte_escape);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (!is_byte_escape) {
        parser->pattern_bytes = continued_escape_bytes;
        set_error_span(parser, escape_bytes, continued_escape_bytes);
        return NK_ERR_INCOMPLETE_ESCAPED_BYTE_SEQUENCE;
      }
    }

    err = lex_escape_single_byte(parser, continued_escape_bytes, &bytes[i]);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

/**
 * `\` followed by a character that is not printable ASCII is the character
 * itself, as outside a name.
 */
static nk_error_t lex_escaped_char_in_name(ink_parser_t* parser, int8_t width, ink_pbuf_t* out_name_buf) {
  const uint8_t* char_bytes = parser->pattern_bytes;
  parser->pattern_bytes += width;
  ink_pbuf_t char_pbuf = {.type = INK_PBUF_VIEW, .bytes = char_bytes, .bytes_len = (size_t)width};
  return ink_pbuf_append(&parser->arena, out_name_buf, &char_pbuf);
}

static nk_error_t append_escaped_code_to_name(
  ink_parser_t* parser,
  ink_pbuf_t* out_name_buf,
  uint32_t code,
  const uint8_t* code_bytes,
  const uint8_t* code_bytes_end
) {
  if (take_given_up_code(parser)) {
    return NK_SUCCESS;
  }
  nk_error_t err = ink_pbuf_append_code(&parser->arena, out_name_buf, parser->scheme, code);
  if (err == NK_ERR_INVALID_CODE_POINT || err == NK_ERR_CODE_POINT_OUT_OF_RANGE) {
    set_error_span(parser, code_bytes, code_bytes_end);
    err = recover_from_error(parser, err);
  }
  return err;
}

/**
 * `*out_is_handled` is false for the escapes other than `\u...` and `\x{...}`.
 */
static nk_error_t lex_code_escape_in_name(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  int8_t width,
  uint32_t code,
  ink_pbuf_t* out_name_buf,
  bool* out_is_handled
) {
  *out_is_handled = false;
  if (code != 'u' && code != 'x') {
    return NK_SUCCESS;
  }
  const uint8_t* letter_bytes = parser->pattern_bytes;
  parser->pattern_bytes += width;

  uint32_t escaped_code;
  bool is_unclosed_brace;
  const uint8_t* code_bytes;
  const uint8_t* code_bytes_end;
  nk_error_t err;
  if (code == 'u') {
    err = lex_unicode_escape(parser, escape_bytes, &escaped_code, &is_unclosed_brace, &code_bytes, &code_bytes_end);
  } else {
    bool has_brace = false;
    err = consume_escape_brace(parser, &has_brace);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (!has_brace) {
      parser->pattern_bytes = letter_bytes;  // `\xHH`, a byte
      return NK_SUCCESS;
    }
    err = lex_code_escape_brace(
      parser,
      escape_bytes,
      HEX_ESCAPE_MAX_DIGITS,
      false,
      &escaped_code,
      &is_unclosed_brace,
      &code_bytes,
      &code_bytes_end
    );
  }
  if (err != NK_SUCCESS) {
    return err;
  }
  *out_is_handled = true;

  while (true) {
    err = append_escaped_code_to_name(parser, out_name_buf, escaped_code, code_bytes, code_bytes_end);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (!is_unclosed_brace) {
      return NK_SUCCESS;
    }
    err = lex_code_escape_in_brace(parser, &escaped_code, &is_unclosed_brace, &code_bytes, &code_bytes_end);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
}

/**
 * In a name of a group, an unescaped `)` ends the name unterminated, as it
 * closes the group. The caller sets the span of the error.
 */
static nk_error_t lex_name(
  ink_parser_t* parser,
  uint32_t terminator,
  const uint8_t* limit,
  bool is_group_name,
  ink_pbuf_t* out_name_buf,
  nk_error_t unterminated_error
) {
  out_name_buf->type = INK_PBUF_VIEW;
  out_name_buf->bytes = parser->pattern_bytes;
  out_name_buf->bytes_len = 0;

  while (!is_at_end(parser)) {
    if (limit != NULL && parser->pattern_bytes >= limit) {
      return NK_SUCCESS;
    }

    if (
      parser->ascii_compatible && out_name_buf->type == INK_PBUF_VIEW &&
      ink_bytes_end(out_name_buf->bytes, out_name_buf->bytes_len) == parser->pattern_bytes
    ) {
      const uint8_t* bytes = parser->pattern_bytes;
      const uint8_t* end = limit != NULL && limit < parser->pattern_bytes_end ? limit : parser->pattern_bytes_end;
      while (bytes < end && *bytes < 0x80 && *bytes != terminator && *bytes != '\\' &&
             !(is_group_name && *bytes == ')')) {
        bytes++;
      }
      if (bytes != parser->pattern_bytes) {
        out_name_buf->bytes_len += (size_t)(bytes - parser->pattern_bytes);
        parser->pattern_bytes = bytes;
        continue;
      }
    }

    int8_t width;
    uint32_t code;
    nk_error_t err = consume(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (code == terminator) {
      parser->pattern_bytes -= width;
      return NK_SUCCESS;
    }

    if (is_group_name && code == ')') {
      parser->pattern_bytes -= width;
      return unterminated_error;
    }

    if (code == '\\') {
      const uint8_t* escape_bytes = parser->pattern_bytes - width;
      if (parser->pattern_bytes >= parser->pattern_bytes_end) {
        return unterminated_error;
      }
      int8_t width;
      uint32_t code;
      nk_error_t err = peek_raw(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (!is_ascii_printable(code)) {
        err = lex_escaped_char_in_name(parser, width, out_name_buf);
        if (err != NK_SUCCESS) {
          return err;
        }
        continue;
      }

      bool is_handled = false;
      err = lex_code_escape_in_name(parser, escape_bytes, width, code, out_name_buf, &is_handled);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (is_handled) {
        continue;
      }

      err = lex_char_escape(parser, escape_bytes, false, &code);  // no back reference in a name
      if (err != NK_SUCCESS) {
        return err;
      }

      err = append_escaped_code_to_name(parser, out_name_buf, code, escape_bytes, parser->pattern_bytes);
      if (err != NK_SUCCESS) {
        return err;
      }

      continue;
    }

    ink_pbuf_t literal_pbuf = {
      .type = INK_PBUF_VIEW,
      .bytes = parser->pattern_bytes - width,
      .bytes_len = (size_t)width
    };
    err = ink_pbuf_append(&parser->arena, out_name_buf, &literal_pbuf);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  return unterminated_error;
}

// The name of a group, or the target of a reference, given up after an error.
#define EMPTY_NAME_BUF ((ink_pbuf_t){.type = INK_PBUF_VIEW, .cap = 0, .bytes = NULL, .bytes_len = 0})

/**
 * `*out_terminator_bytes` is NULL if the name is not terminated: `)` ends a
 * name.
 */
static nk_error_t find_group_name_terminator(
  ink_parser_t* parser,
  const uint8_t* name_bytes,
  uint32_t terminator,
  const uint8_t** out_terminator_bytes
) {
  *out_terminator_bytes = NULL;
  const uint8_t* bytes = name_bytes;
  while (bytes < parser->pattern_bytes_end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
    if (r.status != NK_CHAR_VALID) {
      set_error_span(parser, bytes, invalid_char_end(parser->scheme, bytes, parser->pattern_bytes_end));
      return NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN;
    }
    if (r.code == terminator) {
      *out_terminator_bytes = bytes;
      return NK_SUCCESS;
    }
    if (r.code == ')') {
      return NK_SUCCESS;
    }
    bytes += r.len;
    if (r.code == '\\' && bytes < parser->pattern_bytes_end) {
      nk_char_t next = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
      if (next.status != NK_CHAR_VALID) {
        set_error_span(parser, bytes, invalid_char_end(parser->scheme, bytes, parser->pattern_bytes_end));
        return NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN;
      }
      bytes += next.len;
    }
  }
  return NK_SUCCESS;
}

static nk_error_t invalid_group_name(
  ink_parser_t* parser,
  const uint8_t* opening_bytes,
  const uint8_t* name_bytes,
  uint32_t terminator,
  nk_error_t unterminated_error
) {
  const uint8_t* terminator_bytes;
  nk_error_t err = find_group_name_terminator(parser, name_bytes, terminator, &terminator_bytes);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (terminator_bytes != NULL) {
    set_error_span(parser, name_bytes, terminator_bytes);
    return NK_ERR_INVALID_GROUP_NAME;
  }
  set_error_span(parser, opening_bytes, name_bytes);
  return unterminated_error;
}

/**
 * When the name is terminated, the name and the terminator are skipped, and
 * the token is made without its target.
 */
static nk_error_t recover_from_group_name_error(
  ink_parser_t* parser,
  nk_error_t err,
  const uint8_t* name_bytes,
  uint32_t terminator,
  bool* out_is_recovered
);

static const uint8_t* find_condition_close(ink_parser_t* parser, const uint8_t* bytes) {
  while (bytes < parser->pattern_bytes_end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
    if (r.status != NK_CHAR_VALID) {
      return NULL;
    }
    if (r.code == ')') {
      return bytes;
    }
    bytes += r.len;
    if (r.code == '\\' && bytes < parser->pattern_bytes_end) {
      nk_char_t next = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
      if (next.status != NK_CHAR_VALID) {
        return NULL;
      }
      bytes += next.len;
    }
  }
  return NULL;
}

/**
 * When `)` closes the condition, the condition is skipped up to `)`, and the
 * group is made without the target of the condition.
 */
static nk_error_t recover_from_condition_error(
  ink_parser_t* parser,
  nk_error_t err,
  const uint8_t* condition_bytes,
  bool* out_is_recovered
) {
  *out_is_recovered = false;
  if (!parser->recovers_errors) {
    return err;
  }
  switch (err) {
    case NK_ERR_INVALID_CONDITION:
    case NK_ERR_EMPTY_GROUP_NAME:
    case NK_ERR_INVALID_GROUP_NAME:
    case NK_ERR_INVALID_GROUP_NUMBER:
    case NK_ERR_TOO_LARGE_CAPTURE_NUMBER:
    case NK_ERR_TOO_LARGE_CAPTURE_DEPTH:
    case NK_ERR_UNDEFINED_GROUP:
      break;
    default:
      return err;
  }
  nk_char_t open =
    nk_scheme_next(parser->scheme, condition_bytes, (size_t)(parser->pattern_bytes_end - condition_bytes));
  const uint8_t* close_bytes =
    open.status == NK_CHAR_VALID ? find_condition_close(parser, condition_bytes + open.len) : NULL;
  if (close_bytes == NULL) {
    return err;
  }
  err = recover_from_error(parser, err);
  if (err != NK_SUCCESS) {
    return err;
  }
  parser->pattern_bytes = close_bytes;
  *out_is_recovered = true;
  return NK_SUCCESS;
}

static nk_error_t recover_from_group_name_error(
  ink_parser_t* parser,
  nk_error_t err,
  const uint8_t* name_bytes,
  uint32_t terminator,
  bool* out_is_recovered
) {
  *out_is_recovered = false;
  if (!parser->recovers_errors) {
    return err;
  }
  switch (err) {
    case NK_ERR_EMPTY_GROUP_NAME:
    case NK_ERR_INVALID_GROUP_NAME:
    case NK_ERR_INVALID_GROUP_NUMBER:
    case NK_ERR_TOO_LARGE_CAPTURE_NUMBER:
    case NK_ERR_TOO_LARGE_CAPTURE_DEPTH:
    case NK_ERR_UNDEFINED_GROUP:
      break;
    default:
      return err;
  }

  const uint8_t* error_bytes = parser->error_bytes;
  const uint8_t* error_bytes_end = parser->error_bytes_end;
  const uint8_t* terminator_bytes;
  nk_error_t find_err = find_group_name_terminator(parser, name_bytes, terminator, &terminator_bytes);
  parser->error_bytes = error_bytes;
  parser->error_bytes_end = error_bytes_end;
  if (find_err != NK_SUCCESS || terminator_bytes == NULL) {
    return err;
  }

  err = recover_from_error(parser, err);
  if (err != NK_SUCCESS) {
    return err;
  }
  int8_t width;
  uint32_t code;
  parser->pattern_bytes = terminator_bytes;
  err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  parser->pattern_bytes += width;
  *out_is_recovered = true;
  return NK_SUCCESS;
}

/**
 * As `lex_capture_num_or_name` reads it.
 */
static bool begins_capture_num(const ink_parser_t* parser) {
  const uint8_t* bytes = skip_line_continuations(parser, parser->pattern_bytes);
  const uint8_t* end = parser->pattern_bytes_end;
  if (bytes >= end) {
    return false;
  }
  nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(end - bytes));
  if (r.status != NK_CHAR_VALID) {
    return false;
  }
  if (is_decimal_digit(r.code) || r.code == '-') {
    return true;
  }
  if (r.code != '+') {
    return false;
  }
  bytes = skip_line_continuations(parser, bytes + r.len);
  if (bytes >= end) {
    return false;
  }
  nk_char_t next = nk_scheme_next(parser->scheme, bytes, (size_t)(end - bytes));
  return next.status == NK_CHAR_VALID && is_decimal_digit(next.code);
}

static nk_error_t lex_group_name_terminator(
  ink_parser_t* parser,
  const uint8_t* opening_bytes,
  const uint8_t* name_bytes,
  uint32_t terminator
) {
  if (is_at_end(parser)) {
    set_error_span(parser, opening_bytes, name_bytes);
    return NK_ERR_UNTERMINATED_GROUP_NAME;
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (code != terminator) {
    return invalid_group_name(parser, opening_bytes, name_bytes, terminator, NK_ERR_UNTERMINATED_GROUP_NAME);
  }

  parser->pattern_bytes += width;
  return NK_SUCCESS;
}

static nk_error_t lex_capture_num_or_name(
  ink_parser_t* parser,
  const uint8_t* opening_bytes,
  uint32_t terminator,
  const uint8_t* limit,
  uint32_t* out_num,
  bool* out_has_name,
  ink_pbuf_t* out_name_buf,
  nk_error_t unterminated_error
) {
  *out_has_name = true;
  const uint8_t* name_bytes = parser->pattern_bytes;

  if (is_at_end(parser)) {
    set_error_span(parser, opening_bytes, name_bytes);
    return unterminated_error;
  }

  int8_t width;
  uint32_t code;
  nk_error_t err = peek(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }

  int32_t sign = 1;
  bool is_forward_relative = false;
  const uint8_t* num_begin = parser->pattern_bytes;
  if (is_decimal_digit(code)) {
    *out_has_name = false;
  } else if (code == '-') {
    sign = -1;
    num_begin = parser->pattern_bytes;
    parser->pattern_bytes += width;

    if (is_at_end(parser)) {
      set_error_span(parser, opening_bytes, name_bytes);
      return unterminated_error;
    }

    err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (!is_decimal_digit(code)) {
      return invalid_group_name(parser, opening_bytes, name_bytes, terminator, unterminated_error);
    }

    *out_has_name = false;
  } else if (code == '+') {
    // `+` followed by a non-digit begins a name.
    const uint8_t* plus_bytes = parser->pattern_bytes;
    parser->pattern_bytes += width;

    int8_t next_width = 0;
    uint32_t next_code = 0;
    if (!is_at_end(parser)) {
      err = peek(parser, &next_width, &next_code);
      if (err != NK_SUCCESS) {
        return err;
      }
    }

    if (!is_at_end(parser) && is_decimal_digit(next_code)) {
      num_begin = plus_bytes;
      *out_has_name = false;
      is_forward_relative = true;
    } else {
      parser->pattern_bytes = plus_bytes;
    }
  }

  if (*out_has_name) {
    nk_error_t err = lex_name(parser, terminator, limit, true, out_name_buf, unterminated_error);
    if (err != NK_SUCCESS) {
      if (err == unterminated_error) {
        set_error_span(parser, opening_bytes, name_bytes);
      }
      return err;
    }

    if (out_name_buf->bytes_len == 0) {
      err = peek(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }
      set_error_span(parser, opening_bytes, parser->pattern_bytes + width);
      return NK_ERR_EMPTY_GROUP_NAME;
    }

    return NK_SUCCESS;
  }

  uint32_t num;
  err = lex_decimal_number(parser, &num, INK_MAX_CAPTURE_NUM, NK_ERR_TOO_LARGE_CAPTURE_NUMBER);
  if (err != NK_SUCCESS) {
    return err;
  }

  if ((is_forward_relative || sign < 0) && num == 0) {
    set_error_span_to_current(parser, num_begin);
    return NK_ERR_INVALID_GROUP_NUMBER;
  }

  if (is_forward_relative) {
    // Whether the group exists is checked when the references are resolved.
    if ((uint64_t)parser->num_capture_groups + num > INK_MAX_CAPTURE_NUM) {
      set_error_span_to_current(parser, num_begin);
      return NK_ERR_TOO_LARGE_CAPTURE_NUMBER;
    }
    *out_num = parser->num_capture_groups + num;
    return NK_SUCCESS;
  }

  int32_t num_or_relative_num = sign * (int32_t)num;
  if (num_or_relative_num >= 0) {
    *out_num = (uint32_t)num_or_relative_num;
  } else {
    if ((int64_t)parser->num_capture_groups + 1 + num_or_relative_num <= 0) {
      set_error_span_to_current(parser, num_begin);
      return NK_ERR_UNDEFINED_GROUP;
    }

    *out_num = (uint32_t)((int32_t)parser->num_capture_groups + 1 + num_or_relative_num);
  }

  return NK_SUCCESS;
}

/**
 * A sign is a depth only when it is not escaped, is followed only by digits up
 * to the terminator, and is not at the beginning (`\k<-1>` is a relative
 * number).
 */
static const uint8_t* find_depth_suffix(ink_parser_t* parser, uint32_t terminator) {
  const uint8_t* begin = skip_line_continuations(parser, parser->pattern_bytes);
  const uint8_t* bytes = begin;
  const uint8_t* sign_bytes = NULL;
  bool has_digits_after_sign = false;

  while (bytes < parser->pattern_bytes_end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
    if (r.status != NK_CHAR_VALID) {
      return NULL;
    }

    if (r.code == terminator) {
      return sign_bytes != NULL && has_digits_after_sign && sign_bytes != begin ? sign_bytes : NULL;
    }
    if (r.code == ')') {
      return NULL;
    }

    if (r.code == '\\') {
      const uint8_t* continuations_end = skip_line_continuations(parser, bytes);
      if (continuations_end != bytes) {
        bytes = continuations_end;
        continue;
      }
      bytes += r.len;
      if (bytes < parser->pattern_bytes_end) {
        nk_char_t next = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
        if (next.status != NK_CHAR_VALID) {
          return NULL;
        }
        bytes += next.len;
      }
      sign_bytes = NULL;
      continue;
    }

    if (r.code == '+' || r.code == '-') {
      sign_bytes = bytes;
      has_digits_after_sign = false;
    } else if (is_decimal_digit(r.code)) {
      has_digits_after_sign = true;
    } else {
      sign_bytes = NULL;
    }
    bytes += r.len;
  }

  return NULL;
}

static nk_error_t lex_capture_num_or_name_with_depth(
  ink_parser_t* parser,
  const uint8_t* opening_bytes,
  uint32_t terminator,
  uint32_t* out_num,
  bool* out_has_name,
  ink_pbuf_t* out_name_buf,
  bool* out_has_depth,
  int32_t* out_depth,
  nk_error_t unterminated_error
) {
  *out_has_depth = false;

  // Any other `+` or `-` is a part of the name.
  const uint8_t* depth_begin = find_depth_suffix(parser, terminator);

  nk_error_t err = lex_capture_num_or_name(
    parser,
    opening_bytes,
    terminator,
    depth_begin,
    out_num,
    out_has_name,
    out_name_buf,
    unterminated_error
  );
  if (err != NK_SUCCESS) {
    return err;
  }

  if (depth_begin == NULL || parser->pattern_bytes != depth_begin) {
    return NK_SUCCESS;
  }

  int8_t width;
  uint32_t code;
  err = consume(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  bool is_negative = code == '-';

  // The level has no bound but its type, `int32_t`.
  uint32_t depth;
  uint32_t max_depth = is_negative ? (uint32_t)INT32_MAX + 1u : (uint32_t)INT32_MAX;
  err = lex_decimal_number(parser, &depth, max_depth, NK_ERR_TOO_LARGE_CAPTURE_DEPTH);
  if (err != NK_SUCCESS) {
    return err;
  }

  *out_has_depth = true;
  if (!is_negative) {
    *out_depth = (int32_t)depth;
  } else if (depth > (uint32_t)INT32_MAX) {
    *out_depth = INT32_MIN;
  } else {
    *out_depth = -(int32_t)depth;
  }
  return NK_SUCCESS;
}

static nk_error_t lex_pending_code_escape_in_brace(ink_parser_t* parser, token_t* out_token, bool* out_is_handled) {
  *out_is_handled = false;

  if (parser->code_escape_brace_bytes == NULL) {
    return NK_SUCCESS;
  }

  uint32_t code;
  bool is_unclosed_brace;
  const uint8_t* code_bytes;
  const uint8_t* code_bytes_end;
  nk_error_t err = lex_code_escape_in_brace(parser, &code, &is_unclosed_brace, &code_bytes, &code_bytes_end);
  if (err != NK_SUCCESS) {
    return err;
  }

  out_token->type = TK_CODE;
  out_token->data.code.value = code;
  out_token->data.code.is_given_up = take_given_up_code(parser);
  out_token->data.code.code_bytes = code_bytes;
  out_token->data.code.code_bytes_end = code_bytes_end;
  *out_is_handled = true;
  return NK_SUCCESS;
}

static inline bool lex_escaped_char_type(uint32_t code, token_t* out_token) {
  out_token->type = TK_CHAR_TYPE;
  switch (code) {
    case 'd':
      out_token->data.char_type.type = NK_CHAR_TYPE_DIGIT;
      out_token->data.char_type.is_positive = true;
      return true;
    case 'D':
      out_token->data.char_type.type = NK_CHAR_TYPE_DIGIT;
      out_token->data.char_type.is_positive = false;
      return true;
    case 'w':
      out_token->data.char_type.type = NK_CHAR_TYPE_WORD;
      out_token->data.char_type.is_positive = true;
      return true;
    case 'W':
      out_token->data.char_type.type = NK_CHAR_TYPE_WORD;
      out_token->data.char_type.is_positive = false;
      return true;
    case 's':
      out_token->data.char_type.type = NK_CHAR_TYPE_SPACE;
      out_token->data.char_type.is_positive = true;
      return true;
    case 'S':
      out_token->data.char_type.type = NK_CHAR_TYPE_SPACE;
      out_token->data.char_type.is_positive = false;
      return true;
    case 'h':
      out_token->data.char_type.type = NK_CHAR_TYPE_HEX_DIGIT;
      out_token->data.char_type.is_positive = true;
      return true;
    case 'H':
      out_token->data.char_type.type = NK_CHAR_TYPE_HEX_DIGIT;
      out_token->data.char_type.is_positive = false;
      return true;
    default:
      return false;
  }
}

static inline bool is_ascii_letter(uint32_t code) {
  return ('A' <= code && code <= 'Z') || ('a' <= code && code <= 'z');
}

static nk_error_t skip_inline_flag_in_error(ink_parser_t* parser, int8_t width, nk_error_t err) {
  set_error_span(parser, parser->pattern_bytes, parser->pattern_bytes + width);
  err = recover_from_error(parser, err);
  if (err == NK_SUCCESS) {
    parser->pattern_bytes += width;
  }
  return err;
}

/**
 * An escape of an ASCII letter or digit that has no meaning is the letter
 * itself with a warning, or an error under `(*strict_escapes)`. The letters are
 * kept for new escapes.
 */
static nk_error_t lex_unknown_escape(ink_parser_t* parser, uint32_t code, token_t* out_token) {
  if (parser->strict_escapes) {
    set_error_span_to_current(parser, out_token->span_bytes);
    nk_error_t err = recover_from_error(parser, NK_ERR_UNKNOWN_ESCAPE);
    if (err != NK_SUCCESS) {
      return err;
    }
  } else {
    report_warning(parser, NK_WARN_UNKNOWN_ESCAPE, out_token->span_bytes, parser->pattern_bytes);
  }
  out_token->type = TK_CODE;
  out_token->data.code.value = code;
  out_token->data.code.is_given_up = false;
  out_token->data.code.code_bytes = out_token->span_bytes;
  out_token->data.code.code_bytes_end = parser->pattern_bytes;
  return NK_SUCCESS;
}

static inline bool is_ascii_alnum(uint32_t code) {
  return ('0' <= code && code <= '9') || ('A' <= code && code <= 'Z') || ('a' <= code && code <= 'z');
}

static nk_error_t lex_char_prop_escape(ink_parser_t* parser, uint32_t code, token_t* out_token) {
  bool is_positive = code == 'p';

  bool has_brace = false;
  nk_error_t err = consume_escape_brace(parser, &has_brace);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (!has_brace) {
    return lex_unknown_escape(parser, code, out_token);
  }

  const uint8_t* opening_bytes_end = parser->pattern_bytes;
  const uint8_t* name_bytes_for_error_report = parser->pattern_bytes;

  if (!is_at_end(parser)) {
    int8_t negation_width;
    uint32_t negation_code;
    nk_error_t err = peek(parser, &negation_width, &negation_code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (negation_code == '^') {
      is_positive = !is_positive;
      parser->pattern_bytes += negation_width;
      name_bytes_for_error_report = parser->pattern_bytes;
    }
  }

  ink_pbuf_t name_buf;
  err = lex_name(parser, '}', NULL, false, &name_buf, NK_ERR_UNTERMINATED_CHAR_PROP);
  if (err != NK_SUCCESS) {
    if (err == NK_ERR_UNTERMINATED_CHAR_PROP) {
      set_error_span(parser, out_token->span_bytes, opening_bytes_end);
    }
    return err;
  }

  int8_t brace_width;
  uint32_t brace_code;
  err = consume(parser, &brace_width, &brace_code);
  if (err != NK_SUCCESS) {
    return err;
  }

  if (name_buf.bytes_len == 0) {
    set_error_span_to_current(parser, out_token->span_bytes);
    err = recover_from_error(parser, NK_ERR_EMPTY_CHAR_PROP_NAME);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  // The name is not looked up by the lexer.
  out_token->type = TK_CHAR_PROP;
  out_token->data.char_prop.is_positive = is_positive;
  out_token->data.char_prop.name_buf = name_buf;
  out_token->data.char_prop.name_bytes = name_bytes_for_error_report;
  out_token->data.char_prop.name_bytes_end = parser->pattern_bytes - brace_width;
  return NK_SUCCESS;
}

/**
 * Spaces are a part of the name, also under `x`.
 */
static nk_error_t lex_char_name_escape(ink_parser_t* parser, token_t* out_token) {
  const uint8_t* name_bytes = parser->pattern_bytes;

  ink_pbuf_t name_buf;
  nk_error_t err = lex_name(parser, '}', NULL, false, &name_buf, NK_ERR_UNTERMINATED_CHAR_NAME);
  if (err != NK_SUCCESS) {
    if (err == NK_ERR_UNTERMINATED_CHAR_NAME) {
      set_error_span(parser, out_token->span_bytes, name_bytes);
    }
    return err;
  }

  const uint8_t* name_bytes_end = parser->pattern_bytes;
  int8_t brace_width;
  uint32_t brace_code;
  err = consume(parser, &brace_width, &brace_code);
  if (err != NK_SUCCESS) {
    return err;
  }

  if (name_buf.bytes_len == 0) {
    set_error_span_to_current(parser, out_token->span_bytes);
    err = recover_from_error(parser, NK_ERR_EMPTY_CHAR_NAME);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  out_token->type = TK_CHAR_NAME;
  out_token->data.char_name.name_buf = name_buf;
  out_token->data.char_name.name_bytes = name_bytes;
  out_token->data.char_name.name_bytes_end = name_bytes_end;
  return NK_SUCCESS;
}

static nk_error_t lex_common_escape(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  int8_t width,
  uint32_t code,
  bool reads_back_refs,
  bool* out_is_handled,
  token_t* out_token
) {
  *out_is_handled = false;

  switch (code) {
    case 'u':
    {
      uint32_t escaped_code;
      bool is_unclosed_brace;
      const uint8_t* code_bytes;
      const uint8_t* code_bytes_end;
      nk_error_t err =
        lex_unicode_escape(parser, escape_bytes, &escaped_code, &is_unclosed_brace, &code_bytes, &code_bytes_end);
      if (err != NK_SUCCESS) {
        return err;
      }

      out_token->type = TK_CODE;
      out_token->data.code.value = escaped_code;
      out_token->data.code.is_given_up = take_given_up_code(parser);
      out_token->data.code.code_bytes = code_bytes;
      out_token->data.code.code_bytes_end = code_bytes_end;
      *out_is_handled = true;
      return NK_SUCCESS;
    }

    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case 'x':
    case 'c':
    case 'C':
    case 'M':
    case 'n':
    case 't':
    case 'r':
    case 'f':
    case 'v':
    case 'a':
    case 'e':
    case 'b':  // only in a character class
    {
      parser->pattern_bytes -= width;

      uint32_t escaped_code;
      nk_error_t err = lex_char_escape(parser, escape_bytes, reads_back_refs, &escaped_code);
      if (err != NK_SUCCESS) {
        return err;
      }

      out_token->type = TK_CODE;
      out_token->data.code.value = escaped_code;
      out_token->data.code.is_given_up = take_given_up_code(parser);
      out_token->data.code.code_bytes = out_token->span_bytes;
      out_token->data.code.code_bytes_end = parser->pattern_bytes;
      *out_is_handled = true;
      return NK_SUCCESS;
    }

    default:
      return NK_SUCCESS;
  }
}

/**
 * `\` followed by `\r` alone is `\r`. `reads_back_refs` tells whether the
 * digits after `\` may be a back reference there.
 */
static nk_error_t lex_escaped_token_common(
  ink_parser_t* parser,
  const uint8_t* escape_bytes,
  int8_t width,
  uint32_t code,
  bool reads_back_refs,
  token_t* out_token
) {
  if (lex_escaped_char_type(code, out_token)) {
    return NK_SUCCESS;
  }

  if (code == 'p' || code == 'P') {
    return lex_char_prop_escape(parser, code, out_token);
  }

  // Without `(*character_names)`, `\N` is an unknown escape.
  if ((code == 'N' && parser->character_names) || code == 'x') {
    bool has_brace = false;
    nk_error_t err = consume_escape_brace(parser, &has_brace);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (has_brace && code == 'N') {
      return lex_char_name_escape(parser, out_token);
    }
    if (has_brace) {
      uint32_t escaped_code;
      bool is_unclosed_brace;
      const uint8_t* code_bytes;
      const uint8_t* code_bytes_end;
      err = lex_code_escape_brace(
        parser,
        escape_bytes,
        HEX_ESCAPE_MAX_DIGITS,
        false,
        &escaped_code,
        &is_unclosed_brace,
        &code_bytes,
        &code_bytes_end
      );
      if (err != NK_SUCCESS) {
        return err;
      }
      out_token->type = TK_CODE;
      out_token->data.code.value = escaped_code;
      out_token->data.code.is_given_up = take_given_up_code(parser);
      out_token->data.code.code_bytes = code_bytes;
      out_token->data.code.code_bytes_end = code_bytes_end;
      return NK_SUCCESS;
    }
  }

  bool is_handled = false;
  nk_error_t err = lex_common_escape(parser, escape_bytes, width, code, reads_back_refs, &is_handled, out_token);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (is_handled) {
    return NK_SUCCESS;
  }

  if (is_ascii_alnum(code)) {
    return lex_unknown_escape(parser, code, out_token);
  }

  out_token->type = TK_CODE;
  out_token->data.code.value = code;
  out_token->data.code.is_given_up = false;
  out_token->data.code.code_bytes = out_token->span_bytes;
  out_token->data.code.code_bytes_end = parser->pattern_bytes;
  return NK_SUCCESS;
}

// A code out of ASCII or a word too long makes it unknown.
static inline void append_ascii_word(char* buf, size_t cap, size_t* len, bool* fits, uint32_t code) {
  if (code >= 0x80 || *len >= cap) {
    *fits = false;
    return;
  }
  buf[(*len)++] = (char)code;
}

static inline bool ascii_word_equals(const char* buf, size_t len, bool fits, const char* word) {
  return fits && len == strlen(word) && memcmp(buf, word, len) == 0;
}

static int switch_value_index(const char* value, size_t len, bool fits, const char* const* names, size_t name_count) {
  for (size_t i = 0; i < name_count; i++) {
    if (ascii_word_equals(value, len, fits, names[i])) {
      return (int)i;
    }
  }
  return -1;
}

typedef enum {
  SETTING_VALUE_NONE,
  SETTING_VALUE_COUNT,    // decimal digits of a `uint32_t`
  SETTING_VALUE_SIZE,     // decimal digits of a `size_t`
  SETTING_VALUE_SECONDS,  // seconds above 0, as nanoseconds of a `uint64_t`
  SETTING_VALUE_MEMO_TABLE_STRATEGY,
} setting_value_kind_t;

typedef struct {
  const char* name;
  nk_execution_setting_t setting;
  bool is_implementation;
  setting_value_kind_t value_kind;
} setting_switch_t;

static const setting_switch_t SETTING_SWITCHES[] = {
  {"max_interval_bound", NK_EXECUTION_SETTING_MAX_INTERVAL_BOUND, false, SETTING_VALUE_COUNT},
  {"max_parse_depth", NK_EXECUTION_SETTING_MAX_PARSE_DEPTH, false, SETTING_VALUE_COUNT},
  {"timeout", NK_EXECUTION_SETTING_MATCH_TIMEOUT_NS, false, SETTING_VALUE_SECONDS},
  {"max_parse_arena_size", NK_EXECUTION_SETTING_MAX_PARSE_ARENA_SIZE, true, SETTING_VALUE_SIZE},
  {"max_parse_stack_size", NK_EXECUTION_SETTING_MAX_PARSE_STACK_SIZE, true, SETTING_VALUE_SIZE},
  {"max_nfa_size", NK_EXECUTION_SETTING_MAX_NFA_SIZE, true, SETTING_VALUE_SIZE},
  {"max_match_stack_size", NK_EXECUTION_SETTING_MAX_MATCH_STACK_SIZE, true, SETTING_VALUE_SIZE},
  {"max_memo_table_size", NK_EXECUTION_SETTING_MAX_MEMO_TABLE_SIZE, true, SETTING_VALUE_SIZE},
  {"max_dfa_cache_size", NK_EXECUTION_SETTING_MAX_DFA_CACHE_SIZE, true, SETTING_VALUE_SIZE},
  {"max_pike_cache_size", NK_EXECUTION_SETTING_MAX_PIKE_CACHE_SIZE, true, SETTING_VALUE_SIZE},
  {"no_backtrack", NK_EXECUTION_SETTING_NO_BACKTRACK, true, SETTING_VALUE_NONE},
  {"must_be_memoizable", NK_EXECUTION_SETTING_MUST_BE_MEMOIZABLE, true, SETTING_VALUE_NONE},
  {"memo_table", NK_EXECUTION_SETTING_MEMO_TABLE, true, SETTING_VALUE_MEMO_TABLE_STRATEGY},
  {"upgrade_len", NK_EXECUTION_SETTING_UPGRADE_LEN, true, SETTING_VALUE_SIZE},
  {"upgrade_ticks", NK_EXECUTION_SETTING_UPGRADE_TICKS, true, SETTING_VALUE_SIZE},
};

static const char* const MEMO_TABLE_STRATEGY_NAMES[] = {"auto", "keep_all", "evict", "none"};
static const nk_memo_table_strategy_t MEMO_TABLE_STRATEGY_VALUES[] = {
  NK_MEMO_TABLE_STRATEGY_AUTO,
  NK_MEMO_TABLE_STRATEGY_KEEP_ALL,
  NK_MEMO_TABLE_STRATEGY_EVICT,
  NK_MEMO_TABLE_STRATEGY_NONE,
};

#define SETTING_SWITCH_COUNT (sizeof(SETTING_SWITCHES) / sizeof(SETTING_SWITCHES[0]))

#define NANOSECONDS_PER_SECOND 1000000000u
#define SECONDS_FRACTION_MAX_DIGITS 9

// The value of a switch read as a number, a character at a time. The value may
// be of any length.
typedef struct {
  uint64_t integer;
  size_t integer_digits;
  bool integer_overflows;
  bool has_point;
  uint32_t fraction;  // the first `SECONDS_FRACTION_MAX_DIGITS` digits after `.`
  size_t fraction_digits;
  bool is_malformed;
} switch_number_t;

static void switch_number_append(switch_number_t* num, uint32_t code) {
  if (code == '.' && !num->has_point) {
    num->has_point = true;
  } else if (!is_decimal_digit(code)) {
    num->is_malformed = true;
  } else if (num->has_point) {
    if (num->fraction_digits < SECONDS_FRACTION_MAX_DIGITS) {
      num->fraction = num->fraction * 10 + (code - '0');
    }
    num->fraction_digits++;
  } else {
    uint32_t digit = code - '0';
    if (num->integer > (UINT64_MAX - digit) / 10) {
      num->integer_overflows = true;
    } else {
      num->integer = num->integer * 10 + digit;
    }
    num->integer_digits++;
  }
}

// Returns whether the value is right. The caller reads a value that is a name.
static bool
setting_switch_value(const setting_switch_t* sw, bool has_value, const switch_number_t* num, uint64_t* out_value) {
  if (sw->value_kind == SETTING_VALUE_NONE) {
    return !has_value;
  }
  if (!has_value || num->is_malformed || num->integer_digits == 0 || num->integer_overflows) {
    return false;
  }
  uint64_t value = num->integer;
  uint64_t max_value = UINT64_MAX;
  switch (sw->value_kind) {
    case SETTING_VALUE_SECONDS:
    {
      if (num->has_point && (num->fraction_digits == 0 || num->fraction_digits > SECONDS_FRACTION_MAX_DIGITS)) {
        return false;
      }
      uint32_t fraction = num->fraction;
      for (size_t i = num->fraction_digits; i < SECONDS_FRACTION_MAX_DIGITS; i++) {
        fraction *= 10;
      }
      if (value > (UINT64_MAX - fraction) / NANOSECONDS_PER_SECOND) {
        return false;
      }
      value = value * NANOSECONDS_PER_SECOND + fraction;
      if (value == 0) {
        return false;
      }
      *out_value = value;
      return true;
    }
    case SETTING_VALUE_COUNT:
      max_value = UINT32_MAX;
      break;
    case SETTING_VALUE_SIZE:
      max_value = SIZE_MAX;
      break;
    case SETTING_VALUE_NONE:
    case SETTING_VALUE_MEMO_TABLE_STRATEGY:
      return false;
  }
  if (num->has_point || value > max_value) {
    return false;
  }
  *out_value = value;
  return true;
}

/**
 * The value of a setting of the implementation of an unknown name is any text
 * until `)`. Only `(` followed by `*` is a switch, also under `x`.
 */
static nk_error_t lex_switch(ink_parser_t* parser, const uint8_t* switch_begin, token_t* out_token) {
  char name[32];
  size_t name_len = 0;
  bool name_fits = true;
  char value[8];
  size_t value_len = 0;
  bool value_fits = true;
  switch_number_t value_number = {0};
  bool has_value = false;
  bool is_name = true;

  bool is_implementation = false;
  if (!is_at_end(parser)) {
    int8_t width;
    uint32_t code;
    nk_error_t err = peek(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }
    if (code == '*') {
      parser->pattern_bytes += width;
      is_implementation = true;
    }
  }

  const uint8_t* name_bytes = parser->pattern_bytes;
  const uint8_t* name_bytes_end = NULL;
  const uint8_t* value_bytes = NULL;
  const uint8_t* close_bytes = NULL;

  while (close_bytes == NULL) {
    if (is_at_end(parser)) {
      set_error_span(parser, switch_begin, name_bytes);
      return NK_ERR_UNTERMINATED_SWITCH;
    }

    int8_t width;
    uint32_t code;
    nk_error_t err = consume(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    if (code == ')') {
      close_bytes = parser->pattern_bytes - width;
    } else if (code == '=' && !has_value) {
      has_value = true;
      name_bytes_end = parser->pattern_bytes - width;
      value_bytes = parser->pattern_bytes;
    } else if (has_value) {
      append_ascii_word(value, sizeof(value), &value_len, &value_fits, code);
      switch_number_append(&value_number, code);
    } else {
      append_ascii_word(name, sizeof(name), &name_len, &name_fits, code);
      is_name = is_name && (is_ascii_alnum(code) || code == '_');
    }
  }
  if (!has_value) {
    name_bytes_end = close_bytes;
  }
  // Not only line continuations.
  is_name = is_name && name_len > 0;

  // In the order of their enumerations.
  static const char* const case_fold_kinds[] = {"full", "simple"};
  static const char* const case_fold_locales[] = {"none", "tr", "az", "lt", "ascii"};
  static const nk_case_fold_locale_t case_fold_locale_values[] = {
    NK_CASE_FOLD_LOCALE_NONE,
    NK_CASE_FOLD_LOCALE_TURKIC,
    NK_CASE_FOLD_LOCALE_TURKIC,
    NK_CASE_FOLD_LOCALE_LITHUANIAN,
    NK_CASE_FOLD_LOCALE_ASCII,
  };

  const setting_switch_t* setting_switch = NULL;
  for (size_t i = 0; i < SETTING_SWITCH_COUNT; i++) {
    if (ascii_word_equals(name, name_len, name_fits, SETTING_SWITCHES[i].name)) {
      setting_switch = &SETTING_SWITCHES[i];
      break;
    }
  }

  switch_kind_t kind;
  if (setting_switch != NULL) {
    kind = SWITCH_SETTING;
  } else if (ascii_word_equals(name, name_len, name_fits, "class_sets")) {
    kind = SWITCH_CLASS_SETS;
  } else if (ascii_word_equals(name, name_len, name_fits, "string_escapes")) {
    kind = SWITCH_STRING_ESCAPES;
  } else if (ascii_word_equals(name, name_len, name_fits, "unicode_consistent")) {
    kind = SWITCH_UNICODE_CONSISTENT;
  } else if (ascii_word_equals(name, name_len, name_fits, "strict_escapes")) {
    kind = SWITCH_STRICT_ESCAPES;
  } else if (ascii_word_equals(name, name_len, name_fits, "grapheme_cluster_boundaries")) {
    kind = SWITCH_GRAPHEME_CLUSTER_BOUNDARIES;
  } else if (ascii_word_equals(name, name_len, name_fits, "strict_assertion_quantifiers")) {
    kind = SWITCH_STRICT_ASSERTION_QUANTIFIERS;
  } else if (ascii_word_equals(name, name_len, name_fits, "character_names")) {
    kind = SWITCH_CHARACTER_NAMES;
  } else if (ascii_word_equals(name, name_len, name_fits, "possessive_intervals")) {
    kind = SWITCH_POSSESSIVE_INTERVALS;
  } else if (ascii_word_equals(name, name_len, name_fits, "strict_class_ranges")) {
    kind = SWITCH_STRICT_CLASS_RANGES;
  } else if (ascii_word_equals(name, name_len, name_fits, "case_fold")) {
    kind = SWITCH_CASE_FOLD;
  } else if (ascii_word_equals(name, name_len, name_fits, "case_fold_locale")) {
    kind = SWITCH_CASE_FOLD_LOCALE;
  } else {
    kind = SWITCH_UNDEFINED;
  }

  // A setting of the implementation of an unknown name is ignored, but not one
  // that is no name. A known name in the other form is an error, so that a
  // switch of the specification is never ignored.
  bool is_known = kind != SWITCH_UNDEFINED;
  bool is_implementation_name = setting_switch != NULL && setting_switch->is_implementation;
  if (!is_known && is_implementation && is_name) {
    kind = SWITCH_UNKNOWN_SETTING;
  } else if (!is_known || is_implementation_name != is_implementation) {
    set_error_span(parser, name_bytes, name_bytes_end);
    nk_error_t err = recover_from_error(parser, is_known ? NK_ERR_WRONG_SWITCH_FORM : NK_ERR_UNDEFINED_SWITCH);
    if (err != NK_SUCCESS) {
      return err;
    }
    kind = SWITCH_UNDEFINED;
  }

  bool is_valid_value;
  int index = -1;
  uint64_t setting_value = 0;
  switch (kind) {
    case SWITCH_SETTING:
      if (setting_switch->value_kind == SETTING_VALUE_MEMO_TABLE_STRATEGY) {
        index = switch_value_index(
          value,
          value_len,
          value_fits,
          MEMO_TABLE_STRATEGY_NAMES,
          sizeof(MEMO_TABLE_STRATEGY_NAMES) / sizeof(MEMO_TABLE_STRATEGY_NAMES[0])
        );
        is_valid_value = has_value && index >= 0;
        if (is_valid_value) {
          setting_value = (uint64_t)MEMO_TABLE_STRATEGY_VALUES[index];
        }
      } else {
        is_valid_value = setting_switch_value(setting_switch, has_value, &value_number, &setting_value);
      }
      break;
    case SWITCH_CASE_FOLD:
      index = switch_value_index(
        value,
        value_len,
        value_fits,
        case_fold_kinds,
        sizeof(case_fold_kinds) / sizeof(case_fold_kinds[0])
      );
      is_valid_value = has_value && index >= 0;
      break;
    case SWITCH_CASE_FOLD_LOCALE:
      index = switch_value_index(
        value,
        value_len,
        value_fits,
        case_fold_locales,
        sizeof(case_fold_locales) / sizeof(case_fold_locales[0])
      );
      is_valid_value = has_value && index >= 0;
      break;
    case SWITCH_UNKNOWN_SETTING:
    case SWITCH_UNDEFINED:
      is_valid_value = true;
      break;
    default:
      is_valid_value = !has_value || ascii_word_equals(value, value_len, value_fits, "off");
      break;
  }
  if (!is_valid_value) {
    if (has_value) {
      set_error_span(parser, value_bytes, close_bytes);
    } else {
      set_error_span(parser, name_bytes, name_bytes_end);
    }
    nk_error_t err = recover_from_error(parser, NK_ERR_INVALID_SWITCH_VALUE);
    if (err != NK_SUCCESS) {
      return err;
    }
    kind = SWITCH_UNDEFINED;
  }

  out_token->type = TK_SWITCH;
  out_token->data.switch_.kind = kind;
  out_token->data.switch_.is_on = !has_value;
  out_token->data.switch_.case_fold_kind = kind == SWITCH_CASE_FOLD ? (nk_case_fold_kind_t)index : NK_CASE_FOLD_FULL;
  out_token->data.switch_.case_fold_locale =
    kind == SWITCH_CASE_FOLD_LOCALE ? case_fold_locale_values[index] : NK_CASE_FOLD_LOCALE_NONE;
  out_token->data.switch_.setting = kind == SWITCH_SETTING ? setting_switch->setting : (nk_execution_setting_t)0;
  out_token->data.switch_.setting_value = setting_value;
  return NK_SUCCESS;
}

static nk_error_t lex_impl(ink_parser_t* parser, token_t* out_token) {
  if (parser->code_escape_brace_bytes != NULL) {
    begin_token(parser, out_token);
    bool is_handled;
    return lex_pending_code_escape_in_brace(parser, out_token, &is_handled);
  }

  bool retry = true;

  while (retry) {
    retry = false;

    if (begin_token(parser, out_token)) {
      out_token->type = TK_END;
      return NK_SUCCESS;
    }

    int8_t width;
    uint32_t code;
    nk_error_t err = consume(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }

    switch (code) {
      case ' ':
      case '\t':
      case '\n':
      case '\r':
      case '\f':
        if (parser->extended_mode) {
          retry = true;
          continue;
        }
        break;

      case '#':
        // A `\` goes with the character after it: `\\` followed by a newline
        // ends the comment, but a line continuation does not.
        if (parser->extended_mode) {
          while (!is_at_end_of_pattern(parser)) {
            int8_t width;
            uint32_t code;
            nk_error_t err = consume(parser, &width, &code);
            if (err != NK_SUCCESS) {
              return err;
            }

            if (code == '\n') {
              break;
            }
            if (code == '\\' && parser->pattern_bytes < parser->pattern_bytes_end) {
              err = consume_raw(parser, &width, &code);
              if (err != NK_SUCCESS) {
                return err;
              }
            }
          }
          retry = true;
          continue;
        }
        break;

      case '[':
        out_token->type = TK_CHAR_CLASS_OPEN;
        return NK_SUCCESS;

      case '.':
        out_token->type = TK_DOT;
        return NK_SUCCESS;

      case '^':
        out_token->type = TK_ASSERTION;
        out_token->data.assertion.type = NK_ASSERTION_TYPE_BEGIN_OF_LINE;
        return NK_SUCCESS;

      case '$':
        out_token->type = TK_ASSERTION;
        out_token->data.assertion.type = NK_ASSERTION_TYPE_END_OF_LINE;
        return NK_SUCCESS;

      case '|':
        out_token->type = TK_ALT;
        return NK_SUCCESS;

      case '*':
      {
        out_token->type = TK_QUANTIFIER;
        out_token->data.quantifier.min = 0;
        out_token->data.quantifier.has_max = false;
        out_token->data.quantifier.max = 0;
        nk_error_t err = lex_quantifier_type(parser, &out_token->data.quantifier.type, true, true);
        if (err != NK_SUCCESS) {
          return err;
        }
        return NK_SUCCESS;
      }

      case '+':
      {
        out_token->type = TK_QUANTIFIER;
        out_token->data.quantifier.min = 1;
        out_token->data.quantifier.has_max = false;
        out_token->data.quantifier.max = 0;
        nk_error_t err = lex_quantifier_type(parser, &out_token->data.quantifier.type, true, true);
        if (err != NK_SUCCESS) {
          return err;
        }
        return NK_SUCCESS;
      }

      case '?':
      {
        out_token->type = TK_QUANTIFIER;
        out_token->data.quantifier.min = 0;
        out_token->data.quantifier.has_max = true;
        out_token->data.quantifier.max = 1;
        nk_error_t err = lex_quantifier_type(parser, &out_token->data.quantifier.type, true, true);
        if (err != NK_SUCCESS) {
          return err;
        }
        return NK_SUCCESS;
      }

      case '{':
      {
        const uint8_t* pattern_bytes_backup = parser->pattern_bytes;

        out_token->type = TK_QUANTIFIER;

        bool is_incomplete;
        bool allows_reluctant;
        nk_error_t err = lex_bounded_quantifier(
          parser,
          out_token->span_bytes,
          &out_token->data.quantifier.min,
          &out_token->data.quantifier.has_max,
          &out_token->data.quantifier.max,
          &is_incomplete,
          &allows_reluctant
        );
        if (err != NK_SUCCESS) {
          return err;
        }

        if (is_incomplete) {
          parser->pattern_bytes = pattern_bytes_backup;
          break;
        }

        err =
          lex_quantifier_type(parser, &out_token->data.quantifier.type, allows_reluctant, parser->possessive_intervals);
        if (err != NK_SUCCESS) {
          return err;
        }
        return NK_SUCCESS;
      }

      case '(':
      {
        const uint8_t* group_open_begin = parser->pattern_bytes - width;
        if (!is_at_end(parser)) {
          int8_t width;
          uint32_t code;
          nk_error_t err = peek(parser, &width, &code);
          if (err != NK_SUCCESS) {
            return err;
          }

          if (code == '*') {
            parser->pattern_bytes += width;
            return lex_switch(parser, group_open_begin, out_token);
          }

          if (code == '?') {
            const uint8_t* group_specifier_begin = group_open_begin;
            parser->pattern_bytes += width;

            if (is_at_end(parser)) {
              set_error_span_to_current(parser, group_specifier_begin);
              return NK_ERR_UNTERMINATED_GROUP;
            }

            err = peek(parser, &width, &code);
            if (err != NK_SUCCESS) {
              return err;
            }

            switch (code) {
              case '#':
              {
                // A backslash escapes the next character.
                parser->pattern_bytes += width;
                const uint8_t* comment_head_end = parser->pattern_bytes;
                bool is_closed = false;
                while (!is_at_end_of_pattern(parser)) {
                  int8_t width;
                  uint32_t code;
                  nk_error_t err = consume(parser, &width, &code);
                  if (err != NK_SUCCESS) {
                    return err;
                  }

                  if (code == '\\') {
                    if (parser->pattern_bytes < parser->pattern_bytes_end) {
                      err = consume_raw(parser, &width, &code);
                      if (err != NK_SUCCESS) {
                        return err;
                      }
                    }
                    continue;
                  }

                  if (code == ')') {
                    is_closed = true;
                    break;
                  }
                }
                if (!is_closed) {
                  set_error_span(parser, group_specifier_begin, comment_head_end);
                  return NK_ERR_UNTERMINATED_GROUP;
                }
                retry = true;
                continue;
              }

              case '=':
                parser->pattern_bytes += width;
                out_token->type = TK_LOOKAROUND_OPEN;
                out_token->data.assertion.type = NK_ASSERTION_TYPE_POSITIVE_LOOKAHEAD;
                return NK_SUCCESS;
              case '!':
                parser->pattern_bytes += width;
                out_token->type = TK_LOOKAROUND_OPEN;
                out_token->data.assertion.type = NK_ASSERTION_TYPE_NEGATIVE_LOOKAHEAD;
                return NK_SUCCESS;
              case '>':
                parser->pattern_bytes += width;
                out_token->type = TK_ATOMIC_OPEN;
                return NK_SUCCESS;
              case '~':
                parser->pattern_bytes += width;
                out_token->type = TK_ABSENCE_OPEN;
                return NK_SUCCESS;

              case '<':
              {
                const uint8_t* less_than_bytes = parser->pattern_bytes;
                parser->pattern_bytes += width;
                if (is_at_end(parser)) {
                  set_error_span_to_current(parser, group_specifier_begin);
                  return NK_ERR_UNTERMINATED_GROUP;
                }

                int8_t lookbehind_width;
                uint32_t lookbehind_code;
                nk_error_t err = peek(parser, &lookbehind_width, &lookbehind_code);
                if (err != NK_SUCCESS) {
                  return err;
                }

                if (lookbehind_code == '=') {
                  parser->pattern_bytes += lookbehind_width;
                  out_token->type = TK_LOOKAROUND_OPEN;
                  out_token->data.assertion.type = NK_ASSERTION_TYPE_POSITIVE_LOOKBEHIND;
                  return NK_SUCCESS;
                } else if (lookbehind_code == '!') {
                  parser->pattern_bytes += lookbehind_width;
                  out_token->type = TK_LOOKAROUND_OPEN;
                  out_token->data.assertion.type = NK_ASSERTION_TYPE_NEGATIVE_LOOKBEHIND;
                  return NK_SUCCESS;
                }

                parser->pattern_bytes = less_than_bytes;
                NARAKU_FALLTHROUGH;
              }

              case '\'':
              {
                parser->pattern_bytes += width;
                const uint8_t* group_name_begin = parser->pattern_bytes;

                uint32_t name_terminator = code == '\'' ? '\'' : '>';
                uint32_t capture_num;
                bool has_name;
                ink_pbuf_t name_buf = EMPTY_NAME_BUF;
                nk_error_t err;
                if (begins_capture_num(parser)) {
                  // A number is not a name of a group.
                  err = invalid_group_name(
                    parser,
                    group_specifier_begin,
                    group_name_begin,
                    name_terminator,
                    NK_ERR_UNTERMINATED_GROUP_NAME
                  );
                } else {
                  err = lex_capture_num_or_name(
                    parser,
                    group_specifier_begin,
                    name_terminator,
                    NULL,
                    &capture_num,
                    &has_name,
                    &name_buf,
                    NK_ERR_UNTERMINATED_GROUP_NAME
                  );
                }

                const uint8_t* group_name_end = parser->pattern_bytes;
                if (err == NK_SUCCESS) {
                  err = lex_group_name_terminator(parser, group_specifier_begin, group_name_begin, name_terminator);
                }
                bool is_recovered;
                err = recover_from_group_name_error(parser, err, group_name_begin, name_terminator, &is_recovered);
                if (err != NK_SUCCESS) {
                  return err;
                }
                if (is_recovered) {
                  name_buf = EMPTY_NAME_BUF;
                  group_name_end = group_name_begin;
                }

                out_token->type = TK_NAMED_GROUP_OPEN;
                out_token->data.named_group.name_buf = name_buf;
                out_token->data.named_group.name_bytes = group_name_begin;
                out_token->data.named_group.name_bytes_end = group_name_end;

                return NK_SUCCESS;
              }

              case '(':
              {
                const uint8_t* condition_bytes = parser->pattern_bytes;
                parser->pattern_bytes += width;

                if (is_at_end(parser)) {
                  set_error_span_to_current(parser, group_specifier_begin);
                  return NK_ERR_UNTERMINATED_GROUP;
                }

                int8_t width;
                uint32_t code;
                nk_error_t err = peek(parser, &width, &code);
                if (err != NK_SUCCESS) {
                  return err;
                }

                const uint8_t* name_bytes = parser->pattern_bytes;
                const uint8_t* name_bytes_end = name_bytes;

                uint32_t capture_num;
                bool has_name;
                ink_pbuf_t name_buf;
                bool has_depth;
                int32_t depth;

                bool is_recovered = false;
                if (is_decimal_digit(code) || code == '-' || code == '+') {
                  err = lex_capture_num_or_name_with_depth(
                    parser,
                    group_specifier_begin,
                    ')',
                    &capture_num,
                    &has_name,
                    &name_buf,
                    &has_depth,
                    &depth,
                    NK_ERR_UNTERMINATED_GROUP
                  );
                  name_bytes_end = parser->pattern_bytes;
                } else if (code == '\'' || code == '<') {
                  parser->pattern_bytes += width;
                  name_bytes = parser->pattern_bytes;

                  uint32_t name_terminator = code == '\'' ? '\'' : '>';
                  err = lex_capture_num_or_name_with_depth(
                    parser,
                    group_specifier_begin,
                    name_terminator,
                    &capture_num,
                    &has_name,
                    &name_buf,
                    &has_depth,
                    &depth,
                    NK_ERR_UNTERMINATED_GROUP_NAME
                  );
                  name_bytes_end = parser->pattern_bytes;
                  if (err == NK_SUCCESS) {
                    err = lex_group_name_terminator(parser, group_specifier_begin, name_bytes, name_terminator);
                  }
                } else {
                  set_error_span(parser, condition_bytes, parser->pattern_bytes + width);
                  err = NK_ERR_INVALID_CONDITION;
                }
                err = recover_from_condition_error(parser, err, condition_bytes, &is_recovered);
                if (err != NK_SUCCESS) {
                  return err;
                }

                if (is_at_end(parser)) {
                  set_error_span_to_current(parser, group_specifier_begin);
                  return NK_ERR_UNTERMINATED_GROUP;
                }

                err = peek(parser, &width, &code);
                if (err != NK_SUCCESS) {
                  return err;
                }

                if (code != ')') {
                  set_error_span(parser, condition_bytes, parser->pattern_bytes + width);
                  err = recover_from_condition_error(parser, NK_ERR_INVALID_CONDITION, condition_bytes, &is_recovered);
                  if (err != NK_SUCCESS) {
                    return err;
                  }
                  err = peek(parser, &width, &code);
                  if (err != NK_SUCCESS) {
                    return err;
                  }
                }

                if (!is_recovered && !has_name && capture_num == 0) {
                  set_error_span(parser, name_bytes, name_bytes_end);
                  err = recover_from_error(parser, NK_ERR_INVALID_GROUP_NUMBER);
                  if (err != NK_SUCCESS) {
                    return err;
                  }
                  is_recovered = true;
                }
                parser->pattern_bytes += width;

                out_token->type = TK_CONDITIONAL_OPEN;
                if (is_recovered) {
                  out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_NAME;
                  out_token->data.back_ref.name_buf = EMPTY_NAME_BUF;
                  out_token->data.back_ref.capture_num = 0;
                  has_depth = false;
                } else if (has_name) {
                  out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_NAME;
                  out_token->data.back_ref.name_buf = name_buf;
                  out_token->data.back_ref.capture_num = 0;
                } else {
                  out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_CAPTURE_NUM;
                  out_token->data.back_ref.capture_num = capture_num;
                }
                out_token->data.back_ref.has_depth = has_depth;
                out_token->data.back_ref.depth = has_depth ? depth : 0;

                return NK_SUCCESS;
              }

              default:
                if (!is_ascii_letter(code)) {
                  set_error_span(parser, parser->pattern_bytes, parser->pattern_bytes + width);
                  return NK_ERR_UNDEFINED_INLINE_FLAG;
                }
                NARAKU_FALLTHROUGH;
              case 'i':
              case 'm':
              case 'x':
              case 'd':
              case 'a':
              case 'u':
              case '-':
              case ':':
              {
                out_token->data.flags.extended_mode = parser->extended_mode;
                out_token->data.flags.ignore_case = parser->ignore_case;
                out_token->data.flags.dot_allows_newline = parser->dot_allows_newline;
                out_token->data.flags.char_type_is_ascii_only = parser->char_type_is_ascii_only;
                out_token->data.flags.posix_bracket_is_ascii_only = parser->posix_bracket_is_ascii_only;
                out_token->data.flags.has_flags = false;

                bool is_positive = true;

                while (!is_at_end(parser)) {
                  int8_t width;
                  uint32_t code;
                  nk_error_t err = peek(parser, &width, &code);
                  if (err != NK_SUCCESS) {
                    return err;
                  }

                  if (code != '-' && code != ':' && code != ')') {
                    out_token->data.flags.has_flags = true;
                  }
                  switch (code) {
                    case 'i':
                      parser->pattern_bytes += width;
                      out_token->data.flags.ignore_case = is_positive;
                      break;
                    case 'm':
                      parser->pattern_bytes += width;
                      out_token->data.flags.dot_allows_newline = is_positive;
                      break;
                    case 'x':
                      parser->pattern_bytes += width;
                      out_token->data.flags.extended_mode = is_positive;
                      break;
                    case 'd':
                      if (!is_positive) {
                        err = skip_inline_flag_in_error(parser, width, NK_ERR_NON_BOOLEAN_INLINE_FLAG);
                        if (err != NK_SUCCESS) {
                          return err;
                        }
                        break;
                      }
                      parser->pattern_bytes += width;
                      out_token->data.flags.char_type_is_ascii_only = true;
                      out_token->data.flags.posix_bracket_is_ascii_only = false;
                      break;
                    case 'a':
                      if (!is_positive) {
                        err = skip_inline_flag_in_error(parser, width, NK_ERR_NON_BOOLEAN_INLINE_FLAG);
                        if (err != NK_SUCCESS) {
                          return err;
                        }
                        break;
                      }
                      parser->pattern_bytes += width;
                      out_token->data.flags.char_type_is_ascii_only = true;
                      out_token->data.flags.posix_bracket_is_ascii_only = true;
                      break;
                    case 'u':
                      if (!is_positive) {
                        err = skip_inline_flag_in_error(parser, width, NK_ERR_NON_BOOLEAN_INLINE_FLAG);
                        if (err != NK_SUCCESS) {
                          return err;
                        }
                        break;
                      }
                      parser->pattern_bytes += width;
                      out_token->data.flags.char_type_is_ascii_only = false;
                      out_token->data.flags.posix_bracket_is_ascii_only = false;
                      break;
                    case '-':
                      if (!is_positive) {
                        report_warning(
                          parser,
                          NK_WARN_REDUNDANT_INLINE_FLAG_MINUS,
                          parser->pattern_bytes,
                          parser->pattern_bytes + width
                        );
                        parser->pattern_bytes += width;
                        break;
                      }
                      parser->pattern_bytes += width;
                      is_positive = false;
                      break;
                    case ':':
                      parser->pattern_bytes += width;
                      out_token->type = TK_FLAG_GROUP_OPEN;
                      return NK_SUCCESS;
                    case ')':
                      parser->pattern_bytes += width;
                      out_token->type = TK_INLINE_FLAGS;
                      return NK_SUCCESS;
                    default:
                      if (!is_ascii_letter(code)) {
                        set_error_span(parser, parser->pattern_bytes, parser->pattern_bytes + width);
                        return NK_ERR_UNDEFINED_INLINE_FLAG;
                      }
                      err = skip_inline_flag_in_error(parser, width, NK_ERR_UNDEFINED_INLINE_FLAG);
                      if (err != NK_SUCCESS) {
                        return err;
                      }
                      break;
                  }
                }

                set_error_span_to_current(parser, group_specifier_begin);
                return NK_ERR_UNTERMINATED_GROUP;
              }
            }
          }
        }

        out_token->type = TK_GROUP_OPEN;
        return NK_SUCCESS;
      }

      case ')':
      {
        out_token->type = TK_GROUP_CLOSE;
        return NK_SUCCESS;
      }

      case '\\':
      {
        const uint8_t* escape_bytes = parser->pattern_bytes - width;
        if (parser->pattern_bytes >= parser->pattern_bytes_end) {
          set_error_span_to_current(parser, escape_bytes);
          return NK_ERR_INCOMPLETE_ESCAPE;
        }

        nk_error_t err = consume_raw(parser, &width, &code);
        if (err != NK_SUCCESS) {
          return err;
        }

        switch (code) {
          case 'X':
            out_token->type = TK_GRAPHEME_CLUSTER;
            return NK_SUCCESS;
          case 'K':
            out_token->type = TK_KEEP;
            return NK_SUCCESS;
          case 'R':
            out_token->type = TK_NEWLINE;
            return NK_SUCCESS;

          case 'b':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_WORD_BOUNDARY;
            return NK_SUCCESS;
          case 'B':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_NON_WORD_BOUNDARY;
            return NK_SUCCESS;
          case 'y':
          case 'Y':
            if (!parser->grapheme_cluster_boundaries) {
              return lex_unknown_escape(parser, code, out_token);
            }
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type =
              code == 'y' ? NK_ASSERTION_TYPE_GRAPHEME_BOUNDARY : NK_ASSERTION_TYPE_NON_GRAPHEME_BOUNDARY;
            return NK_SUCCESS;
          case 'A':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_BEGIN_OF_STRING;
            return NK_SUCCESS;
          case 'z':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_END_OF_STRING_STRICT;
            return NK_SUCCESS;
          case 'Z':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_END_OF_STRING_LOOSE;
            return NK_SUCCESS;
          case 'G':
            out_token->type = TK_ASSERTION;
            out_token->data.assertion.type = NK_ASSERTION_TYPE_END_OF_PREVIOUS_MATCH;
            return NK_SUCCESS;

          case 'k':
          {
            const uint8_t* back_ref_begin = out_token->span_bytes;
            const uint8_t* letter_end = parser->pattern_bytes;
            int8_t next_width = 0;
            uint32_t next_code = 0;
            if (!is_at_end(parser)) {
              err = peek(parser, &next_width, &next_code);
              if (err != NK_SUCCESS) {
                return err;
              }
            }

            if (next_code != '<' && next_code != '\'') {
              parser->pattern_bytes = letter_end;  // not the line continuations after it
              return lex_unknown_escape(parser, 'k', out_token);
            }

            parser->pattern_bytes += next_width;
            const uint8_t* name_bytes = parser->pattern_bytes;

            uint32_t name_terminator = next_code == '\'' ? '\'' : '>';
            bool has_name = true;
            ink_pbuf_t name_buf;
            uint32_t capture_num;
            bool has_depth;
            int32_t depth;
            err = lex_capture_num_or_name_with_depth(
              parser,
              back_ref_begin,
              name_terminator,
              &capture_num,
              &has_name,
              &name_buf,
              &has_depth,
              &depth,
              NK_ERR_UNTERMINATED_GROUP_NAME
            );
            const uint8_t* name_bytes_end = parser->pattern_bytes;
            if (err == NK_SUCCESS) {
              err = lex_group_name_terminator(parser, back_ref_begin, name_bytes, name_terminator);
            }
            bool is_recovered;
            err = recover_from_group_name_error(parser, err, name_bytes, name_terminator, &is_recovered);
            if (err != NK_SUCCESS) {
              return err;
            }

            // The group 0 is the whole pattern, not a group to refer back to.
            if (!is_recovered && !has_name && capture_num == 0) {
              set_error_span(parser, name_bytes, name_bytes_end);
              err = recover_from_error(parser, NK_ERR_INVALID_GROUP_NUMBER);
              if (err != NK_SUCCESS) {
                return err;
              }
              is_recovered = true;
            }

            out_token->type = TK_BACK_REF;
            if (is_recovered) {
              out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_NAME;
              out_token->data.back_ref.name_buf = EMPTY_NAME_BUF;
              out_token->data.back_ref.capture_num = 0;
              has_depth = false;
            } else if (has_name) {
              out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_NAME;
              out_token->data.back_ref.name_buf = name_buf;
              out_token->data.back_ref.capture_num = 0;
            } else {
              out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_CAPTURE_NUM;
              out_token->data.back_ref.capture_num = capture_num;
            }
            out_token->data.back_ref.has_depth = has_depth;
            out_token->data.back_ref.depth = has_depth ? depth : 0;

            return NK_SUCCESS;
          }

          case 'g':
          {
            const uint8_t* subexp_call_begin = out_token->span_bytes;
            const uint8_t* letter_end = parser->pattern_bytes;
            int8_t next_width = 0;
            uint32_t next_code = 0;
            if (!is_at_end(parser)) {
              err = peek(parser, &next_width, &next_code);
              if (err != NK_SUCCESS) {
                return err;
              }
            }

            if (next_code != '<' && next_code != '\'') {
              parser->pattern_bytes = letter_end;  // not the line continuations after it
              return lex_unknown_escape(parser, 'g', out_token);
            }

            parser->pattern_bytes += next_width;
            const uint8_t* name_bytes = parser->pattern_bytes;

            uint32_t name_terminator = next_code == '\'' ? '\'' : '>';
            uint32_t capture_num;
            bool has_name;
            ink_pbuf_t name_buf;
            err = lex_capture_num_or_name(
              parser,
              subexp_call_begin,
              name_terminator,
              NULL,
              &capture_num,
              &has_name,
              &name_buf,
              NK_ERR_UNTERMINATED_GROUP_NAME
            );
            if (err == NK_SUCCESS) {
              err = lex_group_name_terminator(parser, subexp_call_begin, name_bytes, name_terminator);
            }
            bool is_recovered;
            err = recover_from_group_name_error(parser, err, name_bytes, name_terminator, &is_recovered);
            if (err != NK_SUCCESS) {
              return err;
            }

            out_token->type = TK_CALL;
            if (is_recovered) {
              out_token->data.call.target_kind = NK_CALL_TARGET_KIND_NAME;
              out_token->data.call.capture_num = 0;
              out_token->data.call.name_buf = EMPTY_NAME_BUF;
            } else if (has_name) {
              out_token->data.call.target_kind = NK_CALL_TARGET_KIND_NAME;
              out_token->data.call.capture_num = 0;
              out_token->data.call.name_buf = name_buf;
            } else if (capture_num == 0) {
              out_token->data.call.target_kind = NK_CALL_TARGET_KIND_ROOT;
              out_token->data.call.capture_num = 0;
            } else {
              out_token->data.call.target_kind = NK_CALL_TARGET_KIND_CAPTURE_NUM;
              out_token->data.call.capture_num = capture_num;
            }

            return NK_SUCCESS;
          }

          // Back reference or octal escape:
          case '1':
          case '2':
          case '3':
          case '4':
          case '5':
          case '6':
          case '7':
          case '8':
          case '9':
          {
            const uint8_t* pattern_bytes_backup = parser->pattern_bytes;
            parser->pattern_bytes -= width;

            bool is_back_ref;
            uint32_t num;
            nk_error_t err = lex_bare_back_ref_num(parser, &is_back_ref, &num);
            if (err != NK_SUCCESS) {
              return err;
            }

            if (is_back_ref) {
              out_token->type = TK_BACK_REF;
              out_token->data.back_ref.target_kind = NK_REF_TARGET_KIND_CAPTURE_NUM;
              out_token->data.back_ref.capture_num = num;
              out_token->data.back_ref.has_depth = false;
              out_token->data.back_ref.depth = 0;
              return NK_SUCCESS;
            }

            parser->pattern_bytes = pattern_bytes_backup;
            NARAKU_FALLTHROUGH;
          }

          default:
            return lex_escaped_token_common(parser, escape_bytes, width, code, true, out_token);
        }
      }
    }

    if (code == ']') {
      report_warning(
        parser,
        NK_WARN_LITERAL_RIGHT_BRACKET_OUTSIDE_CHAR_CLASS,
        out_token->span_bytes,
        parser->pattern_bytes
      );
    }

    if (code >= 0x80) {
      parser->has_non_ascii_literal = true;
    }
    out_token->type = TK_LITERAL;
    out_token->data.literal.bytes = parser->pattern_bytes - width;
    out_token->data.literal.bytes_end = parser->pattern_bytes;

    return NK_SUCCESS;
  }

  return NK_ERR_PARSER_BUG;  // unreachable
}

// The ASCII characters with a meaning outside a class (`]` for its warning).
static const bool lex_special_ascii[0x80] = {
  ['\\'] = true,
  ['['] = true,
  [']'] = true,
  ['.'] = true,
  ['^'] = true,
  ['$'] = true,
  ['|'] = true,
  ['*'] = true,
  ['+'] = true,
  ['?'] = true,
  ['{'] = true,
  ['('] = true,
  [')'] = true,
};

static inline bool is_extended_mode_special(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '#';
}

static bool give_up_cut_token(ink_parser_t* parser, token_t* out_token, nk_error_t err, bool in_char_class) {
  if (parser->next_parts_len == 0 || parser->pattern_bytes < parser->pattern_bytes_end || ink_is_fragment_error(err)) {
    return false;
  }
  const uint8_t* bytes = out_token->span_bytes;
  nk_char_t first = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
  nk_char_t second = {.status = NK_CHAR_INVALID};
  if (first.status == NK_CHAR_VALID && first.code == '\\') {
    second = nk_scheme_next(parser->scheme, bytes + first.len, (size_t)(parser->pattern_bytes_end - bytes - first.len));
  }
  bool is_escaped = second.status == NK_CHAR_VALID;
  if (first.status == NK_CHAR_VALID && first.code == '(' && !in_char_class) {
    out_token->type = TK_GROUP_OPEN;
  } else if (is_escaped && (second.code == 'p' || second.code == 'P')) {
    out_token->type = TK_CHAR_PROP;
    out_token->data.char_prop.is_positive = second.code == 'p';
    out_token->data.char_prop.name_buf = EMPTY_NAME_BUF;
    out_token->data.char_prop.name_bytes = parser->pattern_bytes;
    out_token->data.char_prop.name_bytes_end = parser->pattern_bytes;
  } else if (is_escaped && second.code == 'N') {
    out_token->type = TK_CHAR_NAME;
    out_token->data.char_name.name_buf = EMPTY_NAME_BUF;
    out_token->data.char_name.name_bytes = parser->pattern_bytes;
    out_token->data.char_name.name_bytes_end = parser->pattern_bytes;
  } else if (in_char_class) {
    out_token->type = TK_CHAR_TYPE;
    out_token->data.char_type.is_positive = true;
    out_token->data.char_type.type = NK_CHAR_TYPE_WORD;
  } else {
    out_token->type = TK_LITERAL;
    out_token->data.literal.bytes = bytes;
    out_token->data.literal.bytes_end = parser->pattern_bytes;
  }
  parser->error_bytes = NULL;
  parser->error_bytes_end = NULL;
  end_token(parser, out_token);
  return true;
}

nk_error_t ink_lex(ink_parser_t* parser, token_t* out_token) {
  const uint8_t* bytes = parser->pattern_bytes;
  if (
    bytes < parser->pattern_bytes_end && *bytes < 0x80 && parser->ascii_compatible && !lex_special_ascii[*bytes] &&
    parser->code_escape_brace_bytes == NULL && !(parser->extended_mode && is_extended_mode_special(*bytes))
  ) {
    parser->pattern_bytes = bytes + 1;
    out_token->type = TK_LITERAL;
    out_token->span_bytes = bytes;
    out_token->span_bytes_end = bytes + 1;
    out_token->data.literal.bytes = bytes;
    out_token->data.literal.bytes_end = bytes + 1;
    return NK_SUCCESS;
  }

  nk_error_t err = lex_impl(parser, out_token);
  if (err != NK_SUCCESS) {
    if (give_up_cut_token(parser, out_token, err, false)) {
      return NK_SUCCESS;
    }
    if (parser->error_bytes == NULL) {
      parser->error_bytes = parser->pattern_bytes;
      parser->error_bytes_end = parser->pattern_bytes;
    }

    return err;
  }

  end_token(parser, out_token);
  return NK_SUCCESS;
}

bool ink_lex_skip_literals(ink_parser_t* parser) {
  if (!parser->ascii_compatible || parser->code_escape_brace_bytes != NULL) {
    return false;
  }
  const uint8_t* bytes = parser->pattern_bytes;
  const uint8_t* end = parser->pattern_bytes_end;
  if (parser->extended_mode) {
    while (bytes < end && *bytes < 0x80 && !lex_special_ascii[*bytes] && !is_extended_mode_special(*bytes)) {
      bytes++;
    }
  } else {
    while (bytes < end && *bytes < 0x80 && !lex_special_ascii[*bytes]) {
      bytes++;
    }
  }
  bool skipped = bytes != parser->pattern_bytes;
  parser->pattern_bytes = bytes;
  return skipped;
}

void ink_lex_join_literals(ink_parser_t* parser, token_t* tok) {
  const uint8_t* bytes = tok->span_bytes;
  if (
    tok->type != TK_LITERAL || tok->span_bytes_end != bytes + 1 || parser->pattern_bytes != bytes + 1 ||
    tok->data.literal.bytes != bytes || tok->data.literal.bytes_end != bytes + 1 || !ink_lex_skip_literals(parser)
  ) {
    return;
  }
  const uint8_t* end = parser->pattern_bytes;
  bool repeatable = end < parser->pattern_bytes_end ? *end != '|' && *end != ')' : parser->next_parts_len > 0;
  if (repeatable) {
    end--;
    parser->pattern_bytes = end;
  }
  tok->span_bytes_end = end;
  tok->data.literal.bytes_end = end;
}

/**
 * Finds the end of a collating element `[.x.]` or an equivalence class
 * `[=x=]`: `NULL` if `delimiter` and `]` do not appear before another `[` or
 * `]`. Nothing is consumed.
 */
static const uint8_t* find_posix_bracket_end(ink_parser_t* parser, int8_t delimiter_width, uint32_t delimiter) {
  const uint8_t* bytes = parser->pattern_bytes + delimiter_width;
  bool follows_delimiter = false;

  while (bytes < parser->pattern_bytes_end) {
    nk_char_t r = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
    if (r.status != NK_CHAR_VALID) {
      return NULL;
    }

    if (r.code == ']') {
      return follows_delimiter ? bytes + r.len : NULL;
    }
    if (r.code == '[') {
      return NULL;
    }

    const uint8_t* continuations_end = r.code == '\\' ? skip_line_continuations(parser, bytes) : bytes;
    if (continuations_end != bytes) {
      bytes = continuations_end;
      continue;
    }

    follows_delimiter = r.code == delimiter;
    bytes += r.len;

    if (r.code == '\\' && bytes < parser->pattern_bytes_end) {
      nk_char_t next = nk_scheme_next(parser->scheme, bytes, (size_t)(parser->pattern_bytes_end - bytes));
      if (next.status != NK_CHAR_VALID) {
        return NULL;
      }
      bytes += next.len;
    }
  }

  return NULL;
}

static nk_error_t lex_posix_bracket_name(
  ink_parser_t* parser,
  bool* out_is_closed,
  ink_pbuf_t* out_name_buf,
  const uint8_t** out_name_bytes_end_for_error_report
) {
  *out_is_closed = false;
  out_name_buf->type = INK_PBUF_VIEW;
  out_name_buf->bytes = parser->pattern_bytes;
  out_name_buf->bytes_len = 0;

  while (!is_at_end(parser)) {
    int8_t width;
    uint32_t code;
    nk_error_t err = consume(parser, &width, &code);
    if (err != NK_SUCCESS) {
      return err;
    }
    const uint8_t* char_bytes = parser->pattern_bytes - width;

    if (code == '[' || code == ']') {
      return NK_SUCCESS;  // unclosed
    }

    if (code == ':') {
      if (is_at_end(parser)) {
        return NK_SUCCESS;  // unclosed
      }

      int8_t bracket_width;
      uint32_t bracket_code;
      err = peek(parser, &bracket_width, &bracket_code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (bracket_code == ']') {
        *out_name_bytes_end_for_error_report = char_bytes;
        parser->pattern_bytes += bracket_width;
        *out_is_closed = true;
        return NK_SUCCESS;
      }
    }

    if (code == '\\') {
      const uint8_t* escape_bytes = char_bytes;
      if (parser->pattern_bytes >= parser->pattern_bytes_end) {
        set_error_span_to_current(parser, escape_bytes);
        return NK_ERR_INCOMPLETE_ESCAPE;
      }

      int8_t width;
      uint32_t code;
      nk_error_t err = peek_raw(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (!is_ascii_printable(code)) {
        err = lex_escaped_char_in_name(parser, width, out_name_buf);
        if (err != NK_SUCCESS) {
          return err;
        }
        continue;
      }

      bool is_handled = false;
      err = lex_code_escape_in_name(parser, escape_bytes, width, code, out_name_buf, &is_handled);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (is_handled) {
        continue;
      }

      err = lex_char_escape(parser, escape_bytes, false, &code);  // no back reference in a name
      if (err != NK_SUCCESS) {
        return err;
      }

      err = append_escaped_code_to_name(parser, out_name_buf, code, escape_bytes, parser->pattern_bytes);
      if (err != NK_SUCCESS) {
        return err;
      }

      continue;
    }

    // After `:`, the look-ahead for `]` may have passed over line
    // continuations.
    ink_pbuf_t literal_pbuf = {.type = INK_PBUF_VIEW, .bytes = char_bytes, .bytes_len = (size_t)width};
    err = ink_pbuf_append(&parser->arena, out_name_buf, &literal_pbuf);
    if (err != NK_SUCCESS) {
      return err;
    }
  }

  return NK_SUCCESS;  // unclosed
}

typedef struct poxis_char_class_entry {
  const uint8_t* name;
  nk_posix_bracket_t char_class;
} posix_bracket_entry_t;

static const posix_bracket_entry_t posix_bracket_entries[] = {
  {(const uint8_t*)"alnum", NK_POSIX_BRACKET_ALNUM},
  {(const uint8_t*)"alpha", NK_POSIX_BRACKET_ALPHA},
  {(const uint8_t*)"blank", NK_POSIX_BRACKET_BLANK},
  {(const uint8_t*)"cntrl", NK_POSIX_BRACKET_CNTRL},
  {(const uint8_t*)"digit", NK_POSIX_BRACKET_DIGIT},
  {(const uint8_t*)"graph", NK_POSIX_BRACKET_GRAPH},
  {(const uint8_t*)"lower", NK_POSIX_BRACKET_LOWER},
  {(const uint8_t*)"print", NK_POSIX_BRACKET_PRINT},
  {(const uint8_t*)"punct", NK_POSIX_BRACKET_PUNCT},
  {(const uint8_t*)"space", NK_POSIX_BRACKET_SPACE},
  {(const uint8_t*)"upper", NK_POSIX_BRACKET_UPPER},
  {(const uint8_t*)"xdigit", NK_POSIX_BRACKET_XDIGIT},
  {(const uint8_t*)"ascii", NK_POSIX_BRACKET_ASCII},
  {(const uint8_t*)"word", NK_POSIX_BRACKET_WORD},
};

static nk_error_t name_to_posix_bracket(
  nk_scheme_t scheme,
  const uint8_t* name_bytes,
  const uint8_t* name_bytes_end,
  nk_posix_bracket_t* out_char_class
) {
  if (name_bytes >= name_bytes_end) {
    return NK_ERR_EMPTY_POSIX_BRACKET_NAME;
  }

  for (size_t i = 0; i < sizeof(posix_bracket_entries) / sizeof(posix_bracket_entry_t); i++) {
    const posix_bracket_entry_t* entry = &posix_bracket_entries[i];
    const uint8_t* entry_name_bytes = entry->name;
    const uint8_t* name_bytes_for_check = name_bytes;
    while (*entry_name_bytes != '\0' && name_bytes_for_check < name_bytes_end) {
      nk_char_t r = nk_scheme_next(scheme, name_bytes_for_check, (size_t)(name_bytes_end - name_bytes_for_check));
      if (r.status == NK_CHAR_INCOMPLETE) {
        return NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN;
      }
      if (r.status == NK_CHAR_INVALID) {
        return NK_ERR_INVALID_BYTE_SEQUENCE_IN_PATTERN;
      }

      if (r.code != *entry_name_bytes) {
        break;
      }

      entry_name_bytes++;
      name_bytes_for_check += r.len;
    }

    if (*entry_name_bytes == '\0' && name_bytes_for_check == name_bytes_end) {
      *out_char_class = entry->char_class;
      return NK_SUCCESS;
    }
  }

  return NK_ERR_INVALID_POSIX_BRACKET_NAME;
}

// Nothing is consumed.
static nk_error_t peek_doubled(ink_parser_t* parser, uint32_t c, bool* out_is_doubled) {
  *out_is_doubled = false;
  const uint8_t* pattern_bytes_backup = parser->pattern_bytes;
  for (int i = 0; i < 2; i++) {
    if (is_at_end(parser)) {
      parser->pattern_bytes = pattern_bytes_backup;
      return NK_SUCCESS;
    }
    int8_t width;
    uint32_t code;
    nk_error_t err = consume(parser, &width, &code);
    if (err != NK_SUCCESS || code != c) {
      parser->pattern_bytes = pattern_bytes_backup;
      return err;
    }
  }
  parser->pattern_bytes = pattern_bytes_backup;
  *out_is_doubled = true;
  return NK_SUCCESS;
}

// Nothing is consumed.
static nk_error_t peek_char_class_operator(ink_parser_t* parser, bool* out_is_operator) {
  nk_error_t err = peek_doubled(parser, '&', out_is_operator);
  if (err != NK_SUCCESS || *out_is_operator || !parser->class_sets) {
    return err;
  }
  err = peek_doubled(parser, '-', out_is_operator);
  if (err != NK_SUCCESS || *out_is_operator) {
    return err;
  }
  return peek_doubled(parser, '~', out_is_operator);
}

/**
 * Otherwise, also `\q` without `{`, nothing is consumed, and `\q` is an
 * unknown escape.
 */
static nk_error_t
lex_string_disjunction_open(ink_parser_t* parser, uint32_t code, token_t* out_token, bool* out_is_string_disjunction) {
  *out_is_string_disjunction = false;
  if (code != 'q' || !parser->string_escapes) {
    return NK_SUCCESS;
  }
  nk_error_t err = consume_escape_brace(parser, out_is_string_disjunction);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (*out_is_string_disjunction) {
    out_token->type = TK_STRING_DISJUNCTION_OPEN;
  }
  return NK_SUCCESS;
}

static nk_error_t lex_in_char_class_impl(ink_parser_t* parser, token_t* out_token, lex_cc_state_t state) {
  bool is_end = begin_token(parser, out_token);

  bool has_pending_unicode_escape = false;
  nk_error_t err = lex_pending_code_escape_in_brace(parser, out_token, &has_pending_unicode_escape);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (has_pending_unicode_escape) {
    return NK_SUCCESS;
  }

  if (is_end) {
    out_token->type = TK_END;
    return NK_SUCCESS;
  }

  int8_t width;
  uint32_t code;
  err = consume(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }
  const uint8_t* char_end = parser->pattern_bytes;

  switch (code) {
    case '^':
      if (state == CC_STATE_BEGIN && !is_after_interpolation(parser, out_token)) {
        out_token->type = TK_CHAR_CLASS_NEGATION;
        return NK_SUCCESS;
      }
      break;
    case '-':
    {
      // The look-ahead consumes nothing, also no line continuation.
      const uint8_t* hyphen_end = parser->pattern_bytes;
      if (parser->class_sets && !is_at_end(parser)) {
        int8_t next_width;
        uint32_t next_code;
        nk_error_t err = peek(parser, &next_width, &next_code);
        if (err != NK_SUCCESS) {
          return err;
        }
        if (next_code == '-') {
          parser->pattern_bytes += next_width;
          out_token->type = TK_CHAR_CLASS_DIFFERENCE;
          return NK_SUCCESS;
        }
      }

      bool is_range_hyphen = state == CC_STATE_HAS_RANGE_BEGIN;
      bool is_first = state == CC_STATE_BEGIN || state == CC_STATE_BEGIN_AFTER_NEGATION;
      bool is_last = false;

      if (is_at_end(parser)) {
        is_range_hyphen = false;
        is_last = true;
      } else {
        int8_t next_width;
        uint32_t next_code;
        nk_error_t err = peek(parser, &next_width, &next_code);
        if (err != NK_SUCCESS) {
          parser->pattern_bytes = hyphen_end;
          return err;
        }

        if (next_code == ']') {
          is_range_hyphen = false;
          is_last = true;
        }
        bool is_before_operator;
        err = peek_char_class_operator(parser, &is_before_operator);
        if (err != NK_SUCCESS) {
          parser->pattern_bytes = hyphen_end;
          return err;
        }
        if (is_before_operator) {
          is_range_hyphen = false;
        }
      }
      parser->pattern_bytes = hyphen_end;

      if (is_range_hyphen) {
        out_token->type = TK_CHAR_CLASS_RANGE_HYPHEN;
        return NK_SUCCESS;
      }

      if (!is_first && !is_last && state != CC_STATE_AFTER_LEADING_NESTED_CLASSES) {
        report_warning(parser, NK_WARN_LITERAL_HYPHEN_IN_CHAR_CLASS, out_token->span_bytes, parser->pattern_bytes);
      }

      out_token->type = TK_CHAR_CLASS_LITERAL_HYPHEN;
      out_token->data.literal_hyphen.is_first = is_first;
      out_token->data.literal_hyphen.is_last = is_last;

      return NK_SUCCESS;
    }
    case '&':
    {
      if (is_at_end(parser)) {
        break;
      }

      int8_t next_width;
      uint32_t next_code;
      nk_error_t err = peek(parser, &next_width, &next_code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (next_code == '&') {
        parser->pattern_bytes += next_width;
        out_token->type = TK_CHAR_CLASS_INTERSECTION;
        return NK_SUCCESS;
      }
      break;
    }
    case '~':
    {
      if (!parser->class_sets || is_at_end(parser)) {
        break;
      }

      int8_t next_width;
      uint32_t next_code;
      nk_error_t err = peek(parser, &next_width, &next_code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (next_code == '~') {
        parser->pattern_bytes += next_width;
        out_token->type = TK_CHAR_CLASS_SYMMETRIC_DIFFERENCE;
        return NK_SUCCESS;
      }
      break;
    }
    case '[':
    {
      if (is_at_end(parser)) {
        out_token->type = TK_CHAR_CLASS_OPEN;
        return NK_SUCCESS;
      }

      int8_t colon_width;
      uint32_t colon_code;
      nk_error_t err = peek(parser, &colon_width, &colon_code);
      if (err != NK_SUCCESS) {
        return err;
      }

      if (colon_code == ':') {
        const uint8_t* pattern_bytes_backup = parser->pattern_bytes;
        parser->pattern_bytes += colon_width;

        const uint8_t* name_bytes_for_error_report = parser->pattern_bytes;

        bool is_positive = true;
        if (!is_at_end(parser)) {
          int8_t negate_width;
          uint32_t negate_code;
          nk_error_t err = peek(parser, &negate_width, &negate_code);
          if (err != NK_SUCCESS) {
            return err;
          }

          if (negate_code == '^') {
            parser->pattern_bytes += negate_width;
            name_bytes_for_error_report = parser->pattern_bytes;
            is_positive = false;
          }
        }

        bool is_closed = false;
        ink_pbuf_t name_buf;
        const uint8_t* name_bytes_end_for_error_report;
        nk_error_t err = lex_posix_bracket_name(parser, &is_closed, &name_buf, &name_bytes_end_for_error_report);
        if (err != NK_SUCCESS) {
          return err;
        }

        if (is_closed) {
          nk_posix_bracket_t char_class;
          nk_error_t err = name_to_posix_bracket(
            parser->scheme,
            name_buf.bytes,
            ink_bytes_end(name_buf.bytes, name_buf.bytes_len),
            &char_class
          );
          if (err == NK_ERR_EMPTY_POSIX_BRACKET_NAME) {
            set_error_span_to_current(parser, out_token->span_bytes);
          } else if (err != NK_SUCCESS) {
            parser->error_bytes = name_bytes_for_error_report;
            parser->error_bytes_end = name_bytes_end_for_error_report;
          }
          if (err == NK_ERR_EMPTY_POSIX_BRACKET_NAME || err == NK_ERR_INVALID_POSIX_BRACKET_NAME) {
            err = recover_from_error(parser, err);
            char_class = NK_POSIX_BRACKET_ALNUM;  // any, for the class given up
          }
          if (err != NK_SUCCESS) {
            return err;
          }

          out_token->type = TK_POSIX_BRACKET;
          out_token->data.posix_bracket.is_positive = is_positive;
          out_token->data.posix_bracket.char_class = char_class;
          return NK_SUCCESS;
        }

        parser->pattern_bytes = pattern_bytes_backup;
      }

      if (colon_code == '.' || colon_code == '=') {
        const uint8_t* bracket_end = find_posix_bracket_end(parser, colon_width, colon_code);
        if (bracket_end != NULL) {
          set_error_span(parser, out_token->span_bytes, bracket_end);
          nk_error_t err = recover_from_error(parser, NK_ERR_UNSUPPORTED_POSIX_BRACKET);
          if (err != NK_SUCCESS) {
            return err;
          }
          parser->pattern_bytes = bracket_end;
          out_token->type = TK_POSIX_BRACKET;  // any, for the bracket given up
          out_token->data.posix_bracket.is_positive = true;
          out_token->data.posix_bracket.char_class = NK_POSIX_BRACKET_ALNUM;
          return NK_SUCCESS;
        }
      }

      // Onigmo treats `[` as a literal if `:]` comes 21 or more characters
      // after `[:`. Naraku does not, as the rule needs O(N^2) parsing time.

      out_token->type = TK_CHAR_CLASS_OPEN;
      return NK_SUCCESS;
    }
    case ']':
      if (
        (state != CC_STATE_BEGIN && state != CC_STATE_BEGIN_AFTER_NEGATION) || is_at_end(parser) ||
        is_after_interpolation(parser, out_token)
      ) {
        out_token->type = TK_CHAR_CLASS_CLOSE;
        return NK_SUCCESS;
      }
      report_warning(parser, NK_WARN_LITERAL_RIGHT_BRACKET_IN_CHAR_CLASS, out_token->span_bytes, char_end);
      break;
    case '\\':
    {
      const uint8_t* escape_bytes = parser->pattern_bytes - width;
      if (parser->pattern_bytes >= parser->pattern_bytes_end) {
        set_error_span_to_current(parser, escape_bytes);
        return NK_ERR_INCOMPLETE_ESCAPE;
      }

      int8_t width;
      uint32_t code;
      nk_error_t err = consume_raw(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }

      bool is_string_disjunction = false;
      err = lex_string_disjunction_open(parser, code, out_token, &is_string_disjunction);
      if (err != NK_SUCCESS || is_string_disjunction) {
        return err;
      }

      return lex_escaped_token_common(parser, escape_bytes, width, code, false, out_token);  // `\1` is octal
    }
  }

  // Without what a look-ahead passed over.
  parser->pattern_bytes = char_end;
  out_token->type = TK_CHAR_CLASS_LITERAL_CODE;
  out_token->data.code.value = code;
  out_token->data.code.code_bytes = out_token->span_bytes;
  out_token->data.code.code_bytes_end = char_end;

  return NK_SUCCESS;
}

static inline void set_default_error_span(ink_parser_t* parser) {
  if (parser->error_bytes == NULL) {
    parser->error_bytes = parser->pattern_bytes;
    parser->error_bytes_end = parser->pattern_bytes;
  }
}

nk_error_t ink_lex_in_char_class(ink_parser_t* parser, token_t* out_token, lex_cc_state_t state) {
  nk_error_t err = lex_in_char_class_impl(parser, out_token, state);
  if (err != NK_SUCCESS) {
    if (give_up_cut_token(parser, out_token, err, true)) {
      return NK_SUCCESS;
    }
    set_default_error_span(parser);
    return err;
  }

  end_token(parser, out_token);
  return NK_SUCCESS;
}

// In a string disjunction, the characters but `\`, `|` and `}` are
// themselves, and the escapes are those of a class.
static nk_error_t lex_in_string_disjunction_impl(ink_parser_t* parser, token_t* out_token) {
  bool is_end = begin_token(parser, out_token);

  bool has_pending_code = false;
  nk_error_t err = lex_pending_code_escape_in_brace(parser, out_token, &has_pending_code);
  if (err != NK_SUCCESS || has_pending_code) {
    return err;
  }

  if (is_end) {
    out_token->type = TK_END;
    return NK_SUCCESS;
  }

  int8_t width;
  uint32_t code;
  err = consume(parser, &width, &code);
  if (err != NK_SUCCESS) {
    return err;
  }

  switch (code) {
    case '|':
      out_token->type = TK_STRING_DISJUNCTION_ALT;
      return NK_SUCCESS;
    case '}':
      out_token->type = TK_STRING_DISJUNCTION_CLOSE;
      return NK_SUCCESS;
    case '\\':
    {
      const uint8_t* escape_bytes = parser->pattern_bytes - width;
      if (parser->pattern_bytes >= parser->pattern_bytes_end) {
        set_error_span_to_current(parser, escape_bytes);
        return NK_ERR_INCOMPLETE_ESCAPE;
      }

      int8_t width;
      uint32_t code;
      err = consume_raw(parser, &width, &code);
      if (err != NK_SUCCESS) {
        return err;
      }

      // `\q{` in it is a set, which the parser does not take.
      bool is_string_disjunction = false;
      err = lex_string_disjunction_open(parser, code, out_token, &is_string_disjunction);
      if (err != NK_SUCCESS || is_string_disjunction) {
        return err;
      }

      return lex_escaped_token_common(parser, escape_bytes, width, code, false, out_token);  // `\1` is octal
    }
    default:
      break;
  }

  out_token->type = TK_CHAR_CLASS_LITERAL_CODE;
  out_token->data.code.value = code;
  out_token->data.code.code_bytes = out_token->span_bytes;
  out_token->data.code.code_bytes_end = parser->pattern_bytes;
  return NK_SUCCESS;
}

nk_error_t ink_lex_in_string_disjunction(ink_parser_t* parser, token_t* out_token) {
  nk_error_t err = lex_in_string_disjunction_impl(parser, out_token);
  if (err != NK_SUCCESS) {
    set_default_error_span(parser);
    return err;
  }

  end_token(parser, out_token);
  return NK_SUCCESS;
}

nk_error_t ink_lex_code_in_brace(ink_parser_t* parser, token_t* out_token) {
  begin_token(parser, out_token);

  bool is_handled = false;
  nk_error_t err = lex_pending_code_escape_in_brace(parser, out_token, &is_handled);
  if (err == NK_SUCCESS && !is_handled) {
    err = NK_ERR_PARSER_BUG;  // no code is pending
  }
  if (err != NK_SUCCESS) {
    set_default_error_span(parser);
    return err;
  }

  end_token(parser, out_token);
  return NK_SUCCESS;
}
