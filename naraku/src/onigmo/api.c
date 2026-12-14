#include <naraku_onigmo.h>

#include <naraku/encoding.h>
#include <naraku/engine.h>
#include <naraku/error.h>
#include <naraku/internal/allocator.h>
#include <naraku/internal/compiler/compile.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/error_messages.h>
#include <naraku/scheme.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// With `-DNARAKU_ONIGMO_XCHECK`, the host defines these in
// `naraku_onigmo_xcheck.h`: its clock and interrupt check, which the matchings
// call with NULL, and the timeout in nanoseconds of a regex whose timelimit is
// 0, 0 for none.
#ifdef NARAKU_ONIGMO_XCHECK
#include "naraku_onigmo_xcheck.h"
#if !defined(NARAKU_ONIGMO_XCLOCK) || !defined(NARAKU_ONIGMO_XINTERRUPT_CHECK) || !defined(NARAKU_ONIGMO_XTIMEOUT_NS)
#error \
  "naraku_onigmo_xcheck.h must define NARAKU_ONIGMO_XCLOCK, NARAKU_ONIGMO_XINTERRUPT_CHECK and NARAKU_ONIGMO_XTIMEOUT_NS"
#endif
#endif

#define SYN_POSIX_COMMON_OP                                                                                     \
  (ONIG_SYN_OP_DOT_ANYCHAR | ONIG_SYN_OP_POSIX_BRACKET | ONIG_SYN_OP_DECIMAL_BACKREF | ONIG_SYN_OP_BRACKET_CC | \
   ONIG_SYN_OP_ASTERISK_ZERO_INF | ONIG_SYN_OP_LINE_ANCHOR | ONIG_SYN_OP_ESC_CONTROL_CHARS)

#define SYN_GNU_REGEX_OP                                                                                           \
  (ONIG_SYN_OP_DOT_ANYCHAR | ONIG_SYN_OP_BRACKET_CC | ONIG_SYN_OP_POSIX_BRACKET | ONIG_SYN_OP_DECIMAL_BACKREF |    \
   ONIG_SYN_OP_BRACE_INTERVAL | ONIG_SYN_OP_LPAREN_SUBEXP | ONIG_SYN_OP_VBAR_ALT | ONIG_SYN_OP_ASTERISK_ZERO_INF | \
   ONIG_SYN_OP_PLUS_ONE_INF | ONIG_SYN_OP_QMARK_ZERO_ONE | ONIG_SYN_OP_ESC_AZ_BUF_ANCHOR |                         \
   ONIG_SYN_OP_ESC_CAPITAL_G_BEGIN_ANCHOR | ONIG_SYN_OP_ESC_W_WORD | ONIG_SYN_OP_ESC_B_WORD_BOUND |                \
   ONIG_SYN_OP_ESC_LTGT_WORD_BEGIN_END | ONIG_SYN_OP_ESC_S_WHITE_SPACE | ONIG_SYN_OP_ESC_D_DIGIT |                 \
   ONIG_SYN_OP_LINE_ANCHOR)

#define SYN_GNU_REGEX_BV                                                                                      \
  (ONIG_SYN_CONTEXT_INDEP_ANCHORS | ONIG_SYN_CONTEXT_INDEP_REPEAT_OPS | ONIG_SYN_CONTEXT_INVALID_REPEAT_OPS | \
   ONIG_SYN_ALLOW_INVALID_INTERVAL | ONIG_SYN_BACKSLASH_ESCAPE_IN_CC | ONIG_SYN_ALLOW_DOUBLE_RANGE_OP_IN_CC)

#define SYN_PERL_OP                                                                                     \
  ((SYN_GNU_REGEX_OP | ONIG_SYN_OP_QMARK_NON_GREEDY | ONIG_SYN_OP_ESC_OCTAL3 | ONIG_SYN_OP_ESC_X_HEX2 | \
    ONIG_SYN_OP_ESC_X_BRACE_HEX8 | ONIG_SYN_OP_ESC_CONTROL_CHARS | ONIG_SYN_OP_ESC_C_CONTROL) &         \
   ~ONIG_SYN_OP_ESC_LTGT_WORD_BEGIN_END)

#define META_CHARS             \
  {'\\',                       \
   ONIG_INEFFECTIVE_META_CHAR, \
   ONIG_INEFFECTIVE_META_CHAR, \
   ONIG_INEFFECTIVE_META_CHAR, \
   ONIG_INEFFECTIVE_META_CHAR, \
   ONIG_INEFFECTIVE_META_CHAR}

const OnigSyntaxType OnigSyntaxASIS = {0, ONIG_SYN_OP2_INEFFECTIVE_ESCAPE, 0, ONIG_OPTION_NONE, META_CHARS};

const OnigSyntaxType OnigSyntaxPosixBasic = {
  SYN_POSIX_COMMON_OP | ONIG_SYN_OP_ESC_LPAREN_SUBEXP | ONIG_SYN_OP_ESC_BRACE_INTERVAL,
  0,
  0,
  ONIG_OPTION_SINGLELINE | ONIG_OPTION_MULTILINE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxPosixExtended = {
  SYN_POSIX_COMMON_OP | ONIG_SYN_OP_LPAREN_SUBEXP | ONIG_SYN_OP_BRACE_INTERVAL | ONIG_SYN_OP_PLUS_ONE_INF |
    ONIG_SYN_OP_QMARK_ZERO_ONE | ONIG_SYN_OP_VBAR_ALT,
  0,
  ONIG_SYN_CONTEXT_INDEP_ANCHORS | ONIG_SYN_CONTEXT_INDEP_REPEAT_OPS | ONIG_SYN_CONTEXT_INVALID_REPEAT_OPS |
    ONIG_SYN_ALLOW_UNMATCHED_CLOSE_SUBEXP | ONIG_SYN_ALLOW_DOUBLE_RANGE_OP_IN_CC,
  ONIG_OPTION_SINGLELINE | ONIG_OPTION_MULTILINE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxEmacs = {
  ONIG_SYN_OP_DOT_ANYCHAR | ONIG_SYN_OP_BRACKET_CC | ONIG_SYN_OP_ESC_BRACE_INTERVAL | ONIG_SYN_OP_ESC_LPAREN_SUBEXP |
    ONIG_SYN_OP_ESC_VBAR_ALT | ONIG_SYN_OP_ASTERISK_ZERO_INF | ONIG_SYN_OP_PLUS_ONE_INF | ONIG_SYN_OP_QMARK_ZERO_ONE |
    ONIG_SYN_OP_DECIMAL_BACKREF | ONIG_SYN_OP_LINE_ANCHOR | ONIG_SYN_OP_ESC_CONTROL_CHARS,
  ONIG_SYN_OP2_ESC_GNU_BUF_ANCHOR,
  ONIG_SYN_ALLOW_EMPTY_RANGE_IN_CC,
  ONIG_OPTION_NONE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxGrep = {
  ONIG_SYN_OP_DOT_ANYCHAR | ONIG_SYN_OP_BRACKET_CC | ONIG_SYN_OP_POSIX_BRACKET | ONIG_SYN_OP_ESC_BRACE_INTERVAL |
    ONIG_SYN_OP_ESC_LPAREN_SUBEXP | ONIG_SYN_OP_ESC_VBAR_ALT | ONIG_SYN_OP_ASTERISK_ZERO_INF |
    ONIG_SYN_OP_ESC_PLUS_ONE_INF | ONIG_SYN_OP_ESC_QMARK_ZERO_ONE | ONIG_SYN_OP_LINE_ANCHOR | ONIG_SYN_OP_ESC_W_WORD |
    ONIG_SYN_OP_ESC_B_WORD_BOUND | ONIG_SYN_OP_ESC_LTGT_WORD_BEGIN_END | ONIG_SYN_OP_DECIMAL_BACKREF,
  0,
  ONIG_SYN_ALLOW_EMPTY_RANGE_IN_CC | ONIG_SYN_NOT_NEWLINE_IN_NEGATIVE_CC,
  ONIG_OPTION_NONE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxGnuRegex = {SYN_GNU_REGEX_OP, 0, SYN_GNU_REGEX_BV, ONIG_OPTION_NONE, META_CHARS};

const OnigSyntaxType OnigSyntaxJava = {
  (SYN_GNU_REGEX_OP | ONIG_SYN_OP_QMARK_NON_GREEDY | ONIG_SYN_OP_ESC_CONTROL_CHARS | ONIG_SYN_OP_ESC_C_CONTROL |
   ONIG_SYN_OP_ESC_OCTAL3 | ONIG_SYN_OP_ESC_X_HEX2) &
    ~ONIG_SYN_OP_ESC_LTGT_WORD_BEGIN_END,
  ONIG_SYN_OP2_ESC_CAPITAL_Q_QUOTE | ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_PERL |
    ONIG_SYN_OP2_PLUS_POSSESSIVE_REPEAT | ONIG_SYN_OP2_PLUS_POSSESSIVE_INTERVAL | ONIG_SYN_OP2_CCLASS_SET_OP |
    ONIG_SYN_OP2_ESC_V_VTAB | ONIG_SYN_OP2_ESC_U_HEX4 | ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY,
  SYN_GNU_REGEX_BV | ONIG_SYN_DIFFERENT_LEN_ALT_LOOK_BEHIND,
  ONIG_OPTION_SINGLELINE | ONIG_OPTION_ASCII_RANGE | ONIG_OPTION_WORD_BOUND_ALL_RANGE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxPerl58 = {
  SYN_PERL_OP,
  ONIG_SYN_OP2_ESC_CAPITAL_Q_QUOTE | ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_PERL |
    ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY | ONIG_SYN_OP2_ESC_P_BRACE_CIRCUMFLEX_NOT |
    ONIG_SYN_OP2_ESC_CAPITAL_X_EXTENDED_GRAPHEME_CLUSTER | ONIG_SYN_OP2_QMARK_LPAREN_CONDITION,
  SYN_GNU_REGEX_BV,
  ONIG_OPTION_SINGLELINE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxPerl58_NG = {
  SYN_PERL_OP,
  ONIG_SYN_OP2_ESC_CAPITAL_Q_QUOTE | ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_PERL |
    ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY | ONIG_SYN_OP2_ESC_P_BRACE_CIRCUMFLEX_NOT |
    ONIG_SYN_OP2_ESC_CAPITAL_X_EXTENDED_GRAPHEME_CLUSTER | ONIG_SYN_OP2_QMARK_LPAREN_CONDITION |
    ONIG_SYN_OP2_QMARK_LT_NAMED_GROUP | ONIG_SYN_OP2_ESC_K_NAMED_BACKREF | ONIG_SYN_OP2_ESC_G_SUBEXP_CALL,
  SYN_GNU_REGEX_BV | ONIG_SYN_CAPTURE_ONLY_NAMED_GROUP | ONIG_SYN_ALLOW_MULTIPLEX_DEFINITION_NAME,
  ONIG_OPTION_SINGLELINE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxPerl = {
  SYN_PERL_OP | ONIG_SYN_OP_ESC_O_BRACE_OCTAL,
  ONIG_SYN_OP2_ESC_CAPITAL_Q_QUOTE | ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_PERL |
    ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY | ONIG_SYN_OP2_ESC_P_BRACE_CIRCUMFLEX_NOT |
    ONIG_SYN_OP2_ESC_CAPITAL_X_EXTENDED_GRAPHEME_CLUSTER | ONIG_SYN_OP2_QMARK_LPAREN_CONDITION |
    ONIG_SYN_OP2_PLUS_POSSESSIVE_REPEAT | ONIG_SYN_OP2_PLUS_POSSESSIVE_INTERVAL | ONIG_SYN_OP2_ESC_CAPITAL_R_LINEBREAK |
    ONIG_SYN_OP2_ESC_CAPITAL_K_KEEP | ONIG_SYN_OP2_QMARK_SUBEXP_CALL | ONIG_SYN_OP2_ESC_G_BRACE_BACKREF |
    ONIG_SYN_OP2_QMARK_CAPITAL_P_NAMED_GROUP | ONIG_SYN_OP2_QMARK_LT_NAMED_GROUP | ONIG_SYN_OP2_ESC_K_NAMED_BACKREF,
  SYN_GNU_REGEX_BV | ONIG_SYN_ALLOW_MULTIPLEX_DEFINITION_NAME | ONIG_SYN_ALLOW_MULTIPLEX_DEFINITION_NAME_CALL |
    ONIG_SYN_USE_LEFT_MOST_NAMED_GROUP,
  ONIG_OPTION_SINGLELINE | ONIG_OPTION_CAPTURE_GROUP,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxRuby = {
  SYN_PERL_OP,
  ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_RUBY | ONIG_SYN_OP2_QMARK_LT_NAMED_GROUP |
    ONIG_SYN_OP2_ESC_K_NAMED_BACKREF | ONIG_SYN_OP2_ESC_G_SUBEXP_CALL | ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY |
    ONIG_SYN_OP2_ESC_P_BRACE_CIRCUMFLEX_NOT | ONIG_SYN_OP2_PLUS_POSSESSIVE_REPEAT | ONIG_SYN_OP2_CCLASS_SET_OP |
    ONIG_SYN_OP2_ESC_CAPITAL_C_BAR_CONTROL | ONIG_SYN_OP2_ESC_CAPITAL_M_BAR_META | ONIG_SYN_OP2_ESC_V_VTAB |
    ONIG_SYN_OP2_ESC_H_XDIGIT | ONIG_SYN_OP2_ESC_U_HEX4 | ONIG_SYN_OP2_ESC_CAPITAL_X_EXTENDED_GRAPHEME_CLUSTER |
    ONIG_SYN_OP2_QMARK_LPAREN_CONDITION | ONIG_SYN_OP2_ESC_CAPITAL_R_LINEBREAK | ONIG_SYN_OP2_ESC_CAPITAL_K_KEEP |
    ONIG_SYN_OP2_QMARK_TILDE_ABSENT,
  SYN_GNU_REGEX_BV | ONIG_SYN_ALLOW_INTERVAL_LOW_ABBREV | ONIG_SYN_DIFFERENT_LEN_ALT_LOOK_BEHIND |
    ONIG_SYN_CAPTURE_ONLY_NAMED_GROUP | ONIG_SYN_ALLOW_MULTIPLEX_DEFINITION_NAME |
    ONIG_SYN_FIXED_INTERVAL_IS_GREEDY_ONLY | ONIG_SYN_WARN_CC_OP_NOT_ESCAPED | ONIG_SYN_WARN_CC_DUP |
    ONIG_SYN_WARN_REDUNDANT_NESTED_REPEAT,
  ONIG_OPTION_ASCII_RANGE | ONIG_OPTION_POSIX_BRACKET_ALL_RANGE | ONIG_OPTION_WORD_BOUND_ALL_RANGE,
  META_CHARS
};

const OnigSyntaxType OnigSyntaxPython = {
  SYN_PERL_OP,
  ONIG_SYN_OP2_QMARK_GROUP_EFFECT | ONIG_SYN_OP2_OPTION_PERL | ONIG_SYN_OP2_ESC_P_BRACE_CHAR_PROPERTY |
    ONIG_SYN_OP2_ESC_P_BRACE_CIRCUMFLEX_NOT | ONIG_SYN_OP2_PLUS_POSSESSIVE_REPEAT | ONIG_SYN_OP2_ESC_V_VTAB |
    ONIG_SYN_OP2_ESC_U_HEX4 | ONIG_SYN_OP2_QMARK_LPAREN_CONDITION | ONIG_SYN_OP2_QMARK_CAPITAL_P_NAMED_GROUP,
  SYN_GNU_REGEX_BV | ONIG_SYN_ALLOW_INTERVAL_LOW_ABBREV,
  ONIG_OPTION_SINGLELINE | ONIG_OPTION_ASCII_RANGE,
  META_CHARS
};

const OnigSyntaxType* OnigDefaultSyntax = ONIG_SYNTAX_RUBY;

OnigCaseFoldType OnigDefaultCaseFoldFlag = ONIGENC_CASE_FOLD_MIN;

static bool same_meta_chars(const OnigMetaCharTableType* a, const OnigMetaCharTableType* b) {
  return a->esc == b->esc && a->anychar == b->anychar && a->anytime == b->anytime &&
         a->zero_or_one_time == b->zero_or_one_time && a->one_or_more_time == b->one_or_more_time &&
         a->anychar_anytime == b->anychar_anytime;
}

static bool ruby_syntax(const OnigSyntaxType* syntax) {
  const OnigSyntaxType* ruby = &OnigSyntaxRuby;
  return syntax == ruby ||
         (syntax != NULL && syntax->op == ruby->op && syntax->op2 == ruby->op2 && syntax->behavior == ruby->behavior &&
          same_meta_chars(&syntax->meta_char_table, &ruby->meta_char_table));
}

int onig_set_default_syntax(const OnigSyntaxType* syntax) {
  OnigDefaultSyntax = syntax == NULL ? ONIG_SYNTAX_RUBY : syntax;
  return ONIG_NORMAL;
}

void onig_copy_syntax(OnigSyntaxType* to, const OnigSyntaxType* from) {
  *to = *from;
}

unsigned int onig_get_syntax_op(const OnigSyntaxType* syntax) {
  return syntax->op;
}

unsigned int onig_get_syntax_op2(const OnigSyntaxType* syntax) {
  return syntax->op2;
}

unsigned int onig_get_syntax_behavior(const OnigSyntaxType* syntax) {
  return syntax->behavior;
}

OnigOptionType onig_get_syntax_options(const OnigSyntaxType* syntax) {
  return syntax->options;
}

void onig_set_syntax_op(OnigSyntaxType* syntax, unsigned int op) {
  syntax->op = op;
}

void onig_set_syntax_op2(OnigSyntaxType* syntax, unsigned int op2) {
  syntax->op2 = op2;
}

void onig_set_syntax_behavior(OnigSyntaxType* syntax, unsigned int behavior) {
  syntax->behavior = behavior;
}

void onig_set_syntax_options(OnigSyntaxType* syntax, OnigOptionType options) {
  syntax->options = options;
}

int onig_set_meta_char(OnigSyntaxType* syntax, unsigned int what, OnigCodePoint code) {
  OnigMetaCharTableType* table = &syntax->meta_char_table;
  switch (what) {
    case ONIG_META_CHAR_ESCAPE:
      table->esc = code;
      break;
    case ONIG_META_CHAR_ANYCHAR:
      table->anychar = code;
      break;
    case ONIG_META_CHAR_ANYTIME:
      table->anytime = code;
      break;
    case ONIG_META_CHAR_ZERO_OR_ONE_TIME:
      table->zero_or_one_time = code;
      break;
    case ONIG_META_CHAR_ONE_OR_MORE_TIME:
      table->one_or_more_time = code;
      break;
    case ONIG_META_CHAR_ANYCHAR_ANYTIME:
      table->anychar_anytime = code;
      break;
    default:
      return ONIGERR_INVALID_ARGUMENT;
  }
  return ONIG_NORMAL;
}

void onig_null_warn(const char* s) {
  (void)s;
}

static OnigWarnFunc onig_warn = onig_null_warn;
static unsigned int match_stack_limit_size = 0;
static unsigned int parse_depth_limit = NK_DEFAULT_MAX_PARSE_DEPTH;
static OnigEncoding default_encoding = ONIG_ENCODING_ASCII;

void onig_set_warn_func(OnigWarnFunc f) {
  onig_warn = f;
}

void onig_set_verb_warn_func(OnigWarnFunc f) {
  (void)f;
}

OnigCaseFoldType onig_get_default_case_fold_flag(void) {
  return OnigDefaultCaseFoldFlag;
}

int onig_set_default_case_fold_flag(OnigCaseFoldType case_fold_flag) {
  OnigDefaultCaseFoldFlag = case_fold_flag;
  return ONIG_NORMAL;
}

unsigned int onig_get_match_stack_limit_size(void) {
  return match_stack_limit_size;
}

int onig_set_match_stack_limit_size(unsigned int size) {
  match_stack_limit_size = size;
  return ONIG_NORMAL;
}

unsigned int onig_get_parse_depth_limit(void) {
  return parse_depth_limit;
}

int onig_set_parse_depth_limit(unsigned int depth) {
  parse_depth_limit = depth == 0 ? NK_DEFAULT_MAX_PARSE_DEPTH : depth;
  return ONIG_NORMAL;
}

int onig_initialize(OnigEncoding encodings[], int n) {
  (void)encodings;
  (void)n;
  return ONIG_NORMAL;
}

int onig_init(void) {
  return ONIG_NORMAL;
}

int onig_end(void) {
  return ONIG_NORMAL;
}

const char* onig_version(void) {
  return "6.2.0";
}

const char* onig_copyright(void) {
  return "Naraku : Copyright (C) 2026 H.Fujinami, Onigmo 6.2.0 : Copyright (C) 2002-2018 K.Kosako, 2011-2019 "
         "K.Takata";
}

int onigenc_init(void) {
  return ONIG_NORMAL;
}

OnigEncoding onigenc_get_default_encoding(void) {
  return default_encoding;
}

int onigenc_set_default_encoding(OnigEncoding enc) {
  default_encoding = enc;
  return ONIG_NORMAL;
}

void onig_copy_encoding(OnigEncodingType* to, OnigEncoding from) {
  *to = *from;
}

static int precise_length(const OnigUChar* p, const OnigUChar* e, OnigEncoding enc) {
  const nk_encoding_t* nk = enc->naraku_encoding;
  if (nk == NULL) {
    return ONIGENC_PRECISE_MBC_ENC_LEN(enc, p, e);
  }
  int len = nk_scheme_length(nk->scheme, p, (size_t)(e - p));
  if (len > 0) {
    return ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(len);
  }
  return len == 0 ? ONIGENC_CONSTRUCT_MBCLEN_INVALID() : ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(-len);
}

int onigenc_mbclen(const OnigUChar* p, const OnigUChar* e, const struct OnigEncodingTypeST* enc) {
  if (p >= e) {
    return 0;
  }
  int r = precise_length(p, e, enc);
  if (ONIGENC_MBCLEN_CHARFOUND_P(r)) {
    int len = ONIGENC_MBCLEN_CHARFOUND_LEN(r);
    return len < e - p ? len : (int)(e - p);
  }
  return ONIGENC_MBCLEN_NEEDMORE_P(r) ? (int)(e - p) : 1;
}

static OnigUChar* left_adjust(OnigEncoding enc, const OnigUChar* start, const OnigUChar* s, const OnigUChar* end) {
  const nk_encoding_t* nk = enc->naraku_encoding;
  if (nk == NULL) {
    return ONIGENC_LEFT_ADJUST_CHAR_HEAD(enc, start, s, end);
  }
  if (s <= start || s >= end) {
    return (OnigUChar*)s;
  }
  return (OnigUChar*)start + nk_scheme_char_head(nk->scheme, start, (size_t)(end - start), (size_t)(s - start));
}

OnigUChar*
onigenc_get_left_adjust_char_head(OnigEncoding enc, const OnigUChar* start, const OnigUChar* s, const OnigUChar* end) {
  return left_adjust(enc, start, s, end);
}

OnigUChar*
onigenc_get_right_adjust_char_head(OnigEncoding enc, const OnigUChar* start, const OnigUChar* s, const OnigUChar* end) {
  OnigUChar* p = left_adjust(enc, start, s, end);
  if (p < s) {
    p += onigenc_mbclen(p, end, enc);
  }
  return p;
}

OnigUChar* onigenc_get_right_adjust_char_head_with_prev(
  OnigEncoding enc,
  const OnigUChar* start,
  const OnigUChar* s,
  const OnigUChar* end,
  const OnigUChar** prev
) {
  OnigUChar* p = left_adjust(enc, start, s, end);
  if (p < s) {
    if (prev != NULL) {
      *prev = p;
    }
    p += onigenc_mbclen(p, end, enc);
  } else if (prev != NULL) {
    *prev = NULL;
  }
  return p;
}

OnigUChar*
onigenc_get_prev_char_head(OnigEncoding enc, const OnigUChar* start, const OnigUChar* s, const OnigUChar* end) {
  if (s <= start) {
    return NULL;
  }
  return left_adjust(enc, start, s - 1, end);
}

OnigUChar*
onigenc_step_back(OnigEncoding enc, const OnigUChar* start, const OnigUChar* s, const OnigUChar* end, int n) {
  while (s != NULL && n-- > 0) {
    if (s <= start) {
      return NULL;
    }
    s = left_adjust(enc, start, s - 1, end);
  }
  return (OnigUChar*)s;
}

int onigenc_strlen(OnigEncoding enc, const OnigUChar* p, const OnigUChar* end) {
  int n = 0;
  while (p < end) {
    p += onigenc_mbclen(p, end, enc);
    n++;
  }
  return n;
}

static bool at_null(OnigEncoding enc, const OnigUChar* p) {
  for (int i = 0; i < ONIGENC_MBC_MINLEN(enc); i++) {
    if (p[i] != '\0') {
      return false;
    }
  }
  return true;
}

int onigenc_strlen_null(OnigEncoding enc, const OnigUChar* s) {
  int n = 0;
  for (const OnigUChar* p = s; !at_null(enc, p); n++) {
    p += onigenc_mbclen(p, p + ONIGENC_MBC_MAXLEN(enc), enc);
  }
  return n;
}

int onigenc_str_bytelen_null(OnigEncoding enc, const OnigUChar* s) {
  const OnigUChar* p = s;
  while (!at_null(enc, p)) {
    p += onigenc_mbclen(p, p + ONIGENC_MBC_MAXLEN(enc), enc);
  }
  return (int)(p - s);
}

static OnigCodePoint ascii_case_mapped(OnigCodePoint code, OnigCaseFoldType* flags) {
  if (code >= 'a' && code <= 'z' && (*flags & ONIGENC_CASE_UPCASE)) {
    *flags |= ONIGENC_CASE_MODIFIED;
    code -= 'a' - 'A';
  } else if (code >= 'A' && code <= 'Z' && (*flags & (ONIGENC_CASE_DOWNCASE | ONIGENC_CASE_FOLD))) {
    *flags |= ONIGENC_CASE_MODIFIED;
    code += 'a' - 'A';
  }
  if (*flags & ONIGENC_CASE_TITLECASE) {
    *flags ^= (ONIGENC_CASE_UPCASE | ONIGENC_CASE_DOWNCASE | ONIGENC_CASE_TITLECASE);
  }
  return code;
}

int onigenc_ascii_only_case_map(
  OnigCaseFoldType* flagP,
  const OnigUChar** pp,
  const OnigUChar* end,
  OnigUChar* to,
  OnigUChar* to_end,
  const struct OnigEncodingTypeST* enc
) {
  const nk_encoding_t* nk = enc->naraku_encoding;
  OnigUChar* to_start = to;
  OnigCaseFoldType flags = *flagP;
  while (*pp < end && to < to_end) {
    OnigCodePoint code;
    int len;
    if (nk != NULL) {
      nk_char_t c = nk_scheme_next(nk->scheme, *pp, (size_t)(end - *pp));
      if (c.status == NK_CHAR_INVALID) {
        return ONIGENC_CONSTRUCT_MBCLEN_INVALID();
      }
      if (c.status == NK_CHAR_INCOMPLETE) {
        return ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(c.missing);
      }
      code = c.code;
      len = c.len;
    } else {
      len = ONIGENC_PRECISE_MBC_ENC_LEN(enc, *pp, end);
      if (len < 0) {
        return len;
      }
      code = ONIGENC_MBC_TO_CODE(enc, *pp, end);
    }
    code = ascii_case_mapped(code, &flags);
    if (nk != NULL) {
      nk_encode_t encoded = nk_scheme_encode(nk->scheme, code, to, (size_t)(to_end - to));
      if (encoded.status != NK_ENCODE_OK) {
        break;
      }
      to += encoded.written;
    } else {
      to += ONIGENC_CODE_TO_MBC(enc, code, to);
    }
    *pp += len;
  }
  *flagP = flags;
  return (int)(to - to_start);
}

static int code_of(nk_error_t err) {
  switch (err) {
    case NK_SUCCESS:
      return ONIG_NORMAL;
    case NK_ERR_MEMORY_ALLOCATION_FAILED:
      return ONIGERR_MEMORY;
    case NK_ERR_MATCH_TIMEOUT:
    case NK_ERR_MATCH_INTERRUPTED:
      return ONIGERR_TIMEOUT;
    case NK_ERR_MATCH_STACK_LIMIT_EXCEEDED:
      return ONIGERR_MATCH_STACK_LIMIT_OVER;
    case NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED:
      return ONIGERR_PARSE_DEPTH_LIMIT_OVER;
    default:
      break;
  }
  switch (nk_error_category(err)) {
    case NK_ERROR_CATEGORY_PATTERN:
    case NK_ERROR_CATEGORY_LIMIT:
    case NK_ERROR_CATEGORY_INPUT:
      return -(int)err;
    case NK_ERROR_CATEGORY_INTERNAL:
      return ONIGERR_PARSER_BUG;
    default:
      return ONIGERR_INVALID_ARGUMENT;
  }
}

static bool known_error(nk_error_t err) {
  switch (err) {
#define KNOWN_ERROR(name, message) case name:
    INK_PARSER_ERROR_MESSAGES(KNOWN_ERROR)
    INK_NON_PARSER_ERROR_MESSAGES(KNOWN_ERROR)
#undef KNOWN_ERROR
    return true;
    default:
      return false;
  }
}

static const char* message_of(OnigPosition code) {
  switch (code) {
    case ONIG_MISMATCH:
      return "mismatch";
    case ONIG_NO_SUPPORT_CONFIG:
      return "no support in this configuration";
    case ONIGERR_MEMORY:
      return (const char*)nk_error_message(NK_ERR_MEMORY_ALLOCATION_FAILED);
    case ONIGERR_PARSER_BUG:
      return (const char*)nk_error_message(NK_ERR_INTERNAL_ERROR);
    case ONIGERR_MATCH_STACK_LIMIT_OVER:
      return (const char*)nk_error_message(NK_ERR_MATCH_STACK_LIMIT_EXCEEDED);
    case ONIGERR_PARSE_DEPTH_LIMIT_OVER:
      return (const char*)nk_error_message(NK_ERR_PARSE_DEPTH_LIMIT_EXCEEDED);
    case ONIGERR_TIMEOUT:
      return (const char*)nk_error_message(NK_ERR_MATCH_TIMEOUT);
    case ONIGERR_DEFAULT_ENCODING_IS_NOT_SET:
      return "default multibyte-encoding is not set";
    case ONIGERR_INVALID_ARGUMENT:
      return "invalid argument";
    case ONIGERR_UNDEFINED_NAME_REFERENCE:
      return "undefined name reference";
    case ONIGERR_NOT_SUPPORTED_ENCODING_COMBINATION:
      return "not supported encoding combination";
    case ONIGERR_INVALID_COMBINATION_OF_OPTIONS:
      return "invalid combination of options";
    case ONIGERR_INVALID_CODE_POINT_VALUE:
      return "invalid code point value";
    case ONIGERR_INVALID_CHAR_PROPERTY_NAME:
      return "invalid character property name";
    default:
      break;
  }
  if (ONIG_IS_PATTERN_ERROR(code) && known_error((nk_error_t)-code)) {
    return (const char*)nk_error_message((nk_error_t)-code);
  }
  return "undefined error code";
}

int onig_error_code_to_str(OnigUChar* s, OnigPosition err_code, ...) {
  const char* message = message_of(err_code);
  size_t len = strlen(message);
  if (len >= ONIG_MAX_ERROR_MESSAGE_LEN) {
    len = ONIG_MAX_ERROR_MESSAGE_LEN - 1;
  }
  memcpy(s, message, len);
  s[len] = '\0';
  return (int)len;
}

static void free_positions(OnigRegion* region) {
  size_t size = (size_t)region->allocated * sizeof(OnigPosition);
  NARAKU_XFREE_SIZED(region->beg, size);
  NARAKU_XFREE_SIZED(region->end, size);
  region->beg = NULL;
  region->end = NULL;
  region->allocated = 0;
}

void onig_region_init(OnigRegion* region) {
  region->allocated = 0;
  region->num_regs = 0;
  region->beg = NULL;
  region->end = NULL;
}

OnigRegion* onig_region_new(void) {
  OnigRegion* region = NARAKU_XMALLOC(sizeof(OnigRegion));
  if (region != NULL) {
    onig_region_init(region);
  }
  return region;
}

void onig_region_free(OnigRegion* region, int free_self) {
  if (region == NULL) {
    return;
  }
  if (region->allocated > 0) {
    free_positions(region);
  }
  if (free_self) {
    NARAKU_XFREE_SIZED(region, sizeof(OnigRegion));
  } else {
    onig_region_init(region);
  }
}

void onig_region_clear(OnigRegion* region) {
  for (int i = 0; i < region->num_regs; i++) {
    region->beg[i] = ONIG_REGION_NOTPOS;
    region->end[i] = ONIG_REGION_NOTPOS;
  }
}

int onig_region_resize(OnigRegion* region, int n) {
  if (n < 0) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  int cap = n < ONIG_NREGION ? ONIG_NREGION : n;
  if (region->allocated < cap) {
    size_t new_size = (size_t)cap * sizeof(OnigPosition);
    OnigPosition* beg = NARAKU_XMALLOC(new_size);
    OnigPosition* end = beg != NULL ? NARAKU_XMALLOC(new_size) : NULL;
    if (end == NULL) {
      if (beg != NULL) {
        NARAKU_XFREE_SIZED(beg, new_size);
      }
      return ONIGERR_MEMORY;
    }
    if (region->allocated > 0) {
      memcpy(beg, region->beg, (size_t)region->allocated * sizeof(OnigPosition));
      memcpy(end, region->end, (size_t)region->allocated * sizeof(OnigPosition));
      free_positions(region);
    }
    region->beg = beg;
    region->end = end;
    region->allocated = cap;
  }
  region->num_regs = n;
  return ONIG_NORMAL;
}

static int region_resize_clear(OnigRegion* region, int n) {
  int r = onig_region_resize(region, n);
  if (r == ONIG_NORMAL) {
    onig_region_clear(region);
  }
  return r;
}

int onig_region_set(OnigRegion* region, int at, int beg, int end) {
  if (at < 0) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  if (at >= region->allocated) {
    int r = onig_region_resize(region, at + 1);
    if (r != ONIG_NORMAL) {
      return r;
    }
  }
  region->beg[at] = beg;
  region->end[at] = end;
  return ONIG_NORMAL;
}

void onig_region_copy(OnigRegion* to, const OnigRegion* from) {
  if (to == from || onig_region_resize(to, from->num_regs) != ONIG_NORMAL) {
    return;
  }
  for (int i = 0; i < from->num_regs; i++) {
    to->beg[i] = from->beg[i];
    to->end[i] = from->end[i];
  }
}

size_t onig_region_memsize(const struct re_registers* regs) {
  if (regs == NULL) {
    return 0;
  }
  size_t size = sizeof(*regs);
  if (regs->beg != NULL) {
    size += (size_t)regs->allocated * sizeof(OnigPosition) * 2;
  }
  return size;
}

OnigCaptureTreeNode* onig_get_capture_tree(OnigRegion* region) {
  (void)region;
  return NULL;
}

int onig_capture_tree_traverse(
  OnigRegion* region,
  int at,
  int (*callback_func)(int, OnigPosition, OnigPosition, int, int, void*),
  void* arg
) {
  (void)region;
  (void)at;
  (void)callback_func;
  (void)arg;
  return ONIG_NO_SUPPORT_CONFIG;
}

#define UNSUPPORTED_PATTERN_OPTIONS                                                                                  \
  (ONIG_OPTION_SINGLELINE | ONIG_OPTION_FIND_LONGEST | ONIG_OPTION_FIND_NOT_EMPTY | ONIG_OPTION_DONT_CAPTURE_GROUP | \
   ONIG_OPTION_CAPTURE_GROUP | ONIG_OPTION_NEWLINE_CRLF)

#define UNSUPPORTED_MATCHING_OPTIONS                                                                              \
  (ONIG_OPTION_NOTBOL | ONIG_OPTION_NOTEOL | ONIG_OPTION_NOTBOS | ONIG_OPTION_NOTEOS | ONIG_OPTION_FIND_LONGEST | \
   ONIG_OPTION_FIND_NOT_EMPTY)

#define RANGE_OPTIONS (ONIG_OPTION_ASCII_RANGE | ONIG_OPTION_POSIX_BRACKET_ALL_RANGE | ONIG_OPTION_WORD_BOUND_ALL_RANGE)

static void clear_body(OnigRegex reg) {
  reg->pattern = NULL;
  reg->program = NULL;
  reg->num_mem = 0;
  reg->name_group_numbers = NULL;
}

int onig_reg_init(
  OnigRegex reg,
  OnigOptionType option,
  OnigCaseFoldType case_fold_flag,
  OnigEncoding enc,
  const OnigSyntaxType* syntax
) {
  if (reg == NULL) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  clear_body(reg);
  if (ONIGENC_IS_UNDEF(enc)) {
    return ONIGERR_DEFAULT_ENCODING_IS_NOT_SET;
  }
  if (
    (option & (ONIG_OPTION_DONT_CAPTURE_GROUP | ONIG_OPTION_CAPTURE_GROUP)) ==
    (ONIG_OPTION_DONT_CAPTURE_GROUP | ONIG_OPTION_CAPTURE_GROUP)
  ) {
    return ONIGERR_INVALID_COMBINATION_OF_OPTIONS;
  }
  if (syntax == NULL) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  option |= syntax->options;
  if (option & ONIG_OPTION_NEGATE_SINGLELINE) {
    option &= ~ONIG_OPTION_SINGLELINE;
  }
  reg->options = option;
  reg->enc = enc;
  reg->syntax = syntax;
  reg->case_fold_flag = case_fold_flag;
  reg->timelimit = 0;
  return ONIG_NORMAL;
}

static int pattern_options_of(const OnigRegexType* reg, nk_pattern_options_t* out) {
  OnigOptionType option = reg->options;
  if (!ruby_syntax(reg->syntax) || (option & UNSUPPORTED_PATTERN_OPTIONS) != 0) {
    return ONIG_NO_SUPPORT_CONFIG;
  }
  nk_pattern_options_t options = nk_pattern_options_default();
  nk_parser_options_t* parser = &options.parser_options;
  switch (option & RANGE_OPTIONS) {
    case RANGE_OPTIONS:
      parser->char_type_is_ascii_only = true;
      parser->posix_bracket_is_ascii_only = false;
      break;
    case ONIG_OPTION_ASCII_RANGE:
      parser->char_type_is_ascii_only = true;
      parser->posix_bracket_is_ascii_only = true;
      break;
    default:
      if (option & ONIG_OPTION_ASCII_RANGE) {
        return ONIG_NO_SUPPORT_CONFIG;
      }
      parser->char_type_is_ascii_only = false;
      parser->posix_bracket_is_ascii_only = false;
      break;
  }
  parser->ignore_case = (option & ONIG_OPTION_IGNORECASE) != 0;
  parser->extended_mode = (option & ONIG_OPTION_EXTEND) != 0;
  parser->dot_allows_newline = (option & ONIG_OPTION_MULTILINE) != 0;
  parser->case_fold.kind =
    (reg->case_fold_flag & INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR) ? NK_CASE_FOLD_FULL : NK_CASE_FOLD_SIMPLE;
  parser->case_fold.locale =
    (reg->case_fold_flag & ONIGENC_CASE_FOLD_TURKISH_AZERI) ? NK_CASE_FOLD_LOCALE_TURKIC : NK_CASE_FOLD_LOCALE_NONE;
  parser->limits.max_parse_depth = parse_depth_limit;
  options.fixed_encoding = true;
  *out = options;
  return ONIG_NORMAL;
}

static size_t num_name_group_numbers(const nk_pattern_t* pattern) {
  size_t num_names;
  const nk_group_name_t* names = nk_pattern_group_names(pattern, &num_names);
  size_t total = 0;
  for (size_t i = 0; i < num_names; i++) {
    total += names[i].num_groups;
  }
  return total;
}

static int set_name_group_numbers(OnigRegex reg) {
  size_t total = num_name_group_numbers(reg->pattern);
  if (total == 0) {
    return ONIG_NORMAL;
  }
  int* numbers = NARAKU_XMALLOC(total * sizeof(int));
  if (numbers == NULL) {
    return ONIGERR_MEMORY;
  }
  size_t num_names;
  const nk_group_name_t* names = nk_pattern_group_names(reg->pattern, &num_names);
  size_t k = 0;
  for (size_t i = 0; i < num_names; i++) {
    for (size_t j = 0; j < names[i].num_groups; j++) {
      numbers[k++] = (int)names[i].group_nums[j];
    }
  }
  reg->name_group_numbers = numbers;
  return ONIG_NORMAL;
}

static char* append(char* out, const char* s) {
  size_t len = strlen(s);
  memcpy(out, s, len);
  return out + len;
}

static char* append_escaped_byte(char* out, uint8_t b) {
  static const char digits[] = "0123456789abcdef";
  *out++ = '\\';
  *out++ = 'x';
  *out++ = digits[b >> 4];
  *out++ = digits[b & 0xF];
  return out;
}

static char* append_pattern(char* out, const nk_encoding_t* nk, const OnigUChar* p, const OnigUChar* end) {
  bool ascii_compatible = (nk_scheme_info(nk->scheme)->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  bool escaped = false;
  *out++ = '/';
  while (p < end) {
    nk_char_t c = nk_scheme_next(nk->scheme, p, (size_t)(end - p));
    bool ascii = c.status == NK_CHAR_VALID && c.code < 0x80;
    if (c.status == NK_CHAR_VALID && !ascii && ascii_compatible) {
      memcpy(out, p, c.len);
      out += c.len;
    } else if (!ascii || c.code < 0x20 || c.code == 0x7F) {
      for (size_t i = 0; i < c.len; i++) {
        out = append_escaped_byte(out, p[i]);
      }
    } else {
      if (c.code == '/' && !escaped) {
        *out++ = '\\';
      }
      *out++ = (char)c.code;
    }
    escaped = !escaped && ascii && c.code == '\\';
    p += c.len;
  }
  *out++ = '/';
  return out;
}

static void warn_pattern(
  const OnigRegexType* reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  const char* sourcefile,
  int sourceline
) {
  if (onig_warn == onig_null_warn) {
    return;
  }
  size_t num_warnings;
  const nk_parser_warning_t* warnings = nk_pattern_warnings(reg->pattern, &num_warnings);
  char line[32] = "";
  if (sourcefile != NULL) {
    snprintf(line, sizeof(line), ":%d: ", sourceline);
  } else {
    sourcefile = "";
  }
  for (size_t i = 0; i < num_warnings; i++) {
    const char* message = (const char*)nk_warning_message(warnings[i].warning);
    size_t size = strlen(sourcefile) + strlen(line) + strlen(message) + 4 * (size_t)(pattern_end - pattern) + 5;
    char* buf = NARAKU_XMALLOC(size);
    if (buf == NULL) {
      return;
    }
    char* out = append(append(append(append(buf, sourcefile), line), message), ": ");
    out = append_pattern(out, reg->enc->naraku_encoding, pattern, pattern_end);
    *out = '\0';
    onig_warn(buf);
    NARAKU_XFREE_SIZED(buf, size);
  }
}

void onig_free_body(OnigRegex reg) {
  if (reg == NULL) {
    return;
  }
  if (reg->pattern != NULL) {
    NARAKU_XFREE_SIZED(reg->name_group_numbers, num_name_group_numbers(reg->pattern) * sizeof(int));
  }
  nk_program_free(reg->program);
  nk_pattern_free(reg->pattern);
  clear_body(reg);
}

void onig_free(OnigRegex reg) {
  if (reg == NULL) {
    return;
  }
  onig_free_body(reg);
  NARAKU_XFREE_SIZED(reg, sizeof(OnigRegexType));
}

static int set_compiled(OnigRegex reg, nk_pattern_t* pattern, nk_program_t* program) {
  reg->pattern = pattern;
  reg->program = program;
  reg->num_mem = (int)nk_program_num_captures(program);
  return set_name_group_numbers(reg);
}

// The program of the single-walk compile, or of `nk_program_new`, or the
// full compile of the parse result for a fast compile that has one; the
// programs of the other encodings parse the source again, so as not to keep
// the parse result.
// It is a full compile with a cache per match, so that the matchings of several threads write nothing to it.
static nk_error_t first_program(
  nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* cache,
  nk_parser_error_t* out_error,
  nk_program_t** program
) {
  nk_error_t err = NK_SUCCESS;
  if (*program == NULL) {
    if (nk_pattern_fixed_encoding(pattern)) {
      enc = nk_pattern_encoding(pattern);
    }
    err = nk_program_new(pattern, enc, cache, out_error, program);
  }
  if (err == NK_SUCCESS && (*program)->body->fast_compile) {
    nk_program_t* full;
    err = ink_program_full_compile(pattern, (*program)->enc, cache, NULL, &full);
    nk_program_free(*program);
    *program = err == NK_SUCCESS ? full : NULL;
  }
  nk_pattern_release_parse_result(pattern);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_program_set_cache_per_match(*program);
  return NK_SUCCESS;
}

static int compile(
  OnigRegex reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigErrorInfo* einfo,
  const char* sourcefile,
  int sourceline
) {
  if (einfo != NULL) {
    einfo->enc = reg->enc;
    einfo->par = NULL;
    einfo->par_end = NULL;
  }
  if (pattern == NULL || pattern_end < pattern) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  const nk_encoding_t* nk = reg->enc->naraku_encoding;
  if (nk == NULL) {
    return ONIG_NO_SUPPORT_CONFIG;
  }
  nk_pattern_options_t options;
  int r = pattern_options_of(reg, &options);
  if (r != ONIG_NORMAL) {
    return r;
  }
  nk_parser_error_t error = {.error = NK_SUCCESS};
  nk_pattern_t* compiled = NULL;
  nk_program_t* program = NULL;
  nk_encoding_cache_t* cache = nk_encoding_cache_new();
  if (cache == NULL) {
    return ONIGERR_MEMORY;
  }
  nk_error_t err =
    nk_pattern_new(pattern, (size_t)(pattern_end - pattern), nk, options, cache, &error, &compiled, &program);
  if (err == NK_SUCCESS) {
    err = first_program(compiled, nk, cache, &error, &program);
    if (err != NK_SUCCESS) {
      nk_pattern_free(compiled);
    }
  }
  nk_encoding_cache_free(cache);
  if (err != NK_SUCCESS) {
    if (einfo != NULL && error.error != NK_SUCCESS) {
      einfo->par = (OnigUChar*)pattern + error.offset;
      einfo->par_end = einfo->par + error.length;
    }
    return code_of(err);
  }
  r = set_compiled(reg, compiled, program);
  if (r != ONIG_NORMAL) {
    onig_free_body(reg);
    return r;
  }
  warn_pattern(reg, pattern, pattern_end, sourcefile, sourceline);
  return ONIG_NORMAL;
}

int onig_new_with_source(
  OnigRegex reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigOptionType option,
  OnigEncoding enc,
  const OnigSyntaxType* syntax,
  OnigErrorInfo* einfo,
  const char* sourcefile,
  int sourceline
) {
  int r = onig_reg_init(reg, option, ONIGENC_CASE_FOLD_DEFAULT, enc, syntax);
  if (r != ONIG_NORMAL) {
    return r;
  }
  return compile(reg, pattern, pattern_end, einfo, sourcefile, sourceline);
}

int onig_new_without_alloc(
  OnigRegex reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigOptionType option,
  OnigEncoding enc,
  const OnigSyntaxType* syntax,
  OnigErrorInfo* einfo
) {
  return onig_new_with_source(reg, pattern, pattern_end, option, enc, syntax, einfo, NULL, 0);
}

static int new_regex(
  OnigRegex* reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigOptionType option,
  OnigCaseFoldType case_fold_flag,
  OnigEncoding enc,
  const OnigSyntaxType* syntax,
  OnigErrorInfo* einfo
) {
  *reg = NARAKU_XMALLOC(sizeof(OnigRegexType));
  if (*reg == NULL) {
    return ONIGERR_MEMORY;
  }
  int r = onig_reg_init(*reg, option, case_fold_flag, enc, syntax);
  if (r == ONIG_NORMAL) {
    r = compile(*reg, pattern, pattern_end, einfo, NULL, 0);
  }
  if (r != ONIG_NORMAL) {
    onig_free(*reg);
    *reg = NULL;
  }
  return r;
}

int onig_new(
  OnigRegex* reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigOptionType option,
  OnigEncoding enc,
  const OnigSyntaxType* syntax,
  OnigErrorInfo* einfo
) {
  return new_regex(reg, pattern, pattern_end, option, ONIGENC_CASE_FOLD_DEFAULT, enc, syntax, einfo);
}

int onig_new_deluxe(
  OnigRegex* reg,
  const OnigUChar* pattern,
  const OnigUChar* pattern_end,
  OnigCompileInfo* ci,
  OnigErrorInfo* einfo
) {
  if (einfo != NULL) {
    einfo->par = NULL;
  }
  if (ci->pattern_enc != ci->target_enc) {
    *reg = NULL;
    return ONIGERR_NOT_SUPPORTED_ENCODING_COMBINATION;
  }
  return new_regex(reg, pattern, pattern_end, ci->option, ci->case_fold_flag, ci->target_enc, ci->syntax, einfo);
}

int onig_reg_copy_body(OnigRegex reg, OnigRegex orig_reg) {
  *reg = *orig_reg;
  clear_body(reg);
  if (orig_reg->pattern == NULL) {
    return ONIG_NORMAL;
  }
  nk_pattern_t* pattern = NULL;
  nk_program_t* program = NULL;
  nk_encoding_cache_t* cache = nk_encoding_cache_new();
  if (cache == NULL) {
    return ONIGERR_MEMORY;
  }
  nk_error_t err = ink_pattern_copy(orig_reg->pattern, cache, &pattern, &program);
  if (err == NK_SUCCESS) {
    err = first_program(pattern, orig_reg->enc->naraku_encoding, cache, NULL, &program);
  }
  nk_encoding_cache_free(cache);
  if (err != NK_SUCCESS) {
    nk_pattern_free(pattern);
    return code_of(err);
  }
  int r = set_compiled(reg, pattern, program);
  if (r != ONIG_NORMAL) {
    onig_free_body(reg);
  }
  return r;
}

int onig_reg_copy(OnigRegex* reg, OnigRegex orig_reg) {
  *reg = NARAKU_XMALLOC(sizeof(OnigRegexType));
  if (*reg == NULL) {
    return ONIGERR_MEMORY;
  }
  int r = onig_reg_copy_body(*reg, orig_reg);
  if (r != ONIG_NORMAL) {
    onig_free(*reg);
    *reg = NULL;
  }
  return r;
}

OnigEncoding onig_get_encoding(const OnigRegexType* reg) {
  return reg->enc;
}

OnigOptionType onig_get_options(const OnigRegexType* reg) {
  return reg->options;
}

OnigCaseFoldType onig_get_case_fold_flag(const OnigRegexType* reg) {
  return reg->case_fold_flag;
}

const OnigSyntaxType* onig_get_syntax(const OnigRegexType* reg) {
  return reg->syntax;
}

int onig_number_of_captures(const OnigRegexType* reg) {
  return reg->num_mem;
}

int onig_number_of_capture_histories(const OnigRegexType* reg) {
  (void)reg;
  return 0;
}

int onig_check_linear_time(OnigRegex reg) {
  return reg->program != NULL && nk_program_linear_time(reg->program);
}

int onig_number_of_names(const OnigRegexType* reg) {
  size_t num_names = 0;
  if (reg->pattern != NULL) {
    nk_pattern_group_names(reg->pattern, &num_names);
  }
  return (int)num_names;
}

int onig_name_to_group_numbers(OnigRegex reg, const OnigUChar* name, const OnigUChar* name_end, int** nums) {
  size_t num_names = 0;
  const nk_group_name_t* names = reg->pattern != NULL ? nk_pattern_group_names(reg->pattern, &num_names) : NULL;
  size_t len = (size_t)(name_end - name);
  int* numbers = reg->name_group_numbers;
  for (size_t i = 0; i < num_names; i++) {
    if (names[i].name_len == len && memcmp(names[i].name, name, len) == 0) {
      *nums = numbers;
      return (int)names[i].num_groups;
    }
    numbers += names[i].num_groups;
  }
  return ONIGERR_UNDEFINED_NAME_REFERENCE;
}

int onig_name_to_backref_number(
  OnigRegex reg,
  const OnigUChar* name,
  const OnigUChar* name_end,
  const OnigRegion* region
) {
  int* nums;
  int n = onig_name_to_group_numbers(reg, name, name_end, &nums);
  if (n < 0) {
    return n;
  }
  if (n == 0) {
    return ONIGERR_PARSER_BUG;
  }
  if (region != NULL) {
    for (int i = n - 1; i >= 0; i--) {
      if (nums[i] < region->num_regs && region->beg[nums[i]] != ONIG_REGION_NOTPOS) {
        return nums[i];
      }
    }
  }
  return nums[n - 1];
}

int onig_foreach_name(
  OnigRegex reg,
  int (*func)(const OnigUChar*, const OnigUChar*, int, int*, OnigRegex, void*),
  void* arg
) {
  size_t num_names = 0;
  const nk_group_name_t* names = reg->pattern != NULL ? nk_pattern_group_names(reg->pattern, &num_names) : NULL;
  int* numbers = reg->name_group_numbers;
  for (size_t i = 0; i < num_names; i++) {
    int r = func(names[i].name, names[i].name + names[i].name_len, (int)names[i].num_groups, numbers, reg, arg);
    if (r != 0) {
      return r;
    }
    numbers += names[i].num_groups;
  }
  return 0;
}

int onig_noname_group_capture_is_active(const OnigRegexType* reg) {
  return onig_number_of_names(reg) == 0;
}

typedef enum {
  MATCHING_FORWARD,
  MATCHING_BACKWARD,
  MATCHING_AT,
} matching_kind_t;

#define LOCAL_CAPTURES 16

static void settings_of(const OnigRegexType* reg, nk_match_limits_t* limits, nk_match_settings_t* settings) {
#ifdef NARAKU_ONIGMO_XCHECK
  uint64_t timeout_ns = reg->timelimit != 0 ? reg->timelimit : (uint64_t)(NARAKU_ONIGMO_XTIMEOUT_NS);
  const nk_match_limits_t* program_limits = nk_program_match_limits(reg->program);
  if (timeout_ns != 0) {
    *limits = *program_limits;
    limits->match_timeout_ns = timeout_ns;
    settings->match_limits = limits;
  }
  if (timeout_ns != 0 || program_limits->match_timeout_ns != 0) {
    settings->clock = NARAKU_ONIGMO_XCLOCK;
  }
  settings->interrupt_check = NARAKU_ONIGMO_XINTERRUPT_CHECK;
#else
  (void)reg;
  (void)limits;
  (void)settings;
#endif
}

static void set_region(OnigRegion* region, const nk_span_t* captures) {
  for (int i = 0; i < region->num_regs; i++) {
    nk_span_t span = captures[i];
    region->beg[i] = span.begin == NK_UNSET ? ONIG_REGION_NOTPOS : (OnigPosition)span.begin;
    region->end[i] = span.begin == NK_UNSET ? ONIG_REGION_NOTPOS : (OnigPosition)span.end;
  }
}

static OnigPosition run_matching(
  OnigRegex reg,
  const OnigUChar* str,
  const OnigUChar* end,
  const OnigUChar* start_ptr,
  const OnigUChar* range_ptr,
  matching_kind_t kind,
  OnigRegion* region,
  OnigOptionType option
) {
  if (reg->program == NULL) {
    return ONIGERR_INVALID_ARGUMENT;
  }
  if (option & UNSUPPORTED_MATCHING_OPTIONS) {
    return ONIG_NO_SUPPORT_CONFIG;
  }
  if (region != NULL) {
    int r = region_resize_clear(region, reg->num_mem + 1);
    if (r != ONIG_NORMAL) {
      return r;
    }
  }
  if (start_ptr < str || start_ptr > end) {
    return ONIG_MISMATCH;
  }
  size_t len = (size_t)(end - str);
  size_t start = (size_t)(start_ptr - str);
  size_t range = range_ptr < str ? 0 : range_ptr > end ? len : (size_t)(range_ptr - str);
  size_t num_captures = region != NULL ? (size_t)reg->num_mem + 1 : 1;
  nk_span_t local[LOCAL_CAPTURES + 1];
  nk_span_t* captures =
    num_captures <= sizeof(local) / sizeof(local[0]) ? local : NARAKU_XMALLOC(num_captures * sizeof(nk_span_t));
  if (captures == NULL) {
    return ONIGERR_MEMORY;
  }
  nk_match_limits_t limits;
  nk_match_settings_t settings = {0};
  settings_of(reg, &limits, &settings);
  nk_match_t match = {.captures = captures};
  bool matched = false;
  nk_error_t err;
  if (kind == MATCHING_BACKWARD) {
    nk_span_t starts = {range, start};
    err = nk_match_backward(reg->program, &settings, NULL, str, len, starts, region == NULL, &match, &matched);
  } else {
    nk_span_t starts = {start, kind == MATCHING_AT ? start : range};
    err = nk_match(reg->program, &settings, NULL, str, len, starts, region == NULL, &match, &matched);
  }
  OnigPosition result;
  if (err != NK_SUCCESS) {
    result = code_of(err);
  } else if (!matched) {
    result = ONIG_MISMATCH;
  } else {
    if (region != NULL) {
      set_region(region, captures);
    }
    result = kind == MATCHING_AT ? (OnigPosition)(captures[0].end - start) : (OnigPosition)match.tried_at;
  }
  if (captures != local) {
    NARAKU_XFREE_SIZED(captures, num_captures * sizeof(nk_span_t));
  }
  return result;
}

OnigPosition onig_search_gpos(
  OnigRegex reg,
  const OnigUChar* str,
  const OnigUChar* end,
  const OnigUChar* global_pos,
  const OnigUChar* start,
  const OnigUChar* range,
  OnigRegion* region,
  OnigOptionType option
) {
  if (global_pos != start) {
    return ONIG_NO_SUPPORT_CONFIG;
  }
  matching_kind_t kind = range < start ? MATCHING_BACKWARD : MATCHING_FORWARD;
  return run_matching(reg, str, end, start, range, kind, region, option);
}

OnigPosition onig_search(
  OnigRegex reg,
  const OnigUChar* str,
  const OnigUChar* end,
  const OnigUChar* start,
  const OnigUChar* range,
  OnigRegion* region,
  OnigOptionType option
) {
  return onig_search_gpos(reg, str, end, start, start, range, region, option);
}

OnigPosition onig_match(
  OnigRegex reg,
  const OnigUChar* str,
  const OnigUChar* end,
  const OnigUChar* at,
  OnigRegion* region,
  OnigOptionType option
) {
  return run_matching(reg, str, end, at, at, MATCHING_AT, region, option);
}

OnigPosition onig_scan(
  OnigRegex reg,
  const OnigUChar* str,
  const OnigUChar* end,
  OnigRegion* region,
  OnigOptionType option,
  int (*scan_callback)(OnigPosition, OnigPosition, OnigRegion*, void*),
  void* callback_arg
) {
  OnigRegion own;
  onig_region_init(&own);
  if (region == NULL) {
    region = &own;
  }
  OnigPosition n = 0;
  const OnigUChar* start = str;
  for (;;) {
    OnigPosition r = onig_search(reg, str, end, start, end, region, option);
    if (r == ONIG_MISMATCH) {
      break;
    }
    if (r < 0) {
      n = r;
      break;
    }
    int rs = scan_callback(n, r, region, callback_arg);
    n++;
    if (rs != 0) {
      n = rs;
      break;
    }
    if (region->end[0] == start - str) {
      if (start >= end) {
        break;
      }
      start += onigenc_mbclen(start, end, reg->enc);
    } else {
      start = str + region->end[0];
    }
    if (start > end) {
      break;
    }
  }
  onig_region_free(&own, 0);
  return n;
}
