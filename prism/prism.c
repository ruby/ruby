#include "prism/compiler/accel.h"
#include "prism/compiler/branch.h"
#include "prism/compiler/fallthrough.h"
#include "prism/compiler/unused.h"

#include "prism/internal/allocator.h"
#include "prism/internal/arena.h"
#include "prism/internal/assert.h"
#include "prism/internal/bit.h"
#include "prism/internal/buffer.h"
#include "prism/internal/char.h"
#include "prism/internal/comments.h"
#include "prism/internal/constant_pool.h"
#include "prism/internal/diagnostic.h"
#include "prism/internal/double.h"
#include "prism/internal/encoding.h"
#include "prism/internal/integer.h"
#include "prism/internal/line_offset_list.h"
#include "prism/internal/list.h"
#include "prism/internal/magic_comments.h"
#include "prism/internal/memchr.h"
#include "prism/internal/memequal.h"
#include "prism/internal/node.h"
#include "prism/internal/oom.h"
#include "prism/internal/overflow.h"
#include "prism/internal/options.h"
#include "prism/internal/parser.h"
#include "prism/internal/regexp.h"
#include "prism/internal/serialize.h"
#include "prism/internal/source.h"
#include "prism/internal/static_literals.h"
#include "prism/internal/stringy.h"
#include "prism/internal/strncasecmp.h"
#include "prism/internal/strpbrk.h"
#include "prism/internal/tokens.h"

#include "prism/excludes.h"
#include "prism/serialize.h"
#include "prism/stream.h"
#include "prism/version.h"

#include <limits.h>
#include <stdlib.h>

/**
 * When we are parsing using recursive descent, we want to protect against
 * malicious payloads that could attempt to crash our parser. We do this by
 * specifying a maximum depth to which we are allowed to recurse.
 */
#ifndef PRISM_DEPTH_MAXIMUM
    #define PRISM_DEPTH_MAXIMUM 10000
#endif

/**
 * A simple utility macro to concatenate two tokens together, necessary when one
 * of the tokens is itself a macro.
 */
#define PM_CONCATENATE(left, right) left ## right

/**
 * We want to be able to use static assertions, but they weren't standardized
 * until C11. As such, we polyfill it here by making a hacky typedef that will
 * fail to compile due to a negative array size if the condition is false.
 */
#if defined(_Static_assert)
#   define PM_STATIC_ASSERT(line, condition, message) _Static_assert(condition, message)
#else
#   define PM_STATIC_ASSERT(line, condition, message) typedef char PM_CONCATENATE(static_assert_, line)[(condition) ? 1 : -1]
#endif

/**
 * The prism version and the serialization format.
 */
const char *
pm_version(void) {
    return PRISM_VERSION;
}

uint32_t
pm_ast_version(void) {
    return PRISM_AST_VERSION;
}

/**
 * In heredocs, tabs automatically complete up to the next 8 spaces. This is
 * defined in CRuby as TAB_WIDTH.
 */
#define PM_TAB_WHITESPACE_SIZE 8

// Macros for min/max.
#define MIN(a,b) (((a)<(b))?(a):(b))
#define MAX(a,b) (((a)>(b))?(a):(b))

/******************************************************************************/
/* Helpful AST-related macros                                                 */
/******************************************************************************/

#define U32(value_) ((uint32_t) (value_))

#define FL PM_NODE_FLAGS
#define UP PM_NODE_UPCAST

#define PM_TOKEN_START(parser_, token_) U32((token_)->start - (parser_)->start)
#define PM_TOKEN_END(parser_, token_) U32((token_)->end - (parser_)->start)
#define PM_TOKEN_LENGTH(token_) U32((token_)->end - (token_)->start)
#define PM_TOKENS_LENGTH(left_, right_) U32((right_)->end - (left_)->start)

#define PM_NODE_START(node_) (UP(node_)->location.start)
#define PM_NODE_LENGTH(node_) (UP(node_)->location.length)
#define PM_NODE_END(node_) (UP(node_)->location.start + UP(node_)->location.length)
#define PM_NODES_LENGTH(left_, right_) (PM_NODE_END(right_) - PM_NODE_START(left_))

#define PM_TOKEN_NODE_LENGTH(parser_, token_, node_) (PM_NODE_END(node_) - PM_TOKEN_START(parser_, token_))
#define PM_NODE_TOKEN_LENGTH(parser_, node_, token_) (PM_TOKEN_END(parser_, token_) - PM_NODE_START(node_))

#define PM_NODE_START_SET_NODE(left_, right_) (PM_NODE_START(left_) = PM_NODE_START(right_))
#define PM_NODE_START_SET_TOKEN(parser_, node_, token_) (PM_NODE_START(node_) = PM_TOKEN_START(parser_, token_))
#define PM_NODE_LENGTH_SET_NODE(left_, right_) (PM_NODE_LENGTH(left_) = PM_NODE_END(right_) - PM_NODE_START(left_))
#define PM_NODE_LENGTH_SET_TOKEN(parser_, node_, token_) (PM_NODE_LENGTH(node_) = PM_TOKEN_END(parser_, token_) - PM_NODE_START(node_))
#define PM_NODE_LENGTH_SET_LOCATION(node_, location_) (PM_NODE_LENGTH(node_) = PM_LOCATION_END(location_) - PM_NODE_START(node_))

/**
 * A function instead of a compound literal: MSVC 19.16 (VS2017) miscompiles a
 * conditional expression whose arms are both struct compound literals — it
 * materializes both arms before testing the condition, so the token
 * dereferences in the unselected arm of NTOK2LOC and friends fault on NULL.
 * Function call arguments are only evaluated on the selected branch.
 */
static PRISM_INLINE pm_location_t
pm_location_init(uint32_t start, uint32_t length) {
    pm_location_t location = { .start = start, .length = length };
    return location;
}

#define PM_LOCATION_INIT(start_, length_) pm_location_init((start_), (length_))
#define PM_LOCATION_INIT_BOUNDS(start_, end_) PM_LOCATION_INIT((start_), U32((end_) - (start_)))
#define PM_LOCATION_INIT_UNSET PM_LOCATION_INIT(0, 0)
#define PM_LOCATION_INIT_TOKEN(parser_, token_) PM_LOCATION_INIT(PM_TOKEN_START(parser_, token_), PM_TOKEN_LENGTH(token_))
#define PM_LOCATION_INIT_NODE(node_) UP(node_)->location

#define PM_LOCATION_INIT_TOKENS(parser_, left_, right_) PM_LOCATION_INIT(PM_TOKEN_START(parser_, left_), PM_TOKENS_LENGTH(left_, right_))
#define PM_LOCATION_INIT_NODES(left_, right_) PM_LOCATION_INIT(PM_NODE_START(left_), PM_NODES_LENGTH(left_, right_))
#define PM_LOCATION_INIT_TOKEN_NODE(parser_, token_, node_) PM_LOCATION_INIT(PM_TOKEN_START(parser_, token_), PM_TOKEN_NODE_LENGTH(parser_, token_, node_))
#define PM_LOCATION_INIT_NODE_TOKEN(parser_, node_, token_) PM_LOCATION_INIT(PM_NODE_START(node_), PM_NODE_TOKEN_LENGTH(parser_, node_, token_))

#define TOK2LOC(parser_, token_) PM_LOCATION_INIT_TOKEN(parser_, token_)
#define NTOK2LOC(parser_, token_) ((token_) == NULL ? PM_LOCATION_INIT_UNSET : TOK2LOC(parser_, token_))
#define NTOK2PTR(token_) ((token_).start == NULL ? NULL : &(token_))

/******************************************************************************/
/* Lex mode manipulations                                                     */
/******************************************************************************/

/**
 * Returns the incrementor character that should be used to increment the
 * nesting count if one is possible.
 */
static PRISM_INLINE uint8_t
lex_mode_incrementor(const uint8_t start) {
    switch (start) {
        case '(':
        case '[':
        case '{':
        case '<':
            return start;
        default:
            return '\0';
    }
}

/**
 * Returns the matching character that should be used to terminate a list
 * beginning with the given character.
 */
static PRISM_INLINE uint8_t
lex_mode_terminator(const uint8_t start) {
    switch (start) {
        case '(':
            return ')';
        case '[':
            return ']';
        case '{':
            return '}';
        case '<':
            return '>';
        default:
            return start;
    }
}

/**
 * Push a new lex state onto the stack, reusing a popped lex mode if there is
 * one and allocating a new one otherwise.
 */
static void
lex_mode_push(pm_parser_t *parser, pm_lex_mode_t lex_mode) {
    pm_lex_mode_t *next = parser->lex_modes.free;

    if (next != NULL) {
        parser->lex_modes.free = next->prev;
    } else {
        next = PM_ARENA_ALLOC(&parser->scratch_arena, pm_lex_mode_t);
    }

    lex_mode.prev = parser->lex_modes.current;
    *next = lex_mode;
    parser->lex_modes.current = next;
}

/**
 * Push on a new list lex mode.
 */
static PRISM_INLINE void
lex_mode_push_list(pm_parser_t *parser, bool interpolation, uint8_t delimiter) {
    uint8_t incrementor = lex_mode_incrementor(delimiter);
    uint8_t terminator = lex_mode_terminator(delimiter);

    pm_lex_mode_t lex_mode = {
        .mode = PM_LEX_LIST,
        .as.list = {
            .nesting = 0,
            .interpolation = interpolation,
            .started = false,
            .separated = false,
            .incrementor = incrementor,
            .terminator = terminator
        }
    };

    // These are the places where we need to split up the content of the list.
    // We'll use strpbrk to find the first of these characters.
    uint8_t *breakpoints = lex_mode.as.list.breakpoints;
    memset(breakpoints, 0, PM_STRPBRK_CACHE_SIZE);
    memcpy(breakpoints, "\\ \t\f\r\v\n", sizeof("\\ \t\f\r\v\n") - 1);
    size_t index = 7;

    // Now we'll add the terminator to the list of breakpoints. If the
    // terminator is not already a NULL byte, add it to the list.
    if (terminator != '\0') {
        breakpoints[index++] = terminator;
    }

    // If interpolation is allowed, then we're going to check for the #
    // character. Otherwise we'll only look for escapes and the terminator.
    if (interpolation) {
        breakpoints[index++] = '#';
    }

    // If there is an incrementor, then we'll check for that as well.
    if (incrementor != '\0') {
        breakpoints[index++] = incrementor;
    }

    parser->explicit_encoding = NULL;
    lex_mode_push(parser, lex_mode);
}

/**
 * Push on a new list lex mode that is only used for compatibility. This is
 * called when we're at the end of the file. We want the parser to be able to
 * perform its normal error tolerance.
 */
static PRISM_INLINE void
lex_mode_push_list_eof(pm_parser_t *parser) {
    lex_mode_push_list(parser, false, '\0');
}

/**
 * Push on a new regexp lex mode.
 */
static PRISM_INLINE void
lex_mode_push_regexp(pm_parser_t *parser, uint8_t incrementor, uint8_t terminator) {
    pm_lex_mode_t lex_mode = {
        .mode = PM_LEX_REGEXP,
        .as.regexp = {
            .nesting = 0,
            .incrementor = incrementor,
            .terminator = terminator
        }
    };

    // These are the places where we need to split up the content of the
    // regular expression. We'll use strpbrk to find the first of these
    // characters.
    uint8_t *breakpoints = lex_mode.as.regexp.breakpoints;
    memset(breakpoints, 0, PM_STRPBRK_CACHE_SIZE);
    memcpy(breakpoints, "\r\n\\#", sizeof("\r\n\\#") - 1);
    size_t index = 4;

    // First we'll add the terminator.
    if (terminator != '\0') {
        breakpoints[index++] = terminator;
    }

    // Next, if there is an incrementor, then we'll check for that as well.
    if (incrementor != '\0') {
        breakpoints[index++] = incrementor;
    }

    parser->explicit_encoding = NULL;
    lex_mode_push(parser, lex_mode);
}

/**
 * Push on a new string lex mode.
 */
static PRISM_INLINE void
lex_mode_push_string(pm_parser_t *parser, bool interpolation, bool label_allowed, uint8_t incrementor, uint8_t terminator) {
    pm_lex_mode_t lex_mode = {
        .mode = PM_LEX_STRING,
        .as.string = {
            .nesting = 0,
            .interpolation = interpolation,
            .label_allowed = label_allowed,
            .incrementor = incrementor,
            .terminator = terminator
        }
    };

    // These are the places where we need to split up the content of the
    // string. We'll use strpbrk to find the first of these characters.
    uint8_t *breakpoints = lex_mode.as.string.breakpoints;
    memset(breakpoints, 0, PM_STRPBRK_CACHE_SIZE);
    memcpy(breakpoints, "\r\n\\", sizeof("\r\n\\") - 1);
    size_t index = 3;

    // Now add in the terminator. If the terminator is not already a NULL byte,
    // then we'll add it.
    if (terminator != '\0') {
        breakpoints[index++] = terminator;
    }

    // If interpolation is allowed, then we're going to check for the #
    // character. Otherwise we'll only look for escapes and the terminator.
    if (interpolation) {
        breakpoints[index++] = '#';
    }

    // If we have an incrementor, then we'll add that in as a breakpoint as
    // well.
    if (incrementor != '\0') {
        breakpoints[index++] = incrementor;
    }

    parser->explicit_encoding = NULL;
    lex_mode_push(parser, lex_mode);
}

/**
 * Push on a new string lex mode that is only used for compatibility. This is
 * called when we're at the end of the file. We want the parser to be able to
 * perform its normal error tolerance.
 */
static PRISM_INLINE void
lex_mode_push_string_eof(pm_parser_t *parser) {
    lex_mode_push_string(parser, false, false, '\0', '\0');
}

/**
 * Pop the current lex state off the stack, keeping it for reuse by the next
 * push. The base lex mode is never popped, so popping it instead resets it to
 * the default mode.
 */
static void
lex_mode_pop(pm_parser_t *parser) {
    pm_lex_mode_t *popped = parser->lex_modes.current;

    if (popped == &parser->lex_modes.base) {
        popped->mode = PM_LEX_DEFAULT;
    } else {
        parser->lex_modes.current = popped->prev;
        popped->prev = parser->lex_modes.free;
        parser->lex_modes.free = popped;
    }
}

/**
 * This is the equivalent of IS_lex_state is CRuby.
 */
static PRISM_INLINE bool
lex_state_p(const pm_parser_t *parser, pm_lex_state_t state) {
    return parser->lex_state & state;
}

typedef enum {
    PM_IGNORED_NEWLINE_NONE = 0,
    PM_IGNORED_NEWLINE_ALL,
    PM_IGNORED_NEWLINE_LABELED
} pm_ignored_newline_type_t;

static PRISM_INLINE pm_ignored_newline_type_t
lex_state_ignored_p(pm_parser_t *parser) {
    bool ignored = lex_state_p(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_CLASS | PM_LEX_STATE_FNAME | PM_LEX_STATE_DOT) && !lex_state_p(parser, PM_LEX_STATE_LABELED);

    if (ignored) {
        return PM_IGNORED_NEWLINE_ALL;
    } else if ((parser->lex_state & ~((unsigned int) PM_LEX_STATE_LABEL)) == (PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED)) {
        return PM_IGNORED_NEWLINE_LABELED;
    } else {
        return PM_IGNORED_NEWLINE_NONE;
    }
}

static PRISM_INLINE bool
lex_state_beg_p(pm_parser_t *parser) {
    return lex_state_p(parser, PM_LEX_STATE_BEG_ANY) || ((parser->lex_state & (PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED)) == (PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED));
}

static PRISM_INLINE bool
lex_state_arg_p(pm_parser_t *parser) {
    return lex_state_p(parser, PM_LEX_STATE_ARG_ANY);
}

static PRISM_INLINE bool
lex_state_spcarg_p(pm_parser_t *parser, bool space_seen) {
    /* Like parse.y's IS_SPCARG, treat end-of-input as a non-space. */
    return lex_state_arg_p(parser) && space_seen &&
        (parser->current.end >= parser->end || !pm_char_is_whitespace(*parser->current.end));
}

static PRISM_INLINE bool
lex_state_end_p(pm_parser_t *parser) {
    return lex_state_p(parser, PM_LEX_STATE_END_ANY);
}

/**
 * This is the equivalent of IS_AFTER_OPERATOR in CRuby.
 */
static PRISM_INLINE bool
lex_state_operator_p(pm_parser_t *parser) {
    return lex_state_p(parser, PM_LEX_STATE_FNAME | PM_LEX_STATE_DOT);
}

/**
 * Set the state of the lexer. This is defined as a function to be able to put a
 * breakpoint in it.
 */
static PRISM_INLINE void
lex_state_set(pm_parser_t *parser, pm_lex_state_t state) {
    parser->lex_state = state;
}

/******************************************************************************/
/* Command-line macro helpers                                                 */
/******************************************************************************/

/** True if the parser has the given command-line option. */
#define PM_PARSER_COMMAND_LINE_OPTION(parser, option) ((parser)->command_line & (option))

/** True if the -a command line option was given. */
#define PM_PARSER_COMMAND_LINE_OPTION_A(parser) PM_PARSER_COMMAND_LINE_OPTION(parser, PM_OPTIONS_COMMAND_LINE_A)

/** True if the -e command line option was given. */
#define PM_PARSER_COMMAND_LINE_OPTION_E(parser) PM_PARSER_COMMAND_LINE_OPTION(parser, PM_OPTIONS_COMMAND_LINE_E)

/** True if the -l command line option was given. */
#define PM_PARSER_COMMAND_LINE_OPTION_L(parser) PM_PARSER_COMMAND_LINE_OPTION(parser, PM_OPTIONS_COMMAND_LINE_L)

/** True if the -n command line option was given. */
#define PM_PARSER_COMMAND_LINE_OPTION_N(parser) PM_PARSER_COMMAND_LINE_OPTION(parser, PM_OPTIONS_COMMAND_LINE_N)

/** True if the -p command line option was given. */
#define PM_PARSER_COMMAND_LINE_OPTION_P(parser) PM_PARSER_COMMAND_LINE_OPTION(parser, PM_OPTIONS_COMMAND_LINE_P)

/******************************************************************************/
/* Diagnostic-related functions                                               */
/******************************************************************************/

/**
 * Append an error to the list of errors on the parser.
 */
static PRISM_INLINE void
pm_parser_err(pm_parser_t *parser, uint32_t start, uint32_t length, pm_diagnostic_id_t diag_id) {
    pm_diagnostic_list_append(&parser->metadata_arena, &parser->error_list, start, length, diag_id);
}

/**
 * Append an error to the list of errors on the parser using the location of the
 * given token.
 */
static PRISM_INLINE void
pm_parser_err_token(pm_parser_t *parser, const pm_token_t *token, pm_diagnostic_id_t diag_id) {
    pm_parser_err(parser, PM_TOKEN_START(parser, token), PM_TOKEN_LENGTH(token), diag_id);
}

/**
 * Append an error to the list of errors on the parser using the location of the
 * current token.
 */
static PRISM_INLINE void
pm_parser_err_current(pm_parser_t *parser, pm_diagnostic_id_t diag_id) {
    pm_parser_err_token(parser, &parser->current, diag_id);
}

/**
 * Reports that the stack budget has been used up, at the given location.
 */
void
pm_parser_err_stack_exhausted(pm_parser_t *parser, uint32_t start, uint32_t length) {
    if (parser->stack_exhausted_reported) return;
    parser->stack_exhausted_reported = true;
    pm_parser_err(parser, start, length, PM_ERR_STACK_EXHAUSTED);
}

/**
 * Append an error to the list of errors on the parser using the location of the
 * previous token.
 */
static PRISM_INLINE void
pm_parser_err_previous(pm_parser_t *parser, pm_diagnostic_id_t diag_id) {
    pm_parser_err_token(parser, &parser->previous, diag_id);
}

/**
 * Append an error to the list of errors on the parser using the location of the
 * given node.
 */
static PRISM_INLINE void
pm_parser_err_node(pm_parser_t *parser, const pm_node_t *node, pm_diagnostic_id_t diag_id) {
    pm_parser_err(parser, PM_NODE_START(node), PM_NODE_LENGTH(node), diag_id);
}

/* Report an error at a token using the name of the given token type. */
static void
pm_parser_err_token_type(pm_parser_t *parser, const pm_token_t *token, pm_diagnostic_id_t diag_id, pm_token_type_t type) {
    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->error_list,
        PM_TOKEN_START(parser, token),
        PM_TOKEN_LENGTH(token),
        diag_id,
        pm_token_string(type)
    );
}

/* Consume an unexpected backslash and include any escaped whitespace in the error. */
static void
pm_parser_err_unexpected_backslash(pm_parser_t *parser, uint32_t width, const char *description, size_t description_length) {
    parser->current.end = parser->current.start + width;
    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->error_list,
        PM_TOKEN_START(parser, &parser->current),
        width,
        PM_ERR_UNEXPECTED_TOKEN_IGNORE,
        (pm_string_t) { .source = (const uint8_t *) description, .length = description_length }
    );
}

#define PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser_, width_, description_) \
    pm_parser_err_unexpected_backslash((parser_), (width_), "" description_, sizeof(description_) - 1)

/* Use the source at the diagnostic location as its argument. */
static void
pm_parser_err_content(pm_parser_t *parser, uint32_t start, uint32_t length, pm_diagnostic_id_t diag_id) {
    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->error_list,
        start,
        length,
        diag_id,
        pm_diagnostic_slice(parser->start + start, length)
    );
}

static void
pm_parser_err_token_content(pm_parser_t *parser, const pm_token_t *token, pm_diagnostic_id_t diag_id) {
    pm_parser_err_content(parser, PM_TOKEN_START(parser, token), PM_TOKEN_LENGTH(token), diag_id);
}

static void
pm_parser_err_node_content(pm_parser_t *parser, const pm_node_t *node, pm_diagnostic_id_t diag_id) {
    pm_parser_err_content(parser, PM_NODE_START(node), PM_NODE_LENGTH(node), diag_id);
}

/**
 * Append a warning to the list of warnings on the parser.
 */
static PRISM_INLINE void
pm_parser_warn(pm_parser_t *parser, uint32_t start, uint32_t length, pm_diagnostic_id_t diag_id) {
    pm_diagnostic_list_append(&parser->metadata_arena, &parser->warning_list, start, length, diag_id);
}

/**
 * Append a warning to the list of warnings on the parser using the location of
 * the given token.
 */
static PRISM_INLINE void
pm_parser_warn_token(pm_parser_t *parser, const pm_token_t *token, pm_diagnostic_id_t diag_id) {
    pm_parser_warn(parser, PM_TOKEN_START(parser, token), PM_TOKEN_LENGTH(token), diag_id);
}

/**
 * Append a warning to the list of warnings on the parser using the location of
 * the given node.
 */
static PRISM_INLINE void
pm_parser_warn_node(pm_parser_t *parser, const pm_node_t *node, pm_diagnostic_id_t diag_id) {
    pm_parser_warn(parser, PM_NODE_START(node), PM_NODE_LENGTH(node), diag_id);
}

/* Use the contents of a token as the warning argument. */
static void
pm_parser_warn_token_content(pm_parser_t *parser, const pm_token_t *token, pm_diagnostic_id_t diag_id) {
    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_TOKEN_START(parser, token),
        PM_TOKEN_LENGTH(token),
        diag_id,
        pm_diagnostic_slice(token->start, PM_TOKEN_LENGTH(token))
    );
}

static void
pm_parser_warn_ambiguous_binary_operator(pm_parser_t *parser, const char *interpretation, size_t interpretation_length) {
    uint32_t length = PM_TOKEN_LENGTH(&parser->current);
    pm_diagnostic_list_append_slice_slice(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_TOKEN_START(parser, &parser->current),
        length,
        PM_WARN_AMBIGUOUS_BINARY_OPERATOR,
        (pm_string_t) { .source = parser->current.start, .length = length },
        (pm_string_t) { .source = (const uint8_t *) interpretation, .length = interpretation_length }
    );
}

#define PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser_, interpretation_) \
    pm_parser_warn_ambiguous_binary_operator((parser_), "" interpretation_, sizeof(interpretation_) - 1)

/**
 * Add an error for an expected heredoc terminator. This is a special function
 * only because it grabs its location off of a lex mode instead of a node or a
 * token.
 */
static void
pm_parser_err_heredoc_term(pm_parser_t *parser, const uint8_t *ident_start, size_t ident_length) {
    pm_parser_err_content(parser, U32(ident_start - parser->start), U32(ident_length), PM_ERR_HEREDOC_TERM);
}

/******************************************************************************/
/* Scope-related functions                                                    */
/******************************************************************************/

/**
 * Allocate and initialize a new scope. Push it onto the scope stack.
 */
static void
pm_parser_scope_push(pm_parser_t *parser, bool closed) {
    pm_scope_t *previous = parser->current_scope;
    pm_scope_t *scope = parser->free_scopes;

    if (scope != NULL) {
        parser->free_scopes = scope->previous;
    } else {
        scope = PM_ARENA_ALLOC(&parser->scratch_arena, pm_scope_t);
    }

    uint32_t locals_start = parser->locals_size;

    *scope = (pm_scope_t) {
        .previous = previous,
        .locals_start = locals_start,
        .level = previous == NULL ? 1 : previous->level + 1,
        .floor = (closed || previous == NULL) ? locals_start : previous->floor,
        .parameters = PM_SCOPE_PARAMETERS_NONE,
        .implicit_parameters = { 0 },
        .shareable_constant = previous == NULL ? PM_SCOPE_SHAREABLE_CONSTANT_NONE : previous->shareable_constant,
        .closed = closed
    };

    parser->current_scope = scope;
}

/**
 * Determine if the current scope is at the top level. This means it is either
 * the top-level scope or it is open to the top-level.
 */
static bool
pm_parser_scope_toplevel_p(pm_parser_t *parser) {
    pm_scope_t *scope = parser->current_scope;

    do {
        if (scope->previous == NULL) return true;
        if (scope->closed) return false;
    } while ((scope = scope->previous) != NULL);

    PRISM_ASSERT(false && "unreachable");
    return true;
}

/**
 * Retrieve the scope at the given depth.
 */
static pm_scope_t *
pm_parser_scope_find(pm_parser_t *parser, uint32_t depth) {
    pm_scope_t *scope = parser->current_scope;

    while (depth-- > 0) {
        PRISM_ASSERT(scope != NULL);
        scope = scope->previous;
    }

    return scope;
}

typedef enum {
    PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS,
    PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT,
    PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL
} pm_scope_forwarding_param_check_result_t;

static pm_scope_forwarding_param_check_result_t
pm_parser_scope_forwarding_param_check(pm_parser_t *parser, const uint8_t mask) {
    pm_scope_t *scope = parser->current_scope;
    bool conflict = false;

    while (scope != NULL) {
        if (scope->parameters & mask) {
            if (scope->closed) {
                if (conflict) {
                    return PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT;
                } else {
                    return PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS;
                }
            }

            conflict = true;
        }

        if (scope->closed) break;
        scope = scope->previous;
    }

    return PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL;
}

static void
pm_parser_scope_forwarding_block_check(pm_parser_t *parser, const pm_token_t * token) {
    switch (pm_parser_scope_forwarding_param_check(parser, PM_SCOPE_PARAMETERS_FORWARDING_BLOCK)) {
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS:
            // Pass.
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_CONFLICT_AMPERSAND);
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_NO_FORWARDING_AMPERSAND);
            break;
    }
}

static void
pm_parser_scope_forwarding_positionals_check(pm_parser_t *parser, const pm_token_t * token) {
    switch (pm_parser_scope_forwarding_param_check(parser, PM_SCOPE_PARAMETERS_FORWARDING_POSITIONALS)) {
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS:
            // Pass.
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_CONFLICT_STAR);
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_NO_FORWARDING_STAR);
            break;
    }
}

static void
pm_parser_scope_forwarding_all_check(pm_parser_t *parser, const pm_token_t *token) {
    switch (pm_parser_scope_forwarding_param_check(parser, PM_SCOPE_PARAMETERS_FORWARDING_ALL)) {
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS:
            // Pass.
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT:
            // This shouldn't happen, because ... is not allowed in the
            // declaration of blocks. If we get here, we assume we already have
            // an error for this.
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_NO_FORWARDING_ELLIPSES);
            break;
    }
}

static void
pm_parser_scope_forwarding_keywords_check(pm_parser_t *parser, const pm_token_t * token) {
    switch (pm_parser_scope_forwarding_param_check(parser, PM_SCOPE_PARAMETERS_FORWARDING_KEYWORDS)) {
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_PASS:
            // Pass.
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_CONFLICT:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_CONFLICT_STAR_STAR);
            break;
        case PM_SCOPE_FORWARDING_PARAM_CHECK_RESULT_FAIL:
            pm_parser_err_token(parser, token, PM_ERR_ARGUMENT_NO_FORWARDING_STAR_STAR);
            break;
    }
}

/**
 * Get the current state of constant shareability.
 */
static PRISM_INLINE pm_shareable_constant_value_t
pm_parser_scope_shareable_constant_get(pm_parser_t *parser) {
    return parser->current_scope->shareable_constant;
}

/**
 * Set the current state of constant shareability. We'll set it on all of the
 * open scopes so that reads are quick.
 */
static void
pm_parser_scope_shareable_constant_set(pm_parser_t *parser, pm_shareable_constant_value_t shareable_constant) {
    pm_scope_t *scope = parser->current_scope;

    do {
        scope->shareable_constant = shareable_constant;
    } while (!scope->closed && (scope = scope->previous) != NULL);
}

/******************************************************************************/
/* Local variable-related functions                                           */
/******************************************************************************/

/**
 * Return the index in the locals stack of the innermost live local with the
 * given name, or 0 if there is none.
 */
static PRISM_INLINE uint32_t
pm_parser_binding(const pm_parser_t *parser, pm_constant_id_t name) {
    if (name >= parser->bindings_capacity) return 0;
    return parser->bindings[name];
}

/**
 * Check if any of the currently visible scopes contain a local variable
 * described by the given constant id. The innermost binding of the name is the
 * one that is visible, as long as no closed scope lies between it and the
 * current scope.
 */
static int
pm_parser_local_depth_constant_id(pm_parser_t *parser, pm_constant_id_t constant_id) {
    uint32_t index = pm_parser_binding(parser, constant_id);
    const pm_scope_t *scope = parser->current_scope;

    /* Every local at or above the floor belongs to a scope that the current
     * scope can see into. The floor is never 0, so this also rejects names
     * that are unbound. */
    if (index < scope->floor) return -1;
    return (int) (scope->level - parser->locals[index].level);
}

/**
 * Grow the bindings to match the capacity of the constant pool. The pool can
 * gain constants at any point while parsing, so this happens whenever a local
 * is declared with a name that is newer than the bindings. The pool resizes
 * before it reaches its capacity, so this leaves a slot for every constant id
 * it has assigned. Constant ids never change once they are assigned, so the
 * existing bindings are copied over as they are, and the new slots start out
 * unbound.
 */
static void
pm_parser_bindings_grow(pm_parser_t *parser) {
    uint32_t capacity = parser->constant_pool.capacity;
    uint32_t *bindings = PM_ARENA_ZALLOC_ARRAY(&parser->scratch_arena, uint32_t, capacity);

    if (parser->bindings_capacity > 0) {
        memcpy(bindings, parser->bindings, parser->bindings_capacity * sizeof(uint32_t));
    }

    parser->bindings = bindings;
    parser->bindings_capacity = capacity;
}

/**
 * Grow the locals stack so that it has room for one more local. Nothing holds
 * a pointer into the stack while a local is being declared, so the stack can
 * move.
 */
static void
pm_parser_locals_grow(pm_parser_t *parser) {
    if (PRISM_UNLIKELY(parser->locals_capacity > UINT32_MAX / 2)) pm_overflow();

    uint32_t capacity = parser->locals_capacity == 0 ? 16 : parser->locals_capacity * 2;
    pm_local_t *locals = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_local_t, capacity);

    if (parser->locals_capacity > 0) {
        memcpy(locals, parser->locals, parser->locals_size * sizeof(pm_local_t));
    }

    parser->locals = locals;
    parser->locals_capacity = capacity;
}

/**
 * Add a new local to the current scope, which hides any local of the same name
 * in an enclosing scope until the current scope is popped. If the current scope
 * already declares the name, then this does nothing.
 *
 * @param parser The parser whose current scope the local is added to.
 * @param name The name of the local.
 * @param start The source location that represents the start of the local. This
 *   is used for the location of the warning in case this local is not read.
 * @param length The length of the source location of the local. This is used
 *   for the location of the warning in case this local is not read.
 * @param reads The initial number of reads for this local. Usually this is set
 *   to 0, but for some locals (like parameters) we want to initialize it with
 *   1 so that we never warn on unused parameters.
 */
static void
pm_locals_write(pm_parser_t *parser, pm_constant_id_t name, uint32_t start, uint32_t length, uint32_t reads) {
    const pm_scope_t *scope = parser->current_scope;
    uint32_t shadowed = pm_parser_binding(parser, name);

    /* The locals of the current scope are at the top of the stack, so if it
     * declares the name then that local is the innermost one. */
    if (shadowed >= scope->locals_start) return;

    if (name >= parser->bindings_capacity) pm_parser_bindings_grow(parser);
    PRISM_ASSERT(name < parser->bindings_capacity);

    if (parser->locals_size >= parser->locals_capacity) pm_parser_locals_grow(parser);

    uint32_t index = parser->locals_size++;

    parser->locals[index] = (pm_local_t) {
        .name = name,
        .location = { .start = start, .length = length },
        .reads = reads,
        .level = scope->level,
        .shadowed = shadowed
    };

    parser->bindings[name] = index;
}

/**
 * Return the local variable that the given name refers to, which must be
 * visible from the current scope. The reads of a local are adjusted while the
 * node that refers to it is being built, before a later declaration can hide
 * it, so the innermost binding of the name is always the local that is meant.
 */
static pm_local_t *
pm_locals_get(const pm_parser_t *parser, pm_constant_id_t name) {
    uint32_t index = pm_parser_binding(parser, name);
    PRISM_ASSERT(index >= parser->current_scope->floor);

    return &parser->locals[index];
}

/**
 * Called when a variable is read in a certain lexical context. Tracks the read
 * by adding to the reads count.
 */
static void
pm_locals_read(const pm_parser_t *parser, pm_constant_id_t name) {
    pm_local_t *local = pm_locals_get(parser, name);
    PRISM_ASSERT(local->reads < UINT32_MAX);

    local->reads++;
}

/**
 * Called when a variable read is transformed into a variable write, because a
 * write operator is found after the variable name.
 */
static void
pm_locals_unread(const pm_parser_t *parser, pm_constant_id_t name) {
    pm_local_t *local = pm_locals_get(parser, name);
    PRISM_ASSERT(local->reads > 0);

    local->reads--;
}

/**
 * Returns the current number of reads for a local variable.
 */
static uint32_t
pm_locals_reads(const pm_parser_t *parser, pm_constant_id_t name) {
    return pm_locals_get(parser, name)->reads;
}

/**
 * Write out the locals of the current scope into the given list of constant
 * ids in the order they were declared. This is used to set the list of locals
 * on the nodes in the tree once we're sure no additional locals will be added
 * to the scope.
 *
 * This function is also responsible for warning when a local variable has been
 * written but not read in certain contexts.
 */
static void
pm_locals_order(pm_parser_t *parser, pm_constant_id_list_t *list, bool toplevel) {
    uint32_t start = parser->current_scope->locals_start;
    pm_constant_id_list_init(parser->arena, list, parser->locals_size - start);

    // We will only warn for unused variables if we're not at the top level, or
    // if we're parsing a file outside of eval or -e.
    bool warn_unused = !toplevel || (!parser->parsing_eval && !PM_PARSER_COMMAND_LINE_OPTION_E(parser));

    for (uint32_t index = start; index < parser->locals_size; index++) {
        pm_local_t *local = &parser->locals[index];
        pm_constant_id_list_insert(list, index - start, local->name);

        if (warn_unused && local->reads == 0 && ((parser->start_line >= 0) || (pm_line_offset_list_line(&parser->line_offsets, local->location.start, parser->start_line) >= 0))) {
            pm_constant_t *constant = pm_constant_pool_id_to_constant(&parser->constant_pool, local->name);

            if (constant->length >= 1 && *constant->start != '_') {
                pm_diagnostic_list_append_slice(
                    &parser->metadata_arena,
                    &parser->warning_list,
                    local->location.start,
                    local->location.length,
                    PM_WARN_UNUSED_LOCAL_VARIABLE,
                    pm_diagnostic_slice(constant->start, constant->length)
                );
            }
        }
    }
}

/******************************************************************************/
/* Node-related functions                                                     */
/******************************************************************************/

/**
 * Retrieve the constant pool id for the given location.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_constant_id_raw(pm_parser_t *parser, const uint8_t *start, const uint8_t *end) {
    /* Fast path: if this is the same token as the last lookup (same pointer
     * range), return the cached result. */
    if (start == parser->constant_cache.start && end == parser->constant_cache.end) {
        return parser->constant_cache.id;
    }

    pm_constant_id_t id = pm_constant_pool_insert_shared(&parser->metadata_arena, &parser->constant_pool, start, (size_t) (end - start));

    parser->constant_cache.start = start;
    parser->constant_cache.end = end;
    parser->constant_cache.id = id;

    return id;
}

/**
 * Retrieve the constant pool id for the given string.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_constant_id_owned(pm_parser_t *parser, uint8_t *start, size_t length) {
    return pm_constant_pool_insert_owned(&parser->metadata_arena, &parser->constant_pool, start, length);
}

/**
 * Retrieve the constant pool id for the given static literal C string.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_constant_id_constant(pm_parser_t *parser, const char *start, size_t length) {
    return pm_constant_pool_insert_constant(&parser->metadata_arena, &parser->constant_pool, (const uint8_t *) start, length);
}

/**
 * Retrieve the constant pool id for the given token.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_constant_id_token(pm_parser_t *parser, const pm_token_t *token) {
    return pm_parser_constant_id_raw(parser, token->start, token->end);
}

/**
 * Return the node to diagnose as a void expression, or NULL if the
 * expression can produce a value. A local write counts as a read only
 * when its value is used.
 */
static pm_node_t *
pm_check_value_expression(pm_parser_t *parser, pm_node_t *node, bool value_used) {
    pm_node_t *void_node = NULL;

    while (node != NULL) {
        switch (PM_NODE_TYPE(node)) {
            case PM_RETURN_NODE:
            case PM_BREAK_NODE:
            case PM_NEXT_NODE:
            case PM_REDO_NODE:
            case PM_RETRY_NODE:
            case PM_MATCH_REQUIRED_NODE:
                return void_node != NULL ? void_node : node;
            case PM_MATCH_PREDICATE_NODE:
                return NULL;
            case PM_BEGIN_NODE: {
                pm_begin_node_t *cast = (pm_begin_node_t *) node;

                if (cast->rescue_clause != NULL) {
                    /* Check the begin/rescue/else value before the ensure body. */
                    node = UP(cast->ensure_clause);
                    pm_node_t *rescue_void = NULL;

                    /* https://bugs.ruby-lang.org/issues/21669 */
                    if (cast->else_clause == NULL || parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
                        rescue_void = pm_check_value_expression(parser, UP(cast->statements), value_used);
                        if (rescue_void == NULL) break;
                    }

                    bool rescue_has_value = false;
                    for (pm_rescue_node_t *rescue_clause = cast->rescue_clause; rescue_clause != NULL; rescue_clause = rescue_clause->subsequent) {
                        pm_node_t *vn = pm_check_value_expression(parser, UP(rescue_clause->statements), value_used);

                        if (vn == NULL) {
                            rescue_has_value = true;
                            break;
                        }
                    }

                    if (rescue_has_value && parser->version >= PM_OPTIONS_VERSION_CRUBY_4_1) break;

                    if (cast->else_clause != NULL) {
                        pm_node_t *vn = pm_check_value_expression(parser, UP(cast->else_clause), value_used);
                        if (vn != NULL) {
                            if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1 && !rescue_has_value) {
                                if (void_node != NULL) return void_node;
                                if (rescue_void != NULL) return rescue_void;
                            }
                            return vn;
                        }
                    } else if (!rescue_has_value && rescue_void != NULL) {
                        return void_node != NULL ? void_node : rescue_void;
                    }
                } else if (cast->ensure_clause != NULL) {
                    pm_node_t *vn = pm_check_value_expression(parser, UP(cast->statements), value_used);
                    if (vn != NULL) return vn;
                    node = UP(cast->ensure_clause);
                } else {
                    node = UP(cast->statements);
                }

                break;
            }
            case PM_RESCUE_MODIFIER_NODE: {
                if (parser->version < PM_OPTIONS_VERSION_CRUBY_3_4) return NULL;

                /* Checking a value can mark a local write as read, so visit
                 * branches in source order. Collect the handlers to avoid
                 * recursing down a left-associated rescue chain. */
                pm_rescue_modifier_node_t *rescue = (pm_rescue_modifier_node_t *) node;
                pm_node_t *body = rescue->expression;
                pm_scratch_node_list_t handlers = { 0 };
                while (PM_NODE_TYPE_P(body, PM_RESCUE_MODIFIER_NODE)) {
                    pm_rescue_modifier_node_t *inner = (pm_rescue_modifier_node_t *) body;
                    pm_scratch_node_list_append(&parser->scratch_arena, &handlers, inner->rescue_expression);
                    body = inner->expression;
                }

                pm_node_t *vn = pm_check_value_expression(parser, body, value_used);
                if (vn == NULL) return NULL;
                if (void_node == NULL) void_node = vn;

                for (size_t index = handlers.size; index > 0; index--) {
                    if (pm_check_value_expression(parser, handlers.nodes[index - 1], value_used) == NULL) return NULL;
                }

                node = rescue->rescue_expression;
                break;
            }
            case PM_CASE_NODE: {
                // https://bugs.ruby-lang.org/issues/21669
                if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
                    return NULL;
                }

                pm_case_node_t *cast = (pm_case_node_t *) node;
                if (cast->else_clause == NULL) return NULL;

                pm_node_t *condition;
                PM_NODE_LIST_FOREACH(&cast->conditions, index, condition) {
                    PRISM_ASSERT(PM_NODE_TYPE_P(condition, PM_WHEN_NODE));

                    pm_when_node_t *cast = (pm_when_node_t *) condition;
                    pm_node_t *vn = pm_check_value_expression(parser, UP(cast->statements), value_used);
                    if (vn == NULL) return NULL;
                    if (void_node == NULL) void_node = vn;
                }

                node = UP(cast->else_clause);
                break;
            }
            case PM_CASE_MATCH_NODE: {
                // https://bugs.ruby-lang.org/issues/21669
                if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
                    return NULL;
                }

                pm_case_match_node_t *cast = (pm_case_match_node_t *) node;
                if (cast->else_clause == NULL) return NULL;

                pm_node_t *condition;
                PM_NODE_LIST_FOREACH(&cast->conditions, index, condition) {
                    PRISM_ASSERT(PM_NODE_TYPE_P(condition, PM_IN_NODE));

                    pm_in_node_t *cast = (pm_in_node_t *) condition;
                    pm_node_t *vn = pm_check_value_expression(parser, UP(cast->statements), value_used);
                    if (vn == NULL) return NULL;
                    if (void_node == NULL) void_node = vn;
                }

                node = UP(cast->else_clause);
                break;
            }
            case PM_ENSURE_NODE: {
                pm_ensure_node_t *cast = (pm_ensure_node_t *) node;
                node = UP(cast->statements);
                break;
            }
            case PM_PARENTHESES_NODE: {
                pm_parentheses_node_t *cast = (pm_parentheses_node_t *) node;
                node = UP(cast->body);
                break;
            }
            case PM_STATEMENTS_NODE: {
                pm_statements_node_t *cast = (pm_statements_node_t *) node;

                /* Since Ruby 4.1, an earlier void statement makes the whole
                 * list void. Only the final statement supplies its value. */
                if (parser->version >= PM_OPTIONS_VERSION_CRUBY_4_1) {
                    for (size_t index = 0; index + 1 < cast->body.size; index++) {
                        pm_node_t *vn = pm_check_value_expression(parser, cast->body.nodes[index], false);
                        if (vn != NULL) return vn;
                    }
                }

                node = cast->body.nodes[cast->body.size - 1];
                break;
            }
            case PM_IF_NODE: {
                pm_if_node_t *cast = (pm_if_node_t *) node;
                if (cast->statements == NULL || cast->subsequent == NULL) {
                    return NULL;
                }
                pm_node_t *vn = pm_check_value_expression(parser, UP(cast->statements), value_used);
                if (vn == NULL) {
                    return NULL;
                }
                if (void_node == NULL) {
                    void_node = vn;
                }
                node = cast->subsequent;
                break;
            }
            case PM_UNLESS_NODE: {
                pm_unless_node_t *cast = (pm_unless_node_t *) node;
                if (cast->statements == NULL || cast->else_clause == NULL) {
                    return NULL;
                }
                pm_node_t *vn = pm_check_value_expression(parser, UP(cast->statements), value_used);
                if (vn == NULL) {
                    return NULL;
                }
                if (void_node == NULL) {
                    void_node = vn;
                }
                node = UP(cast->else_clause);
                break;
            }
            case PM_ELSE_NODE: {
                pm_else_node_t *cast = (pm_else_node_t *) node;
                node = UP(cast->statements);
                break;
            }
            case PM_AND_NODE:
            case PM_OR_NODE:
                // The left operand of an and/or node was already checked for a
                // value when the node was created, so descending into it again
                // would re-report the same void value and, in a chain such as
                // `a && a && ...`, walk the whole left branch on every operator,
                // which is quadratic in the length of the chain.
                return NULL;
            case PM_LOCAL_VARIABLE_WRITE_NODE: {
                pm_local_variable_write_node_t *cast = (pm_local_variable_write_node_t *) node;

                if (value_used) {
                    PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, cast->name) == (int) cast->depth);
                    pm_locals_read(parser, cast->name);
                }
                return NULL;
            }
            default:
                return NULL;
        }
    }

    return NULL;
}

static PRISM_INLINE void
pm_assert_value_expression(pm_parser_t *parser, pm_node_t *node) {
    pm_node_t *void_node = pm_check_value_expression(parser, node, true);
    if (void_node != NULL) {
        pm_parser_err_node(parser, void_node, PM_ERR_VOID_EXPRESSION);
    }
}

/**
 * Warn if the given node is a "void" statement.
 */
static void
pm_void_statement_check(pm_parser_t *parser, const pm_node_t *node) {
    const char *type = NULL;
    size_t length = 0;

    switch (PM_NODE_TYPE(node)) {
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_CLASS_VARIABLE_READ_NODE:
        case PM_GLOBAL_VARIABLE_READ_NODE:
        case PM_INSTANCE_VARIABLE_READ_NODE:
        case PM_IT_LOCAL_VARIABLE_READ_NODE:
        case PM_LOCAL_VARIABLE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            type = "a variable";
            length = 10;
            break;
        case PM_CALL_NODE: {
            const pm_call_node_t *cast = (const pm_call_node_t *) node;
            if (cast->call_operator_loc.length > 0 || cast->message_loc.length == 0) break;

            const pm_constant_t *message = pm_constant_pool_id_to_constant(&parser->constant_pool, cast->name);
            switch (message->length) {
                case 1:
                    switch (message->start[0]) {
                        case '+':
                        case '-':
                        case '*':
                        case '/':
                        case '%':
                        case '|':
                        case '^':
                        case '&':
                        case '>':
                        case '<':
                            type = (const char *) message->start;
                            length = 1;
                            break;
                    }
                    break;
                case 2:
                    switch (message->start[1]) {
                        case '=':
                            if (message->start[0] == '<' || message->start[0] == '>' || message->start[0] == '!' || message->start[0] == '=') {
                                type = (const char *) message->start;
                                length = 2;
                            }
                            break;
                        case '@':
                            if (message->start[0] == '+' || message->start[0] == '-') {
                                type = (const char *) message->start;
                                length = 2;
                            }
                            break;
                        case '*':
                            if (message->start[0] == '*') {
                                type = (const char *) message->start;
                                length = 2;
                            }
                            break;
                    }
                    break;
                case 3:
                    if (pm_memequal(message->start, "<=>", 3)) {
                        type = "<=>";
                        length = 3;
                    }
                    break;
            }

            break;
        }
        case PM_CONSTANT_PATH_NODE:
            type = "::";
            length = 2;
            break;
        case PM_CONSTANT_READ_NODE:
            type = "a constant";
            length = 10;
            break;
        case PM_DEFINED_NODE:
            type = "defined?";
            length = 8;
            break;
        case PM_FALSE_NODE:
            type = "false";
            length = 5;
            break;
        case PM_FLOAT_NODE:
        case PM_IMAGINARY_NODE:
        case PM_INTEGER_NODE:
        case PM_INTERPOLATED_REGULAR_EXPRESSION_NODE:
        case PM_INTERPOLATED_STRING_NODE:
        case PM_RATIONAL_NODE:
        case PM_REGULAR_EXPRESSION_NODE:
        case PM_SOURCE_ENCODING_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_SOURCE_LINE_NODE:
        case PM_STRING_NODE:
        case PM_SYMBOL_NODE:
            type = "a literal";
            length = 9;
            break;
        case PM_NIL_NODE:
            type = "nil";
            length = 3;
            break;
        case PM_RANGE_NODE: {
            const pm_range_node_t *cast = (const pm_range_node_t *) node;

            if (PM_NODE_FLAG_P(cast, PM_RANGE_FLAGS_EXCLUDE_END)) {
                type = "...";
                length = 3;
            } else {
                type = "..";
                length = 2;
            }

            break;
        }
        case PM_SELF_NODE:
            type = "self";
            length = 4;
            break;
        case PM_TRUE_NODE:
            type = "true";
            length = 4;
            break;
        default:
            break;
    }

    if (type != NULL) {
        pm_diagnostic_list_append_slice(
            &parser->metadata_arena,
            &parser->warning_list,
            PM_NODE_START(node),
            PM_NODE_LENGTH(node),
            PM_WARN_VOID_STATEMENT,
            pm_diagnostic_slice(type, length)
        );
    }
}

/**
 * Like pm_void_statement_check, but also looks inside parentheses with a single
 * statement and begin blocks without rescue/else/ensure, matching parse.y.
 */
static void
pm_void_statement_check_unwrap(pm_parser_t *parser, const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_BEGIN_NODE: {
            const pm_begin_node_t *cast = (const pm_begin_node_t *) node;
            if (cast->statements == NULL || cast->rescue_clause != NULL || cast->else_clause != NULL || cast->ensure_clause != NULL) break;

            // The rest of the body was already checked when it was parsed.
            const pm_node_list_t *body = &cast->statements->body;
            pm_void_statement_check_unwrap(parser, body->nodes[body->size - 1]);
            break;
        }
        case PM_PARENTHESES_NODE: {
            const pm_parentheses_node_t *cast = (const pm_parentheses_node_t *) node;
            if (cast->body == NULL || !PM_NODE_TYPE_P(cast->body, PM_STATEMENTS_NODE)) break;

            // Unlike begin, parse.y only looks one level into parentheses, so
            // `((foo))` doesn't warn.
            const pm_statements_node_t *statements = (const pm_statements_node_t *) cast->body;
            if (statements->body.size == 1) pm_void_statement_check(parser, statements->body.nodes[0]);
            break;
        }
        default:
            pm_void_statement_check(parser, node);
            break;
    }
}

/**
 * Warn if any of the statements that are not the last statement in the list are
 * a "void" statement.
 */
static void
pm_void_statements_check(pm_parser_t *parser, const pm_statements_node_t *node, bool last_value) {
    PRISM_ASSERT(node->body.size > 0);
    const size_t size = node->body.size - (last_value ? 1 : 0);
    for (size_t index = 0; index < size; index++) {
        pm_void_statement_check_unwrap(parser, node->body.nodes[index]);
    }
}

/**
 * When we're handling the predicate of a conditional, we need to know our
 * context in order to determine the kind of warning we should deliver to the
 * user.
 */
typedef enum {
    PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL,
    PM_CONDITIONAL_PREDICATE_TYPE_FLIP_FLOP,
    PM_CONDITIONAL_PREDICATE_TYPE_NOT
} pm_conditional_predicate_type_t;

/**
 * Add a warning to the parser if the predicate of a conditional is a literal.
 */
static void
pm_parser_warn_conditional_predicate_literal(pm_parser_t *parser, pm_node_t *node, pm_conditional_predicate_type_t type, pm_diagnostic_id_t diag_id, pm_string_t prefix) {
    pm_string_t context;
    switch (type) {
        case PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL:
            context = PM_STRING_LITERAL("condition");
            break;
        case PM_CONDITIONAL_PREDICATE_TYPE_FLIP_FLOP:
            context = PM_STRING_LITERAL("flip-flop");
            break;
        case PM_CONDITIONAL_PREDICATE_TYPE_NOT:
            return;
        default:
            PRISM_ASSERT(false && "unreachable");
            return;
    }

    pm_diagnostic_list_append_slice_slice(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_NODE_START(node),
        PM_NODE_LENGTH(node),
        diag_id,
        prefix,
        context
    );
}

/**
 * Return true if the value being written within the predicate of a conditional
 * is a literal value.
 */
static bool
pm_conditional_predicate_warn_write_literal_p(const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_ARRAY_NODE: {
            if (PM_NODE_FLAG_P(node, PM_NODE_FLAG_STATIC_LITERAL)) return true;

            const pm_array_node_t *cast = (const pm_array_node_t *) node;
            for (size_t index = 0; index < cast->elements.size; index++) {
                if (!pm_conditional_predicate_warn_write_literal_p(cast->elements.nodes[index])) return false;
            }

            return true;
        }
        case PM_HASH_NODE: {
            if (PM_NODE_FLAG_P(node, PM_NODE_FLAG_STATIC_LITERAL)) return true;

            const pm_hash_node_t *cast = (const pm_hash_node_t *) node;
            for (size_t index = 0; index < cast->elements.size; index++) {
                const pm_node_t *element = cast->elements.nodes[index];
                if (!PM_NODE_TYPE_P(element, PM_ASSOC_NODE)) return false;

                const pm_assoc_node_t *assoc = (const pm_assoc_node_t *) element;
                if (!pm_conditional_predicate_warn_write_literal_p(assoc->key) || !pm_conditional_predicate_warn_write_literal_p(assoc->value)) return false;
            }

            return true;
        }
        case PM_FALSE_NODE:
        case PM_FLOAT_NODE:
        case PM_IMAGINARY_NODE:
        case PM_INTEGER_NODE:
        case PM_NIL_NODE:
        case PM_RATIONAL_NODE:
        case PM_REGULAR_EXPRESSION_NODE:
        case PM_SOURCE_ENCODING_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_SOURCE_LINE_NODE:
        case PM_STRING_NODE:
        case PM_SYMBOL_NODE:
        case PM_TRUE_NODE:
            return true;
        default:
            return false;
    }
}

/**
 * Add a warning to the parser if the value that is being written inside of a
 * predicate to a conditional is a literal.
 */
static PRISM_INLINE void
pm_conditional_predicate_warn_write_literal(pm_parser_t *parser, const pm_node_t *node) {
    if (pm_conditional_predicate_warn_write_literal_p(node)) {
        pm_parser_warn_node(parser, node, parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 ? PM_WARN_EQUAL_IN_CONDITIONAL_3_3 : PM_WARN_EQUAL_IN_CONDITIONAL);
    }
}

/* Return the statements of a group whose last expression supplies the predicate. */
static const pm_statements_node_t *
pm_conditional_predicate_statements(const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_PARENTHESES_NODE: {
            const pm_node_t *body = ((const pm_parentheses_node_t *) node)->body;
            if (body != NULL && PM_NODE_TYPE_P(body, PM_STATEMENTS_NODE)) return (const pm_statements_node_t *) body;
            break;
        }
        case PM_BEGIN_NODE: {
            const pm_begin_node_t *cast = (const pm_begin_node_t *) node;
            if (cast->rescue_clause == NULL && cast->else_clause == NULL && cast->ensure_clause == NULL) return cast->statements;
            break;
        }
        default:
            break;
    }
    return NULL;
}

/**
 * The predicate of conditional nodes can change what would otherwise be regular
 * nodes into specialized nodes. For example:
 *
 * if foo .. bar         => RangeNode becomes FlipFlopNode
 * if foo and bar .. baz => RangeNode becomes FlipFlopNode
 * if /foo/              => RegularExpressionNode becomes MatchLastLineNode
 * if /foo #{bar}/       => InterpolatedRegularExpressionNode becomes InterpolatedMatchLastLineNode
 *
 * We also want to warn the user if they're using a static literal as a
 * predicate or writing a static literal as the predicate.
 */
static void
pm_conditional_predicate(pm_parser_t *parser, pm_node_t *predicate, pm_conditional_predicate_type_t type) {
    pm_node_t *node = predicate;
    bool allow_flip_flop = true;
    const pm_statements_node_t *statements;

    while ((statements = pm_conditional_predicate_statements(node)) != NULL) {
        /* A direct range becomes a flip-flop only when it is the sole
         * expression in every enclosing group. Logical operands start fresh. */
        if (!pm_statements_node_single_expression_p(statements)) allow_flip_flop = false;
        node = statements->body.nodes[statements->body.size - 1];
    }

    switch (PM_NODE_TYPE(node)) {
        case PM_AND_NODE: {
            pm_and_node_t *cast = (pm_and_node_t *) node;
            pm_conditional_predicate(parser, cast->left, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);
            pm_conditional_predicate(parser, cast->right, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);
            break;
        }
        case PM_OR_NODE: {
            pm_or_node_t *cast = (pm_or_node_t *) node;
            pm_conditional_predicate(parser, cast->left, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);
            pm_conditional_predicate(parser, cast->right, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);
            break;
        }
        case PM_RANGE_NODE: {
            if (!allow_flip_flop) break;
            pm_range_node_t *cast = (pm_range_node_t *) node;

            if (cast->left != NULL) pm_conditional_predicate(parser, cast->left, PM_CONDITIONAL_PREDICATE_TYPE_FLIP_FLOP);
            if (cast->right != NULL) pm_conditional_predicate(parser, cast->right, PM_CONDITIONAL_PREDICATE_TYPE_FLIP_FLOP);

            // Here we change the range node into a flip flop node. We can do
            // this since the nodes are exactly the same except for the type.
            // We're only asserting against the size when we should probably
            // assert against the entire layout, but we'll assume tests will
            // catch this.
            PRISM_ASSERT(sizeof(pm_range_node_t) == sizeof(pm_flip_flop_node_t));
            node->type = PM_FLIP_FLOP_NODE;

            break;
        }
        case PM_REGULAR_EXPRESSION_NODE:
            // Here we change the regular expression node into a match last line
            // node. We can do this since the nodes are exactly the same except
            // for the type.
            PRISM_ASSERT(sizeof(pm_regular_expression_node_t) == sizeof(pm_match_last_line_node_t));
            node->type = PM_MATCH_LAST_LINE_NODE;

            if (!PM_PARSER_COMMAND_LINE_OPTION_E(parser)) {
                pm_parser_warn_conditional_predicate_literal(parser, node, type, PM_WARN_LITERAL_IN_CONDITION_DEFAULT, PM_STRING_LITERAL("regex "));
            }

            break;
        case PM_INTERPOLATED_REGULAR_EXPRESSION_NODE:
            // Here we change the interpolated regular expression node into an
            // interpolated match last line node. We can do this since the nodes
            // are exactly the same except for the type.
            PRISM_ASSERT(sizeof(pm_interpolated_regular_expression_node_t) == sizeof(pm_interpolated_match_last_line_node_t));
            node->type = PM_INTERPOLATED_MATCH_LAST_LINE_NODE;

            if (!PM_PARSER_COMMAND_LINE_OPTION_E(parser)) {
                pm_parser_warn_conditional_predicate_literal(parser, node, type, PM_WARN_LITERAL_IN_CONDITION_VERBOSE, PM_STRING_LITERAL("regex "));
            }

            break;
        case PM_STRING_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_INTERPOLATED_STRING_NODE:
            pm_parser_warn_conditional_predicate_literal(parser, node, type, PM_WARN_LITERAL_IN_CONDITION_DEFAULT, PM_STRING_LITERAL("string "));
            break;
        case PM_SYMBOL_NODE:
        case PM_INTERPOLATED_SYMBOL_NODE:
            pm_parser_warn_conditional_predicate_literal(parser, node, type, PM_WARN_LITERAL_IN_CONDITION_VERBOSE, PM_STRING_LITERAL("symbol "));
            break;
        case PM_INTEGER_NODE:
            /* Only a bare integer endpoint is compared with the line number. */
            if (type == PM_CONDITIONAL_PREDICATE_TYPE_FLIP_FLOP && node == predicate) {
                if (!PM_PARSER_COMMAND_LINE_OPTION_E(parser)) {
                    pm_parser_warn_node(parser, node, PM_WARN_INTEGER_IN_FLIP_FLOP);
                }
                break;
            }
            PRISM_FALLTHROUGH
        case PM_SOURCE_LINE_NODE:
        case PM_SOURCE_ENCODING_NODE:
        case PM_FLOAT_NODE:
        case PM_RATIONAL_NODE:
        case PM_IMAGINARY_NODE:
            pm_parser_warn_conditional_predicate_literal(parser, node, type, PM_WARN_LITERAL_IN_CONDITION_VERBOSE, PM_STRING_EMPTY);
            break;
        case PM_CLASS_VARIABLE_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_class_variable_write_node_t *) node)->value);
            break;
        case PM_CONSTANT_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_constant_write_node_t *) node)->value);
            break;
        case PM_GLOBAL_VARIABLE_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_global_variable_write_node_t *) node)->value);
            break;
        case PM_INSTANCE_VARIABLE_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_instance_variable_write_node_t *) node)->value);
            break;
        case PM_LOCAL_VARIABLE_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_local_variable_write_node_t *) node)->value);
            break;
        case PM_MULTI_WRITE_NODE:
            pm_conditional_predicate_warn_write_literal(parser, ((pm_multi_write_node_t *) node)->value);
            break;
        default:
            break;
    }
}

enum pm_reduction_kind {
    /* Only the node was recorded. This includes ordinary `arg` productions,
     * statements, and error recovery nodes. */
    PM_REDUCTION_DEFAULT,

    /* A spaced command argument in parentheses, as in `f (expr)`. */
    PM_REDUCTION_PARENTHESIZED_ARGUMENT,

    /* A `command_call`, such as `f x` or `yield x`. A prefix `!` uses this
     * kind to recognize the `! command_call` production. */
    PM_REDUCTION_COMMAND,

    /* A command ending in a brace block, as in `f (x) {}` or `A::B {}`.
     * The same suffix on a block_call receiver is itself a block_call. */
    PM_REDUCTION_BRACE_COMMAND,

    /* A block_call can take a call operator, as in `f x do end.tail`. */
    PM_REDUCTION_BLOCK_CALL,

    /* A call operator follows a command with a misplaced brace block, as in
     * `f 1 {}.tail`. The receiver's recovery continues through the chain. */
    PM_REDUCTION_ERROR_RECOVERY_BLOCK_CALL,

    /* A command_asgn is a single-target write with a command_rhs, as in
     * `x = f 1`, or an endless method with an endless_command body. */
    PM_REDUCTION_COMMAND_ASSIGNMENT,

    /* A return, break, or next command with call_args. A trailing operator
     * can still take the jump as a void operand during error recovery. */
    PM_REDUCTION_JUMP,

    /* An `expr` built by keyword `and` or `or`, `not expr`, `! command_call`,
     * or an infix pattern match (`in` or `=>`). Promoting an `arg` or a
     * `command_call` to `expr` preserves its existing kind. */
    PM_REDUCTION_EXPRESSION,

    /* A statement such as alias, undef, END, a multiple assignment, or a
     * statement modifier. Only a statement modifier can follow it. */
    PM_REDUCTION_STATEMENT
};

typedef uint32_t pm_reduction_kind_t;

/* The result of a prefix or infix reduction in the Pratt parser. */
typedef struct {
    pm_node_t *node;
    pm_reduction_kind_t kind;
} pm_reduction_t;

#define PM_REDUCTION_KIND(reduction_) ((enum pm_reduction_kind) (reduction_).kind)

/**
 * This is a special out parameter to the parse_arguments_list function that
 * includes opening and closing parentheses in addition to the arguments since
 * it's so common. It is handy to use when passing argument information to one
 * of the call node creation functions.
 */
typedef struct {
    /** The optional location of the opening parenthesis or bracket. */
    pm_location_t opening_loc;

    /** The open list of arguments while they are being parsed. */
    pm_node_list_t list;

    /** The location covering the arguments in list. */
    pm_location_t list_loc;

    /** The flags of the arguments node that depend on the arguments in list. */
    pm_node_flags_t list_flags;

    /** The optional location of the closing parenthesis or bracket. */
    pm_location_t closing_loc;

    /** The optional block attached to the call. */
    pm_node_t *block;

    /** The flag indicating whether this arguments list has forwarding argument. */
    bool has_forwarding;

    /** The call form determined by the arguments and any attached block. */
    enum pm_reduction_kind kind;
} pm_arguments_t;

/**
 * Retrieve the end location of a `pm_arguments_t` object.
 */
static PRISM_INLINE const pm_location_t *
pm_arguments_end(pm_arguments_t *arguments) {
    if (arguments->block != NULL) {
        uint32_t end = PM_NODE_END(arguments->block);

        if (arguments->closing_loc.length > 0) {
            uint32_t arguments_end = PM_LOCATION_END(&arguments->closing_loc);
            if (arguments_end > end) {
                return &arguments->closing_loc;
            }
        }
        return &arguments->block->location;
    }
    if (arguments->closing_loc.length > 0) {
        return &arguments->closing_loc;
    }
    if (arguments->list.size > 0) {
        return &arguments->list_loc;
    }
    if (arguments->opening_loc.length > 0) {
        return &arguments->opening_loc;
    }
    return NULL;
}

/**
 * Check that we're not about to attempt to attach a brace block to a call that
 * has arguments without parentheses.
 */
static void
pm_arguments_validate_block(pm_parser_t *parser, pm_arguments_t *arguments, pm_block_node_t *block) {
    // First, check that we have arguments and that we don't have a closing
    // location for them.
    if (arguments->list.size == 0 || arguments->closing_loc.length > 0) {
        return;
    }

    // Next, check that we don't have a single parentheses argument. This would
    // look like:
    //
    //     foo (1) {}
    //
    // In this case, it's actually okay for the block to be attached to the
    // call, even though it looks like it's attached to the argument.
    if (arguments->list.size == 1 && PM_NODE_TYPE_P(pm_node_list_open_last(&arguments->list), PM_PARENTHESES_NODE)) {
        return;
    }

    // If we didn't hit a case before this check, then at this point we need to
    // add a syntax error.
    pm_parser_err_node(parser, UP(block), PM_ERR_ARGUMENT_UNEXPECTED_BLOCK);
}

/******************************************************************************/
/* Basic character checks                                                     */
/******************************************************************************/

/**
 * This function is used extremely frequently to lex all of the identifiers in a
 * source file, so it's important that it be as fast as possible. Every encoding
 * that prism supports is ASCII-compatible, so a byte below 0x80 is the same
 * character in all of them and is checked against the Unicode table. Only the
 * bytes above it go through the parser's encoding, and only when the encoding
 * has changed; otherwise they use the UTF-8 functions directly.
 */
static PRISM_INLINE size_t
char_is_identifier_start(const pm_parser_t *parser, const uint8_t *b, ptrdiff_t n) {
    if (n <= 0) return 0;

    if (parser->encoding_changed && *b >= 0x80) {
        return pm_encoding_char_width(parser->encoding, b, n);
    } else if (*b < 0x80) {
        return pm_encoding_ascii_alpha_p(*b) || (*b == '_');
    } else {
        return pm_encoding_utf_8_char_width(b, n);
    }
}

/**
 * Similar to char_is_identifier but this function assumes that the encoding
 * has not been changed, or that the byte is below 0x80 and so is the same
 * character in every encoding.
 */
static PRISM_INLINE size_t
char_is_identifier_utf8(const uint8_t *b, ptrdiff_t n) {
    if (n <= 0) {
        return 0;
    } else if (*b < 0x80) {
        return (*b == '_') || pm_encoding_ascii_alnum_p(*b);
    } else {
        return pm_encoding_utf_8_char_width(b, n);
    }
}

/**
 * Scan forward through ASCII identifier characters (a-z, A-Z, 0-9, _) using
 * wide operations. Returns the number of leading ASCII identifier bytes.
 * Callers must handle any remaining bytes (short tail or non-ASCII/UTF-8)
 * with a byte-at-a-time loop.
 *
 * Up to three optimized implementations are selected at compile time, with a
 * no-op fallback for unsupported platforms:
 *   1. NEON — processes 16 bytes per iteration on aarch64.
 *   2. SSE2 — processes 16 bytes per iteration on x86-64.
 *   3. SWAR — little-endian fallback, processes 8 bytes per iteration.
 */

#if defined(PRISM_HAS_NEON)
#include <arm_neon.h>

static PRISM_INLINE size_t
scan_identifier_ascii(const uint8_t *start, const uint8_t *end) {
    const uint8_t *cursor = start;

    // Nibble-based lookup tables for classifying [a-zA-Z0-9_].
    // Each high nibble is assigned a unique bit; the low nibble table
    // contains the OR of bits for all high nibbles that have an
    // identifier character at that low nibble position. A byte is an
    // identifier character iff (low_lut[lo] & high_lut[hi]) != 0.
    static const uint8_t low_lut_data[16] = {
        0x15, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F, 0x1F,
        0x1F, 0x1F, 0x1E, 0x0A, 0x0A, 0x0A, 0x0A, 0x0E
    };
    static const uint8_t high_lut_data[16] = {
        0x00, 0x00, 0x00, 0x01, 0x02, 0x04, 0x08, 0x10,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    const uint8x16_t low_lut = vld1q_u8(low_lut_data);
    const uint8x16_t high_lut = vld1q_u8(high_lut_data);
    const uint8x16_t mask_0f = vdupq_n_u8(0x0F);

    while (end - cursor >= 16) {
        uint8x16_t v = vld1q_u8(cursor);

        uint8x16_t lo_class = vqtbl1q_u8(low_lut, vandq_u8(v, mask_0f));
        uint8x16_t hi_class = vqtbl1q_u8(high_lut, vshrq_n_u8(v, 4));
        uint8x16_t ident = vandq_u8(lo_class, hi_class);

        // Fast check: if the per-byte minimum is nonzero, every byte matched.
        if (vminvq_u8(ident) != 0) {
            cursor += 16;
            continue;
        }

        // Find the first non-identifier byte (zero in ident).
        uint8x16_t is_zero = vceqq_u8(ident, vdupq_n_u8(0));
        uint64_t lo = vgetq_lane_u64(vreinterpretq_u64_u8(is_zero), 0);

        if (lo != 0) {
            cursor += pm_ctzll(lo) / 8;
        } else {
            uint64_t hi = vgetq_lane_u64(vreinterpretq_u64_u8(is_zero), 1);
            cursor += 8 + pm_ctzll(hi) / 8;
        }

        return (size_t) (cursor - start);
    }

    return (size_t) (cursor - start);
}

#elif defined(PRISM_HAS_SSE2)
#include <emmintrin.h>

static PRISM_INLINE size_t
scan_identifier_ascii(const uint8_t *start, const uint8_t *end) {
    const uint8_t *cursor = start;

    while (end - cursor >= 16) {
        __m128i v = _mm_loadu_si128((const __m128i *) cursor);
        __m128i zero = _mm_setzero_si128();

        // Unsigned range check via saturating subtraction:
        //   byte >= lo  ⟺  saturate(lo - byte) == 0
        //   byte <= hi  ⟺  saturate(byte - hi) == 0

        // Fold case: OR with 0x20 maps A-Z to a-z.
        __m128i lowered = _mm_or_si128(v, _mm_set1_epi8(0x20));
        __m128i letter = _mm_and_si128(
            _mm_cmpeq_epi8(_mm_subs_epu8(_mm_set1_epi8(0x61), lowered), zero),
            _mm_cmpeq_epi8(_mm_subs_epu8(lowered, _mm_set1_epi8(0x7A)), zero));

        __m128i digit = _mm_and_si128(
            _mm_cmpeq_epi8(_mm_subs_epu8(_mm_set1_epi8(0x30), v), zero),
            _mm_cmpeq_epi8(_mm_subs_epu8(v, _mm_set1_epi8(0x39)), zero));

        __m128i underscore = _mm_cmpeq_epi8(v, _mm_set1_epi8(0x5F));

        __m128i ident = _mm_or_si128(_mm_or_si128(letter, digit), underscore);
        int mask = _mm_movemask_epi8(ident);

        if (mask == 0xFFFF) {
            cursor += 16;
            continue;
        }

        cursor += pm_ctzll((uint64_t) (~mask & 0xFFFF));
        return (size_t) (cursor - start);
    }

    return (size_t) (cursor - start);
}

// The SWAR path uses pm_ctzll to find the first non-matching byte within a
// word, which only yields the correct byte index on little-endian targets.
// We gate on a positive little-endian check so that unknown-endianness
// platforms safely fall through to the no-op fallback.
#elif defined(PRISM_HAS_SWAR)

/**
 * Portable SWAR fallback — processes 8 bytes per iteration.
 *
 * The byte-wise range checks avoid cross-byte borrows by pre-setting the high
 * bit of each byte before subtraction: (byte | 0x80) - lo has a minimum value
 * of 0x80 - 0x7F = 1, so underflow (and thus a borrow into the next byte) is
 * impossible. The result has bit 7 set if and only if byte >= lo. The same
 * reasoning applies to the upper-bound direction.
 */
static PRISM_INLINE size_t
scan_identifier_ascii(const uint8_t *start, const uint8_t *end) {
    static const uint64_t ones = 0x0101010101010101ULL;
    static const uint64_t highs = 0x8080808080808080ULL;
    const uint8_t *cursor = start;

    while (end - cursor >= 8) {
        uint64_t word;
        memcpy(&word, cursor, 8);

        // Bail on any non-ASCII byte.
        if (word & highs) break;

        uint64_t digit = ((word | highs) - ones * 0x30) & ((ones * 0x39 | highs) - word) & highs;

        // Fold upper- and lowercase together by forcing bit 5 (OR 0x20),
        // then check the lowercase range once. A-Z maps to a-z; the
        // only non-letter byte that could alias into [0x61,0x7A] is one
        // whose original value was in [0x41,0x5A] — which is exactly
        // the uppercase letters we want to match.
        uint64_t lowered = word | (ones * 0x20);
        uint64_t letter = ((lowered | highs) - ones * 0x61) & ((ones * 0x7A | highs) - lowered) & highs;

        // Borrow-free SWAR "has zero byte" idiom on (word XOR 0x5F) to find
        // bytes equal to underscore. Adding 0x7F sets bit 7 iff xor_us is in
        // [1, 0x7F]; ORing xor_us covers [0x80, 0xFF]. Subtracting ones would
        // borrow from '_' (xor_us == 0x00) into an adjacent '^' (xor_us == 0x01).
        uint64_t xor_us = word ^ (ones * 0x5F);
        uint64_t underscore = ~((xor_us + ones * 0x7F) | xor_us) & highs;

        uint64_t ident = digit | letter | underscore;

        if (ident == highs) {
            cursor += 8;
            continue;
        }

        // Find the first non-identifier byte. On little-endian the first
        // byte sits in the least-significant position.
        uint64_t not_ident = ~ident & highs;
        cursor += pm_ctzll(not_ident) / 8;
        return (size_t) (cursor - start);
    }

    return (size_t) (cursor - start);
}

#else

// No-op fallback for big-endian or other unsupported platforms.
// The caller's byte-at-a-time loop handles everything.
#define scan_identifier_ascii(start, end) ((size_t) 0)

#endif

/**
 * Like the above, this function is also used extremely frequently to lex all of
 * the identifiers in a source file once the first character has been found. So
 * it's important that it be as fast as possible.
 */
static PRISM_INLINE size_t
char_is_identifier(const pm_parser_t *parser, const uint8_t *b, ptrdiff_t n) {
    if (n <= 0) {
        return 0;
    } else if (parser->encoding_changed && *b >= 0x80) {
        return pm_encoding_char_width(parser->encoding, b, n);
    } else {
        return char_is_identifier_utf8(b, n);
    }
}

// Here we're defining a perfect hash for the characters that are allowed in
// global names. This is used to quickly check the next character after a $ to
// see if it's a valid character for a global name.
#define BIT(c, idx) (((c) / 32 - 1 == idx) ? (1U << ((c) % 32)) : 0)
#define PUNCT(idx) ( \
                BIT('~', idx) | BIT('*', idx) | BIT('$', idx) | BIT('?', idx) | \
                BIT('!', idx) | BIT('@', idx) | BIT('/', idx) | BIT('\\', idx) | \
                BIT(';', idx) | BIT(',', idx) | BIT('.', idx) | BIT('=', idx) | \
                BIT(':', idx) | BIT('<', idx) | BIT('>', idx) | BIT('\"', idx) | \
                BIT('&', idx) | BIT('`', idx) | BIT('\'', idx) | BIT('+', idx) | \
                BIT('0', idx))

const unsigned int pm_global_name_punctuation_hash[(0x7e - 0x20 + 31) / 32] = { PUNCT(0), PUNCT(1), PUNCT(2) };

#undef BIT
#undef PUNCT

static PRISM_INLINE bool
char_is_global_name_punctuation(const uint8_t b) {
    const unsigned int i = (const unsigned int) b;
    if (i <= 0x20 || 0x7e < i) return false;

    return (pm_global_name_punctuation_hash[(i - 0x20) / 32] >> (i % 32)) & 1;
}

static PRISM_INLINE bool
token_is_setter_name(pm_token_t *token) {
    return (
        (token->type == PM_TOKEN_BRACKET_LEFT_RIGHT_EQUAL) ||
        ((token->type == PM_TOKEN_IDENTIFIER) &&
        (token->end - token->start >= 2) &&
        (token->end[-1] == '='))
    );
}

/**
 * Returns true if the given local variable is a keyword.
 */
static bool
pm_local_is_keyword(const char *source, size_t length) {
#define KEYWORD(name) if (pm_memequal(source, name, length)) return true

    switch (length) {
        case 2:
            switch (source[0]) {
                case 'd': KEYWORD("do"); return false;
                case 'i': KEYWORD("if"); KEYWORD("in"); return false;
                case 'o': KEYWORD("or"); return false;
                default: return false;
            }
        case 3:
            switch (source[0]) {
                case 'a': KEYWORD("and"); return false;
                case 'd': KEYWORD("def"); return false;
                case 'e': KEYWORD("end"); return false;
                case 'f': KEYWORD("for"); return false;
                case 'n': KEYWORD("nil"); KEYWORD("not"); return false;
                default: return false;
            }
        case 4:
            switch (source[0]) {
                case 'c': KEYWORD("case"); return false;
                case 'e': KEYWORD("else"); return false;
                case 'n': KEYWORD("next"); return false;
                case 'r': KEYWORD("redo"); return false;
                case 's': KEYWORD("self"); return false;
                case 't': KEYWORD("then");  KEYWORD("true"); return false;
                case 'w': KEYWORD("when"); return false;
                default: return false;
            }
        case 5:
            switch (source[0]) {
                case 'a': KEYWORD("alias"); return false;
                case 'b': KEYWORD("begin"); KEYWORD("break"); return false;
                case 'c': KEYWORD("class"); return false;
                case 'e': KEYWORD("elsif"); return false;
                case 'f': KEYWORD("false"); return false;
                case 'r': KEYWORD("retry"); return false;
                case 's': KEYWORD("super"); return false;
                case 'u': KEYWORD("undef"); KEYWORD("until"); return false;
                case 'w': KEYWORD("while"); return false;
                case 'y': KEYWORD("yield"); return false;
                default: return false;
            }
        case 6:
            switch (source[0]) {
                case 'e': KEYWORD("ensure"); return false;
                case 'm': KEYWORD("module"); return false;
                case 'r': KEYWORD("rescue"); KEYWORD("return"); return false;
                case 'u': KEYWORD("unless"); return false;
                default: return false;
            }
        case 8:
            KEYWORD("__LINE__");
            KEYWORD("__FILE__");
            return false;
        case 12:
            KEYWORD("__ENCODING__");
            return false;
        default:
            return false;
    }

#undef KEYWORD
}

/******************************************************************************/
/* Node flag handling functions                                               */
/******************************************************************************/

/**
 * Set the given flag on the given node.
 */
static PRISM_INLINE void
pm_node_flag_set(pm_node_t *node, pm_node_flags_t flag) {
    node->flags |= flag;
}

/**
 * Remove the given flag from the given node.
 */
static PRISM_INLINE void
pm_node_flag_unset(pm_node_t *node, pm_node_flags_t flag) {
    node->flags &= (pm_node_flags_t) ~flag;
}

/**
 * Mark a literal string as frozen regardless of frozen_string_literal.
 */
static PRISM_INLINE void
pm_node_flag_set_frozen_string(pm_node_t *node) {
    PRISM_ASSERT(PM_NODE_TYPE_P(node, PM_STRING_NODE));
    pm_node_flag_unset(node, PM_STRING_FLAGS_MUTABLE);
    pm_node_flag_set(node, PM_NODE_FLAG_STATIC_LITERAL | PM_STRING_FLAGS_FROZEN);
}

/**
 * Set the repeated parameter flag on the given node.
 */
static PRISM_INLINE void
pm_node_flag_set_repeated_parameter(pm_node_t *node) {
    PRISM_ASSERT(PM_NODE_TYPE(node) == PM_BLOCK_LOCAL_VARIABLE_NODE ||
            PM_NODE_TYPE(node) == PM_BLOCK_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_KEYWORD_REST_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_OPTIONAL_KEYWORD_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_OPTIONAL_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_REQUIRED_KEYWORD_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_REQUIRED_PARAMETER_NODE ||
            PM_NODE_TYPE(node) == PM_REST_PARAMETER_NODE);

    pm_node_flag_set(node, PM_PARAMETER_FLAGS_REPEATED_PARAMETER);
}

/******************************************************************************/
/* Node creation functions                                                    */
/******************************************************************************/

/**
 * When you have an encoding flag on a regular expression, it takes precedence
 * over all of the previously set encoding flags. So we need to mask off any
 * previously set encoding flags before setting the new one.
 */
#define PM_REGULAR_EXPRESSION_ENCODING_MASK ~(PM_REGULAR_EXPRESSION_FLAGS_EUC_JP | PM_REGULAR_EXPRESSION_FLAGS_ASCII_8BIT | PM_REGULAR_EXPRESSION_FLAGS_WINDOWS_31J | PM_REGULAR_EXPRESSION_FLAGS_UTF_8)

/**
 * Parse out the options for a regular expression.
 */
static PRISM_INLINE pm_node_flags_t
pm_regular_expression_flags_create(pm_parser_t *parser, const pm_token_t *closing) {
    pm_node_flags_t flags = 0;

    if (closing->type == PM_TOKEN_REGEXP_END) {
        pm_buffer_t unknown_flags = { 0 };

        // The closing delimiter is normally a single byte, so the options
        // follow it. A `\r\n` newline delimiter is two bytes, however, so we
        // skip past it to avoid misreading the trailing `\n` as an option.
        const uint8_t *flag = closing->start + 1;
        if ((closing->end - closing->start) >= 2 && closing->start[0] == '\r' && closing->start[1] == '\n') {
            flag++;
        }

        for (; flag < closing->end; flag++) {
            switch (*flag) {
                case 'i': flags |= PM_REGULAR_EXPRESSION_FLAGS_IGNORE_CASE; break;
                case 'm': flags |= PM_REGULAR_EXPRESSION_FLAGS_MULTI_LINE; break;
                case 'x': flags |= PM_REGULAR_EXPRESSION_FLAGS_EXTENDED; break;
                case 'o': flags |= PM_REGULAR_EXPRESSION_FLAGS_ONCE; break;

                case 'e': flags = (pm_node_flags_t) (((pm_node_flags_t) (flags & PM_REGULAR_EXPRESSION_ENCODING_MASK)) | PM_REGULAR_EXPRESSION_FLAGS_EUC_JP); break;
                case 'n': flags = (pm_node_flags_t) (((pm_node_flags_t) (flags & PM_REGULAR_EXPRESSION_ENCODING_MASK)) | PM_REGULAR_EXPRESSION_FLAGS_ASCII_8BIT); break;
                case 's': flags = (pm_node_flags_t) (((pm_node_flags_t) (flags & PM_REGULAR_EXPRESSION_ENCODING_MASK)) | PM_REGULAR_EXPRESSION_FLAGS_WINDOWS_31J); break;
                case 'u': flags = (pm_node_flags_t) (((pm_node_flags_t) (flags & PM_REGULAR_EXPRESSION_ENCODING_MASK)) | PM_REGULAR_EXPRESSION_FLAGS_UTF_8); break;

                default: pm_buffer_append_byte(&unknown_flags, *flag);
            }
        }

        size_t unknown_flags_length = pm_buffer_length(&unknown_flags);
        if (unknown_flags_length != 0) {
            pm_string_t word;
            if (unknown_flags_length == 1) {
                word.source = (const uint8_t *) "option";
                word.length = 6;
            } else {
                word.source = (const uint8_t *) "options";
                word.length = 7;
            }

            pm_diagnostic_list_append_slice_slice(
                &parser->metadata_arena,
                &parser->error_list,
                PM_TOKEN_START(parser, &parser->previous),
                PM_TOKEN_LENGTH(&parser->previous),
                PM_ERR_REGEXP_UNKNOWN_OPTIONS,
                word,
                pm_diagnostic_slice(pm_buffer_value(&unknown_flags), unknown_flags_length)
            );
        }
        pm_buffer_cleanup(&unknown_flags);
    }

    return flags;
}

#undef PM_REGULAR_EXPRESSION_ENCODING_MASK

static pm_statements_node_t *
pm_statements_node_single_create(pm_parser_t *parser, pm_node_t *statement, bool newline);

static size_t
pm_statements_node_body_length(pm_statements_node_t *node);

/**
 * Allocate a new ErrorRecoveryNode node with no unexpected child.
 */
static pm_error_recovery_node_t *
pm_error_recovery_node_create(pm_parser_t *parser, uint32_t start, uint32_t length) {
    return pm_error_recovery_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = start, .length = length }),
        NULL
    );
}

/**
 * Allocate a new ErrorRecoveryNode node wrapping an unexpected child node.
 */
static pm_error_recovery_node_t *
pm_error_recovery_node_create_unexpected(pm_parser_t *parser, pm_node_t *unexpected) {
    return pm_error_recovery_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        unexpected->location,
        unexpected
    );
}

/* A list can continue after consuming an unexpected element. */
static bool
pm_error_recovery_node_missing_p(const pm_node_t *node) {
    return PM_NODE_TYPE_P(node, PM_ERROR_RECOVERY_NODE) && ((const pm_error_recovery_node_t *) node)->unexpected == NULL;
}

/**
 * Allocate and initialize a new AliasGlobalVariableNode node.
 */
static pm_alias_global_variable_node_t *
pm_alias_global_variable_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_t *new_name, pm_node_t *old_name) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_ALIAS);

    return pm_alias_global_variable_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, old_name),
        new_name,
        old_name,
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate and initialize a new AliasMethodNode node.
 */
static pm_alias_method_node_t *
pm_alias_method_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_t *new_name, pm_node_t *old_name) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_ALIAS);

    return pm_alias_method_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, old_name),
        new_name,
        old_name,
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate a new AlternationPatternNode node.
 */
static pm_alternation_pattern_node_t *
pm_alternation_pattern_node_create(pm_parser_t *parser, pm_node_t *left, pm_node_t *right, const pm_token_t *operator) {
    return pm_alternation_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(left, right),
        left,
        right,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new and node.
 */
static pm_and_node_t *
pm_and_node_create(pm_parser_t *parser, pm_node_t *left, const pm_token_t *operator, pm_node_t *right) {
    pm_assert_value_expression(parser, left);

    return pm_and_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(left, right),
        left,
        right,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new ArgumentsNode node from the arguments that have
 * been parsed, or return NULL if there are none. The node that takes the
 * arguments calls this when it is created.
 */
static pm_arguments_node_t *
pm_arguments_node_create(pm_parser_t *parser, pm_arguments_t *arguments) {
    if (arguments->list.size == 0) return NULL;
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &arguments->list);

    return pm_arguments_node_new(
        parser->arena,
        ++parser->node_id,
        arguments->list_flags,
        arguments->list_loc,
        arguments->list
    );
}

/**
 * Update the flags of an ArgumentsNode node for a new argument.
 */
static void
pm_arguments_flags_update(pm_node_flags_t *flags, const pm_node_t *argument) {
    if (PM_NODE_TYPE_P(argument, PM_SPLAT_NODE)) {
        if (*flags & PM_ARGUMENTS_NODE_FLAGS_CONTAINS_SPLAT) {
            *flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_MULTIPLE_SPLATS;
        } else {
            *flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_SPLAT;
        }
    }
}

/**
 * Allocate and initialize a new ArgumentsNode node holding a single argument.
 */
static pm_arguments_node_t *
pm_arguments_node_single_create(pm_parser_t *parser, pm_node_t *argument) {
    pm_node_flags_t flags = 0;
    pm_arguments_flags_update(&flags, argument);

    return pm_arguments_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_NODE(argument),
        pm_node_list_single(parser->arena, argument)
    );
}

/**
 * Append an argument that is found after the rest of the arguments have been
 * parsed, creating the ArgumentsNode node if there is not one yet.
 */
static pm_arguments_node_t *
pm_arguments_node_extend(pm_parser_t *parser, pm_arguments_node_t *node, pm_node_t *argument) {
    if (node == NULL) return pm_arguments_node_single_create(parser, argument);

    if (PM_NODE_END(node) < PM_NODE_END(argument)) {
        PM_NODE_LENGTH_SET_NODE(node, argument);
    }

    pm_arguments_flags_update(&node->base.flags, argument);
    pm_node_list_append(parser->arena, &node->arguments, argument);
    return node;
}

/**
 * The elements of an ArrayNode node that is still being parsed. Its flags are
 * worked out as each element is appended, while the element is still in cache,
 * and they are kept so that a zeroed value is an empty array.
 */
typedef struct {
    /** The open list of elements. */
    pm_node_list_t nodes;

    /**
     * Whether any element keeps the array from being a static literal. Nested
     * arrays, hashes, and ranges never count as static literals here.
     */
    bool dynamic;

    /** Whether any element is a splat. */
    bool contains_splat;
} pm_array_elements_t;

/* Whether this entry can be shared when a literal array or hash is copied. */
static bool
pm_static_literal_element_p(const pm_parser_t *parser, const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_ARRAY_NODE:
        case PM_ASSOC_NODE:
        case PM_HASH_NODE:
        case PM_RANGE_NODE:
        case PM_FLIP_FLOP_NODE:
        case PM_MATCH_LAST_LINE_NODE:
        case PM_INTERPOLATED_MATCH_LAST_LINE_NODE:
            return false;
        case PM_INTERPOLATED_STRING_NODE:
            return PM_NODE_FLAG_P(node, PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT) &&
                parser->frozen_string_literal == PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED;
        case PM_INTERPOLATED_SYMBOL_NODE:
            if (PM_NODE_FLAG_P(node, PM_INTERPOLATED_SYMBOL_NODE_FLAGS_CONTAINS_INTERPOLATION)) return false;
            break;
        case PM_INTERPOLATED_REGULAR_EXPRESSION_NODE:
            if (PM_NODE_FLAG_P(node, PM_REGULAR_EXPRESSION_FLAGS_CONTAINS_INTERPOLATION)) return false;
            break;
        default:
            break;
    }

    return PM_NODE_FLAG_P(node, PM_NODE_FLAG_STATIC_LITERAL);
}

/**
 * Append an element to the elements of an ArrayNode node that is still being
 * parsed.
 */
static PRISM_INLINE void
pm_array_elements_append(pm_parser_t *parser, pm_array_elements_t *elements, pm_node_t *element) {
    if (!pm_static_literal_element_p(parser, element)) {
        elements->dynamic = true;
    }

    if (PM_NODE_TYPE_P(element, PM_SPLAT_NODE)) {
        elements->contains_splat = true;
    }

    pm_node_list_open_append(&parser->node_chunks, &elements->nodes, element);
}

/**
 * Allocate and initialize a new ArrayNode node from its elements.
 */
static pm_array_node_t *
pm_array_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_array_elements_t *elements, const pm_token_t *closing) {
    PRISM_ASSERT(closing == NULL || closing->type == PM_TOKEN_BRACKET_RIGHT || closing->type == PM_TOKEN_STRING_END || closing->type == 0);

    pm_node_list_t *nodes = &elements->nodes;
    pm_node_list_finalize(&parser->node_chunks, parser->arena, nodes);

    pm_node_flags_t flags = (pm_node_flags_t) ((elements->dynamic ? 0 : PM_NODE_FLAG_STATIC_LITERAL) | (elements->contains_splat ? PM_ARRAY_NODE_FLAGS_CONTAINS_SPLAT : 0));

    uint32_t start = 0;
    uint32_t end = 0;

    if (opening != NULL) {
        start = PM_TOKEN_START(parser, opening);
        end = PM_TOKEN_END(parser, opening);
    } else if (nodes->size > 0) {
        start = PM_NODE_START(nodes->nodes[0]);
    }

    if (nodes->size > 0) end = PM_NODE_END(nodes->nodes[nodes->size - 1]);
    if (closing != NULL) end = PM_TOKEN_END(parser, closing);

    return pm_array_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_BOUNDS(start, end),
        *nodes,
        NTOK2LOC(parser, opening),
        NTOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new array pattern node. The node list given in the
 * nodes parameter is finalized and guaranteed to have at least two nodes. The
 * first rest splits it into the requireds and the posts, which share its array.
 */
static pm_array_pattern_node_t *
pm_array_pattern_node_node_list_create(pm_parser_t *parser, const pm_node_list_t *nodes) {
    uint32_t rest_index = nodes->size;
    for (uint32_t idx = 0; idx < nodes->size; ++idx) {
        if (PM_NODE_TYPE_P(nodes->nodes[idx], PM_SPLAT_NODE) || PM_NODE_TYPE_P(nodes->nodes[idx], PM_IMPLICIT_REST_NODE)) {
            rest_index = idx;
            break;
        }
    }

    pm_node_t *rest = NULL;
    pm_node_list_t posts = { 0 };

    if (rest_index < nodes->size) {
        rest = nodes->nodes[rest_index];
        posts = pm_node_list_slice(nodes, rest_index + 1, nodes->size - rest_index - 1);
    }

    return pm_array_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(nodes->nodes[0], nodes->nodes[nodes->size - 1]),
        NULL,
        pm_node_list_slice(nodes, 0, rest_index),
        rest,
        posts,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 })
    );
}

/**
 * Allocate and initialize a new array pattern node from a single rest node.
 */
static pm_array_pattern_node_t *
pm_array_pattern_node_rest_create(pm_parser_t *parser, pm_node_t *rest) {
    return pm_array_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODE(rest),
        NULL,
        ((pm_node_list_t) { 0 }),
        rest,
        ((pm_node_list_t) { 0 }),
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 })
    );
}

/**
 * Allocate and initialize a new array pattern node from a constant, opening and
 * closing tokens, and the single required pattern between them, if any.
 */
static pm_array_pattern_node_t *
pm_array_pattern_node_constant_create(pm_parser_t *parser, pm_node_t *constant, const pm_token_t *opening, pm_node_t *inner, const pm_token_t *closing) {
    return pm_array_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODE_TOKEN(parser, constant, closing),
        constant,
        inner == NULL ? ((pm_node_list_t) { 0 }) : pm_node_list_single(parser->arena, inner),
        NULL,
        ((pm_node_list_t) { 0 }),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new array pattern node from opening and closing
 * tokens and the single required pattern between them, if any.
 */
static pm_array_pattern_node_t *
pm_array_pattern_node_bracket_create(pm_parser_t *parser, const pm_token_t *opening, pm_node_t *inner, const pm_token_t *closing) {
    return pm_array_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        NULL,
        inner == NULL ? ((pm_node_list_t) { 0 }) : pm_node_list_single(parser->arena, inner),
        NULL,
        ((pm_node_list_t) { 0 }),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new assoc node.
 */
static pm_assoc_node_t *
pm_assoc_node_create(pm_parser_t *parser, pm_node_t *key, const pm_token_t *operator, pm_node_t *value) {
    uint32_t end;

    if (value != NULL && PM_NODE_END(value) > PM_NODE_END(key)) {
        end = PM_NODE_END(value);
    } else if (operator != NULL) {
        end = PM_TOKEN_END(parser, operator);
    } else {
        end = PM_NODE_END(key);
    }

    // Literal string keys are frozen regardless of frozen_string_literal.
    if (PM_NODE_TYPE_P(key, PM_STRING_NODE)) {
        pm_node_flag_set_frozen_string(key);
    }

    pm_node_flags_t flags = 0;
    bool static_key = PM_NODE_TYPE_P(key, PM_INTERPOLATED_STRING_NODE)
        ? PM_NODE_FLAG_P(key, PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT)
        : pm_static_literal_element_p(parser, key);
    if (value != NULL && static_key && pm_static_literal_element_p(parser, value)) {
        flags = PM_NODE_FLAG_STATIC_LITERAL;
    }

    return pm_assoc_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        ((pm_location_t) { .start = PM_NODE_START(key), .length = U32(end - PM_NODE_START(key)) }),
        key,
        value,
        NTOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new assoc splat node.
 */
static pm_assoc_splat_node_t *
pm_assoc_splat_node_create(pm_parser_t *parser, pm_node_t *value, const pm_token_t *operator) {
    PRISM_ASSERT(operator->type == PM_TOKEN_USTAR_STAR);

    return pm_assoc_splat_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (value == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKEN_NODE(parser, operator, value),
        value,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate a new BackReferenceReadNode node.
 */
static pm_back_reference_read_node_t *
pm_back_reference_read_node_create(pm_parser_t *parser, const pm_token_t *name) {
    PRISM_ASSERT(name->type == PM_TOKEN_BACK_REFERENCE);

    return pm_back_reference_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * Allocate and initialize new a begin node.
 */
static pm_begin_node_t *
pm_begin_node_create(pm_parser_t *parser, const pm_token_t *begin_keyword, pm_statements_node_t *statements) {
    uint32_t start = begin_keyword == NULL ? 0 : PM_TOKEN_START(parser, begin_keyword);
    uint32_t end = statements == NULL ? (begin_keyword == NULL ? 0 : PM_TOKEN_END(parser, begin_keyword)) : PM_NODE_END(statements);

    return pm_begin_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        NTOK2LOC(parser, begin_keyword),
        statements,
        NULL,
        NULL,
        NULL,
        ((pm_location_t) { 0 })
    );
}

/**
 * Set the rescue clause, optionally start, and end location of a begin node.
 */
static void
pm_begin_node_rescue_clause_set(pm_begin_node_t *node, pm_rescue_node_t *rescue_clause) {
    if (node->begin_keyword_loc.length == 0) {
        PM_NODE_START_SET_NODE(node, rescue_clause);
    }
    PM_NODE_LENGTH_SET_NODE(node, rescue_clause);
    node->rescue_clause = rescue_clause;
}

/**
 * Set the else clause and end location of a begin node.
 */
static void
pm_begin_node_else_clause_set(pm_begin_node_t *node, pm_else_node_t *else_clause) {
    if ((node->begin_keyword_loc.length == 0) && PM_NODE_START(node) == 0) {
        PM_NODE_START_SET_NODE(node, else_clause);
    }
    PM_NODE_LENGTH_SET_NODE(node, else_clause);
    node->else_clause = else_clause;
}

/**
 * Set the ensure clause and end location of a begin node.
 */
static void
pm_begin_node_ensure_clause_set(pm_begin_node_t *node, pm_ensure_node_t *ensure_clause) {
    if ((node->begin_keyword_loc.length == 0) && PM_NODE_START(node) == 0) {
        PM_NODE_START_SET_NODE(node, ensure_clause);
    }
    PM_NODE_LENGTH_SET_NODE(node, ensure_clause);
    node->ensure_clause = ensure_clause;
}

/**
 * Set the end keyword and end location of a begin node.
 */
static void
pm_begin_node_end_keyword_set(const pm_parser_t *parser, pm_begin_node_t *node, const pm_token_t *end_keyword) {
    PRISM_ASSERT(end_keyword->type == PM_TOKEN_KEYWORD_END || end_keyword->type == 0);
    PM_NODE_LENGTH_SET_TOKEN(parser, node, end_keyword);
    node->end_keyword_loc = TOK2LOC(parser, end_keyword);
}

/**
 * Allocate and initialize a new BlockArgumentNode node.
 */
static pm_block_argument_node_t *
pm_block_argument_node_create(pm_parser_t *parser, const pm_token_t *operator, pm_node_t *expression) {
    PRISM_ASSERT(operator->type == PM_TOKEN_UAMPERSAND);

    return pm_block_argument_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (expression == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKEN_NODE(parser, operator, expression),
        expression,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new BlockNode node.
 */
static pm_block_node_t *
pm_block_node_create(pm_parser_t *parser, pm_constant_id_list_t *locals, const pm_token_t *opening, pm_node_t *parameters, pm_node_t *body, const pm_token_t *closing) {
    return pm_block_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        *locals,
        parameters,
        body,
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new BlockParameterNode node.
 */
static pm_block_parameter_node_t *
pm_block_parameter_node_create(pm_parser_t *parser, const pm_token_t *name, const pm_token_t *operator) {
    PRISM_ASSERT(operator->type == PM_TOKEN_UAMPERSAND || operator->type == PM_TOKEN_AMPERSAND);

    return pm_block_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (name == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKENS(parser, operator, name),
        name == NULL ? 0 : pm_parser_constant_id_token(parser, name),
        NTOK2LOC(parser, name),
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new BlockParametersNode node.
 */
static pm_block_parameters_node_t *
pm_block_parameters_node_create(pm_parser_t *parser, pm_parameters_node_t *parameters, const pm_token_t *opening, pm_node_list_t *locals) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, locals);

    uint32_t start;
    if (opening != NULL) {
        start = PM_TOKEN_START(parser, opening);
    } else if (parameters != NULL) {
        start = PM_NODE_START(parameters);
    } else {
        start = 0;
    }

    uint32_t end;
    if (parameters != NULL) {
        end = PM_NODE_END(parameters);
    } else if (opening != NULL) {
        end = PM_TOKEN_END(parser, opening);
    } else {
        end = 0;
    }

    /* Locals only follow an opening token, so they always extend the end of
     * a node that has already started. */
    if (locals->size > 0) {
        PRISM_ASSERT(opening != NULL);
        end = PM_NODE_END(locals->nodes[locals->size - 1]);
    }

    return pm_block_parameters_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        parameters,
        *locals,
        NTOK2LOC(parser, opening),
        ((pm_location_t) { 0 })
    );
}

/**
 * Set the closing location of a BlockParametersNode node.
 */
static void
pm_block_parameters_node_closing_set(const pm_parser_t *parser, pm_block_parameters_node_t *node, const pm_token_t *closing) {
    PRISM_ASSERT(closing->type == PM_TOKEN_PIPE || closing->type == PM_TOKEN_PARENTHESIS_RIGHT || closing->type == 0);
    PM_NODE_LENGTH_SET_TOKEN(parser, node, closing);
    node->closing_loc = TOK2LOC(parser, closing);
}

/**
 * Allocate and initialize a new BlockLocalVariableNode node.
 */
static pm_block_local_variable_node_t *
pm_block_local_variable_node_create(pm_parser_t *parser, const pm_token_t *name) {
    return pm_block_local_variable_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * Allocate and initialize a new BreakNode node.
 */
static pm_break_node_t *
pm_break_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_arguments_node_t *arguments) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_BREAK);

    return pm_break_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (arguments == NULL) ? PM_LOCATION_INIT_TOKEN(parser, keyword) : PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, arguments),
        arguments,
        TOK2LOC(parser, keyword)
    );
}

// There are certain flags that we want to use internally but don't want to
// expose because they are not relevant beyond parsing. Therefore we'll define
// them here and not define them in config.yml/a header file.
static const pm_node_flags_t PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY = (1 << 2);

static const pm_node_flags_t PM_CALL_NODE_FLAGS_IMPLICIT_ARRAY = ((PM_CALL_NODE_FLAGS_LAST - 1) << 1);
static const pm_node_flags_t PM_CALL_NODE_FLAGS_COMPARISON = ((PM_CALL_NODE_FLAGS_LAST - 1) << 2);
static const pm_node_flags_t PM_CALL_NODE_FLAGS_INDEX = ((PM_CALL_NODE_FLAGS_LAST - 1) << 3);

/**
 * Allocate and initialize a new CallNode node. This sets everything to NULL
 * such that its values can be overridden in the various specializations of this
 * function.
 */
static pm_call_node_t *
pm_call_node_create(pm_parser_t *parser, pm_node_flags_t flags) {
    return pm_call_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_UNSET,
        NULL,
        ((pm_location_t) { 0 }),
        0,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        NULL,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        NULL
    );
}

/**
 * Returns the value that the ignore visibility flag should be set to for the
 * given receiver.
 */
static PRISM_INLINE pm_node_flags_t
pm_call_node_ignore_visibility_flag(const pm_node_t *receiver) {
    return PM_NODE_TYPE_P(receiver, PM_SELF_NODE) ? PM_CALL_NODE_FLAGS_IGNORE_VISIBILITY : 0;
}

/**
 * Allocate and initialize a new CallNode node from an aref or an aset
 * expression.
 */
static pm_call_node_t *
pm_call_node_aref_create(pm_parser_t *parser, pm_node_t *receiver, pm_arguments_t *arguments) {
    pm_assert_value_expression(parser, receiver);

    pm_node_flags_t flags = pm_call_node_ignore_visibility_flag(receiver);
    if (arguments->block == NULL || PM_NODE_TYPE_P(arguments->block, PM_BLOCK_ARGUMENT_NODE)) {
        flags |= PM_CALL_NODE_FLAGS_INDEX;
    }

    pm_call_node_t *node = pm_call_node_create(parser, flags);

    PM_NODE_START_SET_NODE(node, receiver);

    const pm_location_t *end = pm_arguments_end(arguments);
    PRISM_ASSERT(end != NULL && "unreachable");
    PM_NODE_LENGTH_SET_LOCATION(node, end);

    node->receiver = receiver;
    node->message_loc.start = arguments->opening_loc.start;
    node->message_loc.length = (arguments->closing_loc.start + arguments->closing_loc.length) - arguments->opening_loc.start;

    node->opening_loc = arguments->opening_loc;
    node->arguments = pm_arguments_node_create(parser, arguments);
    node->closing_loc = arguments->closing_loc;
    node->block = arguments->block;

    node->name = pm_parser_constant_id_constant(parser, "[]", 2);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a binary expression.
 */
static pm_call_node_t *
pm_call_node_binary_create(pm_parser_t *parser, pm_node_t *receiver, pm_token_t *operator, pm_node_t *argument, pm_node_flags_t flags) {
    pm_assert_value_expression(parser, receiver);
    pm_assert_value_expression(parser, argument);

    pm_call_node_t *node = pm_call_node_create(parser, pm_call_node_ignore_visibility_flag(receiver) | flags);

    PM_NODE_START_SET_NODE(node, PM_NODE_START(receiver) < PM_NODE_START(argument) ? receiver : argument);
    PM_NODE_LENGTH_SET_NODE(node, PM_NODE_END(receiver) > PM_NODE_END(argument) ? receiver : argument);

    node->receiver = receiver;
    node->message_loc = TOK2LOC(parser, operator);

    node->arguments = pm_arguments_node_single_create(parser, argument);

    node->name = pm_parser_constant_id_token(parser, operator);
    return node;
}

static const uint8_t * parse_operator_symbol_name(const pm_token_t *);

/**
 * Allocate and initialize a new CallNode node from a call expression.
 */
static pm_call_node_t *
pm_call_node_call_create(pm_parser_t *parser, pm_reduction_t parsed, pm_token_t *operator, pm_token_t *message, pm_arguments_t *arguments) {
    pm_node_t *receiver = parsed.node;
    if (PM_REDUCTION_KIND(parsed) != PM_REDUCTION_BLOCK_CALL) pm_assert_value_expression(parser, receiver);

    pm_call_node_t *node = pm_call_node_create(parser, pm_call_node_ignore_visibility_flag(receiver));

    PM_NODE_START_SET_NODE(node, receiver);
    const pm_location_t *end = pm_arguments_end(arguments);
    if (end == NULL) {
        PM_NODE_LENGTH_SET_TOKEN(parser, node, message);
    } else {
        PM_NODE_LENGTH_SET_LOCATION(node, end);
    }

    node->receiver = receiver;
    node->call_operator_loc = TOK2LOC(parser, operator);
    node->message_loc = TOK2LOC(parser, message);
    node->opening_loc = arguments->opening_loc;
    node->arguments = pm_arguments_node_create(parser, arguments);
    node->closing_loc = arguments->closing_loc;
    node->block = arguments->block;

    if (operator->type == PM_TOKEN_AMPERSAND_DOT) {
        pm_node_flag_set(UP(node), PM_CALL_NODE_FLAGS_SAFE_NAVIGATION);
    }

    /**
    * If the final character is `@` as is the case for `foo.~@`,
    * we should ignore the @ in the same way we do for symbols.
    */
    node->name = pm_parser_constant_id_raw(parser, message->start, parse_operator_symbol_name(message));
    return node;
}

/**
 * Allocate and initialize a new synthesized CallNode node from a call expression.
 */
static pm_call_node_t *
pm_call_node_call_synthesized_create(pm_parser_t *parser, pm_node_t *receiver, const char *name, size_t length, pm_arguments_node_t *arguments, pm_location_t location) {
    pm_call_node_t *node = pm_call_node_create(parser, 0);
    node->base.location = location;

    node->receiver = receiver;
    node->arguments = arguments;

    node->name = pm_parser_constant_id_constant(parser, name, length);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a call to a method name
 * without a receiver that could not have been a local variable read.
 */
static pm_call_node_t *
pm_call_node_fcall_create(pm_parser_t *parser, pm_token_t *message, pm_arguments_t *arguments) {
    pm_call_node_t *node = pm_call_node_create(parser, PM_CALL_NODE_FLAGS_IGNORE_VISIBILITY);

    PM_NODE_START_SET_TOKEN(parser, node, message);
    const pm_location_t *end = pm_arguments_end(arguments);
    PRISM_ASSERT(end != NULL && "unreachable");
    PM_NODE_LENGTH_SET_LOCATION(node, end);

    node->message_loc = TOK2LOC(parser, message);
    node->opening_loc = arguments->opening_loc;
    node->arguments = pm_arguments_node_create(parser, arguments);
    node->closing_loc = arguments->closing_loc;
    node->block = arguments->block;

    node->name = pm_parser_constant_id_token(parser, message);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a synthesized call to a
 * method name with the given arguments.
 */
static pm_call_node_t *
pm_call_node_fcall_synthesized_create(pm_parser_t *parser, pm_arguments_node_t *arguments, pm_constant_id_t name) {
    pm_call_node_t *node = pm_call_node_create(parser, PM_CALL_NODE_FLAGS_IGNORE_VISIBILITY);

    node->base.location = (pm_location_t) { 0 };
    node->arguments = arguments;

    node->name = name;
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a not expression.
 */
static pm_call_node_t *
pm_call_node_not_create(pm_parser_t *parser, pm_node_t *receiver, pm_token_t *message, pm_arguments_t *arguments) {
    pm_assert_value_expression(parser, receiver);
    if (receiver != NULL) pm_conditional_predicate(parser, receiver, PM_CONDITIONAL_PREDICATE_TYPE_NOT);

    pm_call_node_t *node = pm_call_node_create(parser, receiver == NULL ? 0 : pm_call_node_ignore_visibility_flag(receiver));

    PM_NODE_START_SET_TOKEN(parser, node, message);
    if (arguments->closing_loc.length > 0) {
        PM_NODE_LENGTH_SET_LOCATION(node, &arguments->closing_loc);
    } else {
        PRISM_ASSERT(receiver != NULL);
        PM_NODE_LENGTH_SET_NODE(node, receiver);
    }

    node->receiver = receiver;
    node->message_loc = TOK2LOC(parser, message);
    node->opening_loc = arguments->opening_loc;
    node->arguments = pm_arguments_node_create(parser, arguments);
    node->closing_loc = arguments->closing_loc;

    node->name = pm_parser_constant_id_constant(parser, "!", 1);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a call shorthand expression.
 */
static pm_call_node_t *
pm_call_node_shorthand_create(pm_parser_t *parser, pm_reduction_t parsed, pm_token_t *operator, pm_arguments_t *arguments) {
    pm_node_t *receiver = parsed.node;
    if (PM_REDUCTION_KIND(parsed) != PM_REDUCTION_BLOCK_CALL) pm_assert_value_expression(parser, receiver);

    pm_call_node_t *node = pm_call_node_create(parser, pm_call_node_ignore_visibility_flag(receiver));

    PM_NODE_START_SET_NODE(node, receiver);
    const pm_location_t *end = pm_arguments_end(arguments);
    PRISM_ASSERT(end != NULL && "unreachable");
    PM_NODE_LENGTH_SET_LOCATION(node, end);

    node->receiver = receiver;
    node->call_operator_loc = TOK2LOC(parser, operator);
    node->opening_loc = arguments->opening_loc;
    node->arguments = pm_arguments_node_create(parser, arguments);
    node->closing_loc = arguments->closing_loc;
    node->block = arguments->block;

    if (operator->type == PM_TOKEN_AMPERSAND_DOT) {
        pm_node_flag_set(UP(node), PM_CALL_NODE_FLAGS_SAFE_NAVIGATION);
    }

    node->name = pm_parser_constant_id_constant(parser, "call", 4);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a unary operator expression.
 */
static pm_call_node_t *
pm_call_node_unary_create(pm_parser_t *parser, pm_token_t *operator, pm_node_t *receiver, const char *name, size_t length) {
    pm_assert_value_expression(parser, receiver);

    pm_call_node_t *node = pm_call_node_create(parser, pm_call_node_ignore_visibility_flag(receiver));

    PM_NODE_START_SET_TOKEN(parser, node, operator);
    PM_NODE_LENGTH_SET_NODE(node, receiver);

    node->receiver = receiver;
    node->message_loc = TOK2LOC(parser, operator);

    node->name = pm_parser_constant_id_constant(parser, name, length);
    return node;
}

/**
 * Allocate and initialize a new CallNode node from a call to a method name
 * without a receiver that could also have been a local variable read.
 */
static pm_call_node_t *
pm_call_node_variable_call_create(pm_parser_t *parser, pm_token_t *message) {
    pm_call_node_t *node = pm_call_node_create(parser, PM_CALL_NODE_FLAGS_IGNORE_VISIBILITY);

    node->base.location = TOK2LOC(parser, message);
    node->message_loc = TOK2LOC(parser, message);

    node->name = pm_parser_constant_id_token(parser, message);
    return node;
}

/**
 * Returns whether a call can become a local or attribute assignment target.
 * Index assignment targets are handled separately.
 */
static PRISM_INLINE bool
pm_call_node_writable_p(const pm_parser_t *parser, const pm_call_node_t *node) {
    return (
        (node->message_loc.length > 0) &&
        (parser->start[node->message_loc.start + node->message_loc.length - 1] != '!') &&
        (parser->start[node->message_loc.start + node->message_loc.length - 1] != '?') &&
        (node->receiver == NULL || node->call_operator_loc.length > 0) &&
        char_is_identifier_start(parser, parser->start + node->message_loc.start, (ptrdiff_t) node->message_loc.length) &&
        (node->opening_loc.length == 0) &&
        (node->arguments == NULL) &&
        (node->block == NULL)
    );
}

/* An index read can become an assignment target. A completed []= call cannot. */
static PRISM_INLINE bool
pm_call_node_index_target_p(const pm_call_node_t *node) {
    return (PM_NODE_FLAGS(node) & (PM_CALL_NODE_FLAGS_INDEX | PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE)) == PM_CALL_NODE_FLAGS_INDEX;
}

/**
 * Initialize the read name by reading the write name and chopping off the '='.
 */
static void
pm_call_write_read_name_init(pm_parser_t *parser, pm_constant_id_t *read_name, pm_constant_id_t *write_name) {
    pm_constant_t *write_constant = pm_constant_pool_id_to_constant(&parser->constant_pool, *write_name);

    if (write_constant->length > 0) {
        size_t length = write_constant->length - 1;

        uint8_t *memory = PM_ARENA_ALLOC_ARRAY(parser->arena, uint8_t, length);
        memcpy(memory, write_constant->start, length);

        *read_name = pm_constant_pool_insert_owned(&parser->metadata_arena, &parser->constant_pool, memory, length);
    } else {
        // We can get here if the message was missing because of a syntax error.
        *read_name = pm_parser_constant_id_constant(parser, "", 0);
    }
}

/**
 * Allocate and initialize a new CallAndWriteNode node.
 */
static pm_call_and_write_node_t *
pm_call_and_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(target->block == NULL);
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    pm_call_and_write_node_t *node = pm_call_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->message_loc,
        0,
        target->name,
        TOK2LOC(parser, operator),
        value
    );

    pm_call_write_read_name_init(parser, &node->read_name, &node->write_name);

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Validate that index expressions do not have keywords or blocks if we are
 * parsing as Ruby 3.4+.
 */
static void
pm_index_arguments_check(pm_parser_t *parser, const pm_arguments_node_t *arguments, const pm_node_t *block) {
    if (parser->version >= PM_OPTIONS_VERSION_CRUBY_3_4) {
        if (arguments != NULL && PM_NODE_FLAG_P(arguments, PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORDS)) {
            pm_node_t *node;
            PM_NODE_LIST_FOREACH(&arguments->arguments, index, node) {
                if (PM_NODE_TYPE_P(node, PM_KEYWORD_HASH_NODE)) {
                    pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_INDEX_KEYWORDS);
                    break;
                }
            }
        }

        if (block != NULL) {
            pm_parser_err_node(parser, block, PM_ERR_UNEXPECTED_INDEX_BLOCK);
        }
    }
}

/**
 * Allocate and initialize a new IndexAndWriteNode node.
 */
static pm_index_and_write_node_t *
pm_index_and_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    pm_index_arguments_check(parser, target->arguments, target->block);

    PRISM_ASSERT(!target->block || PM_NODE_TYPE_P(target->block, PM_BLOCK_ARGUMENT_NODE));

    pm_index_and_write_node_t *node = pm_index_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->opening_loc,
        target->arguments,
        target->closing_loc,
        (pm_block_argument_node_t *) target->block,
        TOK2LOC(parser, operator),
        value
    );

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate a new CallOperatorWriteNode node.
 */
static pm_call_operator_write_node_t *
pm_call_operator_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(target->block == NULL);

    pm_call_operator_write_node_t *node = pm_call_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->message_loc,
        0,
        target->name,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1),
        TOK2LOC(parser, operator),
        value
    );

    pm_call_write_read_name_init(parser, &node->read_name, &node->write_name);

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate a new IndexOperatorWriteNode node.
 */
static pm_index_operator_write_node_t *
pm_index_operator_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    pm_index_arguments_check(parser, target->arguments, target->block);

    PRISM_ASSERT(!target->block || PM_NODE_TYPE_P(target->block, PM_BLOCK_ARGUMENT_NODE));

    pm_index_operator_write_node_t *node = pm_index_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->opening_loc,
        target->arguments,
        target->closing_loc,
        (pm_block_argument_node_t *) target->block,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1),
        TOK2LOC(parser, operator),
        value
    );

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate and initialize a new CallOrWriteNode node.
 */
static pm_call_or_write_node_t *
pm_call_or_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(target->block == NULL);
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    pm_call_or_write_node_t *node = pm_call_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->message_loc,
        0,
        target->name,
        TOK2LOC(parser, operator),
        value
    );

    pm_call_write_read_name_init(parser, &node->read_name, &node->write_name);

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate and initialize a new IndexOrWriteNode node.
 */
static pm_index_or_write_node_t *
pm_index_or_write_node_create(pm_parser_t *parser, pm_call_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    pm_index_arguments_check(parser, target->arguments, target->block);

    PRISM_ASSERT(!target->block || PM_NODE_TYPE_P(target->block, PM_BLOCK_ARGUMENT_NODE));

    pm_index_or_write_node_t *node = pm_index_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODES(target, value),
        target->receiver,
        target->call_operator_loc,
        target->opening_loc,
        target->arguments,
        target->closing_loc,
        (pm_block_argument_node_t *) target->block,
        TOK2LOC(parser, operator),
        value
    );

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate and initialize a new CallTargetNode node from an existing call
 * node.
 */
static pm_call_target_node_t *
pm_call_target_node_create(pm_parser_t *parser, pm_call_node_t *target) {
    pm_call_target_node_t *node = pm_call_target_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target),
        PM_LOCATION_INIT_NODE(target),
        target->receiver,
        target->call_operator_loc,
        target->name,
        target->message_loc
    );

    /* It is possible to get here where we have parsed an invalid syntax tree
     * where the call operator was not present. In that case we will have a
     * problem because it is a required location. In this case we need to fill
     * it in with a fake location so that the syntax tree remains valid. */
    if (node->call_operator_loc.length == 0) {
        node->call_operator_loc = target->base.location;
    }

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate and initialize a new IndexTargetNode node from an existing call
 * node.
 */
static pm_index_target_node_t *
pm_index_target_node_create(pm_parser_t *parser, pm_call_node_t *target) {
    pm_index_arguments_check(parser, target->arguments, target->block);
    PRISM_ASSERT(!target->block || PM_NODE_TYPE_P(target->block, PM_BLOCK_ARGUMENT_NODE));

    pm_index_target_node_t *node = pm_index_target_node_new(
        parser->arena,
        ++parser->node_id,
        FL(target) | PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE,
        PM_LOCATION_INIT_NODE(target),
        target->receiver,
        target->opening_loc,
        target->arguments,
        target->closing_loc,
        (pm_block_argument_node_t *) target->block
    );

    // The target is no longer necessary because we've reused its children.
    // It is arena-allocated so no explicit free is needed.

    return node;
}

/**
 * Allocate and initialize a new CapturePatternNode node.
 */
static pm_capture_pattern_node_t *
pm_capture_pattern_node_create(pm_parser_t *parser, pm_node_t *value, pm_local_variable_target_node_t *target, const pm_token_t *operator) {
    return pm_capture_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(value, target),
        value,
        target,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new CaseNode node.
 */
static pm_case_node_t *
pm_case_node_create(pm_parser_t *parser, const pm_token_t *case_keyword, pm_node_t *predicate, pm_node_list_t *conditions, pm_else_node_t *else_clause, const pm_token_t *end_keyword) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, conditions);

    return pm_case_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, case_keyword, end_keyword),
        predicate,
        *conditions,
        else_clause,
        TOK2LOC(parser, case_keyword),
        TOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize a new CaseMatchNode node.
 */
static pm_case_match_node_t *
pm_case_match_node_create(pm_parser_t *parser, const pm_token_t *case_keyword, pm_node_t *predicate, pm_node_list_t *conditions, pm_else_node_t *else_clause, const pm_token_t *end_keyword) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, conditions);

    return pm_case_match_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, case_keyword, end_keyword),
        predicate,
        *conditions,
        else_clause,
        TOK2LOC(parser, case_keyword),
        TOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate a new ClassNode node.
 */
static pm_class_node_t *
pm_class_node_create(pm_parser_t *parser, pm_constant_id_list_t *locals, const pm_token_t *class_keyword, pm_node_t *constant_path, const pm_token_t *name, const pm_token_t *inheritance_operator, pm_node_t *superclass, pm_node_t *body, const pm_token_t *end_keyword) {
    return pm_class_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, class_keyword, end_keyword),
        *locals,
        TOK2LOC(parser, class_keyword),
        constant_path,
        NTOK2LOC(parser, inheritance_operator),
        superclass,
        body,
        TOK2LOC(parser, end_keyword),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * Allocate and initialize a new ClassVariableAndWriteNode node.
 */
static pm_class_variable_and_write_node_t *
pm_class_variable_and_write_node_create(pm_parser_t *parser, pm_class_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_class_variable_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ClassVariableOperatorWriteNode node.
 */
static pm_class_variable_operator_write_node_t *
pm_class_variable_operator_write_node_create(pm_parser_t *parser, pm_class_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_class_variable_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1)
    );
}

/**
 * Allocate and initialize a new ClassVariableOrWriteNode node.
 */
static pm_class_variable_or_write_node_t *
pm_class_variable_or_write_node_create(pm_parser_t *parser, pm_class_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_class_variable_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ClassVariableReadNode node.
 */
static pm_class_variable_read_node_t *
pm_class_variable_read_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_CLASS_VARIABLE);

    return pm_class_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token),
        pm_parser_constant_id_token(parser, token)
    );
}

/**
 * True if the given node is an implicit array node on a write, as in:
 *
 *     a = *b
 *     a = 1, 2, 3
 */
static PRISM_INLINE pm_node_flags_t
pm_implicit_array_write_flags(const pm_node_t *node, pm_node_flags_t flags) {
    if (PM_NODE_TYPE_P(node, PM_ARRAY_NODE) && ((const pm_array_node_t *) node)->opening_loc.length == 0) {
        return flags;
    }
    return 0;
}

/**
 * Initialize a new ClassVariableWriteNode node from a ClassVariableRead node.
 */
static pm_class_variable_write_node_t *
pm_class_variable_write_node_create(pm_parser_t *parser, pm_class_variable_read_node_t *read_node, pm_token_t *operator, pm_node_t *value) {
    return pm_class_variable_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(read_node, value),
        read_node->name,
        read_node->base.location,
        value,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new ConstantPathAndWriteNode node.
 */
static pm_constant_path_and_write_node_t *
pm_constant_path_and_write_node_create(pm_parser_t *parser, pm_constant_path_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_constant_path_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ConstantPathOperatorWriteNode node.
 */
static pm_constant_path_operator_write_node_t *
pm_constant_path_operator_write_node_create(pm_parser_t *parser, pm_constant_path_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_constant_path_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target,
        TOK2LOC(parser, operator),
        value,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1)
    );
}

/**
 * Allocate and initialize a new ConstantPathOrWriteNode node.
 */
static pm_constant_path_or_write_node_t *
pm_constant_path_or_write_node_create(pm_parser_t *parser, pm_constant_path_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_constant_path_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ConstantPathNode node.
 */
static pm_constant_path_node_t *
pm_constant_path_node_create(pm_parser_t *parser, pm_node_t *parent, const pm_token_t *delimiter, const pm_token_t *name_token) {
    pm_assert_value_expression(parser, parent);

    pm_constant_id_t name = PM_CONSTANT_ID_UNSET;
    if (name_token->type == PM_TOKEN_CONSTANT) {
        name = pm_parser_constant_id_token(parser, name_token);
    }

    return pm_constant_path_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (parent == NULL) ? PM_LOCATION_INIT_TOKENS(parser, delimiter, name_token) : PM_LOCATION_INIT_NODE_TOKEN(parser, parent, name_token),
        parent,
        name,
        TOK2LOC(parser, delimiter),
        TOK2LOC(parser, name_token)
    );
}

/**
 * Allocate a new ConstantPathWriteNode node.
 */
static pm_constant_path_write_node_t *
pm_constant_path_write_node_create(pm_parser_t *parser, pm_constant_path_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_constant_path_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(target, value),
        target,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ConstantAndWriteNode node.
 */
static pm_constant_and_write_node_t *
pm_constant_and_write_node_create(pm_parser_t *parser, pm_constant_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_constant_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ConstantOperatorWriteNode node.
 */
static pm_constant_operator_write_node_t *
pm_constant_operator_write_node_create(pm_parser_t *parser, pm_constant_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_constant_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1)
    );
}

/**
 * Allocate and initialize a new ConstantOrWriteNode node.
 */
static pm_constant_or_write_node_t *
pm_constant_or_write_node_create(pm_parser_t *parser, pm_constant_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_constant_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new ConstantReadNode node.
 */
static pm_constant_read_node_t *
pm_constant_read_node_create(pm_parser_t *parser, const pm_token_t *name) {
    PRISM_ASSERT(name->type == PM_TOKEN_CONSTANT || name->type == 0);

    return pm_constant_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * Allocate a new ConstantWriteNode node.
 */
static pm_constant_write_node_t *
pm_constant_write_node_create(pm_parser_t *parser, pm_constant_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_constant_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        value,
        TOK2LOC(parser, operator)
    );
}

/* Check whether an array containing splats counts as a literal receiver. */
static bool
pm_def_node_receiver_array_literal_p(const pm_array_node_t *array) {
    /* A leading splat needs another positional element to fold into the array. */
    const pm_node_list_t *elements = &array->elements;
    if (elements->size == 1 || PM_NODE_TYPE_P(elements->nodes[1], PM_KEYWORD_HASH_NODE)) return false;

    pm_node_t *element;
    PM_NODE_LIST_FOREACH(elements, index, element) {
        if (PM_NODE_TYPE_P(element, PM_SPLAT_NODE)) {
            const pm_node_t *expression = ((const pm_splat_node_t *) element)->expression;
            if (expression == NULL || !PM_NODE_TYPE_P(expression, PM_ARRAY_NODE)) return false;

            const pm_array_node_t *operand = (const pm_array_node_t *) expression;
            if (!operand->elements.size) return false;
            if (PM_NODE_FLAG_P(operand, PM_ARRAY_NODE_FLAGS_CONTAINS_SPLAT) && !pm_def_node_receiver_array_literal_p(operand)) return false;
        }
    }
    return true;
}

/**
 * Check if the receiver of a `def` node is allowed.
 */
static void
pm_def_node_receiver_check(pm_parser_t *parser, const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_BEGIN_NODE: {
            const pm_begin_node_t *cast = (pm_begin_node_t *) node;
            if (cast->rescue_clause != NULL || cast->ensure_clause != NULL) break;
            if (cast->statements != NULL) pm_def_node_receiver_check(parser, UP(cast->statements));
            break;
        }
        case PM_PARENTHESES_NODE: {
            const pm_parentheses_node_t *cast = (const pm_parentheses_node_t *) node;
            if (cast->body != NULL) pm_def_node_receiver_check(parser, cast->body);
            break;
        }
        case PM_STATEMENTS_NODE: {
            const pm_statements_node_t *cast = (const pm_statements_node_t *) node;
            pm_def_node_receiver_check(parser, cast->body.nodes[cast->body.size - 1]);
            break;
        }
        case PM_ARRAY_NODE:
            if (PM_NODE_FLAG_P(node, PM_ARRAY_NODE_FLAGS_CONTAINS_SPLAT) && !pm_def_node_receiver_array_literal_p((const pm_array_node_t *) node)) break;
            PRISM_FALLTHROUGH
        case PM_FLOAT_NODE:
        case PM_IMAGINARY_NODE:
        case PM_INTEGER_NODE:
        case PM_INTERPOLATED_REGULAR_EXPRESSION_NODE:
        case PM_INTERPOLATED_STRING_NODE:
        case PM_INTERPOLATED_SYMBOL_NODE:
        case PM_INTERPOLATED_X_STRING_NODE:
        case PM_RATIONAL_NODE:
        case PM_REGULAR_EXPRESSION_NODE:
        case PM_SOURCE_ENCODING_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_SOURCE_LINE_NODE:
        case PM_STRING_NODE:
        case PM_SYMBOL_NODE:
        case PM_X_STRING_NODE:
            pm_parser_err_node(parser, node, PM_ERR_SINGLETON_FOR_LITERALS);
            break;
        default:
            break;
    }
}

/**
 * Allocate and initialize a new DefNode node.
 */
static pm_def_node_t *
pm_def_node_create(
    pm_parser_t *parser,
    pm_constant_id_t name,
    const pm_token_t *name_loc,
    pm_node_t *receiver,
    pm_parameters_node_t *parameters,
    pm_node_t *body,
    pm_constant_id_list_t *locals,
    const pm_token_t *def_keyword,
    const pm_token_t *operator,
    const pm_token_t *lparen,
    const pm_token_t *rparen,
    const pm_token_t *equal,
    const pm_token_t *end_keyword
) {
    if (receiver != NULL) {
        pm_def_node_receiver_check(parser, receiver);
    }

    return pm_def_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (end_keyword == NULL) ? PM_LOCATION_INIT_TOKEN_NODE(parser, def_keyword, body) : PM_LOCATION_INIT_TOKENS(parser, def_keyword, end_keyword),
        name,
        TOK2LOC(parser, name_loc),
        receiver,
        parameters,
        body,
        *locals,
        TOK2LOC(parser, def_keyword),
        NTOK2LOC(parser, operator),
        NTOK2LOC(parser, lparen),
        NTOK2LOC(parser, rparen),
        NTOK2LOC(parser, equal),
        NTOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate a new DefinedNode node.
 */
static pm_defined_node_t *
pm_defined_node_create(pm_parser_t *parser, const pm_token_t *lparen, pm_node_t *value, const pm_token_t *rparen, const pm_token_t *keyword) {
    return pm_defined_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (rparen == NULL) ? PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, value) : PM_LOCATION_INIT_TOKENS(parser, keyword, rparen),
        NTOK2LOC(parser, lparen),
        value,
        NTOK2LOC(parser, rparen),
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate and initialize a new ElseNode node.
 */
static pm_else_node_t *
pm_else_node_create(pm_parser_t *parser, const pm_token_t *else_keyword, pm_statements_node_t *statements, const pm_token_t *end_keyword) {
    return pm_else_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (end_keyword == NULL) ? PM_LOCATION_INIT_TOKEN_NODE(parser, else_keyword, statements) : PM_LOCATION_INIT_TOKENS(parser, else_keyword, end_keyword),
        TOK2LOC(parser, else_keyword),
        statements,
        NTOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize a new EmbeddedStatementsNode node.
 */
static pm_embedded_statements_node_t *
pm_embedded_statements_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_statements_node_t *statements, const pm_token_t *closing) {
    const pm_node_t *value = pm_statements_node_single_expression_unwrap(statements);
    pm_node_flags_t flags = 0;
    if (value != NULL && (PM_NODE_TYPE_P(value, PM_STRING_NODE) ||
        (PM_NODE_TYPE_P(value, PM_INTERPOLATED_STRING_NODE) && PM_NODE_FLAG_P(value, PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT)))) {
        flags = PM_EMBEDDED_STATEMENTS_NODE_FLAGS_LITERAL_CONTENT;
    }

    return pm_embedded_statements_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        statements,
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new EmbeddedVariableNode node.
 */
static pm_embedded_variable_node_t *
pm_embedded_variable_node_create(pm_parser_t *parser, const pm_token_t *operator, pm_node_t *variable) {
    return pm_embedded_variable_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, operator, variable),
        TOK2LOC(parser, operator),
        variable
    );
}

/**
 * Allocate a new EnsureNode node.
 */
static pm_ensure_node_t *
pm_ensure_node_create(pm_parser_t *parser, const pm_token_t *ensure_keyword, pm_statements_node_t *statements, const pm_token_t *end_keyword) {
    return pm_ensure_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, ensure_keyword, end_keyword),
        TOK2LOC(parser, ensure_keyword),
        statements,
        TOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize a new FalseNode node.
 */
static pm_false_node_t *
pm_false_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_FALSE);

    return pm_false_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new find pattern node. The node list given in the
 * nodes parameter is guaranteed to have at least two nodes.
 */
static pm_find_pattern_node_t *
pm_find_pattern_node_create(pm_parser_t *parser, const pm_node_list_t *nodes) {
    PRISM_ASSERT(nodes->size >= 2);
    pm_node_t *left = nodes->nodes[0];
    pm_node_t *right = nodes->nodes[nodes->size - 1];

    PRISM_ASSERT(PM_NODE_TYPE_P(left, PM_SPLAT_NODE));
    PRISM_ASSERT(PM_NODE_TYPE_P(right, PM_SPLAT_NODE));

    return pm_find_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(left, right),
        NULL,
        (pm_splat_node_t *) left,
        pm_node_list_slice(nodes, 1, nodes->size - 2),
        (pm_splat_node_t *) right,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 })
    );
}

/**
 * Parse the value of a double, add a warning if it is out of range, and return
 * the value that should be saved on the PM_FLOAT_NODE node.
 */
static double
pm_float_node_value(pm_parser_t *parser, const pm_token_t *token) {
    bool out_of_range;
    double value = pm_double_parse(token->start, token->end, &out_of_range);

    if (out_of_range) {
        uint32_t length = PM_TOKEN_LENGTH(token);
        bool truncated = length > 20;

        pm_diagnostic_list_append_slice_slice(
            &parser->metadata_arena,
            &parser->warning_list,
            PM_TOKEN_START(parser, token),
            length,
            PM_WARN_FLOAT_OUT_OF_RANGE,
            pm_diagnostic_slice(token->start, truncated ? 20 : length),
            pm_diagnostic_slice("...", truncated ? 3 : 0)
        );
    }

    return value;
}

/**
 * Allocate and initialize a new FloatNode node.
 */
static pm_float_node_t *
pm_float_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_FLOAT);

    return pm_float_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        pm_float_node_value(parser, token)
    );
}

/**
 * Allocate and initialize a new FloatNode node from a FLOAT_IMAGINARY token.
 */
static pm_imaginary_node_t *
pm_float_node_imaginary_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_FLOAT_IMAGINARY);

    return pm_imaginary_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        UP(pm_float_node_create(parser, &((pm_token_t) {
            .type = PM_TOKEN_FLOAT,
            .start = token->start,
            .end = token->end - 1
        })))
    );
}

/**
 * Allocate and initialize a new RationalNode node from a FLOAT_RATIONAL token.
 */
static pm_rational_node_t *
pm_float_node_rational_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_FLOAT_RATIONAL);

    pm_rational_node_t *node = pm_rational_node_new(
        parser->arena,
        ++parser->node_id,
        PM_INTEGER_BASE_FLAGS_DECIMAL | PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        ((pm_integer_t) { 0 }),
        ((pm_integer_t) { 0 })
    );

    pm_integer_parse_rational(parser->arena, &node->numerator, &node->denominator, token->start, token->end - 1);
    return node;
}

/**
 * Allocate and initialize a new FloatNode node from a FLOAT_RATIONAL_IMAGINARY
 * token.
 */
static pm_imaginary_node_t *
pm_float_node_rational_imaginary_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_FLOAT_RATIONAL_IMAGINARY);

    return pm_imaginary_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        UP(pm_float_node_rational_create(parser, &((pm_token_t) {
            .type = PM_TOKEN_FLOAT_RATIONAL,
            .start = token->start,
            .end = token->end - 1
        })))
    );
}

/**
 * Allocate and initialize a new ForNode node.
 */
static pm_for_node_t *
pm_for_node_create(
    pm_parser_t *parser,
    pm_node_t *index,
    pm_node_t *collection,
    pm_statements_node_t *statements,
    const pm_token_t *for_keyword,
    const pm_token_t *in_keyword,
    const pm_token_t *do_keyword,
    const pm_token_t *end_keyword
) {
    return pm_for_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, for_keyword, end_keyword),
        index,
        collection,
        statements,
        TOK2LOC(parser, for_keyword),
        TOK2LOC(parser, in_keyword),
        NTOK2LOC(parser, do_keyword),
        TOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize a new ForwardingArgumentsNode node.
 */
static pm_forwarding_arguments_node_t *
pm_forwarding_arguments_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_UDOT_DOT_DOT);

    return pm_forwarding_arguments_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new ForwardingParameterNode node.
 */
static pm_forwarding_parameter_node_t *
pm_forwarding_parameter_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_UDOT_DOT_DOT);

    return pm_forwarding_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new ForwardingSuper node.
 */
static pm_forwarding_super_node_t *
pm_forwarding_super_node_create(pm_parser_t *parser, const pm_token_t *token, pm_arguments_t *arguments) {
    PRISM_ASSERT(arguments->block == NULL || PM_NODE_TYPE_P(arguments->block, PM_BLOCK_NODE));
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_SUPER);

    pm_block_node_t *block = NULL;
    if (arguments->block != NULL) {
        block = (pm_block_node_t *) arguments->block;
    }

    return pm_forwarding_super_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (block == NULL) ? PM_LOCATION_INIT_TOKEN(parser, token) : PM_LOCATION_INIT_TOKEN_NODE(parser, token, block),
        PM_LOCATION_INIT_TOKEN(parser, token),
        block
    );
}

/**
 * Allocate and initialize a new hash pattern node from an opening and closing
 * token.
 */
static pm_hash_pattern_node_t *
pm_hash_pattern_node_empty_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *closing) {
    return pm_hash_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        NULL,
        ((pm_node_list_t) { 0 }),
        NULL,
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new hash pattern node from its open list of
 * elements and its rest, if it has one.
 */
static pm_hash_pattern_node_t *
pm_hash_pattern_node_node_list_create(pm_parser_t *parser, pm_node_list_t *elements, pm_node_t *rest) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, elements);

    uint32_t start;
    uint32_t end;

    if (elements->size > 0) {
        if (rest) {
            start = MIN(PM_NODE_START(rest), PM_NODE_START(elements->nodes[0]));
            end = MAX(PM_NODE_END(rest), PM_NODE_END(elements->nodes[elements->size - 1]));
        } else {
            start = PM_NODE_START(elements->nodes[0]);
            end = PM_NODE_END(elements->nodes[elements->size - 1]);
        }
    } else {
        PRISM_ASSERT(rest != NULL);
        start = PM_NODE_START(rest);
        end = PM_NODE_END(rest);
    }

    return pm_hash_pattern_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_BOUNDS(start, end),
        NULL,
        *elements,
        rest,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 })
    );
}

/**
 * Retrieve the name from a node that will become a global variable write node.
 */
static pm_constant_id_t
pm_global_variable_write_name(pm_parser_t *parser, const pm_node_t *target) {
    switch (PM_NODE_TYPE(target)) {
        case PM_GLOBAL_VARIABLE_READ_NODE:
            return ((pm_global_variable_read_node_t *) target)->name;
        case PM_BACK_REFERENCE_READ_NODE:
            return ((pm_back_reference_read_node_t *) target)->name;
        case PM_NUMBERED_REFERENCE_READ_NODE:
            // This will only ever happen in the event of a syntax error, but we
            // still need to provide something for the node.
            return pm_parser_constant_id_raw(parser, parser->start + PM_NODE_START(target), parser->start + PM_NODE_END(target));
        default:
            PRISM_ASSERT(false && "unreachable");
            return (pm_constant_id_t) -1;
    }
}

/**
 * Allocate and initialize a new GlobalVariableAndWriteNode node.
 */
static pm_global_variable_and_write_node_t *
pm_global_variable_and_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_global_variable_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        pm_global_variable_write_name(parser, target),
        target->location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new GlobalVariableOperatorWriteNode node.
 */
static pm_global_variable_operator_write_node_t *
pm_global_variable_operator_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_global_variable_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        pm_global_variable_write_name(parser, target),
        target->location,
        TOK2LOC(parser, operator),
        value,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1)
    );
}

/**
 * Allocate and initialize a new GlobalVariableOrWriteNode node.
 */
static pm_global_variable_or_write_node_t *
pm_global_variable_or_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_global_variable_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        pm_global_variable_write_name(parser, target),
        target->location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate a new GlobalVariableReadNode node.
 */
static pm_global_variable_read_node_t *
pm_global_variable_read_node_create(pm_parser_t *parser, const pm_token_t *name) {
    return pm_global_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * Allocate and initialize a new synthesized GlobalVariableReadNode node.
 */
static pm_global_variable_read_node_t *
pm_global_variable_read_node_synthesized_create(pm_parser_t *parser, pm_constant_id_t name) {
    return pm_global_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_UNSET,
        name
    );
}

/**
 * Allocate and initialize a new GlobalVariableWriteNode node.
 */
static pm_global_variable_write_node_t *
pm_global_variable_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_global_variable_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(target, value),
        pm_global_variable_write_name(parser, target),
        target->location,
        value,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new synthesized GlobalVariableWriteNode node.
 */
static pm_global_variable_write_node_t *
pm_global_variable_write_node_synthesized_create(pm_parser_t *parser, pm_constant_id_t name, pm_node_t *value) {
    return pm_global_variable_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_UNSET,
        name,
        ((pm_location_t) { 0 }),
        value,
        ((pm_location_t) { 0 })
    );
}

/**
 * The elements of a HashNode or KeywordHashNode node that is still being
 * parsed. The flags that depend on the elements are worked out as each one is
 * appended, while it is still in cache, and they are kept so that a zeroed
 * value has no elements.
 */
typedef struct {
    /** The open list of elements. */
    pm_node_list_t nodes;

    /**
     * Whether any element keeps a hash from being a static literal. An assoc is
     * only marked as one when its key and value are, and an assoc splat never
     * is.
     */
    bool dynamic;

    /** Whether any element is not an assoc with a literal symbol key. */
    bool non_symbol_keys;

    /** Whether any element is an explicit key-value pair. */
    bool contains_assoc;
} pm_hash_elements_t;

/**
 * Append an element to the elements of a HashNode or KeywordHashNode node that
 * is still being parsed.
 */
static PRISM_INLINE void
pm_hash_elements_append(pm_parser_t *parser, pm_hash_elements_t *elements, pm_node_t *element) {
    if (!PM_NODE_FLAG_P(element, PM_NODE_FLAG_STATIC_LITERAL)) {
        elements->dynamic = true;
    }

    bool symbol_key = false;
    if (PM_NODE_TYPE_P(element, PM_ASSOC_NODE)) {
        elements->contains_assoc = true;
        const pm_node_t *key = ((const pm_assoc_node_t *) element)->key;

        switch (PM_NODE_TYPE(key)) {
            case PM_SYMBOL_NODE:
                symbol_key = true;
                break;
            case PM_INTERPOLATED_SYMBOL_NODE:
                if (!PM_NODE_FLAG_P(key, PM_INTERPOLATED_SYMBOL_NODE_FLAGS_CONTAINS_INTERPOLATION)) {
                    symbol_key = true;
                }
                break;
            default:
                break;
        }
    }

    if (!symbol_key) elements->non_symbol_keys = true;
    pm_node_list_open_append(&parser->node_chunks, &elements->nodes, element);
}

/**
 * Allocate a new HashNode node.
 */
static pm_hash_node_t *
pm_hash_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_hash_elements_t *elements, const pm_token_t *closing) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &elements->nodes);

    return pm_hash_node_new(
        parser->arena,
        ++parser->node_id,
        elements->dynamic ? 0 : PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        elements->nodes,
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate a new IfNode node.
 */
static pm_if_node_t *
pm_if_node_create(pm_parser_t *parser,
    const pm_token_t *if_keyword,
    pm_node_t *predicate,
    const pm_token_t *then_keyword,
    pm_statements_node_t *statements,
    pm_node_t *subsequent,
    const pm_token_t *end_keyword
) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    uint32_t start = PM_TOKEN_START(parser, if_keyword);
    uint32_t end;

    if (end_keyword != NULL) {
        end = PM_TOKEN_END(parser, end_keyword);
    } else if (subsequent != NULL) {
        end = PM_NODE_END(subsequent);
    } else if (pm_statements_node_body_length(statements) != 0) {
        end = PM_NODE_END(statements);
    } else {
        end = PM_NODE_END(predicate);
    }

    return pm_if_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_NEWLINE,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        TOK2LOC(parser, if_keyword),
        predicate,
        NTOK2LOC(parser, then_keyword),
        statements,
        subsequent,
        NTOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize new IfNode node in the modifier form.
 */
static pm_if_node_t *
pm_if_node_modifier_create(pm_parser_t *parser, pm_node_t *statement, const pm_token_t *if_keyword, pm_node_t *predicate) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    pm_statements_node_t *statements = pm_statements_node_single_create(parser, statement, true);

    return pm_if_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_NEWLINE,
        PM_LOCATION_INIT_NODES(statement, predicate),
        TOK2LOC(parser, if_keyword),
        predicate,
        ((pm_location_t) { 0 }),
        statements,
        NULL,
        ((pm_location_t) { 0 })
    );
}

/**
 * Allocate and initialize an if node from a ternary expression.
 */
static pm_if_node_t *
pm_if_node_ternary_create(pm_parser_t *parser, pm_node_t *predicate, const pm_token_t *qmark, pm_node_t *true_expression, const pm_token_t *colon, pm_node_t *false_expression) {
    pm_assert_value_expression(parser, predicate);
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    pm_statements_node_t *if_statements = pm_statements_node_single_create(parser, true_expression, true);
    pm_statements_node_t *else_statements = pm_statements_node_single_create(parser, false_expression, true);

    pm_else_node_t *else_node = pm_else_node_create(parser, colon, else_statements, NULL);
    return pm_if_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_NEWLINE,
        PM_LOCATION_INIT_NODES(predicate, false_expression),
        ((pm_location_t) { 0 }),
        predicate,
        TOK2LOC(parser, qmark),
        if_statements,
        UP(else_node),
        ((pm_location_t) { 0 })
    );
}

static PRISM_INLINE void
pm_if_node_end_keyword_loc_set(const pm_parser_t *parser, pm_if_node_t *node, const pm_token_t *keyword) {
    PM_NODE_LENGTH_SET_TOKEN(parser, node, keyword);
    node->end_keyword_loc = TOK2LOC(parser, keyword);
}

static PRISM_INLINE void
pm_else_node_end_keyword_loc_set(const pm_parser_t *parser, pm_else_node_t *node, const pm_token_t *keyword) {
    PM_NODE_LENGTH_SET_TOKEN(parser, node, keyword);
    node->end_keyword_loc = TOK2LOC(parser, keyword);
}

/**
 * Allocate and initialize a new ImplicitNode node.
 */
static pm_implicit_node_t *
pm_implicit_node_create(pm_parser_t *parser, pm_node_t *value) {
    return pm_implicit_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODE(value),
        value
    );
}

/**
 * Allocate and initialize a new ImplicitRestNode node.
 */
static pm_implicit_rest_node_t *
pm_implicit_rest_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_COMMA);

    return pm_implicit_rest_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new IntegerNode node.
 */
static pm_integer_node_t *
pm_integer_node_create(pm_parser_t *parser, pm_node_flags_t base, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_INTEGER);

    pm_integer_node_t *node = pm_integer_node_new(
        parser->arena,
        ++parser->node_id,
        base | PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        ((pm_integer_t) { 0 })
    );

    if (parser->integer.start == token->start) {
        // The value was already computed during lexing.
        node->value = pm_integer_uint64(parser->integer.value);
    } else {
        pm_integer_base_t integer_base = PM_INTEGER_BASE_DECIMAL;
        switch (base) {
            case PM_INTEGER_BASE_FLAGS_BINARY: integer_base = PM_INTEGER_BASE_BINARY; break;
            case PM_INTEGER_BASE_FLAGS_OCTAL: integer_base = PM_INTEGER_BASE_OCTAL; break;
            case PM_INTEGER_BASE_FLAGS_DECIMAL: break;
            case PM_INTEGER_BASE_FLAGS_HEXADECIMAL: integer_base = PM_INTEGER_BASE_HEXADECIMAL; break;
            default: PRISM_ASSERT(false && "unreachable"); break;
        }

        pm_integer_parse(parser->arena, &node->value, integer_base, token->start, token->end);
    }

    return node;
}

/**
 * Allocate and initialize a new IntegerNode node from an INTEGER_IMAGINARY
 * token.
 */
static pm_imaginary_node_t *
pm_integer_node_imaginary_create(pm_parser_t *parser, pm_node_flags_t base, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_INTEGER_IMAGINARY);

    return pm_imaginary_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        UP(pm_integer_node_create(parser, base, &((pm_token_t) {
            .type = PM_TOKEN_INTEGER,
            .start = token->start,
            .end = token->end - 1
        })))
    );
}

/**
 * Allocate and initialize a new RationalNode node from an INTEGER_RATIONAL
 * token.
 */
static pm_rational_node_t *
pm_integer_node_rational_create(pm_parser_t *parser, pm_node_flags_t base, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_INTEGER_RATIONAL);

    pm_rational_node_t *node = pm_rational_node_new(
        parser->arena,
        ++parser->node_id,
        base | PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        ((pm_integer_t) { 0 }),
        pm_integer_uint64(1)
    );

    pm_integer_base_t integer_base = PM_INTEGER_BASE_DECIMAL;
    switch (base) {
        case PM_INTEGER_BASE_FLAGS_BINARY: integer_base = PM_INTEGER_BASE_BINARY; break;
        case PM_INTEGER_BASE_FLAGS_OCTAL: integer_base = PM_INTEGER_BASE_OCTAL; break;
        case PM_INTEGER_BASE_FLAGS_DECIMAL: break;
        case PM_INTEGER_BASE_FLAGS_HEXADECIMAL: integer_base = PM_INTEGER_BASE_HEXADECIMAL; break;
        default: PRISM_ASSERT(false && "unreachable"); break;
    }

    pm_integer_parse(parser->arena, &node->numerator, integer_base, token->start, token->end - 1);

    return node;
}

/**
 * Allocate and initialize a new IntegerNode node from an
 * INTEGER_RATIONAL_IMAGINARY token.
 */
static pm_imaginary_node_t *
pm_integer_node_rational_imaginary_create(pm_parser_t *parser, pm_node_flags_t base, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_INTEGER_RATIONAL_IMAGINARY);

    return pm_imaginary_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token),
        UP(pm_integer_node_rational_create(parser, base, &((pm_token_t) {
            .type = PM_TOKEN_INTEGER_RATIONAL,
            .start = token->start,
            .end = token->end - 1
        })))
    );
}

/**
 * Allocate and initialize a new InNode node.
 */
static pm_in_node_t *
pm_in_node_create(pm_parser_t *parser, pm_node_t *pattern, pm_statements_node_t *statements, const pm_token_t *in_keyword, const pm_token_t *then_keyword) {
    uint32_t start = PM_TOKEN_START(parser, in_keyword);
    uint32_t end;

    if (statements != NULL) {
        end = PM_NODE_END(statements);
    } else if (then_keyword != NULL) {
        end = PM_TOKEN_END(parser, then_keyword);
    } else {
        end = PM_NODE_END(pattern);
    }

    return pm_in_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_BOUNDS(start, end),
        pattern,
        statements,
        TOK2LOC(parser, in_keyword),
        NTOK2LOC(parser, then_keyword)
    );
}

/**
 * Allocate and initialize a new InstanceVariableAndWriteNode node.
 */
static pm_instance_variable_and_write_node_t *
pm_instance_variable_and_write_node_create(pm_parser_t *parser, pm_instance_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_instance_variable_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new InstanceVariableOperatorWriteNode node.
 */
static pm_instance_variable_operator_write_node_t *
pm_instance_variable_operator_write_node_create(pm_parser_t *parser, pm_instance_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    return pm_instance_variable_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1)
    );
}

/**
 * Allocate and initialize a new InstanceVariableOrWriteNode node.
 */
static pm_instance_variable_or_write_node_t *
pm_instance_variable_or_write_node_create(pm_parser_t *parser, pm_instance_variable_read_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_instance_variable_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->name,
        target->base.location,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new InstanceVariableReadNode node.
 */
static pm_instance_variable_read_node_t *
pm_instance_variable_read_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_INSTANCE_VARIABLE);

    return pm_instance_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token),
        pm_parser_constant_id_token(parser, token)
    );
}

/**
 * Initialize a new InstanceVariableWriteNode node from an InstanceVariableRead
 * node.
 */
static pm_instance_variable_write_node_t *
pm_instance_variable_write_node_create(pm_parser_t *parser, pm_instance_variable_read_node_t *read_node, pm_token_t *operator, pm_node_t *value) {
    return pm_instance_variable_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(read_node, value),
        read_node->name,
        read_node->base.location,
        value,
        TOK2LOC(parser, operator)
    );
}

/**
 * Update the flags of an interpolated symbol, regular expression, or xstring
 * node for one of its parts, and mark string parts as frozen static literals.
 * Nested interpolated strings that are static literals keep the node static.
 */
static void
pm_interpolated_part_flags(pm_node_flags_t *flags, pm_node_t *part, bool unwrap_begin) {
    switch (PM_NODE_TYPE(part)) {
        case PM_STRING_NODE:
            pm_node_flag_set_frozen_string(part);
            break;
        case PM_EMBEDDED_STATEMENTS_NODE: {
            pm_embedded_statements_node_t *cast = (pm_embedded_statements_node_t *) part;
            pm_node_t *embedded = unwrap_begin
                ? pm_statements_node_single_expression_unwrap(cast->statements)
                : pm_statements_node_single_expression(cast->statements);

            if (embedded == NULL) {
                // If there are no statements or more than one statement, then
                // we lose the static literal flag.
                *flags &= (pm_node_flags_t) ~PM_NODE_FLAG_STATIC_LITERAL;
            } else if (PM_NODE_TYPE_P(embedded, PM_STRING_NODE)) {
                // If the embedded statement is a string, then we can keep the
                // static literal flag and mark the string as frozen.
                pm_node_flag_set_frozen_string(embedded);
            } else if (PM_NODE_TYPE_P(embedded, PM_INTERPOLATED_STRING_NODE) && PM_NODE_FLAG_P(embedded, PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE)) {
                /* An interpolated string whose value is known while parsing
                 * keeps the static literal flag, frozen or not, since only its
                 * value is interpolated. */
            } else {
                // Otherwise we lose the static literal flag.
                *flags &= (pm_node_flags_t) ~PM_NODE_FLAG_STATIC_LITERAL;
            }

            break;
        }
        case PM_EMBEDDED_VARIABLE_NODE:
            *flags &= (pm_node_flags_t) ~PM_NODE_FLAG_STATIC_LITERAL;
            break;
        default:
            PRISM_ASSERT(false && "unexpected node type");
            break;
    }
}

/**
 * The location of an interpolated string or symbol node. Parts are appended in
 * source order, so without an opening the node starts at its first part, and
 * it ends at the later of its closing and its last part.
 */
static pm_location_t
pm_interpolated_location(const pm_parser_t *parser, const pm_token_t *opening, const pm_node_list_t *parts, const pm_token_t *closing) {
    uint32_t start = 0;
    uint32_t end = closing == NULL ? 0 : PM_TOKEN_END(parser, closing);

    if (opening != NULL) {
        start = PM_TOKEN_START(parser, opening);
        if (closing == NULL) end = PM_TOKEN_END(parser, opening);
    } else if (parts->size > 0) {
        start = PM_NODE_START(parts->nodes[0]);
    }

    if (parts->size > 0 && PM_NODE_END(parts->nodes[parts->size - 1]) > end) {
        end = PM_NODE_END(parts->nodes[parts->size - 1]);
    }

    return PM_LOCATION_INIT_BOUNDS(start, end);
}

/**
 * Allocate and initialize a new InterpolatedRegularExpressionNode node from its
 * open list of parts.
 */
static pm_interpolated_regular_expression_node_t *
pm_interpolated_regular_expression_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_node_list_t *parts, const pm_token_t *closing) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, parts);

    pm_node_flags_t flags = PM_NODE_FLAG_STATIC_LITERAL;
    for (size_t idx = 0; idx < parts->size; ++idx) {
        pm_node_t *part = parts->nodes[idx];
        pm_interpolated_part_flags(&flags, part, true);
        if (!PM_NODE_TYPE_P(part, PM_STRING_NODE)) flags |= PM_REGULAR_EXPRESSION_FLAGS_CONTAINS_INTERPOLATION;
    }
    flags |= pm_regular_expression_flags_create(parser, closing);

    return pm_interpolated_regular_expression_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        *parts,
        TOK2LOC(parser, closing)
    );
}

/* Adjacent strings retain their literal content. An interpolation can become
 * part of the surrounding literal text when a squiggly heredoc is dedented. */
static inline bool
pm_string_part_literal_content_p(const pm_node_t *part, bool dedent) {
    switch (PM_NODE_TYPE(part)) {
        case PM_STRING_NODE:
            return true;
        case PM_INTERPOLATED_STRING_NODE:
            return PM_NODE_FLAG_P(part, PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT);
        case PM_EMBEDDED_STATEMENTS_NODE:
            return dedent && PM_NODE_FLAG_P(part, PM_EMBEDDED_STATEMENTS_NODE_FLAGS_LITERAL_CONTENT);
        default:
            return false;
    }
}

/**
 * Allocate and initialize a new InterpolatedStringNode node from its open list
 * of parts, which are processed in order to compute its flags.
 *
 * This has some somewhat complicated semantics, because we need to update
 * multiple flags that have somewhat confusing interactions.
 *
 * PM_NODE_FLAG_STATIC_LITERAL describes the contents of the string. A string
 * with known contents can still be mutable. The compiler also checks
 * PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT and frozen_string_literal
 * to decide whether it can reuse a frozen string.
 *
 * PM_INTERPOLATED_STRING_NODE_FLAGS_FROZEN indicates that the string should be
 * explicitly frozen. This will only happen if the string is comprised entirely
 * of string parts that are themselves static literals and frozen.
 *
 * PM_INTERPOLATED_STRING_NODE_FLAGS_MUTABLE indicates that the string should
 * be explicitly marked as mutable. This will happen from
 * `--disable-frozen-string-literal` or `# frozen_string_literal: false`. This
 * is necessary to indicate that the string should be left up to the runtime,
 * which could potentially use a chilled string otherwise.
 *
 * PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE indicates that the value of
 * the string is known while parsing, whether or not it is frozen. It is kept
 * for as long as every part is a string literal or a string with this flag.
 */
static pm_interpolated_string_node_t *
pm_interpolated_string_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_node_list_t *parts, const pm_token_t *closing, bool dedent) {
#define CLEAR_FLAGS() \
    flags = (pm_node_flags_t) (flags & ~(PM_NODE_FLAG_STATIC_LITERAL | PM_INTERPOLATED_STRING_NODE_FLAGS_FROZEN | PM_INTERPOLATED_STRING_NODE_FLAGS_MUTABLE))

#define MUTABLE_FLAGS() \
    flags = (pm_node_flags_t) ((flags | PM_INTERPOLATED_STRING_NODE_FLAGS_MUTABLE) & ~PM_INTERPOLATED_STRING_NODE_FLAGS_FROZEN)

    pm_node_list_finalize(&parser->node_chunks, parser->arena, parts);
    pm_location_t location = pm_interpolated_location(parser, opening, parts, closing);

    pm_node_flags_t flags = PM_NODE_FLAG_STATIC_LITERAL | PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE | PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT;
    if (dedent) flags |= PM_INTERPOLATED_STRING_NODE_FLAGS_DEDENTED;

    switch (parser->frozen_string_literal) {
        case PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED:
            flags |= PM_INTERPOLATED_STRING_NODE_FLAGS_MUTABLE;
            break;
        case PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED:
            flags |= PM_INTERPOLATED_STRING_NODE_FLAGS_FROZEN;
            break;
    }

    for (size_t idx = 0; idx < parts->size; ++idx) {
        pm_node_t *part = parts->nodes[idx];
        if (!pm_string_part_literal_content_p(part, dedent)) {
            flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_LITERAL_CONTENT;
        }

        switch (PM_NODE_TYPE(part)) {
            case PM_STRING_NODE:
                // If inner string is not frozen, it stops being a static literal. We should *not* clear other flags,
                // because concatenating two frozen strings (`'foo' 'bar'`) is still frozen. This holds true for
                // as long as this interpolation only consists of other string literals.
                if (!PM_NODE_FLAG_P(part, PM_STRING_FLAGS_FROZEN)) {
                    flags &= (pm_node_flags_t) ~PM_NODE_FLAG_STATIC_LITERAL;
                }
                pm_node_flag_set_frozen_string(part);
                break;
            case PM_INTERPOLATED_STRING_NODE:
                if (PM_NODE_FLAG_P(part, PM_NODE_FLAG_STATIC_LITERAL)) {
                    // If the string that we're concatenating is a static literal,
                    // then we can keep the static literal flag for this string.
                } else {
                    // Otherwise, we lose the static literal flag here and we should
                    // also clear the mutability flags.
                    CLEAR_FLAGS();
                }

                if (!PM_NODE_FLAG_P(part, PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE)) {
                    flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE;
                }
                break;
            case PM_EMBEDDED_STATEMENTS_NODE: {
                pm_embedded_statements_node_t *cast = (pm_embedded_statements_node_t *) part;
                pm_node_t *embedded = pm_statements_node_single_expression(cast->statements);

                if (embedded == NULL) {
                    // If we're embedding multiple statements or no statements, then
                    // the string is no longer a static literal.
                    CLEAR_FLAGS();
                } else if (PM_NODE_TYPE_P(embedded, PM_STRING_NODE)) {
                    // If the embedded statement is a string, then we can make that
                    // string as frozen and static literal, and not touch the static
                    // literal status of this string.
                    pm_node_flag_set_frozen_string(embedded);

                    if (flags & PM_NODE_FLAG_STATIC_LITERAL) {
                        MUTABLE_FLAGS();
                    }
                } else if (PM_NODE_TYPE_P(embedded, PM_INTERPOLATED_STRING_NODE) && PM_NODE_FLAG_P(embedded, PM_NODE_FLAG_STATIC_LITERAL)) {
                    // If the embedded statement is an interpolated string, but that
                    // string is marked as static literal, then we can keep our
                    // static literal status for this string.
                    if (flags & PM_NODE_FLAG_STATIC_LITERAL) {
                        MUTABLE_FLAGS();
                    }
                } else {
                    // In all other cases, we lose the static literal flag here and
                    // become mutable.
                    CLEAR_FLAGS();
                }

                if (embedded == NULL || !(PM_NODE_TYPE_P(embedded, PM_STRING_NODE) || (PM_NODE_TYPE_P(embedded, PM_INTERPOLATED_STRING_NODE) && PM_NODE_FLAG_P(embedded, PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE)))) {
                    flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE;
                }

                break;
            }
            case PM_EMBEDDED_VARIABLE_NODE:
                // Embedded variables clear static literal, which means we also
                // should clear the mutability flags.
                CLEAR_FLAGS();
                flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE;
                break;
            case PM_X_STRING_NODE:
            case PM_INTERPOLATED_X_STRING_NODE:
            case PM_SYMBOL_NODE:
            case PM_INTERPOLATED_SYMBOL_NODE:
                // These will only happen in error cases. But we want to handle it
                // here so that we don't fail the assertion.
                CLEAR_FLAGS();
                flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE;
                parts->nodes[idx] = UP(pm_error_recovery_node_create_unexpected(parser, part));
                break;
            case PM_ERROR_RECOVERY_NODE:
                CLEAR_FLAGS();
                flags &= (pm_node_flags_t) ~PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE;
                break;
            default:
                PRISM_ASSERT(false && "unexpected node type");
                break;
        }
    }

    return pm_interpolated_string_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        location,
        NTOK2LOC(parser, opening),
        *parts,
        NTOK2LOC(parser, closing)
    );

#undef CLEAR_FLAGS
#undef MUTABLE_FLAGS
}

/**
 * Allocate and initialize a new InterpolatedXStringNode node from its open list
 * of parts. A backtick call can receive literal command text.
 */
static pm_interpolated_x_string_node_t *
pm_interpolated_xstring_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_node_list_t *parts, const pm_token_t *closing, bool dedent) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, parts);

    bool heredoc = opening->type == PM_TOKEN_HEREDOC_START;
    pm_node_flags_t flags = PM_INTERPOLATED_X_STRING_NODE_FLAGS_LITERAL_CONTENT;
    for (size_t idx = 0; idx < parts->size; ++idx) {
        pm_node_t *part = parts->nodes[idx];
        if (!pm_string_part_literal_content_p(part, dedent)) {
            flags &= (pm_node_flags_t) ~PM_INTERPOLATED_X_STRING_NODE_FLAGS_LITERAL_CONTENT;
        }
        /* Heredoc parts keep their original flags. */
        if (!heredoc) pm_interpolated_part_flags(&flags, part, false);
    }

    return pm_interpolated_x_string_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        heredoc ? TOK2LOC(parser, opening) : PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        *parts,
        TOK2LOC(parser, closing)
    );
}

/**
 * Create a local variable read that is reading the implicit 'it' variable.
 */
static pm_it_local_variable_read_node_t *
pm_it_local_variable_read_node_create(pm_parser_t *parser, const pm_token_t *name) {
    return pm_it_local_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name)
    );
}

/**
 * Allocate and initialize a new ItParametersNode node.
 */
static pm_it_parameters_node_t *
pm_it_parameters_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *closing) {
    return pm_it_parameters_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing)
    );
}

/**
 * Allocate a new KeywordHashNode node.
 */
static pm_keyword_hash_node_t *
pm_keyword_hash_node_create(pm_parser_t *parser, pm_hash_elements_t *elements) {
    pm_node_list_t *nodes = &elements->nodes;
    pm_node_list_finalize(&parser->node_chunks, parser->arena, nodes);

    uint32_t start = 0;
    uint32_t end = 0;

    if (nodes->size > 0) {
        start = PM_NODE_START(nodes->nodes[0]);
        end = PM_NODE_END(nodes->nodes[nodes->size - 1]);
    }

    pm_node_flags_t flags = elements->non_symbol_keys ? 0 : PM_KEYWORD_HASH_NODE_FLAGS_SYMBOL_KEYS;
    if (!elements->contains_assoc) flags |= PM_KEYWORD_HASH_NODE_FLAGS_CONTAINS_ONLY_SPLATS;

    return pm_keyword_hash_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_BOUNDS(start, end),
        *nodes
    );
}

/**
 * Allocate and initialize a new RequiredKeywordParameterNode node.
 */
static pm_required_keyword_parameter_node_t *
pm_required_keyword_parameter_node_create(pm_parser_t *parser, const pm_token_t *name) {
    return pm_required_keyword_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_parser_constant_id_raw(parser, name->start, name->end - 1),
        TOK2LOC(parser, name)
    );
}

/**
 * Allocate a new OptionalKeywordParameterNode node.
 */
static pm_optional_keyword_parameter_node_t *
pm_optional_keyword_parameter_node_create(pm_parser_t *parser, const pm_token_t *name, pm_node_t *value) {
    return pm_optional_keyword_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, name, value),
        pm_parser_constant_id_raw(parser, name->start, name->end - 1),
        TOK2LOC(parser, name),
        value
    );
}

/**
 * Allocate a new KeywordRestParameterNode node.
 */
static pm_keyword_rest_parameter_node_t *
pm_keyword_rest_parameter_node_create(pm_parser_t *parser, const pm_token_t *operator, const pm_token_t *name) {
    return pm_keyword_rest_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (name == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKENS(parser, operator, name),
        name == NULL ? 0 : pm_parser_constant_id_token(parser, name),
        NTOK2LOC(parser, name),
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate a new LambdaNode node.
 */
static pm_lambda_node_t *
pm_lambda_node_create(
    pm_parser_t *parser,
    pm_constant_id_list_t *locals,
    const pm_token_t *operator,
    const pm_token_t *opening,
    const pm_token_t *closing,
    pm_node_t *parameters,
    pm_node_t *body
) {
    return pm_lambda_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, operator, closing),
        *locals,
        TOK2LOC(parser, operator),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing),
        parameters,
        body
    );
}

/**
 * Allocate and initialize a new LocalVariableAndWriteNode node.
 */
static pm_local_variable_and_write_node_t *
pm_local_variable_and_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value, pm_constant_id_t name, uint32_t depth) {
    PRISM_ASSERT(PM_NODE_TYPE_P(target, PM_LOCAL_VARIABLE_READ_NODE) || PM_NODE_TYPE_P(target, PM_IT_LOCAL_VARIABLE_READ_NODE) || PM_NODE_TYPE_P(target, PM_CALL_NODE));
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);

    return pm_local_variable_and_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->location,
        TOK2LOC(parser, operator),
        value,
        name,
        depth
    );
}

/**
 * Allocate and initialize a new LocalVariableOperatorWriteNode node.
 */
static pm_local_variable_operator_write_node_t *
pm_local_variable_operator_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value, pm_constant_id_t name, uint32_t depth) {
    return pm_local_variable_operator_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->location,
        TOK2LOC(parser, operator),
        value,
        name,
        pm_parser_constant_id_raw(parser, operator->start, operator->end - 1),
        depth
    );
}

/**
 * Allocate and initialize a new LocalVariableOrWriteNode node.
 */
static pm_local_variable_or_write_node_t *
pm_local_variable_or_write_node_create(pm_parser_t *parser, pm_node_t *target, const pm_token_t *operator, pm_node_t *value, pm_constant_id_t name, uint32_t depth) {
    PRISM_ASSERT(PM_NODE_TYPE_P(target, PM_LOCAL_VARIABLE_READ_NODE) || PM_NODE_TYPE_P(target, PM_IT_LOCAL_VARIABLE_READ_NODE) || PM_NODE_TYPE_P(target, PM_CALL_NODE));
    PRISM_ASSERT(operator->type == PM_TOKEN_PIPE_PIPE_EQUAL);

    return pm_local_variable_or_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(target, value),
        target->location,
        TOK2LOC(parser, operator),
        value,
        name,
        depth
    );
}

/**
 * Allocate a new LocalVariableReadNode node with constant_id.
 */
static pm_local_variable_read_node_t *
pm_local_variable_read_node_create_constant_id(pm_parser_t *parser, const pm_token_t *name, pm_constant_id_t name_id, uint32_t depth, bool missing) {
    if (!missing) {
        PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, name_id) == (int) depth);
        pm_locals_read(parser, name_id);
    }

    return pm_local_variable_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        name_id,
        depth
    );
}

/**
 * Allocate and initialize a new LocalVariableReadNode node for a missing local
 * variable. (This will only happen when there is a syntax error.)
 */
static pm_local_variable_read_node_t *
pm_local_variable_read_node_missing_create(pm_parser_t *parser, const pm_token_t *name, uint32_t depth) {
    pm_constant_id_t name_id = pm_parser_constant_id_token(parser, name);
    return pm_local_variable_read_node_create_constant_id(parser, name, name_id, depth, true);
}

/**
 * Allocate and initialize a new LocalVariableWriteNode node.
 */
static pm_local_variable_write_node_t *
pm_local_variable_write_node_create(pm_parser_t *parser, pm_constant_id_t name, uint32_t depth, pm_node_t *value, const pm_location_t *name_loc, const pm_token_t *operator) {
    return pm_local_variable_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        ((pm_location_t) { .start = name_loc->start, .length = PM_NODE_END(value) - name_loc->start }),
        name,
        depth,
        *name_loc,
        value,
        TOK2LOC(parser, operator)
    );
}

/**
 * Returns true if the given bounds comprise `it`.
 */
static PRISM_INLINE bool
pm_token_is_it(const uint8_t *start, const uint8_t *end) {
    return (end - start == 2) && (start[0] == 'i') && (start[1] == 't');
}

/**
 * Returns true if the given name is a numbered parameter (_1 through _9).
 */
static PRISM_INLINE bool
pm_name_is_numbered_parameter(const uint8_t *name, size_t length) {
    return length == 2 && name[0] == '_' && name[1] != '0' && pm_char_is_decimal_digit(name[1]);
}

static PRISM_INLINE bool
pm_token_is_numbered_parameter(const pm_parser_t *parser, uint32_t start, uint32_t length) {
    return pm_name_is_numbered_parameter(parser->start + start, length);
}

/**
 * Report a reserved numbered parameter at the original spelling of its name.
 */
static PRISM_INLINE void
pm_refute_numbered_parameter(pm_parser_t *parser, pm_location_t location, const uint8_t *name, size_t length) {
    if (pm_name_is_numbered_parameter(name, length)) {
        pm_diagnostic_list_append_slice(
            &parser->metadata_arena,
            &parser->error_list,
            location.start,
            location.length,
            PM_ERR_PARAMETER_NUMBERED_RESERVED,
            pm_diagnostic_slice(name, length)
        );
    }
}

static PRISM_INLINE void
pm_refute_numbered_parameter_at(pm_parser_t *parser, pm_location_t location) {
    pm_refute_numbered_parameter(parser, location, parser->start + location.start, location.length);
}

/**
 * Allocate and initialize a new LocalVariableTargetNode node with the given
 * name and depth.
 */
static pm_local_variable_target_node_t *
pm_local_variable_target_node_create(pm_parser_t *parser, const pm_location_t *location, pm_constant_id_t name, uint32_t depth) {
    const pm_constant_t *constant = pm_constant_pool_id_to_constant(&parser->constant_pool, name);
    pm_refute_numbered_parameter(parser, *location, constant->start, constant->length);

    return pm_local_variable_target_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = location->start, .length = location->length }),
        name,
        depth
    );
}

/**
 * Allocate and initialize a new MatchPredicateNode node.
 */
static pm_match_predicate_node_t *
pm_match_predicate_node_create(pm_parser_t *parser, pm_node_t *value, pm_node_t *pattern, const pm_token_t *operator) {
    pm_assert_value_expression(parser, value);

    return pm_match_predicate_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(value, pattern),
        value,
        pattern,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new MatchRequiredNode node.
 */
static pm_match_required_node_t *
pm_match_required_node_create(pm_parser_t *parser, pm_node_t *value, pm_node_t *pattern, const pm_token_t *operator) {
    pm_assert_value_expression(parser, value);

    return pm_match_required_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(value, pattern),
        value,
        pattern,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new MatchWriteNode node.
 */
static pm_match_write_node_t *
pm_match_write_node_create(pm_parser_t *parser, pm_call_node_t *call, pm_node_list_t *targets) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, targets);

    return pm_match_write_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODE(call),
        call,
        *targets
    );
}

/**
 * Allocate a new ModuleNode node.
 */
static pm_module_node_t *
pm_module_node_create(pm_parser_t *parser, pm_constant_id_list_t *locals, const pm_token_t *module_keyword, pm_node_t *constant_path, const pm_token_t *name, pm_node_t *body, const pm_token_t *end_keyword) {
    pm_constant_id_list_t module_locals = { .ids = NULL, .size = 0 };
    if (locals != NULL) module_locals = *locals;

    return pm_module_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, module_keyword, end_keyword),
        module_locals,
        TOK2LOC(parser, module_keyword),
        constant_path,
        body,
        TOK2LOC(parser, end_keyword),
        pm_parser_constant_id_token(parser, name)
    );
}

/**
 * The targets of a MultiTargetNode node that is still being parsed, in source
 * order. The first rest among them divides the lefts from the rights.
 */
typedef struct {
    /* The open list of every target, including the rests. */
    pm_node_list_t nodes;

    /* The first splat or implicit rest, or NULL if there has not been one. */
    pm_node_t *rest;

    /* The index of the first rest in nodes, which is only set with rest. */
    uint32_t rest_index;
} pm_multi_targets_t;

/**
 * Append a target to the targets of a MultiTargetNode node. Any rest after the
 * first is an error, and it is kept among the rights.
 */
static void
pm_multi_targets_append(pm_parser_t *parser, pm_multi_targets_t *targets, pm_node_t *target) {
    if (PM_NODE_TYPE_P(target, PM_SPLAT_NODE) || PM_NODE_TYPE_P(target, PM_IMPLICIT_REST_NODE)) {
        if (targets->rest == NULL) {
            targets->rest = target;
            targets->rest_index = targets->nodes.size;
        } else if (PM_NODE_TYPE_P(target, PM_SPLAT_NODE)) {
            pm_parser_err_node(parser, target, PM_ERR_MULTI_ASSIGN_MULTI_SPLATS);
        } else {
            pm_parser_err_token_content(parser, &parser->current, PM_ERR_MULTI_ASSIGN_UNEXPECTED_REST);
        }
    }

    pm_node_list_open_append(&parser->node_chunks, &targets->nodes, target);
}

/**
 * Allocate and initialize new MultiTargetNode node from its targets, of which
 * there is at least one, and its parentheses, if it has them. The lefts and
 * rights share the array of targets.
 */
static pm_multi_target_node_t *
pm_multi_target_node_create(pm_parser_t *parser, pm_multi_targets_t *targets, const pm_token_t *lparen, const pm_token_t *rparen) {
    pm_node_list_t *nodes = &targets->nodes;
    pm_node_list_finalize(&parser->node_chunks, parser->arena, nodes);
    PRISM_ASSERT(nodes->size > 0);

    pm_node_list_t lefts = *nodes;
    pm_node_list_t rights = { 0 };

    if (targets->rest != NULL) {
        lefts = pm_node_list_slice(nodes, 0, targets->rest_index);
        rights = pm_node_list_slice(nodes, targets->rest_index + 1, nodes->size - targets->rest_index - 1);
    }

    pm_location_t location;
    if (lparen != NULL) {
        PRISM_ASSERT(rparen != NULL);
        location = PM_LOCATION_INIT_TOKENS(parser, lparen, rparen);
    } else {
        location = PM_LOCATION_INIT_NODES(nodes->nodes[0], nodes->nodes[nodes->size - 1]);
    }

    return pm_multi_target_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        location,
        lefts,
        targets->rest,
        rights,
        NTOK2LOC(parser, lparen),
        NTOK2LOC(parser, rparen)
    );
}

/**
 * Allocate a new MultiWriteNode node.
 */
static pm_multi_write_node_t *
pm_multi_write_node_create(pm_parser_t *parser, pm_multi_target_node_t *target, const pm_token_t *operator, pm_node_t *value) {
    /* The target is no longer necessary because we have reused its children. It
     * is arena-allocated so no explicit free is needed. */
    return pm_multi_write_node_new(
        parser->arena,
        ++parser->node_id,
        pm_implicit_array_write_flags(value, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY),
        PM_LOCATION_INIT_NODES(target, value),
        target->lefts,
        target->rest,
        target->rights,
        target->lparen_loc,
        target->rparen_loc,
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new NextNode node.
 */
static pm_next_node_t *
pm_next_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_arguments_node_t *arguments) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_NEXT);

    return pm_next_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (arguments == NULL) ? PM_LOCATION_INIT_TOKEN(parser, keyword) : PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, arguments),
        arguments,
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate and initialize a new NilNode node.
 */
static pm_nil_node_t *
pm_nil_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_NIL);

    return pm_nil_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new NoKeywordsParameterNode node.
 */
static pm_no_block_parameter_node_t *
pm_no_block_parameter_node_create(pm_parser_t *parser, const pm_token_t *operator, const pm_token_t *keyword) {
    PRISM_ASSERT(operator->type == PM_TOKEN_AMPERSAND || operator->type == PM_TOKEN_UAMPERSAND);
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_NIL);

    return pm_no_block_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, operator, keyword),
        TOK2LOC(parser, operator),
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate and initialize a new NoKeywordsParameterNode node.
 */
static pm_no_keywords_parameter_node_t *
pm_no_keywords_parameter_node_create(pm_parser_t *parser, const pm_token_t *operator, const pm_token_t *keyword) {
    PRISM_ASSERT(operator->type == PM_TOKEN_USTAR_STAR || operator->type == PM_TOKEN_STAR_STAR);
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_NIL);

    return pm_no_keywords_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, operator, keyword),
        TOK2LOC(parser, operator),
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate and initialize a new NumberedParametersNode node.
 */
static pm_numbered_parameters_node_t *
pm_numbered_parameters_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *closing, uint8_t maximum) {
    return pm_numbered_parameters_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        maximum
    );
}

/**
 * Parse the decimal number represented by the range of bytes. Returns
 * 0 if the number is greater than the maximum value representable by a numbered
 * reference. This function assumes that the range of bytes has already been
 * validated to contain only decimal digits.
 */
static uint32_t
pm_numbered_reference_read_node_number(pm_parser_t *parser, const pm_token_t *token) {
/**
 * The maximum numbered reference value is defined as the maximum value that an
 * integer can hold minus 1 bit for CRuby instruction sequence operand tagging.
 */
#define NTH_REF_MAX ((uint64_t) (uint32_t) (INT_MAX >> 1))

    const uint8_t *start = token->start + 1;
    ptrdiff_t diff = token->end - start;
    PRISM_ASSERT(diff > 0);

    size_t length = (size_t) diff;
    uint64_t value = 0;

    for (size_t idx = 0; idx < length; ++idx) {
        value = value * 10 + (uint64_t) (start[idx] - '0');

        if (value > NTH_REF_MAX) {
            pm_diagnostic_list_append_slice(
                &parser->metadata_arena,
                &parser->warning_list,
                U32(start - parser->start),
                U32(length),
                PM_WARN_INVALID_NUMBERED_REFERENCE,
                pm_diagnostic_slice(token->start, length + 1)
            );
            value = 0;
            break;
        }
    }

    return (uint32_t) value;

#undef NTH_REF_MAX
}

/**
 * Allocate and initialize a new NthReferenceReadNode node.
 */
static pm_numbered_reference_read_node_t *
pm_numbered_reference_read_node_create(pm_parser_t *parser, const pm_token_t *name) {
    PRISM_ASSERT(name->type == PM_TOKEN_NUMBERED_REFERENCE);

    return pm_numbered_reference_read_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, name),
        pm_numbered_reference_read_node_number(parser, name)
    );
}

/**
 * Allocate a new OptionalParameterNode node.
 */
static pm_optional_parameter_node_t *
pm_optional_parameter_node_create(pm_parser_t *parser, const pm_token_t *name, const pm_token_t *operator, pm_node_t *value) {
    return pm_optional_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, name, value),
        pm_parser_constant_id_token(parser, name),
        TOK2LOC(parser, name),
        TOK2LOC(parser, operator),
        value
    );
}

/**
 * Allocate and initialize a new OrNode node.
 */
static pm_or_node_t *
pm_or_node_create(pm_parser_t *parser, pm_node_t *left, const pm_token_t *operator, pm_node_t *right) {
    pm_assert_value_expression(parser, left);

    return pm_or_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(left, right),
        left,
        right,
        TOK2LOC(parser, operator)
    );
}

/**
 * The parameters of a ParametersNode node that is still being parsed. The lists
 * are open, and the location grows to cover each parameter as it is added.
 */
typedef struct {
    /* The location covering every parameter added so far. */
    pm_location_t location;

    /* The required parameters before any optional or rest parameter. */
    pm_node_list_t requireds;

    /* The optional parameters. */
    pm_node_list_t optionals;

    /* The rest parameter, or NULL if there is not one. */
    pm_node_t *rest;

    /* The required parameters after an optional or rest parameter. */
    pm_node_list_t posts;

    /* The keyword parameters. */
    pm_node_list_t keywords;

    /* The keyword rest parameter, or NULL if there is not one. */
    pm_node_t *keyword_rest;

    /* The block parameter, or NULL if there is not one. */
    pm_node_t *block;
} pm_parameters_t;

/**
 * Extend the location of the parameters to cover the given parameter.
 * Parameters can be added out of source order during error recovery, so the
 * location takes the earliest start and the latest end.
 */
static void
pm_parameters_location_extend(pm_parameters_t *params, const pm_node_t *param) {
    params->location = params->location.length == 0
        ? param->location
        : pm_location_join(params->location, param->location);
}

/**
 * Append a required parameter to the parameters.
 */
static void
pm_parameters_requireds_append(pm_parser_t *parser, pm_parameters_t *params, pm_node_t *param) {
    pm_parameters_location_extend(params, param);
    pm_node_list_open_append(&parser->node_chunks, &params->requireds, param);
}

/**
 * Append an optional parameter to the parameters.
 */
static void
pm_parameters_optionals_append(pm_parser_t *parser, pm_parameters_t *params, pm_optional_parameter_node_t *param) {
    pm_parameters_location_extend(params, UP(param));
    pm_node_list_open_append(&parser->node_chunks, &params->optionals, UP(param));
}

/**
 * Append a post optional arguments parameter to the parameters.
 */
static void
pm_parameters_posts_append(pm_parser_t *parser, pm_parameters_t *params, pm_node_t *param) {
    pm_parameters_location_extend(params, param);
    pm_node_list_open_append(&parser->node_chunks, &params->posts, param);
}

/**
 * Set the rest parameter of the parameters.
 */
static void
pm_parameters_rest_set(pm_parameters_t *params, pm_node_t *param) {
    pm_parameters_location_extend(params, param);
    params->rest = param;
}

/**
 * Append a keyword parameter to the parameters.
 */
static void
pm_parameters_keywords_append(pm_parser_t *parser, pm_parameters_t *params, pm_node_t *param) {
    pm_parameters_location_extend(params, param);
    pm_node_list_open_append(&parser->node_chunks, &params->keywords, param);
}

/**
 * Set the keyword rest parameter of the parameters.
 */
static void
pm_parameters_keyword_rest_set(pm_parameters_t *params, pm_node_t *param) {
    PRISM_ASSERT(params->keyword_rest == NULL);
    pm_parameters_location_extend(params, param);
    params->keyword_rest = param;
}

/**
 * Set the block parameter of the parameters.
 */
static void
pm_parameters_block_set(pm_parameters_t *params, pm_node_t *param) {
    PRISM_ASSERT(params->block == NULL);
    pm_parameters_location_extend(params, param);
    params->block = param;
}

/**
 * Allocate and initialize a new ParametersNode node from its parameters.
 */
static pm_parameters_node_t *
pm_parameters_node_create(pm_parser_t *parser, pm_parameters_t *params) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &params->requireds);
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &params->optionals);
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &params->posts);
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &params->keywords);

    return pm_parameters_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        params->location,
        params->requireds,
        params->optionals,
        params->rest,
        params->posts,
        params->keywords,
        params->keyword_rest,
        params->block
    );
}

/**
 * Allocate a new ProgramNode node.
 */
static pm_program_node_t *
pm_program_node_create(pm_parser_t *parser, pm_constant_id_list_t *locals, pm_statements_node_t *statements) {
    return pm_program_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODE(statements),
        *locals,
        statements
    );
}

/**
 * Allocate and initialize new ParenthesesNode node.
 */
static pm_parentheses_node_t *
pm_parentheses_node_create(pm_parser_t *parser, const pm_token_t *opening, pm_node_t *body, const pm_token_t *closing, pm_node_flags_t flags) {
    return pm_parentheses_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        body,
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new PinnedExpressionNode node.
 */
static pm_pinned_expression_node_t *
pm_pinned_expression_node_create(pm_parser_t *parser, pm_node_t *expression, const pm_token_t *operator, const pm_token_t *lparen, const pm_token_t *rparen) {
    return pm_pinned_expression_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, operator, rparen),
        expression,
        TOK2LOC(parser, operator),
        TOK2LOC(parser, lparen),
        TOK2LOC(parser, rparen)
    );
}

/**
 * Allocate and initialize a new PinnedVariableNode node.
 */
static pm_pinned_variable_node_t *
pm_pinned_variable_node_create(pm_parser_t *parser, const pm_token_t *operator, pm_node_t *variable) {
    return pm_pinned_variable_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN_NODE(parser, operator, variable),
        variable,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new PostExecutionNode node.
 */
static pm_post_execution_node_t *
pm_post_execution_node_create(pm_parser_t *parser, const pm_token_t *keyword, const pm_token_t *opening, pm_statements_node_t *statements, const pm_token_t *closing) {
    return pm_post_execution_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, keyword, closing),
        statements,
        TOK2LOC(parser, keyword),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new PreExecutionNode node.
 */
static pm_pre_execution_node_t *
pm_pre_execution_node_create(pm_parser_t *parser, const pm_token_t *keyword, const pm_token_t *opening, pm_statements_node_t *statements, const pm_token_t *closing) {
    return pm_pre_execution_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, keyword, closing),
        statements,
        TOK2LOC(parser, keyword),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize new RangeNode node.
 */
static pm_range_node_t *
pm_range_node_create(pm_parser_t *parser, pm_node_t *left, const pm_token_t *operator, pm_node_t *right) {
    pm_assert_value_expression(parser, left);
    pm_assert_value_expression(parser, right);
    pm_node_flags_t flags = 0;

    // Indicate that this node is an exclusive range if the operator is `...`.
    if (operator->type == PM_TOKEN_DOT_DOT_DOT || operator->type == PM_TOKEN_UDOT_DOT_DOT) {
        flags |= PM_RANGE_FLAGS_EXCLUDE_END;
    }

    // Indicate that this node is a static literal (i.e., can be compiled with
    // a putobject in CRuby) if the left and right are implicit nil, explicit
    // nil, or integers.
    if (
        (left == NULL || PM_NODE_TYPE_P(left, PM_NIL_NODE) || PM_NODE_TYPE_P(left, PM_INTEGER_NODE)) &&
        (right == NULL || PM_NODE_TYPE_P(right, PM_NIL_NODE) || PM_NODE_TYPE_P(right, PM_INTEGER_NODE))
    ) {
        flags |= PM_NODE_FLAG_STATIC_LITERAL;
    }

    uint32_t start = left == NULL ? PM_TOKEN_START(parser, operator) : PM_NODE_START(left);
    uint32_t end = right == NULL ? PM_TOKEN_END(parser, operator) : PM_NODE_END(right);

    return pm_range_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        left,
        right,
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new RedoNode node.
 */
static pm_redo_node_t *
pm_redo_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_REDO);

    return pm_redo_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate a new initialize a new RegularExpressionNode node with the given
 * unescaped string.
 */
static pm_regular_expression_node_t *
pm_regular_expression_node_create_unescaped(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing, const pm_string_t *unescaped) {
    return pm_regular_expression_node_new(
        parser->arena,
        ++parser->node_id,
        pm_regular_expression_flags_create(parser, closing) | PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, content),
        TOK2LOC(parser, closing),
        *unescaped
    );
}

/**
 * Allocate a new initialize a new RegularExpressionNode node.
 */
static PRISM_INLINE pm_regular_expression_node_t *
pm_regular_expression_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing) {
    return pm_regular_expression_node_create_unescaped(parser, opening, content, closing, &PM_STRING_EMPTY);
}

/**
 * Allocate a new RequiredParameterNode node.
 */
static pm_required_parameter_node_t *
pm_required_parameter_node_create(pm_parser_t *parser, const pm_token_t *token) {
    return pm_required_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token),
        pm_parser_constant_id_token(parser, token)
    );
}

/**
 * Allocate a new RescueModifierNode node.
 */
static pm_rescue_modifier_node_t *
pm_rescue_modifier_node_create(pm_parser_t *parser, pm_node_t *expression, const pm_token_t *keyword, pm_node_t *rescue_expression) {
    return pm_rescue_modifier_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_NODES(expression, rescue_expression),
        expression,
        TOK2LOC(parser, keyword),
        rescue_expression
    );
}

/**
 * Allocate and initialize a new RescueNode node.
 */
static pm_rescue_node_t *
pm_rescue_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_list_t *exceptions, const pm_token_t *operator, pm_node_t *reference, const pm_token_t *then_keyword, pm_statements_node_t *statements) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, exceptions);

    uint32_t start = PM_TOKEN_START(parser, keyword);
    uint32_t end = PM_TOKEN_END(parser, keyword);

    if (exceptions->size > 0) end = PM_NODE_END(exceptions->nodes[exceptions->size - 1]);
    if (reference != NULL) end = PM_NODE_END(reference);
    if (statements != NULL && pm_statements_node_body_length(statements) > 0) end = PM_NODE_END(statements);

    return pm_rescue_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_BOUNDS(start, end),
        TOK2LOC(parser, keyword),
        *exceptions,
        NTOK2LOC(parser, operator),
        reference,
        NTOK2LOC(parser, then_keyword),
        statements,
        NULL
    );
}

/**
 * Set the subsequent of a rescue node, and update the location.
 */
static void
pm_rescue_node_subsequent_set(pm_rescue_node_t *node, pm_rescue_node_t *subsequent) {
    node->subsequent = subsequent;
    PM_NODE_LENGTH_SET_NODE(node, subsequent);
}

/**
 * Allocate a new RestParameterNode node.
 */
static pm_rest_parameter_node_t *
pm_rest_parameter_node_create(pm_parser_t *parser, const pm_token_t *operator, const pm_token_t *name) {
    return pm_rest_parameter_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (name == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKENS(parser, operator, name),
        name == NULL ? 0 : pm_parser_constant_id_token(parser, name),
        NTOK2LOC(parser, name),
        TOK2LOC(parser, operator)
    );
}

/**
 * Allocate and initialize a new RetryNode node.
 */
static pm_retry_node_t *
pm_retry_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_RETRY);

    return pm_retry_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate a new ReturnNode node.
 */
static pm_return_node_t *
pm_return_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_arguments_node_t *arguments) {
    return pm_return_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (arguments == NULL) ? PM_LOCATION_INIT_TOKEN(parser, keyword) : PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, arguments),
        TOK2LOC(parser, keyword),
        arguments
    );
}

/**
 * Allocate and initialize a new SelfNode node.
 */
static pm_self_node_t *
pm_self_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_SELF);

    return pm_self_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new ShareableConstantNode node.
 */
static pm_shareable_constant_node_t *
pm_shareable_constant_node_create(pm_parser_t *parser, pm_node_t *write, pm_shareable_constant_value_t value) {
    return pm_shareable_constant_node_new(
        parser->arena,
        ++parser->node_id,
        (pm_node_flags_t) value,
        PM_LOCATION_INIT_NODE(write),
        write
    );
}

/**
 * Allocate a new SingletonClassNode node.
 */
static pm_singleton_class_node_t *
pm_singleton_class_node_create(pm_parser_t *parser, pm_constant_id_list_t *locals, const pm_token_t *class_keyword, const pm_token_t *operator, pm_node_t *expression, pm_node_t *body, const pm_token_t *end_keyword) {
    return pm_singleton_class_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_TOKENS(parser, class_keyword, end_keyword),
        *locals,
        TOK2LOC(parser, class_keyword),
        TOK2LOC(parser, operator),
        expression,
        body,
        TOK2LOC(parser, end_keyword)
    );
}

/**
 * Allocate and initialize a new SourceEncodingNode node.
 */
static pm_source_encoding_node_t *
pm_source_encoding_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD___ENCODING__);

    return pm_source_encoding_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new SourceFileNode node.
 */
static pm_source_file_node_t*
pm_source_file_node_create(pm_parser_t *parser, const pm_token_t *file_keyword) {
    PRISM_ASSERT(file_keyword->type == PM_TOKEN_KEYWORD___FILE__);

    pm_node_flags_t flags = 0;

    switch (parser->frozen_string_literal) {
        case PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED:
            flags |= PM_STRING_FLAGS_MUTABLE;
            break;
        case PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED:
            flags |= PM_STRING_FLAGS_FROZEN;
            if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
                flags |= PM_NODE_FLAG_STATIC_LITERAL;
            }
            break;
    }

    return pm_source_file_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKEN(parser, file_keyword),
        parser->filepath
    );
}

/**
 * Allocate and initialize a new SourceLineNode node.
 */
static pm_source_line_node_t *
pm_source_line_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD___LINE__);

    return pm_source_line_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate a new SplatNode node.
 */
static pm_splat_node_t *
pm_splat_node_create(pm_parser_t *parser, const pm_token_t *operator, pm_node_t *expression) {
    return pm_splat_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        (expression == NULL) ? PM_LOCATION_INIT_TOKEN(parser, operator) : PM_LOCATION_INIT_TOKEN_NODE(parser, operator, expression),
        TOK2LOC(parser, operator),
        expression
    );
}

/**
 * Warn about a statement that follows a jump, since it can never be reached.
 */
static void
pm_statements_unreachable_check(pm_parser_t *parser, const pm_node_t *previous, pm_node_t *statement) {
    switch (PM_NODE_TYPE(previous)) {
        case PM_BREAK_NODE:
        case PM_NEXT_NODE:
        case PM_REDO_NODE:
        case PM_RETRY_NODE:
        case PM_RETURN_NODE:
            pm_parser_warn_node(parser, statement, PM_WARN_UNREACHABLE_STATEMENT);
            break;
        default:
            break;
    }
}

/**
 * The body of a StatementsNode node that is still being parsed.
 */
typedef struct {
    /** The open list of statements. */
    pm_node_list_t nodes;

    /**
     * The location covering the statements. Statements are usually in source
     * order, but error recovery inside a heredoc can resume parsing before an
     * earlier statement, so this takes the earliest start and the latest end.
     */
    pm_location_t location;

    /** Flags accumulated as statements are appended. */
    pm_node_flags_t flags;
} pm_statements_t;

/**
 * Append a statement to the body of a StatementsNode node that is still being
 * parsed.
 */
static void
pm_statements_body_append(pm_parser_t *parser, pm_statements_t *body, pm_node_t *statement, bool newline) {
    body->location = body->nodes.size == 0
        ? statement->location
        : pm_location_join(body->location, statement->location);

    if (body->nodes.size > 0) pm_statements_unreachable_check(parser, pm_node_list_open_last(&body->nodes), statement);
    pm_node_list_open_append(&parser->node_chunks, &body->nodes, statement);
    if (PM_NODE_TYPE_P(statement, PM_PRE_EXECUTION_NODE)) body->flags |= PM_STATEMENTS_FLAGS_CONTAINS_PRE_EXECUTION;
    if (newline) pm_node_flag_set(statement, PM_NODE_FLAG_NEWLINE);
}

/**
 * Allocate and initialize a new StatementsNode node from its body.
 */
static pm_statements_node_t *
pm_statements_node_create(pm_parser_t *parser, pm_statements_t *body) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, &body->nodes);

    return pm_statements_node_new(
        parser->arena,
        ++parser->node_id,
        body->flags,
        body->location,
        body->nodes
    );
}

/**
 * Allocate and initialize a new StatementsNode node holding a single statement.
 */
static pm_statements_node_t *
pm_statements_node_single_create(pm_parser_t *parser, pm_node_t *statement, bool newline) {
    if (newline) pm_node_flag_set(statement, PM_NODE_FLAG_NEWLINE);

    return pm_statements_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_TYPE_P(statement, PM_PRE_EXECUTION_NODE) ? PM_STATEMENTS_FLAGS_CONTAINS_PRE_EXECUTION : 0,
        PM_LOCATION_INIT_NODE(statement),
        pm_node_list_single(parser->arena, statement)
    );
}

/* A statement can wrap its sole expression in one or more plain begin/end blocks. */
pm_node_t *
pm_statements_node_single_expression_unwrap(const pm_statements_node_t *statements) {
    pm_node_t *node = pm_statements_node_single_expression(statements);

    while (node != NULL && PM_NODE_TYPE_P(node, PM_BEGIN_NODE)) {
        const pm_begin_node_t *begin = (const pm_begin_node_t *) node;
        if (begin->rescue_clause != NULL || begin->else_clause != NULL || begin->ensure_clause != NULL) break;
        node = pm_statements_node_single_expression(begin->statements);
    }

    return node;
}

/**
 * Get the length of the given StatementsNode node's body.
 */
static size_t
pm_statements_node_body_length(pm_statements_node_t *node) {
    return node && node->body.size;
}

/**
 * Update the location of a StatementsNode node that has already been created
 * to cover a statement that is being added to it.
 */
static PRISM_INLINE void
pm_statements_node_body_update(pm_statements_node_t *node, pm_node_t *statement) {
    node->base.location = pm_statements_node_body_length(node) == 0
        ? statement->location
        : pm_location_join(node->base.location, statement->location);
    if (PM_NODE_TYPE_P(statement, PM_PRE_EXECUTION_NODE)) pm_node_flag_set(UP(node), PM_STATEMENTS_FLAGS_CONTAINS_PRE_EXECUTION);
}

/**
 * Append a statement to a StatementsNode node that has already been created.
 */
static void
pm_statements_node_body_append(pm_parser_t *parser, pm_statements_node_t *node, pm_node_t *statement) {
    pm_statements_node_body_update(node, statement);
    if (node->body.size > 0) pm_statements_unreachable_check(parser, node->body.nodes[node->body.size - 1], statement);

    pm_node_list_append(parser->arena, &node->body, statement);
    pm_node_flag_set(statement, PM_NODE_FLAG_NEWLINE);
}

/**
 * Prepend a statement to a StatementsNode node that has already been created.
 */
static void
pm_statements_node_body_prepend(pm_arena_t *arena, pm_statements_node_t *node, pm_node_t *statement) {
    pm_statements_node_body_update(node, statement);
    pm_node_list_prepend_finalized(arena, &node->body, statement);
    pm_node_flag_set(statement, PM_NODE_FLAG_NEWLINE);
}

/**
 * Allocate a new StringNode node with the current string on the parser.
 */
static PRISM_INLINE pm_string_node_t *
pm_string_node_create_unescaped(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing, const pm_string_t *string) {
    pm_node_flags_t flags = 0;

    switch (parser->frozen_string_literal) {
        case PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED:
            flags = PM_STRING_FLAGS_MUTABLE;
            break;
        case PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED:
            flags = PM_NODE_FLAG_STATIC_LITERAL | PM_STRING_FLAGS_FROZEN;
            break;
    }

    uint32_t start = PM_TOKEN_START(parser, opening == NULL ? content : opening);
    uint32_t end = PM_TOKEN_END(parser, closing == NULL ? content : closing);

    return pm_string_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        NTOK2LOC(parser, opening),
        TOK2LOC(parser, content),
        NTOK2LOC(parser, closing),
        *string
    );
}

/**
 * Allocate a new StringNode node.
 */
static pm_string_node_t *
pm_string_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing) {
    return pm_string_node_create_unescaped(parser, opening, content, closing, &PM_STRING_EMPTY);
}

/**
 * Allocate a new StringNode node and create it using the current string on the
 * parser.
 */
static pm_string_node_t *
pm_string_node_create_current_string(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing) {
    pm_string_node_t *node = pm_string_node_create_unescaped(parser, opening, content, closing, &parser->current_string);
    parser->current_string = PM_STRING_EMPTY;
    return node;
}

/**
 * Allocate and initialize a new SuperNode node.
 */
static pm_super_node_t *
pm_super_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_arguments_t *arguments) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_SUPER);

    const pm_location_t *end = pm_arguments_end(arguments);
    PRISM_ASSERT(end != NULL && "unreachable");

    return pm_super_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = PM_TOKEN_START(parser, keyword), .length = PM_LOCATION_END(end) - PM_TOKEN_START(parser, keyword) }),
        TOK2LOC(parser, keyword),
        arguments->opening_loc,
        pm_arguments_node_create(parser, arguments),
        arguments->closing_loc,
        arguments->block
    );
}

/**
 * Validate that the contents of the given symbol are all valid UTF-8.
 */
static void
parse_symbol_encoding_validate_utf8(pm_parser_t *parser, const pm_token_t *location, const pm_string_t *contents) {
    for (const uint8_t *cursor = pm_string_source(contents), *end = cursor + pm_string_length(contents); cursor < end;) {
        size_t width = pm_encoding_utf_8_char_width(cursor, end - cursor);

        if (width == 0) {
            pm_parser_err(parser, PM_TOKEN_START(parser, location), PM_TOKEN_LENGTH(location), PM_ERR_INVALID_SYMBOL);
            break;
        }

        cursor += width;
    }
}

/**
 * Validate that the contents of the given symbol are all valid in the encoding
 * of the parser.
 */
static void
parse_symbol_encoding_validate_other(pm_parser_t *parser, const pm_token_t *location, const pm_string_t *contents) {
    const pm_encoding_t *encoding = parser->encoding;

    for (const uint8_t *cursor = pm_string_source(contents), *end = cursor + pm_string_length(contents); cursor < end;) {
        size_t width = pm_encoding_char_width(encoding, cursor, end - cursor);

        if (width == 0) {
            pm_parser_err(parser, PM_TOKEN_START(parser, location), PM_TOKEN_LENGTH(location), PM_ERR_INVALID_SYMBOL);
            break;
        }

        cursor += width;
    }
}

/**
 * Ruby "downgrades" the encoding of Symbols to US-ASCII if the associated
 * encoding is ASCII-compatible and the Symbol consists only of US-ASCII code
 * points. Otherwise, the encoding may be explicitly set with an escape
 * sequence.
 *
 * If the validate flag is set, then it will check the contents of the symbol
 * to ensure that all characters are valid in the encoding.
 */
static PRISM_INLINE pm_node_flags_t
parse_symbol_encoding(pm_parser_t *parser, const pm_encoding_t *explicit_encoding, const pm_token_t *location, const pm_string_t *contents, bool validate) {
    if (explicit_encoding != NULL) {
        // A Symbol may optionally have its encoding explicitly set. This will
        // happen if an escape sequence results in a non-ASCII code point.
        if (explicit_encoding == PM_ENCODING_UTF_8_ENTRY) {
            if (validate) parse_symbol_encoding_validate_utf8(parser, location, contents);
            return PM_SYMBOL_FLAGS_FORCED_UTF8_ENCODING;
        } else if (parser->encoding == PM_ENCODING_US_ASCII_ENTRY) {
            return PM_SYMBOL_FLAGS_FORCED_BINARY_ENCODING;
        } else if (validate) {
            parse_symbol_encoding_validate_other(parser, location, contents);
        }
    } else if (pm_string_ascii_only_p(contents)) {
        // Ruby stipulates that all source files must use an ASCII-compatible
        // encoding. Thus, all symbols appearing in source are eligible for
        // "downgrading" to US-ASCII.
        return PM_SYMBOL_FLAGS_FORCED_US_ASCII_ENCODING;
    } else if (validate) {
        parse_symbol_encoding_validate_other(parser, location, contents);
    }

    return 0;
}

/**
 * Allocate and initialize a new InterpolatedSymbolNode node from its open list
 * of parts.
 */
static pm_interpolated_symbol_node_t *
pm_interpolated_symbol_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *error_token, pm_node_list_t *parts, const pm_token_t *closing) {
    pm_node_list_finalize(&parser->node_chunks, parser->arena, parts);

    pm_node_flags_t flags = PM_NODE_FLAG_STATIC_LITERAL;
    bool literal = error_token != NULL && parts->size > 1;
    bool rewritten = false;

    for (size_t idx = 0; idx < parts->size; ++idx) {
        pm_node_t *part = parts->nodes[idx];
        pm_interpolated_part_flags(&flags, part, false);

        if (!PM_NODE_TYPE_P(part, PM_STRING_NODE)) {
            flags |= PM_INTERPOLATED_SYMBOL_NODE_FLAGS_CONTAINS_INTERPOLATION;
            literal = false;
        } else if (literal && !rewritten) {
            const pm_string_node_t *string = (const pm_string_node_t *) part;
            rewritten = string->unescaped.length != 0 && string->unescaped.source != parser->start + string->content_loc.start;
        }
    }

    /* A pending heredoc can split a literal symbol, even between the bytes of
     * a multibyte character. The lexer already checked the source bytes. */
    if (PRISM_UNLIKELY(literal && rewritten)) {
        pm_buffer_t buffer = { 0 };
        for (uint32_t index = 0; index < parts->size; index++) {
            const pm_string_t *string = &((const pm_string_node_t *) parts->nodes[index])->unescaped;
            pm_buffer_append_string(&buffer, (const char *) pm_string_source(string), pm_string_length(string));
        }

        /* The last text token carries the encoding forced by any escape. */
        const pm_string_node_t *last = (const pm_string_node_t *) parts->nodes[parts->size - 1];
        pm_string_t joined = { (const uint8_t *) buffer.value, buffer.length };
        parse_symbol_encoding(parser, pm_string_node_encoding(last, NULL), error_token, &joined, true);
        pm_buffer_cleanup(&buffer);
    }

    return pm_interpolated_symbol_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        pm_interpolated_location(parser, opening, parts, closing),
        NTOK2LOC(parser, opening),
        *parts,
        NTOK2LOC(parser, closing)
    );
}

/**
 * Allocate and initialize a new SymbolNode node with the given unescaped
 * string.
 */
static pm_symbol_node_t *
pm_symbol_node_create_unescaped(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *value, const pm_token_t *closing, const pm_string_t *unescaped, pm_node_flags_t flags) {
    uint32_t start = opening == NULL ? PM_TOKEN_START(parser, value) : PM_TOKEN_START(parser, opening);
    uint32_t end = closing == NULL ? PM_TOKEN_END(parser, value) : PM_TOKEN_END(parser, closing);

    return pm_symbol_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL | flags,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        NTOK2LOC(parser, opening),
        NTOK2LOC(parser, value),
        NTOK2LOC(parser, closing),
        *unescaped
    );
}

/**
 * Allocate and initialize a new SymbolNode node.
 */
static PRISM_INLINE pm_symbol_node_t *
pm_symbol_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *value, const pm_token_t *closing) {
    return pm_symbol_node_create_unescaped(parser, opening, value, closing, &PM_STRING_EMPTY, 0);
}

/**
 * Allocate and initialize a new SymbolNode node with the current string.
 */
static pm_symbol_node_t *
pm_symbol_node_create_current_string(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *value, const pm_token_t *closing) {
    pm_symbol_node_t *node = pm_symbol_node_create_unescaped(parser, opening, value, closing, &parser->current_string, parse_symbol_encoding(parser, parser->explicit_encoding, value, &parser->current_string, false));
    parser->current_string = PM_STRING_EMPTY;
    return node;
}

/**
 * Allocate and initialize a new SymbolNode node from a label.
 */
static pm_symbol_node_t *
pm_symbol_node_label_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_LABEL);

    pm_token_t closing = { .type = PM_TOKEN_LABEL_END, .start = token->end - 1, .end = token->end };
    pm_token_t label = { .type = PM_TOKEN_LABEL, .start = token->start, .end = token->end - 1 };
    pm_symbol_node_t *node = pm_symbol_node_create(parser, NULL, &label, &closing);

    PRISM_ASSERT((label.end - label.start) >= 0);
    pm_string_shared_init(&node->unescaped, label.start, label.end);
    /* A bare label has no escapes that can change its encoding. */
    pm_node_flag_set(UP(node), parse_symbol_encoding(parser, NULL, &label, &node->unescaped, false));

    return node;
}

/**
 * Allocate and initialize a new synthesized SymbolNode node.
 */
static pm_symbol_node_t *
pm_symbol_node_synthesized_create(pm_parser_t *parser, const char *content, size_t length) {
    return pm_symbol_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL | PM_SYMBOL_FLAGS_FORCED_US_ASCII_ENCODING,
        PM_LOCATION_INIT_UNSET,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        ((pm_string_t) { .source = (const uint8_t *) content, .length = length })
    );
}

/**
 * Check if the given node is a label in a hash.
 */
static bool
pm_symbol_node_label_p(const pm_parser_t *parser, const pm_node_t *node) {
    const pm_location_t *closing;
    uint32_t expected_length;

    switch (PM_NODE_TYPE(node)) {
        case PM_SYMBOL_NODE: {
            const pm_symbol_node_t *cast = (pm_symbol_node_t *) node;
            closing = &cast->closing_loc;
            expected_length = cast->opening_loc.length == 0 ? 1 : 2;
            break;
        }
        case PM_INTERPOLATED_SYMBOL_NODE: {
            const pm_interpolated_symbol_node_t *cast = (pm_interpolated_symbol_node_t *) node;
            closing = &cast->closing_loc;
            expected_length = 2;
            break;
        }
        default:
            return false;
    }

    /* An unquoted label ends with a colon alone. A quoted label ends with
     * its closing quote followed by a colon. */
    return closing->length == expected_length && parser->start[PM_LOCATION_END(closing) - 1] == ':';
}

/**
 * Convert the given StringNode node to a SymbolNode node.
 */
static pm_symbol_node_t *
pm_string_node_to_symbol_node(pm_parser_t *parser, pm_string_node_t *node, const pm_token_t *opening, const pm_token_t *closing) {
    pm_symbol_node_t *new_node = pm_symbol_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        node->content_loc,
        TOK2LOC(parser, closing),
        node->unescaped
    );

    pm_token_t content = {
        .type = PM_TOKEN_IDENTIFIER,
        .start = parser->start + node->content_loc.start,
        .end = parser->start + node->content_loc.start + node->content_loc.length
    };

    /* The token after the closing quote may have reset the lexer's encoding. */
    const pm_encoding_t *explicit_encoding = pm_string_node_encoding(node, NULL);
    pm_node_flag_set(UP(new_node), parse_symbol_encoding(parser, explicit_encoding, &content, &node->unescaped, true));

    /* The old node is arena-allocated so no explicit free is needed. */
    return new_node;
}

/**
 * Convert the given SymbolNode node to a StringNode node.
 */
static pm_string_node_t *
pm_symbol_node_to_string_node(pm_parser_t *parser, pm_symbol_node_t *node) {
    pm_node_flags_t flags = 0;

    switch (parser->frozen_string_literal) {
        case PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED:
            flags = PM_STRING_FLAGS_MUTABLE;
            break;
        case PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED:
            flags = PM_NODE_FLAG_STATIC_LITERAL | PM_STRING_FLAGS_FROZEN;
            break;
    }

    if (PM_NODE_FLAG_P(node, PM_SYMBOL_FLAGS_FORCED_UTF8_ENCODING)) flags |= PM_STRING_FLAGS_FORCED_UTF8_ENCODING;
    if (PM_NODE_FLAG_P(node, PM_SYMBOL_FLAGS_FORCED_BINARY_ENCODING)) flags |= PM_STRING_FLAGS_FORCED_BINARY_ENCODING;

    pm_string_node_t *new_node = pm_string_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_NODE(node),
        node->opening_loc,
        node->content_loc,
        node->closing_loc,
        node->unescaped
    );

    /* The old node is arena-allocated so no explicit free is needed. */
    return new_node;
}

/**
 * Allocate and initialize a new TrueNode node.
 */
static pm_true_node_t *
pm_true_node_create(pm_parser_t *parser, const pm_token_t *token) {
    PRISM_ASSERT(token->type == PM_TOKEN_KEYWORD_TRUE);

    return pm_true_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_TOKEN(parser, token)
    );
}

/**
 * Allocate and initialize a new synthesized TrueNode node.
 */
static pm_true_node_t *
pm_true_node_synthesized_create(pm_parser_t *parser) {
    return pm_true_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_STATIC_LITERAL,
        PM_LOCATION_INIT_UNSET
    );
}

/**
 * Allocate and initialize a new UndefNode node.
 */
static pm_undef_node_t *
pm_undef_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_list_t *names) {
    PRISM_ASSERT(keyword->type == PM_TOKEN_KEYWORD_UNDEF);
    pm_node_list_finalize(&parser->node_chunks, parser->arena, names);

    return pm_undef_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        names->size == 0 ? PM_LOCATION_INIT_TOKEN(parser, keyword) : PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, names->nodes[names->size - 1]),
        *names,
        TOK2LOC(parser, keyword)
    );
}

/**
 * Allocate a new UnlessNode node.
 */
static pm_unless_node_t *
pm_unless_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_t *predicate, const pm_token_t *then_keyword, pm_statements_node_t *statements) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);
    pm_node_t *end = statements == NULL ? predicate : UP(statements);

    return pm_unless_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_NEWLINE,
        PM_LOCATION_INIT_TOKEN_NODE(parser, keyword, end),
        TOK2LOC(parser, keyword),
        predicate,
        NTOK2LOC(parser, then_keyword),
        statements,
        NULL,
        ((pm_location_t) { 0 })
    );
}

/**
 * Allocate and initialize new UnlessNode node in the modifier form.
 */
static pm_unless_node_t *
pm_unless_node_modifier_create(pm_parser_t *parser, pm_node_t *statement, const pm_token_t *unless_keyword, pm_node_t *predicate) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    pm_statements_node_t *statements = pm_statements_node_single_create(parser, statement, true);

    return pm_unless_node_new(
        parser->arena,
        ++parser->node_id,
        PM_NODE_FLAG_NEWLINE,
        PM_LOCATION_INIT_NODES(statement, predicate),
        TOK2LOC(parser, unless_keyword),
        predicate,
        ((pm_location_t) { 0 }),
        statements,
        NULL,
        ((pm_location_t) { 0 })
    );
}

static PRISM_INLINE void
pm_unless_node_end_keyword_loc_set(const pm_parser_t *parser, pm_unless_node_t *node, const pm_token_t *end_keyword) {
    node->end_keyword_loc = TOK2LOC(parser, end_keyword);
    PM_NODE_LENGTH_SET_TOKEN(parser, node, end_keyword);
}

/**
 * Allocate a new UntilNode node.
 */
static pm_until_node_t *
pm_until_node_create(pm_parser_t *parser, const pm_token_t *keyword, const pm_token_t *do_keyword, const pm_token_t *closing, pm_node_t *predicate, pm_statements_node_t *statements, pm_node_flags_t flags) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    return pm_until_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKENS(parser, keyword, closing),
        TOK2LOC(parser, keyword),
        NTOK2LOC(parser, do_keyword),
        TOK2LOC(parser, closing),
        predicate,
        statements
    );
}

/**
 * Allocate a new UntilNode node.
 */
static pm_until_node_t *
pm_until_node_modifier_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_t *predicate, pm_statements_node_t *statements, pm_node_flags_t flags) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    return pm_until_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_NODES(statements, predicate),
        TOK2LOC(parser, keyword),
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        predicate,
        statements
    );
}

/**
 * Allocate and initialize a new WhenNode node.
 */
static pm_when_node_t *
pm_when_node_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_list_t *conditions, const pm_token_t *then_keyword, pm_statements_node_t *statements) {
    PRISM_ASSERT(conditions->size > 0);
    pm_node_list_finalize(&parser->node_chunks, parser->arena, conditions);

    uint32_t start = PM_TOKEN_START(parser, keyword);
    uint32_t end = PM_NODE_END(conditions->nodes[conditions->size - 1]);

    if (then_keyword != NULL) end = PM_TOKEN_END(parser, then_keyword);
    if (statements != NULL && PM_NODE_END(statements) > end) end = PM_NODE_END(statements);

    return pm_when_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_BOUNDS(start, end),
        TOK2LOC(parser, keyword),
        *conditions,
        NTOK2LOC(parser, then_keyword),
        statements
    );
}

/**
 * Allocate a new WhileNode node.
 */
static pm_while_node_t *
pm_while_node_create(pm_parser_t *parser, const pm_token_t *keyword, const pm_token_t *do_keyword, const pm_token_t *closing, pm_node_t *predicate, pm_statements_node_t *statements, pm_node_flags_t flags) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    return pm_while_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_TOKENS(parser, keyword, closing),
        TOK2LOC(parser, keyword),
        NTOK2LOC(parser, do_keyword),
        TOK2LOC(parser, closing),
        predicate,
        statements
    );
}

/**
 * Allocate a new WhileNode node.
 */
static pm_while_node_t *
pm_while_node_modifier_create(pm_parser_t *parser, const pm_token_t *keyword, pm_node_t *predicate, pm_statements_node_t *statements, pm_node_flags_t flags) {
    pm_conditional_predicate(parser, predicate, PM_CONDITIONAL_PREDICATE_TYPE_CONDITIONAL);

    return pm_while_node_new(
        parser->arena,
        ++parser->node_id,
        flags,
        PM_LOCATION_INIT_NODES(statements, predicate),
        TOK2LOC(parser, keyword),
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        predicate,
        statements
    );
}

/**
 * Allocate and initialize a new synthesized while loop.
 */
static pm_while_node_t *
pm_while_node_synthesized_create(pm_parser_t *parser, pm_node_t *predicate, pm_statements_node_t *statements) {
    return pm_while_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        PM_LOCATION_INIT_UNSET,
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        ((pm_location_t) { 0 }),
        predicate,
        statements
    );
}

/**
 * Allocate and initialize a new XStringNode node with the given unescaped
 * string.
 */
static pm_x_string_node_t *
pm_xstring_node_create_unescaped(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing, const pm_string_t *unescaped) {
    return pm_x_string_node_new(
        parser->arena,
        ++parser->node_id,
        PM_STRING_FLAGS_FROZEN,
        PM_LOCATION_INIT_TOKENS(parser, opening, closing),
        TOK2LOC(parser, opening),
        TOK2LOC(parser, content),
        TOK2LOC(parser, closing),
        *unescaped
    );
}

/**
 * Allocate and initialize a new XStringNode node.
 */
static PRISM_INLINE pm_x_string_node_t *
pm_xstring_node_create(pm_parser_t *parser, const pm_token_t *opening, const pm_token_t *content, const pm_token_t *closing) {
    return pm_xstring_node_create_unescaped(parser, opening, content, closing, &PM_STRING_EMPTY);
}

/**
 * Allocate a new YieldNode node.
 */
static pm_yield_node_t *
pm_yield_node_create(pm_parser_t *parser, const pm_token_t *keyword, const pm_location_t *lparen_loc, pm_arguments_node_t *arguments, const pm_location_t *rparen_loc) {
    uint32_t start = PM_TOKEN_START(parser, keyword);
    uint32_t end;

    if (rparen_loc->length > 0) {
        end = PM_LOCATION_END(rparen_loc);
    } else if (arguments != NULL) {
        end = PM_NODE_END(arguments);
    } else if (lparen_loc->length > 0) {
        end = PM_LOCATION_END(lparen_loc);
    } else {
        end = PM_TOKEN_END(parser, keyword);
    }

    return pm_yield_node_new(
        parser->arena,
        ++parser->node_id,
        0,
        ((pm_location_t) { .start = start, .length = U32(end - start) }),
        TOK2LOC(parser, keyword),
        *lparen_loc,
        arguments,
        *rparen_loc
    );
}

/**
 * Check if any of the currently visible scopes contain a local variable
 * described by the given token. This function implicitly inserts a constant
 * into the constant pool.
 */
static PRISM_INLINE int
pm_parser_local_depth(pm_parser_t *parser, pm_token_t *token) {
    return pm_parser_local_depth_constant_id(parser, pm_parser_constant_id_token(parser, token));
}

/**
 * Add a constant id to the local table of the current scope.
 */
static PRISM_INLINE void
pm_parser_local_add(pm_parser_t *parser, pm_constant_id_t constant_id, const uint8_t *start, const uint8_t *end, uint32_t reads) {
    pm_locals_write(parser, constant_id, U32(start - parser->start), U32(end - start), reads);
}

/**
 * Add a local variable from a location to the current scope.
 */
static pm_constant_id_t
pm_parser_local_add_raw(pm_parser_t *parser, const uint8_t *start, const uint8_t *end, uint32_t reads) {
    pm_constant_id_t constant_id = pm_parser_constant_id_raw(parser, start, end);
    if (constant_id != 0) pm_parser_local_add(parser, constant_id, start, end, reads);
    return constant_id;
}

/**
 * Add a local variable from a location to the current scope.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_local_add_location(pm_parser_t *parser, pm_location_t *location, uint32_t reads) {
    return pm_parser_local_add_raw(parser, parser->start + location->start, parser->start + location->start + location->length, reads);
}

/**
 * Add a local variable from a token to the current scope.
 */
static PRISM_INLINE pm_constant_id_t
pm_parser_local_add_token(pm_parser_t *parser, pm_token_t *token, uint32_t reads) {
    return pm_parser_local_add_raw(parser, token->start, token->end, reads);
}

/**
 * Add a local variable from an owned string to the current scope.
 */
static pm_constant_id_t
pm_parser_local_add_owned(pm_parser_t *parser, uint8_t *start, size_t length) {
    pm_constant_id_t constant_id = pm_parser_constant_id_owned(parser, start, length);
    if (constant_id != 0) pm_parser_local_add(parser, constant_id, parser->start, parser->start, 1);
    return constant_id;
}

/**
 * Add a local variable from a constant string to the current scope.
 */
static pm_constant_id_t
pm_parser_local_add_constant(pm_parser_t *parser, const char *start, size_t length) {
    pm_constant_id_t constant_id = pm_parser_constant_id_constant(parser, start, length);
    if (constant_id != 0) pm_parser_local_add(parser, constant_id, parser->start, parser->start, 1);
    return constant_id;
}

/**
 * Add a parameter name to the current scope and check whether the name of the
 * parameter is unique or not.
 *
 * Returns `true` if this is a duplicate parameter name, otherwise returns
 * false.
 */
static bool
pm_parser_parameter_name_check(pm_parser_t *parser, const pm_token_t *name) {
    // We want to check whether the parameter name is a numbered parameter or
    // not.
    pm_refute_numbered_parameter_at(parser, TOK2LOC(parser, name));

    // Otherwise we'll fetch the constant id for the parameter name and check
    // whether it's already in the current scope.
    pm_constant_id_t constant_id = pm_parser_constant_id_token(parser, name);

    if (pm_parser_binding(parser, constant_id) >= parser->current_scope->locals_start) {
        // Add an error if the parameter doesn't start with _ and has been seen before
        if ((name->start < name->end) && (*name->start != '_')) {
            pm_parser_err_token(parser, name, PM_ERR_PARAMETER_NAME_DUPLICATED);
        }
        return true;
    }
    return false;
}

/**
 * Pop the current scope off the scope stack.
 */
static void
pm_parser_scope_pop(pm_parser_t *parser) {
    pm_scope_t *scope = parser->current_scope;

    /* Restore the bindings that the locals of this scope hid, in the reverse of
     * the order they were declared, then discard the locals. */
    for (uint32_t index = parser->locals_size; index > scope->locals_start; index--) {
        const pm_local_t *local = &parser->locals[index - 1];
        parser->bindings[local->name] = local->shadowed;
    }

    parser->locals_size = scope->locals_start;

    parser->current_scope = scope->previous;
    scope->previous = parser->free_scopes;
    parser->free_scopes = scope;
}

/******************************************************************************/
/* Stack helpers                                                              */
/******************************************************************************/

/**
 * Moves the full inline word of the stack into the spill array, growing the
 * array if it is out of room, and leaves the inline word empty.
 */
static void
pm_state_stack_spill(pm_arena_t *arena, pm_state_stack_t *stack) {
    uint32_t size = (stack->depth >> 6) - 1;

    if (size == stack->capacity) {
        if (PRISM_UNLIKELY(stack->capacity > UINT32_MAX / 2)) pm_overflow();
        if (PRISM_UNLIKELY(stack->capacity != 0 && 2 * sizeof(uint64_t) > SIZE_MAX / stack->capacity)) pm_overflow();

        uint32_t capacity = stack->capacity == 0 ? 2 : stack->capacity * 2;
        stack->spill = PM_ARENA_REALLOC(arena, stack->spill, capacity * sizeof(uint64_t), stack->capacity * sizeof(uint64_t), uint64_t);
        stack->capacity = capacity;
    }

    stack->spill[size] = stack->top;
    stack->top = 0;
}

/**
 * Pushes a value onto the stack. The inline word is full when the depth is a
 * nonzero multiple of 64.
 */
static PRISM_INLINE void
pm_state_stack_push(pm_arena_t *arena, pm_state_stack_t *stack, bool value) {
    if (PRISM_UNLIKELY(stack->depth && !(stack->depth & 63))) {
        pm_state_stack_spill(arena, stack);
    }

    stack->top = (stack->top << 1) | value;
    stack->depth++;
}

/**
 * Pops a value off the stack. When that empties the inline word, the newest
 * spilled word moves back into it, so the inline word is empty only when the
 * whole stack is.
 */
static PRISM_INLINE void
pm_state_stack_pop(pm_state_stack_t *stack) {
    /* A closing delimiter without a matching opening one is a syntax error that
     * the parser reports and recovers from, but the lexer still pops for it, so
     * popping an empty stack has to leave it empty. */
    if (PRISM_UNLIKELY(stack->depth == 0)) return;

    stack->top >>= 1;
    stack->depth--;

    if (PRISM_UNLIKELY(stack->depth && !(stack->depth & 63))) {
        stack->top = stack->spill[(stack->depth >> 6) - 1];
    }
}

/**
 * Returns the value at the top of the stack. An empty stack reads as false,
 * because its inline word is 0.
 */
static PRISM_INLINE bool
pm_state_stack_p(const pm_state_stack_t *stack) {
    return stack->top & 1;
}

/**
 * The accepts-block stack stores the negation of each value, so that an empty
 * stack (which reads as false) means blocks are accepted.
 */
static PRISM_INLINE void
pm_accepts_block_stack_push(pm_parser_t *parser, bool value) {
    pm_state_stack_push(&parser->scratch_arena, &parser->accepts_block_stack, !value);
}

static PRISM_INLINE void
pm_accepts_block_stack_pop(pm_parser_t *parser) {
    pm_state_stack_pop(&parser->accepts_block_stack);
}

static PRISM_INLINE bool
pm_accepts_block_stack_p(pm_parser_t *parser) {
    return !pm_state_stack_p(&parser->accepts_block_stack);
}

static PRISM_INLINE void
pm_do_loop_stack_push(pm_parser_t *parser, bool value) {
    pm_state_stack_push(&parser->scratch_arena, &parser->do_loop_stack, value);
}

static PRISM_INLINE void
pm_do_loop_stack_pop(pm_parser_t *parser) {
    pm_state_stack_pop(&parser->do_loop_stack);
}

static PRISM_INLINE bool
pm_do_loop_stack_p(pm_parser_t *parser) {
    return pm_state_stack_p(&parser->do_loop_stack);
}

/**
 * When the lexer finds an opening delimiter (`(`, `[`, `{`, or `#{`) it pushes
 * an enclosure frame onto both bit-stacks that gate how a subsequent `do` is
 * lexed: the do-loop stack (so a `do` inside is not read as a `while`/`until`
 * loop body) and the accepts-block stack (so a `do` inside is accepted as a
 * block rather than binding to an enclosing command). The matching close pops
 * both. Keep the following in mind before touching either stack:
 *
 * - The LEXER owns the frame for delimiter-bound stuff. Every token that opens
 *   a matched pair calls this on the open and `pm_enclosure_frame_pop` on the
 *   close. The exhaustive push sites are the `(`, `[`, `{` cases in
 *   `parser_lex` and the `#{` case in `lex_interpolation`; the pop sites are
 *   the matching `)`, `]`, `}` (including `}` as `EMBEXPR_END`).
 * - The PARSER owns the frame for keyword-bounded blocks, where there is no
 *   delimiter token to hang it on. The `-> do end` lambda body pushes the full
 *   frame through this helper: the lexer produces the lambda's `do` before
 *   consulting the do-loop stack, so the body can open inside a loop condition
 *   and must reset it. The `do`/`end` forms in `parse_block` push only
 *   `accepts_block`: the lexer produces a block's `do` only when the do-loop
 *   stack is already false, so another false frame would change nothing. Both
 *   pop before consuming `end`.
 * - The `parse_arguments_list` command-args branch juggles ONLY `accepts_block`
 *   (never through this helper), because the lexer has pushed a delimiter frame
 *   one token early and the command-args frame must be threaded beneath it. Its
 *   match lookahead sets must stay in sync with the lexer push sites above.
 *   Command arguments change which call a `do` block binds to, not whether a
 *   `do` closes a loop condition (`while foo bar do ... end` still loops), so
 *   the do-loop stack is left alone.
 */
static PRISM_INLINE void
pm_enclosure_frame_push(pm_parser_t *parser) {
    pm_do_loop_stack_push(parser, false);
    pm_accepts_block_stack_push(parser, true);
}

static PRISM_INLINE void
pm_enclosure_frame_pop(pm_parser_t *parser) {
    pm_do_loop_stack_pop(parser);
    pm_accepts_block_stack_pop(parser);
}

/******************************************************************************/
/* Lexer check helpers                                                        */
/******************************************************************************/

/**
 * Get the next character in the source starting from +cursor+. If that position
 * is beyond the end of the source then return '\0'.
 */
static PRISM_INLINE uint8_t
peek_at(const pm_parser_t *parser, const uint8_t *cursor) {
    if (cursor < parser->end) {
        return *cursor;
    } else {
        return '\0';
    }
}

/**
 * Get the next character in the source starting from parser->current.end and
 * adding the given offset. If that position is beyond the end of the source
 * then return '\0'.
 */
static PRISM_INLINE uint8_t
peek_offset(pm_parser_t *parser, ptrdiff_t offset) {
    return peek_at(parser, parser->current.end + offset);
}

/**
 * Get the next character in the source starting from parser->current.end. If
 * that position is beyond the end of the source then return '\0'.
 */
static PRISM_INLINE uint8_t
peek(const pm_parser_t *parser) {
    return peek_at(parser, parser->current.end);
}

/**
 * If the character to be read matches the given value, then returns true and
 * advances the current pointer.
 */
static PRISM_INLINE bool
match(pm_parser_t *parser, uint8_t value) {
    if (peek(parser) == value) {
        parser->current.end++;
        return true;
    }
    return false;
}

/**
 * Return the length of the line ending string starting at +cursor+, or 0 if it
 * is not a line ending. This function is intended to be CRLF/LF agnostic.
 */
static PRISM_INLINE size_t
match_eol_at(pm_parser_t *parser, const uint8_t *cursor) {
    if (peek_at(parser, cursor) == '\n') {
        return 1;
    }
    if (peek_at(parser, cursor) == '\r' && peek_at(parser, cursor + 1) == '\n') {
        return 2;
    }
    return 0;
}

/**
 * Return the length of the line ending string starting at
 * `parser->current.end + offset`, or 0 if it is not a line ending. This
 * function is intended to be CRLF/LF agnostic.
 */
static PRISM_INLINE size_t
match_eol_offset(pm_parser_t *parser, ptrdiff_t offset) {
    return match_eol_at(parser, parser->current.end + offset);
}

/**
 * Return the length of the line ending string starting at parser->current.end,
 * or 0 if it is not a line ending. This function is intended to be CRLF/LF
 * agnostic.
 */
static PRISM_INLINE size_t
match_eol(pm_parser_t *parser) {
    return match_eol_at(parser, parser->current.end);
}

/**
 * Find the next newline. Every supported encoding uses the newline byte
 * only for a newline character.
 */
static PRISM_INLINE const uint8_t *
next_newline(const uint8_t *cursor, ptrdiff_t length) {
    PRISM_ASSERT(length >= 0);

    return pm_memchr(cursor, '\n', (size_t) length);
}

/**
 * This is equivalent to the predicate of warn_balanced in CRuby.
 */
static PRISM_INLINE bool
ambiguous_operator_p(const pm_parser_t *parser, bool space_seen) {
    return !lex_state_p(parser, PM_LEX_STATE_CLASS | PM_LEX_STATE_DOT | PM_LEX_STATE_FNAME | PM_LEX_STATE_ENDFN) && space_seen && !pm_char_is_whitespace(peek(parser));
}

/**
 * Set the source encoding from an encoding name or alias.
 */
static bool
parser_encoding_set(pm_parser_t *parser, const uint8_t *start, const uint8_t *end) {
    const pm_encoding_t *encoding = pm_encoding_find(start, end);

    if (encoding != NULL) {
        if (parser->encoding != encoding) {
            parser->encoding = encoding;
            if (parser->encoding_changed_callback != NULL) parser->encoding_changed_callback(parser);
        }

        parser->encoding_changed = (encoding != PM_ENCODING_UTF_8_ENTRY);
        return true;
    }

    return false;
}

/**
 * Strip one Emacs line-ending suffix before looking up the encoding, as
 * parser_encode_length in parse.y does. UTF8-MAC is itself an encoding name.
 */
static bool
parser_lex_magic_comment_encoding_value(pm_parser_t *parser, const uint8_t *start, const uint8_t *end) {
    size_t length = (size_t) (end - start);

    if (length > 5 && pm_strncasecmp(end - 5, (const uint8_t *) "-unix", 5) == 0) {
        end -= 5;
    } else if (length > 4 && (pm_strncasecmp(end - 4, (const uint8_t *) "-dos", 4) == 0 || pm_strncasecmp(end - 4, (const uint8_t *) "-mac", 4) == 0)) {
        if (length != 8 || pm_strncasecmp(start, (const uint8_t *) "utf8-mac", 8) != 0) {
            end -= 4;
        }
    }

    return parser_encoding_set(parser, start, end);
}

/**
 * Look for a specific pattern of "coding" and potentially set the encoding on
 * the parser.
 */
static void
parser_lex_magic_comment_encoding(pm_parser_t *parser) {
    const uint8_t *cursor = parser->current.start + 1;
    const uint8_t *end = parser->current.end;

    bool separator = false;
    while (true) {
        if (end - cursor <= 6) return;
        switch (cursor[6]) {
            case 'C': case 'c': cursor += 6; continue;
            case 'O': case 'o': cursor += 5; continue;
            case 'D': case 'd': cursor += 4; continue;
            case 'I': case 'i': cursor += 3; continue;
            case 'N': case 'n': cursor += 2; continue;
            case 'G': case 'g': cursor += 1; continue;
            case '=': case ':':
                separator = true;
                cursor += 6;
                break;
            default:
                cursor += 6;
                if (pm_char_is_whitespace(*cursor)) break;
                continue;
        }
        if (pm_strncasecmp(cursor - 6, (const uint8_t *) "coding", 6) == 0) break;
        separator = false;
    }

    while (true) {
        do {
            if (++cursor >= end) return;
        } while (pm_char_is_whitespace(*cursor));

        if (separator) break;
        if (*cursor != '=' && *cursor != ':') return;

        separator = true;
        cursor++;
    }

    /* Keep NUL bytes in the name so the encoding lookup rejects it. */
    const uint8_t *value_start = cursor;
    while ((*cursor == '-' || *cursor == '_' || *cursor == '\0' || pm_encoding_ascii_alnum_p(*cursor)) && ++cursor < end);

    if (!parser_lex_magic_comment_encoding_value(parser, value_start, cursor)) {
        // If we were unable to parse the encoding value, then we've got an
        // issue because we didn't understand the encoding that the user was
        // trying to use. In this case we'll keep using the default encoding but
        // add an error to the parser to indicate an unsuccessful parse.
        pm_parser_err(parser, U32(value_start - parser->start), U32(cursor - value_start), PM_ERR_INVALID_ENCODING_MAGIC_COMMENT);
    }
}

typedef enum {
    PM_MAGIC_COMMENT_BOOLEAN_VALUE_TRUE,
    PM_MAGIC_COMMENT_BOOLEAN_VALUE_FALSE,
    PM_MAGIC_COMMENT_BOOLEAN_VALUE_INVALID
} pm_magic_comment_boolean_value_t;

/**
 * Check if this is a magic comment that includes the frozen_string_literal
 * pragma. If it does, set that field on the parser.
 */
static pm_magic_comment_boolean_value_t
parser_lex_magic_comment_boolean_value(const uint8_t *value_start, uint32_t value_length) {
    if (value_length == 4 && pm_strncasecmp(value_start, (const uint8_t *) "true", 4) == 0) {
        return PM_MAGIC_COMMENT_BOOLEAN_VALUE_TRUE;
    } else if (value_length == 5 && pm_strncasecmp(value_start, (const uint8_t *) "false", 5) == 0) {
        return PM_MAGIC_COMMENT_BOOLEAN_VALUE_FALSE;
    } else {
        return PM_MAGIC_COMMENT_BOOLEAN_VALUE_INVALID;
    }
}

static PRISM_INLINE bool
pm_char_is_magic_comment_key_delimiter(const uint8_t b) {
    return b == '\'' || b == '"' || b == ':' || b == ';';
}

/**
 * Find an emacs magic comment marker (-*-) within the given bounds. If one is
 * found, it returns a pointer to the start of the marker. Otherwise it returns
 * NULL.
 */
static PRISM_INLINE const uint8_t *
parser_lex_magic_comment_emacs_marker(const uint8_t *cursor, const uint8_t *end) {
    // Scan for '*' as the middle character, since it is rarer than '-' in
    // typical comments and avoids repeated searches for '-' that hit
    // dashes in words like "foo-bar".
    while (end - cursor >= 3 && (cursor = pm_memchr(cursor + 1, '*', (size_t) (end - cursor - 1))) != NULL) {
        if (cursor[-1] == '-' && cursor + 1 < end && cursor[1] == '-') {
            return cursor - 1;
        }
    }
    return NULL;
}

/**
 * Returns true if the given magic comment key matches the given name, which is
 * written in lowercase with underscores and is the same length as the key.
 * Keys match case-insensitively, and a dash in the key matches an underscore in
 * the name. Every byte of a name is ASCII, so a byte of a multibyte character
 * in the key never matches one.
 */
static bool
parser_magic_comment_key_p(const uint8_t *key, size_t key_length, const char *name) {
    PRISM_ASSERT(name[key_length] == '\0');

    for (size_t index = 0; index < key_length; index++) {
        uint8_t byte = key[index];
        if (byte == '-') byte = '_';
        if ('A' <= byte && byte <= 'Z') byte |= 0x20;
        if (byte != (uint8_t) name[index]) return false;
    }

    return true;
}

/* Report an invalid magic comment value using the canonical spelling of the key. */
static void
pm_parser_warn_invalid_magic_comment_value(pm_parser_t *parser, const char *key, size_t key_length, const uint8_t *value_start, uint32_t value_length) {
    pm_diagnostic_list_append_slice_slice(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_TOKEN_START(parser, &parser->current),
        PM_TOKEN_LENGTH(&parser->current),
        PM_WARN_INVALID_MAGIC_COMMENT_VALUE,
        (pm_string_t) { .source = (const uint8_t *) key, .length = key_length },
        pm_diagnostic_slice(value_start, value_length)
    );
}

/**
 * Parse the current token on the parser to see if it's a magic comment and
 * potentially perform some action based on that. A regular expression that this
 * function is effectively matching is:
 *
 *     %r"([^\\s\'\":;]+)\\s*:\\s*(\"(?:\\\\.|[^\"])*\"|[^\"\\s;]+)[\\s;]*"
 *
 * It returns true if it consumes the entire comment. Otherwise it returns
 * false.
 */
static PRISM_INLINE bool
parser_lex_magic_comment(pm_parser_t *parser, bool semantic_token_seen, bool accepts_encoding) {
    const uint8_t *start = parser->current.start + 1;
    const uint8_t *end = parser->current.end;

    /* The comment token ends at LF or EOF. An unterminated quoted value
     * includes the LF. */
    if (end < parser->end) end++;
    if (end - start <= 7) return false;

    const uint8_t *cursor;
    bool indicator = false;

    if ((cursor = parser_lex_magic_comment_emacs_marker(start, end)) != NULL) {
        start = cursor + 3;

        if ((cursor = parser_lex_magic_comment_emacs_marker(start, end)) != NULL) {
            end = cursor;
            indicator = true;
        } else {
            // If we have a start marker but not an end marker, then we cannot
            // have a magic comment.
            return false;
        }
    }

    if (!indicator) {
        /* The encoding-comment line needs the full scan because its result
         * controls the fallback encoding scan. Other comments without a colon
         * cannot contain a magic directive, so reject them early. */
        if (!accepts_encoding && pm_memchr(start, ':', (size_t) (end - start)) == NULL) {
            return false;
        }

        start += pm_strspn_whitespace(start, end - start);
    }

    cursor = start;
    while (cursor < end) {
        while (cursor < end && (pm_char_is_magic_comment_key_delimiter(*cursor) || pm_char_is_whitespace(*cursor))) cursor++;

        const uint8_t *key_start = cursor;
        while (cursor < end && (!pm_char_is_magic_comment_key_delimiter(*cursor) && !pm_char_is_whitespace(*cursor))) cursor++;

        const uint8_t *key_end = cursor;
        while (cursor < end && pm_char_is_whitespace(*cursor)) cursor++;
        if (cursor == end) break;

        if (*cursor == ':') {
            cursor++;
        } else {
            if (!indicator) return false;
            continue;
        }

        while (cursor < end && pm_char_is_whitespace(*cursor)) cursor++;
        if (cursor == end) break;

        const uint8_t *value_start;
        const uint8_t *value_end;

        if (*cursor == '"') {
            value_start = ++cursor;
            for (; cursor < end && *cursor != '"'; cursor++) {
                if (*cursor == '\\') {
                    /* The escaped byte can be a newline or the first dash of
                     * a closing -*- marker. At EOF the directive is incomplete. */
                    if (++cursor == parser->end) return false;
                }
            }
            value_end = cursor;
            if (cursor < end && *cursor == '"') cursor++;
        } else {
            value_start = cursor;
            while (cursor < end && *cursor != '"' && *cursor != ';' && !pm_char_is_whitespace(*cursor)) cursor++;
            value_end = cursor;
        }

        if (indicator) {
            while (cursor < end && (*cursor == ';' || pm_char_is_whitespace(*cursor))) cursor++;
        } else {
            while (cursor < end && pm_char_is_whitespace(*cursor)) cursor++;
            if (cursor != end) return false;
        }

        /* Finally, we can start checking the key against the list of known
         * magic comment keys, and potentially change state based on that. */
        const size_t key_length = (size_t) (key_end - key_start);
        uint32_t value_length = (uint32_t) (value_end - value_start);

        switch (key_length) {
            case 6:
            case 8:
                if (accepts_encoding) {
                    if (parser_magic_comment_key_p(key_start, key_length, key_length == 6 ? "coding" : "encoding")) {
                        if (!parser_lex_magic_comment_encoding_value(parser, value_start, value_end)) {
                            pm_parser_err(parser, U32(value_start - parser->start), value_length, PM_ERR_INVALID_ENCODING_MAGIC_COMMENT);
                        }
                    }
                }
                break;
            case 11:
                if (parser_magic_comment_key_p(key_start, key_length, "warn_indent")) {
                    switch (parser_lex_magic_comment_boolean_value(value_start, value_length)) {
                        case PM_MAGIC_COMMENT_BOOLEAN_VALUE_INVALID:
                            pm_parser_warn_invalid_magic_comment_value(parser, "warn_indent", key_length, value_start, value_length);
                            break;
                        case PM_MAGIC_COMMENT_BOOLEAN_VALUE_FALSE:
                            parser->warn_mismatched_indentation = false;
                            break;
                        case PM_MAGIC_COMMENT_BOOLEAN_VALUE_TRUE:
                            parser->warn_mismatched_indentation = true;
                            break;
                    }
                }
                break;
            case 21:
                if (parser_magic_comment_key_p(key_start, key_length, "frozen_string_literal")) {
                    /* We only want to handle frozen string literal comments if
                     * it is before any semantic tokens have been seen. */
                    if (semantic_token_seen) {
                        pm_parser_warn_token(parser, &parser->current, PM_WARN_IGNORED_FROZEN_STRING_LITERAL);
                    } else {
                        switch (parser_lex_magic_comment_boolean_value(value_start, value_length)) {
                            case PM_MAGIC_COMMENT_BOOLEAN_VALUE_INVALID:
                                pm_parser_warn_invalid_magic_comment_value(parser, "frozen_string_literal", key_length, value_start, value_length);
                                break;
                            case PM_MAGIC_COMMENT_BOOLEAN_VALUE_FALSE:
                                parser->frozen_string_literal = PM_OPTIONS_FROZEN_STRING_LITERAL_DISABLED;
                                break;
                            case PM_MAGIC_COMMENT_BOOLEAN_VALUE_TRUE:
                                parser->frozen_string_literal = PM_OPTIONS_FROZEN_STRING_LITERAL_ENABLED;
                                break;
                        }
                    }
                }
                break;
            case 24:
                if (parser_magic_comment_key_p(key_start, key_length, "shareable_constant_value")) {
                    const uint8_t *cursor = parser->current.start;
                    while ((cursor > parser->start) && ((cursor[-1] == ' ') || (cursor[-1] == '\t'))) cursor--;

                    if (!((cursor == parser->start) || (cursor[-1] == '\n'))) {
                        pm_parser_warn_token(parser, &parser->current, PM_WARN_SHAREABLE_CONSTANT_VALUE_LINE);
                    } else if (value_length == 4 && pm_strncasecmp(value_start, (const uint8_t *) "none", 4) == 0) {
                        pm_parser_scope_shareable_constant_set(parser, PM_SCOPE_SHAREABLE_CONSTANT_NONE);
                    } else if (value_length == 7 && pm_strncasecmp(value_start, (const uint8_t *) "literal", 7) == 0) {
                        pm_parser_scope_shareable_constant_set(parser, PM_SCOPE_SHAREABLE_CONSTANT_LITERAL);
                    } else if (value_length == 23 && pm_strncasecmp(value_start, (const uint8_t *) "experimental_everything", 23) == 0) {
                        pm_parser_scope_shareable_constant_set(parser, PM_SCOPE_SHAREABLE_CONSTANT_EXPERIMENTAL_EVERYTHING);
                    } else if (value_length == 17 && pm_strncasecmp(value_start, (const uint8_t *) "experimental_copy", 17) == 0) {
                        pm_parser_scope_shareable_constant_set(parser, PM_SCOPE_SHAREABLE_CONSTANT_EXPERIMENTAL_COPY);
                    } else {
                        pm_parser_warn_invalid_magic_comment_value(parser, "shareable_constant_value", key_length, value_start, value_length);
                    }
                }
                break;
        }

        // Allocate a new magic comment node to append to the parser's list.
        pm_magic_comment_t *magic_comment = PM_ARENA_ALLOC(&parser->metadata_arena, pm_magic_comment_t);
        magic_comment->node.next = NULL;
        magic_comment->key = (pm_location_t) { .start = U32(key_start - parser->start), .length = U32(key_length) };
        magic_comment->value = (pm_location_t) { .start = U32(value_start - parser->start), .length = value_length };
        pm_list_append(&parser->magic_comment_list, (pm_list_node_t *) magic_comment);
    }

    return true;
}

/******************************************************************************/
/* Context manipulations                                                      */
/******************************************************************************/

static const uint32_t context_terminators[] = {
    [PM_CONTEXT_NONE] = 0,
    [PM_CONTEXT_BEGIN] = (1U << PM_TOKEN_KEYWORD_ENSURE) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_ENSURE] = (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_RESCUE_ELSE] = (1U << PM_TOKEN_KEYWORD_ENSURE) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_RESCUE] = (1U << PM_TOKEN_KEYWORD_ENSURE) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_BLOCK_BRACES] = (1U << PM_TOKEN_BRACE_RIGHT),
    [PM_CONTEXT_BLOCK_KEYWORDS] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_BLOCK_PARAMETERS] = (1U << PM_TOKEN_PIPE),
    [PM_CONTEXT_CASE_WHEN] = (1U << PM_TOKEN_KEYWORD_WHEN) | (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_ELSE),
    [PM_CONTEXT_CASE_IN] = (1U << PM_TOKEN_KEYWORD_IN) | (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_ELSE),
    [PM_CONTEXT_CLASS] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_DEF] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_DEF_PARAMS] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_DEFINED] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_DEFAULT_PARAMS] = (1U << PM_TOKEN_COMMA) | (1U << PM_TOKEN_PARENTHESIS_RIGHT),
    [PM_CONTEXT_ELSE] = (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_ELSIF] = (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_ELSIF) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_EMBEXPR] = (1U << PM_TOKEN_EMBEXPR_END) | (1U << PM_TOKEN_HEREDOC_END),
    [PM_CONTEXT_FOR] = (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_FOR_INDEX] = (1U << PM_TOKEN_KEYWORD_IN),
    [PM_CONTEXT_IF] = (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_ELSIF) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_LAMBDA_BRACES] = (1U << PM_TOKEN_BRACE_RIGHT),
    [PM_CONTEXT_LAMBDA_DO_END] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_LAMBDA_PARAMETERS] = (1U << PM_TOKEN_PARENTHESIS_RIGHT),
    [PM_CONTEXT_LOOP_PREDICATE] = (1U << PM_TOKEN_KEYWORD_DO) | (1U << PM_TOKEN_KEYWORD_THEN),
    [PM_CONTEXT_MAIN] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_MODULE] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_MULTI_TARGET] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_PARENS] = (1U << PM_TOKEN_PARENTHESIS_RIGHT),
    [PM_CONTEXT_POSTEXE] = (1U << PM_TOKEN_BRACE_RIGHT),
    [PM_CONTEXT_PREDICATE] = (1U << PM_TOKEN_KEYWORD_THEN) | (1U << PM_TOKEN_NEWLINE) | (1U << PM_TOKEN_SEMICOLON),
    [PM_CONTEXT_PREEXE] = (1U << PM_TOKEN_BRACE_RIGHT),
    /* A malformed header can also stop at the next clause or the closing end. */
    [PM_CONTEXT_RESCUE_HEADER] = (1U << PM_TOKEN_NEWLINE) | (1U << PM_TOKEN_SEMICOLON) | (1U << PM_TOKEN_KEYWORD_THEN) |
        (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_ENSURE) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_RESCUE_MODIFIER] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_SCLASS] = (1U << PM_TOKEN_KEYWORD_END) | (1U << PM_TOKEN_KEYWORD_RESCUE) | (1U << PM_TOKEN_KEYWORD_ENSURE),
    [PM_CONTEXT_TERNARY] = (1U << PM_TOKEN_EOF),
    [PM_CONTEXT_UNLESS] = (1U << PM_TOKEN_KEYWORD_ELSE) | (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_UNTIL] = (1U << PM_TOKEN_KEYWORD_END),
    [PM_CONTEXT_WHILE] = (1U << PM_TOKEN_KEYWORD_END),
};

static PRISM_INLINE bool
context_terminator(pm_context_t context, pm_token_t *token) {
    return token->type < 32 && (context_terminators[context] & (1U << token->type));
}

static PRISM_INLINE const pm_context_frame_t *
context_top(const pm_parser_t *parser) {
    return &parser->contexts[parser->context_depth];
}

/**
 * Returns the context that the given token is found to be terminating, or
 * returns PM_CONTEXT_NONE.
 */
static pm_context_t
context_recoverable(const pm_parser_t *parser, pm_token_t *token) {
    for (const pm_context_frame_t *frame = context_top(parser); frame->context != PM_CONTEXT_NONE; frame--) {
        if (!frame->scope_only && context_terminator(frame->context, token)) return frame->context;
    }

    return PM_CONTEXT_NONE;
}

PM_STATIC_ASSERT(__LINE__, PM_CONTEXT_MAXIMUM <= 64, "Expected every context to fit in the context mask.");

static void
context_push(pm_parser_t *parser, pm_context_t context) {
    uint32_t capacity = parser->context_capacity;

    if (PRISM_UNLIKELY(parser->context_depth == capacity - 1)) {
        const size_t max_capacity = MIN(UINT32_MAX, SIZE_MAX / sizeof(pm_context_frame_t));
        if (PRISM_UNLIKELY(capacity > max_capacity / 2)) pm_overflow();

        size_t bytes = sizeof(pm_context_frame_t) * capacity;
        parser->contexts = PM_ARENA_REALLOC(&parser->scratch_arena, parser->contexts, bytes * 2, bytes, pm_context_frame_t);
        parser->context_capacity = capacity * 2;
    }

    uint32_t depth = ++parser->context_depth;
    uint64_t bit = (uint64_t) 1 << context;
    parser->contexts[depth] = (pm_context_frame_t) { .context = context, .outermost = !(parser->context_mask & bit) };
    parser->context_mask |= bit;
}

static void
context_pop(pm_parser_t *parser) {
    PRISM_ASSERT(parser->context_depth > 0);
    const pm_context_frame_t *frame = context_top(parser);
    if (frame->outermost) parser->context_mask &= ~((uint64_t) 1 << frame->context);
    parser->context_depth--;
}

static bool
context_def_p(const pm_context_frame_t *frame) {
    for (; frame->context != PM_CONTEXT_NONE; frame--) {
        switch (frame->context) {
            case PM_CONTEXT_DEF:
            case PM_CONTEXT_DEF_PARAMS:
                return true;
            case PM_CONTEXT_CLASS:
            case PM_CONTEXT_MODULE:
            case PM_CONTEXT_SCLASS:
                return false;
            default:
                break;
        }
    }

    return false;
}

/* Return the name used for a parent context in recovery diagnostics. */
static pm_string_t
pm_context_string(pm_context_t context) {
#define PM_CONTEXT_NAME(context_, name_) [PM_CONTEXT_##context_] = { (const uint8_t *) ("" name_), sizeof(name_) - 1 }

    static const pm_string_t names[PM_CONTEXT_MAXIMUM] = {
        PM_CONTEXT_NAME(BEGIN, "begin statement"),
        PM_CONTEXT_NAME(BLOCK_BRACES, "'{'..'}' block"),
        PM_CONTEXT_NAME(BLOCK_KEYWORDS, "'do'..'end' block"),
        PM_CONTEXT_NAME(BLOCK_PARAMETERS, "'|'..'|' block parameter"),
        PM_CONTEXT_NAME(CASE_WHEN, "'when' clause"),
        PM_CONTEXT_NAME(CASE_IN, "'in' clause"),
        PM_CONTEXT_NAME(CLASS, "class definition"),
        PM_CONTEXT_NAME(DEF, "method definition"),
        PM_CONTEXT_NAME(DEF_PARAMS, "method parameters"),
        PM_CONTEXT_NAME(DEFINED, "'defined?' expression"),
        PM_CONTEXT_NAME(DEFAULT_PARAMS, "parameter default value"),
        PM_CONTEXT_NAME(ELSE, "'else' clause"),
        PM_CONTEXT_NAME(ELSIF, "'elsif' clause"),
        PM_CONTEXT_NAME(EMBEXPR, "embedded expression"),
        PM_CONTEXT_NAME(FOR, "for loop"),
        PM_CONTEXT_NAME(FOR_INDEX, "for loop index"),
        PM_CONTEXT_NAME(IF, "if statement"),
        PM_CONTEXT_NAME(LAMBDA_BRACES, "'{'..'}' lambda block"),
        PM_CONTEXT_NAME(LAMBDA_DO_END, "'do'..'end' lambda block"),
        PM_CONTEXT_NAME(LAMBDA_PARAMETERS, "lambda parameters"),
        PM_CONTEXT_NAME(LOOP_PREDICATE, "loop predicate"),
        PM_CONTEXT_NAME(MAIN, "top level context"),
        PM_CONTEXT_NAME(MODULE, "module definition"),
        PM_CONTEXT_NAME(MULTI_TARGET, "multiple targets"),
        PM_CONTEXT_NAME(PARENS, "parentheses"),
        PM_CONTEXT_NAME(POSTEXE, "'END' block"),
        PM_CONTEXT_NAME(PREDICATE, "predicate"),
        PM_CONTEXT_NAME(PREEXE, "'BEGIN' block"),
        PM_CONTEXT_NAME(RESCUE_HEADER, "rescue clause header"),
        PM_CONTEXT_NAME(RESCUE, "'rescue' clause"),
        PM_CONTEXT_NAME(RESCUE_ELSE, "'else' clause"),
        PM_CONTEXT_NAME(ENSURE, "'ensure' clause"),
        PM_CONTEXT_NAME(RESCUE_MODIFIER, "'rescue' clause"),
        PM_CONTEXT_NAME(SCLASS, "singleton class definition"),
        PM_CONTEXT_NAME(TERNARY, "ternary expression"),
        PM_CONTEXT_NAME(UNLESS, "unless statement"),
        PM_CONTEXT_NAME(UNTIL, "until statement"),
        PM_CONTEXT_NAME(WHILE, "while statement"),
    };

#undef PM_CONTEXT_NAME

    if (context <= PM_CONTEXT_NONE || context >= PM_CONTEXT_MAXIMUM) {
        PRISM_ASSERT(false && "unreachable");
        return PM_STRING_EMPTY;
    }

    return names[context];
}

/******************************************************************************/
/* Specific token lexers                                                      */
/******************************************************************************/

static PRISM_INLINE void
pm_strspn_number_validate(pm_parser_t *parser, const uint8_t *string, size_t length, const uint8_t *invalid) {
    if (invalid != NULL) {
        pm_diagnostic_id_t diag_id = (invalid == (string + length - 1)) ? PM_ERR_INVALID_NUMBER_UNDERSCORE_TRAILING : PM_ERR_INVALID_NUMBER_UNDERSCORE_INNER;
        pm_parser_err(parser, U32(invalid - parser->start), 1, diag_id);
    }
}

static size_t
pm_strspn_binary_number_validate(pm_parser_t *parser, const uint8_t *string) {
    const uint8_t *invalid = NULL;
    size_t length = pm_strspn_binary_number(string, parser->end - string, &invalid);
    pm_strspn_number_validate(parser, string, length, invalid);
    return length;
}

static size_t
pm_strspn_octal_number_validate(pm_parser_t *parser, const uint8_t *string) {
    const uint8_t *invalid = NULL;
    size_t length = pm_strspn_octal_number(string, parser->end - string, &invalid);
    pm_strspn_number_validate(parser, string, length, invalid);
    return length;
}

static size_t
pm_strspn_decimal_number_validate(pm_parser_t *parser, const uint8_t *string) {
    const uint8_t *invalid = NULL;
    size_t length = pm_strspn_decimal_number(string, parser->end - string, &invalid);
    pm_strspn_number_validate(parser, string, length, invalid);
    return length;
}

static size_t
pm_strspn_hexadecimal_number_validate(pm_parser_t *parser, const uint8_t *string) {
    const uint8_t *invalid = NULL;
    size_t length = pm_strspn_hexadecimal_number(string, parser->end - string, &invalid);
    pm_strspn_number_validate(parser, string, length, invalid);
    return length;
}

static pm_token_type_t
lex_optional_float_suffix(pm_parser_t *parser, bool* seen_e) {
    pm_token_type_t type = PM_TOKEN_INTEGER;

    // Here we're going to attempt to parse the optional decimal portion of a
    // float. If it's not there, then it's okay and we'll just continue on.
    if (peek(parser) == '.') {
        if (pm_char_is_decimal_digit(peek_offset(parser, 1))) {
            parser->current.end += 2;
            parser->current.end += pm_strspn_decimal_number_validate(parser, parser->current.end);
            type = PM_TOKEN_FLOAT;
        } else {
            // If we had a . and then something else, then it's not a float
            // suffix on a number it's a method call or something else.
            return type;
        }
    }

    // Here we're going to attempt to parse the optional exponent portion of a
    // float. If it's not there, it's okay and we'll just continue on.
    if ((peek(parser) == 'e') || (peek(parser) == 'E')) {
        if ((peek_offset(parser, 1) == '+') || (peek_offset(parser, 1) == '-')) {
            parser->current.end += 2;

            if (pm_char_is_decimal_digit(peek(parser))) {
                parser->current.end++;
                parser->current.end += pm_strspn_decimal_number_validate(parser, parser->current.end);
            } else {
                pm_parser_err_current(parser, PM_ERR_INVALID_FLOAT_EXPONENT);
            }
        } else if (pm_char_is_decimal_digit(peek_offset(parser, 1))) {
            parser->current.end++;
            parser->current.end += pm_strspn_decimal_number_validate(parser, parser->current.end);
        } else {
            return type;
        }

        *seen_e = true;
        type = PM_TOKEN_FLOAT;
    }

    return type;
}

static pm_token_type_t
lex_numeric_prefix(pm_parser_t *parser, bool* seen_e) {
    pm_token_type_t type = PM_TOKEN_INTEGER;
    *seen_e = false;

    if (peek_offset(parser, -1) == '0') {
        switch (*parser->current.end) {
            // 0d1111 is a decimal number
            case 'd':
            case 'D':
                parser->current.end++;
                if (pm_char_is_decimal_digit(peek(parser))) {
                    parser->current.end += pm_strspn_decimal_number_validate(parser, parser->current.end);
                } else {
                    match(parser, '_');
                    pm_parser_err_current(parser, PM_ERR_INVALID_NUMBER_DECIMAL);
                }

                break;

            // 0b1111 is a binary number
            case 'b':
            case 'B':
                parser->current.end++;
                if (pm_char_is_binary_digit(peek(parser))) {
                    parser->current.end += pm_strspn_binary_number_validate(parser, parser->current.end);
                } else {
                    match(parser, '_');
                    pm_parser_err_current(parser, PM_ERR_INVALID_NUMBER_BINARY);
                }

                parser->integer.base = PM_INTEGER_BASE_FLAGS_BINARY;
                break;

            // 0o1111 is an octal number
            case 'o':
            case 'O':
                parser->current.end++;
                if (pm_char_is_octal_digit(peek(parser))) {
                    parser->current.end += pm_strspn_octal_number_validate(parser, parser->current.end);
                } else {
                    match(parser, '_');
                    pm_parser_err_current(parser, PM_ERR_INVALID_NUMBER_OCTAL);
                }

                parser->integer.base = PM_INTEGER_BASE_FLAGS_OCTAL;
                break;

            // 01111 is an octal number
            case '_':
            case '0':
            case '1':
            case '2':
            case '3':
            case '4':
            case '5':
            case '6':
            case '7':
                parser->current.end += pm_strspn_octal_number_validate(parser, parser->current.end);
                parser->integer.base = PM_INTEGER_BASE_FLAGS_OCTAL;
                break;

            // 0x1111 is a hexadecimal number
            case 'x':
            case 'X':
                parser->current.end++;
                if (pm_char_is_hexadecimal_digit(peek(parser))) {
                    parser->current.end += pm_strspn_hexadecimal_number_validate(parser, parser->current.end);
                } else {
                    match(parser, '_');
                    pm_parser_err_current(parser, PM_ERR_INVALID_NUMBER_HEXADECIMAL);
                }

                parser->integer.base = PM_INTEGER_BASE_FLAGS_HEXADECIMAL;
                break;

            // 0.xxx is a float
            case '.': {
                type = lex_optional_float_suffix(parser, seen_e);
                break;
            }

            // 0exxx is a float
            case 'e':
            case 'E': {
                type = lex_optional_float_suffix(parser, seen_e);
                break;
            }

            /* Anything else ends the literal, which is just 0. */
            default:
                parser->integer.value = 0;
                parser->integer.start = parser->current.start;
                break;
        }
    } else {
        // If it didn't start with a 0, then we'll lex as far as we can into a
        // decimal number. We compute the integer value inline to avoid
        // re-scanning the digits later in pm_integer_parse.
        {
            const uint8_t *cursor = parser->current.end;
            const uint8_t *end = parser->end;
            uint64_t value = (uint64_t) (cursor[-1] - '0');

            size_t underscores = 0;
            bool prev_underscore = false;
            const uint8_t *invalid = NULL;

            while (cursor < end) {
                uint8_t c = *cursor;
                if (c >= '0' && c <= '9') {
                    value = value * 10 + (uint64_t) (c - '0');
                    prev_underscore = false;
                    cursor++;
                } else if (c == '_') {
                    underscores++;
                    if (prev_underscore && invalid == NULL) invalid = cursor;
                    prev_underscore = true;
                    cursor++;
                } else {
                    break;
                }
            }

            if (underscores > 0) {
                if (prev_underscore && invalid == NULL) invalid = cursor - 1;
                pm_strspn_number_validate(parser, parser->current.end, (size_t) (cursor - parser->current.end), invalid);
            }

            /* This literal does not start with 0, so at most 19 digits means
             * it is below 10**19 and value has not wrapped. */
            size_t digits = (size_t) (cursor - parser->current.end) + 1 - underscores;
            if (digits <= 19) {
                parser->integer.value = value;
                parser->integer.start = parser->current.start;
            }

            parser->current.end = cursor;
        }

        // Afterward, we'll lex as far as we can into an optional float suffix.
        // Guard the function call: the vast majority of decimal numbers are
        // plain integers, so avoid the call when the next byte cannot start a
        // float suffix.
        {
            uint8_t next = peek(parser);
            if (next == '.' || next == 'e' || next == 'E') {
                type = lex_optional_float_suffix(parser, seen_e);
            }
        }
    }

    // At this point we have a completed number, but we want to provide the user
    // with a good experience if they put an additional .xxx fractional
    // component on the end, so we'll check for that here.
    if (peek_offset(parser, 0) == '.' && pm_char_is_decimal_digit(peek_offset(parser, 1))) {
        const uint8_t *fraction_start = parser->current.end;
        const uint8_t *fraction_end = parser->current.end + 2;
        fraction_end += pm_strspn_decimal_digit(fraction_end, parser->end - fraction_end);
        pm_parser_err(parser, U32(fraction_start - parser->start), U32(fraction_end - fraction_start), PM_ERR_INVALID_NUMBER_FRACTION);
    }

    return type;
}

static pm_token_type_t
lex_numeric(pm_parser_t *parser) {
    pm_token_type_t type = PM_TOKEN_INTEGER;
    parser->integer.base = PM_INTEGER_BASE_FLAGS_DECIMAL;

    if (parser->current.end < parser->end) {
        bool seen_e = false;
        type = lex_numeric_prefix(parser, &seen_e);

        const uint8_t *end = parser->current.end;
        pm_token_type_t suffix_type = type;

        if (type == PM_TOKEN_INTEGER) {
            if (match(parser, 'r')) {
                suffix_type = PM_TOKEN_INTEGER_RATIONAL;

                if (match(parser, 'i')) {
                    suffix_type = PM_TOKEN_INTEGER_RATIONAL_IMAGINARY;
                }
            } else if (match(parser, 'i')) {
                suffix_type = PM_TOKEN_INTEGER_IMAGINARY;
            }
        } else {
            if (!seen_e && match(parser, 'r')) {
                suffix_type = PM_TOKEN_FLOAT_RATIONAL;

                if (match(parser, 'i')) {
                    suffix_type = PM_TOKEN_FLOAT_RATIONAL_IMAGINARY;
                }
            } else if (match(parser, 'i')) {
                suffix_type = PM_TOKEN_FLOAT_IMAGINARY;
            }
        }

        const uint8_t b = peek(parser);
        if (b != '\0' && (b >= 0x80 || ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')) || b == '_')) {
            parser->current.end = end;
        } else {
            type = suffix_type;
        }
    }

    return type;
}

static pm_token_type_t
lex_global_variable(pm_parser_t *parser) {
    if (parser->current.end >= parser->end) {
        pm_parser_err_token(parser, &parser->current, PM_ERR_GLOBAL_VARIABLE_BARE);
        return PM_TOKEN_GLOBAL_VARIABLE;
    }

    // True if multiple characters are allowed after the declaration of the
    // global variable. Not true when it starts with "$-".
    bool allow_multiple = true;

    switch (*parser->current.end) {
        case '~':  // $~: match-data
        case '*':  // $*: argv
        case '$':  // $$: pid
        case '?':  // $?: last status
        case '!':  // $!: error string
        case '@':  // $@: error position
        case '/':  // $/: input record separator
        case '\\': // $\: output record separator
        case ';':  // $;: field separator
        case ',':  // $,: output field separator
        case '.':  // $.: last read line number
        case '=':  // $=: ignorecase
        case ':':  // $:: load path
        case '<':  // $<: reading filename
        case '>':  // $>: default output handle
        case '\"': // $": already loaded files
            parser->current.end++;
            return PM_TOKEN_GLOBAL_VARIABLE;

        case '&':  // $&: last match
        case '`':  // $`: string before last match
        case '\'': // $': string after last match
        case '+':  // $+: string matches last paren.
            parser->current.end++;
            return lex_state_p(parser, PM_LEX_STATE_FNAME) ? PM_TOKEN_GLOBAL_VARIABLE : PM_TOKEN_BACK_REFERENCE;

        case '0': {
            parser->current.end++;
            size_t width;

            if ((width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end)) > 0) {
                do {
                    parser->current.end += width;
                } while ((width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end)) > 0);

                // $0 isn't allowed to be followed by anything.
                pm_diagnostic_id_t diag_id = parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 ? PM_ERR_INVALID_VARIABLE_GLOBAL_3_3 : PM_ERR_INVALID_VARIABLE_GLOBAL;
                pm_parser_err_token_content(parser, &parser->current, diag_id);
            }

            return PM_TOKEN_GLOBAL_VARIABLE;
        }

        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
            parser->current.end += pm_strspn_decimal_digit(parser->current.end, parser->end - parser->current.end);
            return lex_state_p(parser, PM_LEX_STATE_FNAME) ? PM_TOKEN_GLOBAL_VARIABLE : PM_TOKEN_NUMBERED_REFERENCE;

        case '-':
            parser->current.end++;
            allow_multiple = false;
            PRISM_FALLTHROUGH
        default: {
            size_t width;

            if ((width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end)) > 0) {
                do {
                    parser->current.end += width;
                } while (allow_multiple && (width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end)) > 0);
            } else if (pm_char_is_whitespace(peek(parser))) {
                // If we get here, then we have a $ followed by whitespace,
                // which is not allowed.
                pm_parser_err_token(parser, &parser->current, PM_ERR_GLOBAL_VARIABLE_BARE);
            } else {
                // If we get here, then we have a $ followed by something that
                // isn't recognized as a global variable.
                pm_diagnostic_id_t diag_id = parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 ? PM_ERR_INVALID_VARIABLE_GLOBAL_3_3 : PM_ERR_INVALID_VARIABLE_GLOBAL;
                size_t width = pm_encoding_char_width(parser->encoding, parser->current.end, parser->end - parser->current.end);
                pm_parser_err_content(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current) + U32(width), diag_id);
            }

            return PM_TOKEN_GLOBAL_VARIABLE;
        }
    }
}

/**
 * A Ruby keyword, along with the lex state that it transitions to and the
 * token types that it produces.
 */
typedef struct {
    /* The keyword itself. */
    const char *name;

    /* The keyword's first, middle, and last bytes and its length, packed by
     * PM_KEYWORD_PACK. */
    uint32_t packed;

    /* The state to transition to when the keyword is lexed. */
    pm_lex_state_t state;

    /* The token type of the keyword. */
    pm_token_type_t type;

    /* The token type of the keyword in modifier position, or PM_TOKEN_EOF if
     * the keyword has no modifier form. */
    pm_token_type_t modifier_type;
} pm_keyword_t;

/**
 * The length of the longest keyword, __ENCODING__.
 */
#define PM_KEYWORD_LENGTH_MAXIMUM 12

/**
 * Pack the first, middle (at index length / 2), and last bytes of an identifier
 * together with its length. No two keywords pack to the same value.
 */
#define PM_KEYWORD_PACK(first, middle, last, length) \
    ((uint32_t) (first) | ((uint32_t) (middle) << 8) | ((uint32_t) (last) << 16) | ((uint32_t) (length) << 24))

/**
 * The number of bits in a slot index of pm_keywords, which has
 * 1 << PM_KEYWORD_SLOT_BITS slots.
 */
#define PM_KEYWORD_SLOT_BITS 6

/**
 * Return the slot in pm_keywords for a packed identifier. This is
 * multiplicative hashing: the product is taken modulo 2^32, and the slot is its
 * top PM_KEYWORD_SLOT_BITS bits. The top bits are used because the low bits of
 * a product depend only on the low bits of its operands (here, the low bits of
 * the first byte), while the top bits depend on all of them.
 *
 * The multiplier comes from `bin/prism keywords`, which searches for one that
 * gives every keyword its own slot, making this a perfect hash over the
 * keywords. Rerun it whenever the set of keywords changes. The table below is
 * indexed with this same macro, so if two keywords ever shared a slot, the
 * compiler would reject the duplicate initializer.
 */
#define PM_KEYWORD_SLOT(packed) ((uint32_t) ((uint32_t) (packed) * 0x75f796ddU) >> (32 - PM_KEYWORD_SLOT_BITS))

/**
 * Define the entry in pm_keywords for a keyword, given its first, middle, and
 * last characters.
 */
#define PM_KEYWORD(name, first, middle, last, state, type, modifier_type) \
    [PM_KEYWORD_SLOT(PM_KEYWORD_PACK(first, middle, last, sizeof(name) - 1))] = { name, PM_KEYWORD_PACK(first, middle, last, sizeof(name) - 1), state, type, modifier_type }

/**
 * The keywords, indexed by PM_KEYWORD_SLOT. Unused slots are zeroed, and a
 * packed value of zero never matches an identifier because its length is at
 * least one.
 */
static const pm_keyword_t pm_keywords[1 << PM_KEYWORD_SLOT_BITS] = {
    PM_KEYWORD("do", 'd', 'o', 'o', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_DO, PM_TOKEN_EOF),
    PM_KEYWORD("if", 'i', 'f', 'f', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_IF, PM_TOKEN_KEYWORD_IF_MODIFIER),
    PM_KEYWORD("in", 'i', 'n', 'n', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_IN, PM_TOKEN_EOF),
    PM_KEYWORD("or", 'o', 'r', 'r', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_OR, PM_TOKEN_EOF),
    PM_KEYWORD("and", 'a', 'n', 'd', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_AND, PM_TOKEN_EOF),
    PM_KEYWORD("def", 'd', 'e', 'f', PM_LEX_STATE_FNAME, PM_TOKEN_KEYWORD_DEF, PM_TOKEN_EOF),
    PM_KEYWORD("end", 'e', 'n', 'd', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_END, PM_TOKEN_EOF),
    PM_KEYWORD("END", 'E', 'N', 'D', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_END_UPCASE, PM_TOKEN_EOF),
    PM_KEYWORD("for", 'f', 'o', 'r', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_FOR, PM_TOKEN_EOF),
    PM_KEYWORD("nil", 'n', 'i', 'l', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_NIL, PM_TOKEN_EOF),
    PM_KEYWORD("not", 'n', 'o', 't', PM_LEX_STATE_ARG, PM_TOKEN_KEYWORD_NOT, PM_TOKEN_EOF),
    PM_KEYWORD("case", 'c', 's', 'e', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_CASE, PM_TOKEN_EOF),
    PM_KEYWORD("else", 'e', 's', 'e', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_EOF),
    PM_KEYWORD("next", 'n', 'x', 't', PM_LEX_STATE_MID, PM_TOKEN_KEYWORD_NEXT, PM_TOKEN_EOF),
    PM_KEYWORD("redo", 'r', 'd', 'o', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_REDO, PM_TOKEN_EOF),
    PM_KEYWORD("self", 's', 'l', 'f', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_SELF, PM_TOKEN_EOF),
    PM_KEYWORD("then", 't', 'e', 'n', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_THEN, PM_TOKEN_EOF),
    PM_KEYWORD("true", 't', 'u', 'e', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_TRUE, PM_TOKEN_EOF),
    PM_KEYWORD("when", 'w', 'e', 'n', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_WHEN, PM_TOKEN_EOF),
    PM_KEYWORD("alias", 'a', 'i', 's', PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM, PM_TOKEN_KEYWORD_ALIAS, PM_TOKEN_EOF),
    PM_KEYWORD("begin", 'b', 'g', 'n', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_BEGIN, PM_TOKEN_EOF),
    PM_KEYWORD("BEGIN", 'B', 'G', 'N', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_BEGIN_UPCASE, PM_TOKEN_EOF),
    PM_KEYWORD("break", 'b', 'e', 'k', PM_LEX_STATE_MID, PM_TOKEN_KEYWORD_BREAK, PM_TOKEN_EOF),
    PM_KEYWORD("class", 'c', 'a', 's', PM_LEX_STATE_CLASS, PM_TOKEN_KEYWORD_CLASS, PM_TOKEN_EOF),
    PM_KEYWORD("elsif", 'e', 's', 'f', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_ELSIF, PM_TOKEN_EOF),
    PM_KEYWORD("false", 'f', 'l', 'e', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_FALSE, PM_TOKEN_EOF),
    PM_KEYWORD("retry", 'r', 't', 'y', PM_LEX_STATE_END, PM_TOKEN_KEYWORD_RETRY, PM_TOKEN_EOF),
    PM_KEYWORD("super", 's', 'p', 'r', PM_LEX_STATE_ARG, PM_TOKEN_KEYWORD_SUPER, PM_TOKEN_EOF),
    PM_KEYWORD("undef", 'u', 'd', 'f', PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM, PM_TOKEN_KEYWORD_UNDEF, PM_TOKEN_EOF),
    PM_KEYWORD("until", 'u', 't', 'l', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_UNTIL, PM_TOKEN_KEYWORD_UNTIL_MODIFIER),
    PM_KEYWORD("while", 'w', 'i', 'e', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_WHILE, PM_TOKEN_KEYWORD_WHILE_MODIFIER),
    PM_KEYWORD("yield", 'y', 'e', 'd', PM_LEX_STATE_ARG, PM_TOKEN_KEYWORD_YIELD, PM_TOKEN_EOF),
    PM_KEYWORD("ensure", 'e', 'u', 'e', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_ENSURE, PM_TOKEN_EOF),
    PM_KEYWORD("module", 'm', 'u', 'e', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_MODULE, PM_TOKEN_EOF),
    PM_KEYWORD("rescue", 'r', 'c', 'e', PM_LEX_STATE_MID, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_RESCUE_MODIFIER),
    PM_KEYWORD("return", 'r', 'u', 'n', PM_LEX_STATE_MID, PM_TOKEN_KEYWORD_RETURN, PM_TOKEN_EOF),
    PM_KEYWORD("unless", 'u', 'e', 's', PM_LEX_STATE_BEG, PM_TOKEN_KEYWORD_UNLESS, PM_TOKEN_KEYWORD_UNLESS_MODIFIER),
    PM_KEYWORD("defined?", 'd', 'n', '?', PM_LEX_STATE_ARG, PM_TOKEN_KEYWORD_DEFINED, PM_TOKEN_EOF),
    PM_KEYWORD("__LINE__", '_', 'N', '_', PM_LEX_STATE_END, PM_TOKEN_KEYWORD___LINE__, PM_TOKEN_EOF),
    PM_KEYWORD("__FILE__", '_', 'L', '_', PM_LEX_STATE_END, PM_TOKEN_KEYWORD___FILE__, PM_TOKEN_EOF),
    PM_KEYWORD("__ENCODING__", '_', 'D', '_', PM_LEX_STATE_END, PM_TOKEN_KEYWORD___ENCODING__, PM_TOKEN_EOF)
};

#undef PM_KEYWORD

/**
 * Return the keyword that the identifier corresponds to or NULL if it is not in
 * the table.
 */
static PRISM_INLINE const pm_keyword_t *
pm_keyword_find(const uint8_t *start, const uint8_t *end) {
    ptrdiff_t width = end - start;
    if (width < 2 || width > PM_KEYWORD_LENGTH_MAXIMUM) return NULL;

    size_t uwidth = (size_t) width;
    uint32_t packed = PM_KEYWORD_PACK(start[0], start[uwidth >> 1], start[uwidth - 1], uwidth);

    const pm_keyword_t *keyword = &pm_keywords[PM_KEYWORD_SLOT(packed)];
    if (keyword->packed != packed) return NULL;

    // The packed value covers every byte of two- and three-byte keywords.
    return (uwidth <= 3 || pm_memequal(start, keyword->name, uwidth)) ? keyword : NULL;
}

/**
 * Returns true if the bytes between start and end spell a keyword, using the
 * same lookup that the lexer does.
 */
bool
pm_keyword_p(const uint8_t *start, const uint8_t *end) {
    return pm_keyword_find(start, end) != NULL;
}

static pm_token_type_t
lex_identifier(pm_parser_t *parser, bool previous_command_start) {
    /* Lex as far as we can into the current identifier. */
    const uint8_t *end = parser->end;
    const uint8_t *current_start = parser->current.start;
    const uint8_t *current_end = parser->current.end;
    bool encoding_changed = parser->encoding_changed;

    /* Fast path: scan ASCII identifier bytes using wide operations. Every
     * encoding that prism supports is ASCII-compatible, so this holds whether
     * or not the encoding has been changed. */
    current_end += scan_identifier_ascii(current_end, end);

    /* Byte-at-a-time fallback for the tail and any multibyte characters. */
    size_t width;
    if (encoding_changed) {
        while ((width = char_is_identifier(parser, current_end, end - current_end)) > 0) {
            current_end += width;
        }
    } else {
        while ((width = char_is_identifier_utf8(current_end, end - current_end)) > 0) {
            current_end += width;
        }
    }

    parser->current.end = current_end;

    /* Whether the identifier ends in ! or ?, which makes it a method name
     * unless it spells a keyword (defined?). */
    bool method_name = false;

    if (current_end < end) {
        if (((current_end + 1 >= end) || (current_end[1] != '=')) && (match(parser, '!') || match(parser, '?'))) {
            /* Extend the identifier by the ! or ?, so that the keyword lookup
             * below sees the whole name. */
            current_end++;

            if (
                ((lex_state_p(parser, PM_LEX_STATE_LABEL | PM_LEX_STATE_ENDFN) && !previous_command_start) || lex_state_arg_p(parser)) &&
                (peek(parser) == ':') && (peek_offset(parser, 1) != ':')
            ) {
                /* If we are in a position where we can accept a : at the end of
                 * an identifier, then we will optionally accept it. */
                lex_state_set(parser, PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED);
                (void) match(parser, ':');

                /* A label is a symbol lexed inline rather than through a lex
                 * mode, so it clears the encoding here. */
                parser->explicit_encoding = NULL;
                return PM_TOKEN_LABEL;
            }

            method_name = true;
        } else if (lex_state_p(parser, PM_LEX_STATE_FNAME) && peek_offset(parser, 1) != '~' && peek_offset(parser, 1) != '>' && (peek_offset(parser, 1) != '=' || peek_offset(parser, 2) == '>') && match(parser, '=')) {
            /* If we are in a position where we can accept a = at the end of an
             * identifier, then we will optionally accept it. */
            return PM_TOKEN_IDENTIFIER;
        } else if (
            ((lex_state_p(parser, PM_LEX_STATE_LABEL | PM_LEX_STATE_ENDFN) && !previous_command_start) || lex_state_arg_p(parser)) &&
            peek(parser) == ':' && peek_offset(parser, 1) != ':'
        ) {
            /* If we are in a position where we can accept a : at the end of an
             * identifier, then we will optionally accept it. */
            lex_state_set(parser, PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED);
            (void) match(parser, ':');

            /* A label is a symbol lexed inline rather than through a lex
             * mode, so it clears the encoding here. */
            parser->explicit_encoding = NULL;
            return PM_TOKEN_LABEL;
        }
    }

    if (parser->lex_state != PM_LEX_STATE_DOT) {
        /* The lex state from before the keyword changes it, which decides
         * whether the keyword is in its modifier form and whether `do` is a
         * plain name below. */
        pm_lex_state_t previous_lex_state = parser->lex_state;
        const pm_keyword_t *keyword = pm_keyword_find(current_start, current_end);

        if (keyword != NULL) {
            if (previous_lex_state & PM_LEX_STATE_FNAME) {
                lex_state_set(parser, PM_LEX_STATE_ENDFN);
            } else {
                lex_state_set(parser, keyword->state);
                if (keyword->state == PM_LEX_STATE_BEG) {
                    parser->command_start = true;
                }

                if ((keyword->modifier_type != PM_TOKEN_EOF) && !(previous_lex_state & (PM_LEX_STATE_BEG | PM_LEX_STATE_LABELED | PM_LEX_STATE_CLASS))) {
                    lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                    return keyword->modifier_type;
                }
            }

            if (keyword->type == PM_TOKEN_KEYWORD_DO) {
                /* In FNAME position (a symbol like `:do` or a method name like
                 * `def do`), `do` is a plain name rather than a block, loop, or
                 * lambda opener, so none of the discrimination below applies
                 * and the lambda nesting is left untouched. */
                if (previous_lex_state & PM_LEX_STATE_FNAME) {
                    return PM_TOKEN_KEYWORD_DO;
                }
                if (parser->enclosure_nesting == parser->lambda_enclosure_nesting) {
                    /* At the bare nesting level of a lambda literal (no
                     * delimiter opened since `->`), a `do` opens the lambda
                     * body. This is a distinct token so that a command in a
                     * parameter default cannot consume it as its own block
                     * (`-> a = foo do end` is `->(a = foo) do end`).
                     *
                     * Clear the nesting so that no token within the `do`/`end`
                     * body is considered to be at the beginning of a lambda;
                     * the parser restores the enclosing value once the lambda
                     * has been fully parsed. */
                    parser->lambda_enclosure_nesting = -1;
                    return PM_TOKEN_KEYWORD_DO_LAMBDA;
                }
                if (pm_do_loop_stack_p(parser)) {
                    return PM_TOKEN_KEYWORD_DO_LOOP;
                }
                /* A name in CMDARG state can take its own plain do block,
                 * even inside an enclosing command's arguments. */
                if (!pm_accepts_block_stack_p(parser) && !(previous_lex_state & PM_LEX_STATE_CMDARG)) {
                    return PM_TOKEN_KEYWORD_DO_BLOCK;
                }
                return PM_TOKEN_KEYWORD_DO;
            }

            return keyword->type;
        }
    }

    if (method_name) {
        return PM_TOKEN_METHOD_NAME;
    }

    if (encoding_changed) {
        return pm_encoding_isupper_char(parser->encoding, current_start, end - current_start, parser->version) ? PM_TOKEN_CONSTANT : PM_TOKEN_IDENTIFIER;
    }

    /* Identifiers usually start with an ASCII byte, for which the uppercase
     * check is a simple range comparison. This avoids the call into the
     * encoding module for every identifier. */
    if (*current_start < 0x80) {
        return (*current_start >= 'A' && *current_start <= 'Z') ? PM_TOKEN_CONSTANT : PM_TOKEN_IDENTIFIER;
    }
    return pm_encoding_utf_8_isupper_char(current_start, end - current_start, parser->version) ? PM_TOKEN_CONSTANT : PM_TOKEN_IDENTIFIER;
}

/**
 * Returns true if the current token that the parser is considering is at the
 * beginning of a line or the beginning of the source, after an optional BOM.
 */
static bool
current_token_starts_line(pm_parser_t *parser) {
    if (parser->current.start == parser->start) return true;

    switch (parser->current.start[-1]) {
        case '\n':
            return true;
        case 0xbf:
            return (parser->current.start - parser->start == 3 && parser->start[0] == 0xef && parser->start[1] == 0xbb);
        default:
            return false;
    }
}

/**
 * When we hit a # while lexing something like a string, we need to potentially
 * handle interpolation. This function performs that check. It returns a token
 * type representing what it found. Those cases are:
 *
 * * 0 - No interpolation was found at this point. The caller should keep
 *     lexing.
 * * PM_TOKEN_STRING_CONTENT - No interpolation was found at this point. The
 *     caller should return this token type.
 * * PM_TOKEN_EMBEXPR_BEGIN - An embedded expression was found. The caller
 *     should return this token type.
 * * PM_TOKEN_EMBVAR - An embedded variable was found. The caller should return
 *     this token type.
 */
static pm_token_type_t
lex_interpolation(pm_parser_t *parser, const uint8_t *pound) {
    // If there is no content following this #, then we're at the end of
    // the string and we can safely return string content.
    if (pound + 1 >= parser->end) {
        parser->current.end = pound + 1;
        return PM_TOKEN_STRING_CONTENT;
    }

    // Now we'll check against the character that follows the #. If it
    // constitutes valid interpolation, we'll handle that, otherwise we'll return
    // 0.
    switch (pound[1]) {
        case '@': {
            // In this case we may have hit an embedded instance or class variable.
            if (pound + 2 >= parser->end) {
                parser->current.end = pound + 1;
                return PM_TOKEN_STRING_CONTENT;
            }

            // If we're looking at a @ and there's another @, then we'll skip past the
            // second @.
            const uint8_t *variable = pound + 2;
            if (*variable == '@' && pound + 3 < parser->end) variable++;

            if (char_is_identifier_start(parser, variable, parser->end - variable)) {
                // At this point we're sure that we've either hit an embedded instance
                // or class variable. In this case we'll first need to check if we've
                // already consumed content.
                if (pound > parser->current.start) {
                    parser->current.end = pound;
                    return PM_TOKEN_STRING_CONTENT;
                }

                // Otherwise we need to return the embedded variable token
                // and then switch to the embedded variable lex mode.
                lex_mode_push(parser, (pm_lex_mode_t) { .mode = PM_LEX_EMBVAR });
                parser->current.end = pound + 1;
                return PM_TOKEN_EMBVAR;
            }

            // If we didn't get a valid interpolation, then this is just regular
            // string content. This is like if we get "#@-". In this case the caller
            // should keep lexing.
            parser->current.end = pound + 1;
            return 0;
        }
        case '$':
            // In this case we may have hit an embedded global variable. If there's
            // not enough room, then we'll just return string content.
            if (pound + 2 >= parser->end) {
                parser->current.end = pound + 1;
                return PM_TOKEN_STRING_CONTENT;
            }

            // This is the character that we're going to check to see if it is the
            // start of an identifier that would indicate that this is a global
            // variable.
            const uint8_t *check = pound + 2;

            if (pound[2] == '-') {
                if (pound + 3 >= parser->end) {
                    parser->current.end = pound + 2;
                    return PM_TOKEN_STRING_CONTENT;
                }

                check++;
            }

            // If the character that we're going to check is the start of an
            // identifier, or we don't have a - and the character is a decimal number
            // or a global name punctuation character, then we've hit an embedded
            // global variable.
            if (
                char_is_identifier_start(parser, check, parser->end - check) ||
                (pound[2] != '-' && (pm_char_is_decimal_digit(pound[2]) || char_is_global_name_punctuation(pound[2])))
            ) {
                // In this case we've hit an embedded global variable. First check to
                // see if we've already consumed content. If we have, then we need to
                // return that content as string content first.
                if (pound > parser->current.start) {
                    parser->current.end = pound;
                    return PM_TOKEN_STRING_CONTENT;
                }

                // Otherwise, we need to return the embedded variable token and switch
                // to the embedded variable lex mode.
                lex_mode_push(parser, (pm_lex_mode_t) { .mode = PM_LEX_EMBVAR });
                parser->current.end = pound + 1;
                return PM_TOKEN_EMBVAR;
            }

            // In this case we've hit a #$ that does not indicate a global variable.
            // In this case we'll continue lexing past it.
            parser->current.end = pound + 1;
            return 0;
        case '{':
            // In this case it's the start of an embedded expression. If we have
            // already consumed content, then we need to return that content as string
            // content first.
            if (pound > parser->current.start) {
                parser->current.end = pound;
                return PM_TOKEN_STRING_CONTENT;
            }

            parser->enclosure_nesting++;

            // Otherwise we'll skip past the #{ and begin lexing the embedded
            // expression.
            lex_mode_push(parser, (pm_lex_mode_t) { .mode = PM_LEX_EMBEXPR });
            parser->current.end = pound + 2;
            parser->command_start = true;
            pm_enclosure_frame_push(parser);
            return PM_TOKEN_EMBEXPR_BEGIN;
        default:
            // In this case we've hit a # that doesn't constitute interpolation. We'll
            // mark that by returning the not provided token type. This tells the
            // consumer to keep lexing forward.
            parser->current.end = pound + 1;
            return 0;
    }
}

static const uint8_t PM_ESCAPE_FLAG_NONE = 0x0;
static const uint8_t PM_ESCAPE_FLAG_CONTROL = 0x1;
static const uint8_t PM_ESCAPE_FLAG_META = 0x2;
static const uint8_t PM_ESCAPE_FLAG_SINGLE = 0x4;
static const uint8_t PM_ESCAPE_FLAG_REGEXP = 0x8;

/**
 * This is a lookup table for whether or not an ASCII character is printable.
 */
static const bool ascii_printable_chars[] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0
};

static PRISM_INLINE bool
char_is_ascii_printable(const uint8_t b) {
    return (b < 0x80) && ascii_printable_chars[b];
}

/**
 * Return the value that a hexadecimal digit character represents. For example,
 * transform 'a' into 10, 'b' into 11, etc.
 */
static PRISM_INLINE uint8_t
escape_hexadecimal_digit(const uint8_t value) {
    return (uint8_t) ((value <= '9') ? (value - '0') : (value & 0x7) + 9);
}

/**
 * Scan the 4 digits of a Unicode escape into the value. Returns the number of
 * digits scanned. This function assumes that the characters have already been
 * validated.
 */
static PRISM_INLINE uint32_t
escape_unicode(pm_parser_t *parser, const uint8_t *string, size_t length, const pm_location_t *error_location, const uint8_t flags) {
    uint32_t value = 0;
    for (size_t index = 0; index < length; index++) {
        if (index != 0) value <<= 4;
        value |= escape_hexadecimal_digit(string[index]);
    }

    // Here we're going to verify that the value is actually a valid Unicode
    // codepoint and not a surrogate pair.
    if (value >= 0xD800 && value <= 0xDFFF) {
        if (flags & PM_ESCAPE_FLAG_REGEXP) {
            // In regexp context, defer the error to regexp encoding
            // validation where we can produce a regexp-specific message.
        } else if (error_location != NULL) {
            pm_parser_err(parser, error_location->start, error_location->length, PM_ERR_ESCAPE_INVALID_UNICODE);
        } else {
            pm_parser_err(parser, U32(string - parser->start), U32(length), PM_ERR_ESCAPE_INVALID_UNICODE);
        }
        return 0xFFFD;
    }

    return value;
}

/**
 * Escape a single character value based on the given flags.
 */
static PRISM_INLINE uint8_t
escape_byte(uint8_t value, const uint8_t flags) {
    if (flags & PM_ESCAPE_FLAG_CONTROL) value &= 0x9f;
    if (flags & PM_ESCAPE_FLAG_META) value |= 0x80;
    return value;
}

/**
 * Write a unicode codepoint to the given buffer.
 */
static PRISM_INLINE void
escape_write_unicode(pm_parser_t *parser, pm_buffer_t *buffer, const uint8_t flags, const uint8_t *start, const uint8_t *end, uint32_t value) {
    // \u escape sequences in string-like structures implicitly change the
    // encoding to UTF-8 if they are >= 0x80 or if they are used in a character
    // literal.
    if (value >= 0x80 || flags & PM_ESCAPE_FLAG_SINGLE) {
        if (parser->explicit_encoding != NULL && parser->explicit_encoding != PM_ENCODING_UTF_8_ENTRY) {
            if (flags & PM_ESCAPE_FLAG_REGEXP) {
                // In regexp context, suppress this error — the regexp encoding
                // validation will produce a more specific error message.
            } else {
                pm_diagnostic_list_append_slice(
                    &parser->metadata_arena,
                    &parser->error_list,
                    U32(start - parser->start),
                    U32(end - start),
                    PM_ERR_MIXED_ENCODING,
                    pm_encoding_string(parser->explicit_encoding)
                );
            }
        }

        parser->explicit_encoding = PM_ENCODING_UTF_8_ENTRY;
    }

    if (!(flags & PM_ESCAPE_FLAG_REGEXP) && !pm_buffer_append_unicode_codepoint(buffer, value)) {
        pm_parser_err(parser, U32(start - parser->start), U32(end - start), PM_ERR_ESCAPE_INVALID_UNICODE);
        pm_buffer_append_byte(buffer, 0xEF);
        pm_buffer_append_byte(buffer, 0xBF);
        pm_buffer_append_byte(buffer, 0xBD);
    }
}

/**
 * When you're writing a byte to the unescape buffer, if the byte is non-ASCII
 * (i.e., the top bit is set) then it locks in the encoding. A regexp still
 * locks in the encoding, but writes nothing since it keeps the escape's source
 * text rather than its value.
 */
static PRISM_INLINE void
escape_write_byte_encoded(pm_parser_t *parser, pm_buffer_t *buffer, const uint8_t flags, uint8_t byte) {
    if (byte >= 0x80) {
        if (flags & PM_ESCAPE_FLAG_REGEXP) {
            /* Regexp validation reports encoding conflicts. */
            parser->explicit_encoding = parser->encoding;
        } else {
            pm_parser_explicit_encoding_set(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current));
        }
    }

    if (!(flags & PM_ESCAPE_FLAG_REGEXP)) pm_buffer_append_byte(buffer, byte);
}

/**
 * The regular expression engine doesn't support the same escape sequences as
 * Ruby does. So first we have to read the escape sequence, and then we have to
 * format it like the regular expression engine expects it. For example, in Ruby
 * if we have:
 *
 *     /\M-\C-?/
 *
 * then the first byte is actually 255, so we have to rewrite this as:
 *
 *     /\xFF/
 *
 * Note that in this case there is a literal \ byte in the regular expression
 * source so that the regular expression engine will perform its own unescaping.
 */
static PRISM_INLINE void
escape_write_byte(pm_parser_t *parser, pm_buffer_t *buffer, uint8_t flags, uint8_t byte) {
    if (flags & PM_ESCAPE_FLAG_REGEXP) {
        pm_buffer_append_byte_escape(buffer, byte);
    }

    escape_write_byte_encoded(parser, buffer, flags, byte);
}

/**
 * This function will be called when a newline is encountered. In some newlines,
 * we need to check if there is a heredoc or heredocs that we have already lexed
 * the body of that we need to now skip past. That will be indicated by the
 * heredoc_end field on the parser.
 *
 * If it is set, then we need to skip past the heredoc body and then clear the
 * heredoc_end field.
 */
static PRISM_INLINE void
parser_flush_heredoc_end(pm_parser_t *parser) {
    PRISM_ASSERT(parser->heredoc_end <= parser->end);
    parser->next_start = parser->heredoc_end;
    parser->heredoc_end = NULL;
}

/**
 * Account for a newline consumed by an escape sequence, where width is the
 * distance from the end of the current token to the start of the next line.
 *
 * When the body of a heredoc opened on this line has already been lexed, its
 * lines are already tracked and the next line of source is the one after that
 * body. In that case next_start is set, and whoever is reading the escape must
 * stop consuming bytes so that the next token begins there.
 */
static PRISM_INLINE void
escape_consume_newline(pm_parser_t *parser, uint32_t width) {
    if (parser->heredoc_end == NULL) {
        pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current) + width);
    } else {
        parser_flush_heredoc_end(parser);
    }
}

/**
 * Write the byte that a malformed escape stands for, which is a NUL byte with
 * the meta and control flags of the escapes that wrap it applied.
 */
static PRISM_INLINE void
escape_write_invalid(pm_parser_t *parser, pm_buffer_t *buffer, uint8_t flags) {
    escape_write_byte(parser, buffer, flags, escape_byte(0, flags));
}

/**
 * Skip the character that makes a meta or control escape malformed, which
 * belongs to the escape rather than to the content that follows it.
 */
static PRISM_INLINE void
escape_skip_char(pm_parser_t *parser) {
    if (parser->current.end >= parser->end) return;

    size_t eol_length = match_eol(parser);
    if (eol_length > 0) {
        escape_consume_newline(parser, U32(eol_length));
        parser->current.end += eol_length;
        return;
    }

    size_t width = pm_encoding_char_width(parser->encoding, parser->current.end, parser->end - parser->current.end);
    parser->current.end += (width == 0 ? 1 : width);
}

/**
 * Write each byte of the given escaped character into the buffer.
 */
static PRISM_INLINE void
escape_write_escape_encoded(pm_parser_t *parser, pm_buffer_t *buffer, uint8_t flags) {
    size_t width;
    if (parser->encoding_changed) {
        width = pm_encoding_char_width(parser->encoding, parser->current.end, parser->end - parser->current.end);
    } else {
        width = pm_encoding_utf_8_char_width(parser->current.end, parser->end - parser->current.end);
    }

    if (width == 1) {
        if (*parser->current.end == '\n') escape_consume_newline(parser, 1);
        escape_write_byte(parser, buffer, flags, escape_byte(*parser->current.end++, flags));
    } else if (width > 1) {
        /* The escaped character keeps its source encoding. */
        if (parser->encoding_changed) {
            pm_parser_explicit_encoding_set(parser, U32(parser->current.end - parser->start), U32(width));
        }
        pm_buffer_append_bytes(buffer, parser->current.end, width);
        parser->current.end += width;
    } else {
        // Assume the next character wasn't meant to be part of this escape
        // sequence since it is invalid. Add an error and move on.
        parser->current.end++;
        pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_CONTROL);
    }
}

/* Write the canonical prefix for a control or meta escape. */
static size_t
escape_write_modifier(uint8_t *dest, uint8_t flags) {
    if ((flags & (PM_ESCAPE_FLAG_CONTROL | PM_ESCAPE_FLAG_META)) == 0) return 0;

    dest[0] = '\\';
    dest[1] = (flags & PM_ESCAPE_FLAG_CONTROL) ? 'C' : 'M';
    dest[2] = '-';
    return 3;
}

/* Suggest the escaped form of a literal whitespace character. */
static void
escape_read_warn(pm_parser_t *parser, uint8_t flags, uint8_t flag, uint8_t letter) {
    uint8_t suggestion[sizeof("\\C-\\M-\\s") - 1];
    size_t length = escape_write_modifier(suggestion, flags);
    length += escape_write_modifier(suggestion + length, flag);
    suggestion[length++] = '\\';
    suggestion[length++] = letter;

    pm_diagnostic_list_append_slice(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_TOKEN_START(parser, &parser->current),
        PM_TOKEN_LENGTH(&parser->current),
        PM_WARN_INVALID_CHARACTER,
        (pm_string_t) { .source = suggestion, .length = length }
    );
}

/**
 * Consume the byte that a control or meta escape applies to, and return the
 * byte to apply it to. A line ending of either form reads as a single newline.
 * Whitespace other than a space has an escaped form to warn about, and flags
 * and flag select the prefixes of that warning.
 */
static PRISM_INLINE uint8_t
escape_consume_modified_byte(pm_parser_t *parser, uint8_t byte, uint8_t flags, uint8_t flag) {
    size_t eol_length = match_eol(parser);

    if (eol_length > 0) {
        escape_consume_newline(parser, U32(eol_length));
        parser->current.end += eol_length;
        byte = '\n';
    } else {
        parser->current.end++;
    }

    switch (byte) {
        case '\n': escape_read_warn(parser, flags, flag, 'n'); break;
        case '\t': escape_read_warn(parser, flags, flag, 't'); break;
        case '\v': escape_read_warn(parser, flags, flag, 'v'); break;
        case '\f': escape_read_warn(parser, flags, flag, 'f'); break;
        case '\r': escape_read_warn(parser, flags, flag, 'r'); break;
        default: break;
    }

    return byte;
}

/**
 * Read the value of an escape into the buffer. With PM_ESCAPE_FLAG_REGEXP, the
 * escape is written in a form the regexp engine understands rather than as its
 * value, since the regexp engine performs its own unescaping.
 *
 * The control and meta forms can wrap another escape (as in \C-\M-x). Those
 * loop back to the top with the accumulated flags rather than recursing, so
 * that arbitrarily long chains of prefixes use constant stack space regardless
 * of whether the compiler eliminates tail calls.
 *
 * A malformed control or meta escape ends at the character that makes it
 * malformed, and stands for the byte that escape_write_invalid writes. The
 * escapes that wrap it apply their flags to that byte, so \M-\M-a is the byte
 * 0x80 followed by the characters -a.
 */
static void
escape_read(pm_parser_t *parser, pm_buffer_t *buffer, uint8_t flags) {
    uint8_t peeked;

    escape_read_next:
    switch (peeked = peek(parser)) {
        case '\\': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\\', flags));
            return;
        }
        case '\'': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\'', flags));
            return;
        }
        case 'a': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\a', flags));
            return;
        }
        case 'b': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\b', flags));
            return;
        }
        case 'e': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\033', flags));
            return;
        }
        case 'f': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\f', flags));
            return;
        }
        case 'n': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\n', flags));
            return;
        }
        case 'r': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\r', flags));
            return;
        }
        case 's': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte(' ', flags));
            return;
        }
        case 't': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\t', flags));
            return;
        }
        case 'v': {
            parser->current.end++;
            escape_write_byte(parser, buffer, flags, escape_byte('\v', flags));
            return;
        }
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            uint8_t value = (uint8_t) (*parser->current.end - '0');
            parser->current.end++;

            if (pm_char_is_octal_digit(peek(parser))) {
                value = ((uint8_t) (value << 3)) | ((uint8_t) (*parser->current.end - '0'));
                parser->current.end++;

                if (pm_char_is_octal_digit(peek(parser))) {
                    value = ((uint8_t) (value << 3)) | ((uint8_t) (*parser->current.end - '0'));
                    parser->current.end++;
                }
            }

            value = escape_byte(value, flags);
            escape_write_byte(parser, buffer, flags, value);
            return;
        }
        case 'x': {
            const uint8_t *start = parser->current.end - 1;

            parser->current.end++;
            uint8_t byte = peek(parser);

            if (pm_char_is_hexadecimal_digit(byte)) {
                uint8_t value = escape_hexadecimal_digit(byte);
                parser->current.end++;

                byte = peek(parser);
                if (pm_char_is_hexadecimal_digit(byte)) {
                    value = (uint8_t) ((value << 4) | escape_hexadecimal_digit(byte));
                    parser->current.end++;
                }

                value = escape_byte(value, flags);
                if (flags & PM_ESCAPE_FLAG_REGEXP) {
                    if (flags & (PM_ESCAPE_FLAG_CONTROL | PM_ESCAPE_FLAG_META)) {
                        pm_buffer_append_byte_escape(buffer, value);
                    } else {
                        pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                    }
                }

                escape_write_byte_encoded(parser, buffer, flags, value);
            } else {
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_HEXADECIMAL);

                /* A malformed hex escape in a regular expression stands for
                 * nothing unless another escape wraps it. */
                if (!(flags & PM_ESCAPE_FLAG_REGEXP) || (flags & (PM_ESCAPE_FLAG_CONTROL | PM_ESCAPE_FLAG_META))) {
                    escape_write_invalid(parser, buffer, flags);
                }
            }

            return;
        }
        case 'u': {
            const uint8_t *start = parser->current.end - 1;
            parser->current.end++;

            if (parser->current.end == parser->end) {
                if (flags & PM_ESCAPE_FLAG_REGEXP) {
                    /* The regular expression is validated even though it is
                     * not terminated, which reports this escape. */
                    pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                } else {
                    const uint8_t *start = parser->current.end - 2;
                    pm_parser_err_content(parser, U32(start - parser->start), U32(parser->current.end - start), PM_ERR_ESCAPE_INVALID_UNICODE_SHORT);
                }
            } else if (peek(parser) == '{') {
                const uint8_t *unicode_codepoints_start = parser->current.end - 2;
                parser->current.end++;
                parser->current.end += pm_strspn_inline_whitespace(parser->current.end, parser->end - parser->current.end);

                const uint8_t *extra_codepoints_start = NULL;
                int codepoints_count = 0;

                while ((parser->current.end < parser->end) && (*parser->current.end != '}')) {
                    const uint8_t *unicode_start = parser->current.end;
                    size_t hexadecimal_length = pm_strspn_hexadecimal_digit(parser->current.end, parser->end - parser->current.end);

                    if (hexadecimal_length > 6) {
                        /* A code point has at most 6 hexadecimal digits. In a
                         * regular expression the escape may be in a comment,
                         * so the code point is checked once its escapes are
                         * read. */
                        if (!(flags & PM_ESCAPE_FLAG_REGEXP)) {
                            pm_parser_err(parser, U32(unicode_start - parser->start), U32(hexadecimal_length), PM_ERR_ESCAPE_INVALID_UNICODE_LONG);
                        }
                    } else if (hexadecimal_length == 0) {
                        // there are not hexadecimal characters

                        if (flags & PM_ESCAPE_FLAG_REGEXP) {
                            // If this is a regular expression, we are going to
                            // let the regular expression engine handle this
                            // error instead of us because we don't know at this
                            // point if we're inside a comment in /x mode.
                            pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                        } else {
                            pm_parser_err(parser, PM_TOKEN_END(parser, &parser->current), 0, PM_ERR_ESCAPE_INVALID_UNICODE);
                            pm_parser_err(parser, PM_TOKEN_END(parser, &parser->current), 0, PM_ERR_ESCAPE_INVALID_UNICODE_TERM);
                        }

                        return;
                    }

                    parser->current.end += hexadecimal_length;
                    codepoints_count++;
                    if (flags & PM_ESCAPE_FLAG_SINGLE && codepoints_count == 2) {
                        extra_codepoints_start = unicode_start;
                    }

                    uint32_t value = escape_unicode(parser, unicode_start, hexadecimal_length, NULL, flags);
                    escape_write_unicode(parser, buffer, flags, unicode_start, parser->current.end, value);

                    parser->current.end += pm_strspn_inline_whitespace(parser->current.end, parser->end - parser->current.end);
                }

                // ?\u{nnnn} character literal should contain only one codepoint
                // and cannot be like ?\u{nnnn mmmm}.
                if (flags & PM_ESCAPE_FLAG_SINGLE && codepoints_count > 1) {
                    pm_parser_err(parser, U32(extra_codepoints_start - parser->start), U32(parser->current.end - extra_codepoints_start), PM_ERR_ESCAPE_INVALID_UNICODE_LITERAL);
                }

                if (parser->current.end == parser->end) {
                    /* The regular expression is validated even though it is
                     * not terminated, which reports this escape. */
                    if (!(flags & PM_ESCAPE_FLAG_REGEXP)) {
                        pm_parser_err_content(parser, U32(start - parser->start), U32(parser->current.end - start), PM_ERR_ESCAPE_INVALID_UNICODE_LIST);
                    }
                } else if (peek(parser) == '}') {
                    parser->current.end++;
                } else {
                    if (flags & PM_ESCAPE_FLAG_REGEXP) {
                        // If this is a regular expression, we are going to let
                        // the regular expression engine handle this error
                        // instead of us because we don't know at this point if
                        // we're inside a comment in /x mode.
                        pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                    } else {
                        pm_parser_err(parser, U32(unicode_codepoints_start - parser->start), U32(parser->current.end - unicode_codepoints_start), PM_ERR_ESCAPE_INVALID_UNICODE_TERM);
                    }
                }

                if (flags & PM_ESCAPE_FLAG_REGEXP) {
                    pm_buffer_append_bytes(buffer, unicode_codepoints_start, (size_t) (parser->current.end - unicode_codepoints_start));
                }
            } else {
                size_t length = pm_strspn_hexadecimal_digit(parser->current.end, MIN(parser->end - parser->current.end, 4));

                if (length == 0) {
                    if (flags & PM_ESCAPE_FLAG_REGEXP) {
                        pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                    } else {
                        const uint8_t *start = parser->current.end - 2;
                        pm_parser_err_content(parser, U32(start - parser->start), U32(parser->current.end - start), PM_ERR_ESCAPE_INVALID_UNICODE_SHORT);
                    }
                } else if (length == 4) {
                    uint32_t value = escape_unicode(parser, parser->current.end, 4, NULL, flags);

                    if (flags & PM_ESCAPE_FLAG_REGEXP) {
                        pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end + 4 - start));
                    }

                    escape_write_unicode(parser, buffer, flags, start, parser->current.end + 4, value);
                    parser->current.end += 4;
                } else {
                    parser->current.end += length;

                    if (flags & PM_ESCAPE_FLAG_REGEXP) {
                        // If this is a regular expression, we are going to let
                        // the regular expression engine handle this error
                        // instead of us.
                        pm_buffer_append_bytes(buffer, start, (size_t) (parser->current.end - start));
                    } else {
                        pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_UNICODE);
                    }
                }
            }

            return;
        }
        case 'C': {
            parser->current.end++;

            if (peek(parser) != '-') {
                escape_skip_char(parser);
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_CONTROL);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            /* After its dash, a \C- escape is read the same as a \c escape,
             * starting by skipping the dash in place of the c. */
            PRISM_FALLTHROUGH
        }
        case 'c': {
            parser->current.end++;

            if (flags & PM_ESCAPE_FLAG_CONTROL) {
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_CONTROL_REPEAT);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            if (parser->current.end == parser->end) {
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_CONTROL);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            uint8_t peeked = peek(parser);
            switch (peeked) {
                case '?': {
                    parser->current.end++;
                    escape_write_byte(parser, buffer, flags, escape_byte(0x7f, flags));
                    return;
                }
                case '\\':
                    parser->current.end++;

                    if (match(parser, 'u') || match(parser, 'U')) {
                        pm_parser_err(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current), PM_ERR_INVALID_ESCAPE_CHARACTER);
                        escape_write_invalid(parser, buffer, flags);
                        return;
                    }

                    flags |= PM_ESCAPE_FLAG_CONTROL;
                    goto escape_read_next;
                case ' ':
                    parser->current.end++;
                    escape_read_warn(parser, flags, PM_ESCAPE_FLAG_CONTROL, 's');
                    escape_write_byte(parser, buffer, flags, escape_byte(peeked, flags | PM_ESCAPE_FLAG_CONTROL));
                    return;
                default: {
                    if (!char_is_ascii_printable(peeked)) {
                        escape_skip_char(parser);
                        pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_CONTROL);
                        escape_write_invalid(parser, buffer, flags);
                        return;
                    }

                    escape_write_byte(parser, buffer, flags, escape_byte(escape_consume_modified_byte(parser, peeked, flags, 0), flags | PM_ESCAPE_FLAG_CONTROL));
                    return;
                }
            }
        }
        case 'M': {
            parser->current.end++;

            if (flags & PM_ESCAPE_FLAG_META) {
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_META_REPEAT);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            if (peek(parser) != '-') {
                escape_skip_char(parser);
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_META);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            parser->current.end++;
            if (parser->current.end == parser->end) {
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_META);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            uint8_t peeked = peek(parser);
            switch (peeked) {
                case '\\':
                    parser->current.end++;

                    if (match(parser, 'u') || match(parser, 'U')) {
                        pm_parser_err(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current), PM_ERR_INVALID_ESCAPE_CHARACTER);
                        escape_write_invalid(parser, buffer, flags);
                        return;
                    }

                    flags |= PM_ESCAPE_FLAG_META;
                    goto escape_read_next;
                case ' ':
                    parser->current.end++;
                    escape_read_warn(parser, flags, PM_ESCAPE_FLAG_META, 's');
                    escape_write_byte(parser, buffer, flags, escape_byte(peeked, flags | PM_ESCAPE_FLAG_META));
                    return;
                default:
                    if (!char_is_ascii_printable(peeked)) {
                        escape_skip_char(parser);
                        pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_META);
                        escape_write_invalid(parser, buffer, flags);
                        return;
                    }

                    escape_write_byte(parser, buffer, flags, escape_byte(escape_consume_modified_byte(parser, peeked, flags & ((uint8_t) ~PM_ESCAPE_FLAG_CONTROL), PM_ESCAPE_FLAG_META), flags | PM_ESCAPE_FLAG_META));
                    return;
            }
        }
        case '\r': {
            if (peek_offset(parser, 1) == '\n') {
                escape_consume_newline(parser, 2);
                parser->current.end += 2;
                escape_write_byte(parser, buffer, flags, escape_byte('\n', flags));
                return;
            }
            PRISM_FALLTHROUGH
        }
        default: {
            /* A meta or control escape may wrap an escape of any ASCII
             * character, including the control characters that it may not
             * wrap directly, but not one of a character that is not ASCII. */
            bool wrapped = (flags & (PM_ESCAPE_FLAG_CONTROL | PM_ESCAPE_FLAG_META)) != 0;

            if (wrapped && parser->current.end < parser->end && peeked >= 0x80) {
                escape_skip_char(parser);
                pm_parser_err_current(parser, PM_ERR_ESCAPE_INVALID_META);
                escape_write_invalid(parser, buffer, flags);
                return;
            }

            if (parser->current.end < parser->end) {
                escape_write_escape_encoded(parser, buffer, flags);
            } else {
                pm_parser_err_current(parser, PM_ERR_INVALID_ESCAPE_CHARACTER);
                if (wrapped) escape_write_invalid(parser, buffer, flags);
            }
            return;
        }
    }
}

/**
 * Start rewriting a token, keeping any capacity from the previous token.
 */
static PRISM_INLINE void
pm_lex_buffer_start(pm_buffer_t *buffer) {
    if (buffer->capacity == 0) {
        pm_buffer_init(buffer, 16);
    } else {
        pm_buffer_clear(buffer);
    }
}

/**
 * Keep the rewritten token in the AST arena so subsequent tokens can reuse
 * the lexer buffer.
 */
static PRISM_INLINE void
pm_lex_buffer_copy(pm_parser_t *parser) {
    const pm_buffer_t *buffer = &parser->lex_buffer;
    void *arena_data = pm_arena_memdup(parser->arena, buffer->value, buffer->length, PRISM_ALIGNOF(uint8_t));
    pm_string_init(&parser->current_string, (const uint8_t *) arena_data, buffer->length);
}

/**
 * This function is responsible for lexing either a character literal or the ?
 * operator. The supported character literals are described below.
 *
 * \\a            bell, ASCII 07h (BEL)
 * \\b            backspace, ASCII 08h (BS)
 * \t             horizontal tab, ASCII 09h (TAB)
 * \\n            newline (line feed), ASCII 0Ah (LF)
 * \v             vertical tab, ASCII 0Bh (VT)
 * \f             form feed, ASCII 0Ch (FF)
 * \r             carriage return, ASCII 0Dh (CR)
 * \\e            escape, ASCII 1Bh (ESC)
 * \s             space, ASCII 20h (SPC)
 * \\             backslash
 * \nnn           octal bit pattern, where nnn is 1-3 octal digits ([0-7])
 * \xnn           hexadecimal bit pattern, where nn is 1-2 hexadecimal digits ([0-9a-fA-F])
 * \unnnn         Unicode character, where nnnn is exactly 4 hexadecimal digits ([0-9a-fA-F])
 * \u{nnnn ...}   Unicode character(s), where each nnnn is 1-6 hexadecimal digits ([0-9a-fA-F])
 * \cx or \C-x    control character, where x is an ASCII printable character
 * \M-x           meta character, where x is an ASCII printable character
 * \M-\C-x        meta control character, where x is an ASCII printable character
 * \M-\cx         same as above
 * \\c\M-x        same as above
 * \\c? or \C-?   delete, ASCII 7Fh (DEL)
 */
static pm_token_type_t
lex_question_mark(pm_parser_t *parser) {
    if (lex_state_end_p(parser)) {
        lex_state_set(parser, PM_LEX_STATE_BEG);
        return PM_TOKEN_QUESTION_MARK;
    }

    /*
     * A literal takes its encoding from its own contents. Literals that push a
     * lex mode clear this in lex_mode_push_*; a character literal is lexed
     * inline, so it clears the encoding here.
     */
    parser->explicit_encoding = NULL;

    if (parser->current.end >= parser->end) {
        pm_parser_err_current(parser, PM_ERR_INCOMPLETE_QUESTION_MARK);
        pm_string_shared_init(&parser->current_string, parser->current.start + 1, parser->current.end);
        return PM_TOKEN_CHARACTER_LITERAL;
    }

    lex_state_set(parser, PM_LEX_STATE_BEG);

    if (pm_char_is_whitespace(*parser->current.end)) {
        return PM_TOKEN_QUESTION_MARK;
    }

    if (match(parser, '\\')) {
        lex_state_set(parser, PM_LEX_STATE_END);

        pm_lex_buffer_start(&parser->lex_buffer);
        escape_read(parser, &parser->lex_buffer, PM_ESCAPE_FLAG_SINGLE);
        pm_lex_buffer_copy(parser);

        return PM_TOKEN_CHARACTER_LITERAL;
    } else {
        size_t encoding_width = pm_encoding_char_width(parser->encoding, parser->current.end, parser->end - parser->current.end);

        /* A ? followed by two identifier characters, as in `a ?bc : d`, is
         * the ? of a ternary operator rather than a character literal. Any
         * character that is not ASCII is an identifier character. */
        if (
            !char_is_identifier(parser, parser->current.end, parser->end - parser->current.end) ||
            (
                (parser->current.end + encoding_width >= parser->end) ||
                !char_is_identifier(parser, parser->current.end + encoding_width, parser->end - (parser->current.end + encoding_width))
            )
        ) {
            lex_state_set(parser, PM_LEX_STATE_END);
            parser->current.end += encoding_width;
            pm_string_shared_init(&parser->current_string, parser->current.start + 1, parser->current.end);
            return PM_TOKEN_CHARACTER_LITERAL;
        }
    }

    return PM_TOKEN_QUESTION_MARK;
}

/**
 * Lex a variable that starts with an @ sign (either an instance or class
 * variable).
 */
static pm_token_type_t
lex_at_variable(pm_parser_t *parser) {
    pm_token_type_t type = match(parser, '@') ? PM_TOKEN_CLASS_VARIABLE : PM_TOKEN_INSTANCE_VARIABLE;
    const uint8_t *end = parser->end;

    size_t width;
    if ((width = char_is_identifier_start(parser, parser->current.end, end - parser->current.end)) > 0) {
        parser->current.end += width;

        while ((width = char_is_identifier(parser, parser->current.end, end - parser->current.end)) > 0) {
            parser->current.end += width;
        }
    } else if (parser->current.end < end && pm_char_is_decimal_digit(*parser->current.end)) {
        pm_diagnostic_id_t diag_id = (type == PM_TOKEN_CLASS_VARIABLE) ? PM_ERR_INCOMPLETE_VARIABLE_CLASS : PM_ERR_INCOMPLETE_VARIABLE_INSTANCE;
        if (parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3) {
            diag_id = (type == PM_TOKEN_CLASS_VARIABLE) ? PM_ERR_INCOMPLETE_VARIABLE_CLASS_3_3 : PM_ERR_INCOMPLETE_VARIABLE_INSTANCE_3_3;
        }

        size_t width = pm_encoding_char_width(parser->encoding, parser->current.end, end - parser->current.end);
        pm_diagnostic_list_append_slice(
            &parser->metadata_arena,
            &parser->error_list,
            PM_TOKEN_START(parser, &parser->current),
            PM_TOKEN_LENGTH(&parser->current),
            diag_id,
            pm_diagnostic_slice(parser->current.start, PM_TOKEN_LENGTH(&parser->current) + width)
        );
    } else {
        pm_diagnostic_id_t diag_id = (type == PM_TOKEN_CLASS_VARIABLE) ? PM_ERR_CLASS_VARIABLE_BARE : PM_ERR_INSTANCE_VARIABLE_BARE;
        pm_parser_err_token(parser, &parser->current, diag_id);
    }

    // If we're lexing an embedded variable, then we need to pop back into the
    // parent lex context.
    if (parser->lex_modes.current->mode == PM_LEX_EMBVAR) {
        lex_mode_pop(parser);
    }

    return type;
}

/**
 * Optionally call out to the lex callback if one is provided.
 */
static PRISM_INLINE void
parser_lex_callback(pm_parser_t *parser) {
    if (parser->lex_callback.callback) {
        parser->lex_callback.callback(parser, &parser->current, parser->lex_callback.data);
    }
}

/**
 * Return a new comment node of the specified type.
 */
static PRISM_INLINE pm_comment_t *
parser_comment(pm_parser_t *parser, pm_comment_type_t type) {
    pm_comment_t *comment = PM_ARENA_ALLOC(&parser->metadata_arena, pm_comment_t);

    *comment = (pm_comment_t) {
        .type = type,
        .location = TOK2LOC(parser, &parser->current)
    };

    return comment;
}

/**
 * Lex out embedded documentation, and return when we have either hit the end of
 * the file or the end of the embedded documentation. This calls the callback
 * manually because only the lexer should see these tokens, not the parser.
 */
static pm_token_type_t
lex_embdoc(pm_parser_t *parser) {
    // First, lex out the EMBDOC_BEGIN token.
    const uint8_t *newline = next_newline(parser->current.end, parser->end - parser->current.end);

    if (newline == NULL) {
        parser->current.end = parser->end;
    } else {
        pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(newline - parser->start + 1));
        parser->current.end = newline + 1;
    }

    parser->current.type = PM_TOKEN_EMBDOC_BEGIN;
    parser_lex_callback(parser);

    // Now, create a comment that is going to be attached to the parser.
    const uint8_t *comment_start = parser->current.start;
    pm_comment_t *comment = parser_comment(parser, PM_COMMENT_EMBDOC);

    // Now, loop until we find the end of the embedded documentation or the end
    // of the file.
    while (parser->current.end < parser->end) {
        parser->current.start = parser->current.end;

        // If we've hit the end of the embedded documentation then we'll return
        // that token here.
        if (
            (parser->end - parser->current.end >= 4) &&
            pm_memequal(parser->current.end, "=end", 4) &&
            (
                (parser->current.end + 4 == parser->end) || // end of file
                pm_char_is_whitespace(parser->current.end[4]) || // whitespace
                (parser->current.end[4] == '\0') || // NUL or end of script
                (parser->current.end[4] == '\004') || // ^D
                (parser->current.end[4] == '\032') // ^Z
            )
        ) {
            const uint8_t *newline = next_newline(parser->current.end, parser->end - parser->current.end);

            if (newline == NULL) {
                parser->current.end = parser->end;
            } else {
                pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(newline - parser->start + 1));
                parser->current.end = newline + 1;
            }

            parser->current.type = PM_TOKEN_EMBDOC_END;
            parser_lex_callback(parser);

            comment->location.length = (uint32_t) (parser->current.end - comment_start);
            pm_list_append(&parser->comment_list, (pm_list_node_t *) comment);

            return PM_TOKEN_EMBDOC_END;
        }

        // Otherwise, we'll parse until the end of the line and return a line of
        // embedded documentation.
        const uint8_t *newline = next_newline(parser->current.end, parser->end - parser->current.end);

        if (newline == NULL) {
            parser->current.end = parser->end;
        } else {
            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(newline - parser->start + 1));
            parser->current.end = newline + 1;
        }

        parser->current.type = PM_TOKEN_EMBDOC_LINE;
        parser_lex_callback(parser);
    }

    pm_parser_err_current(parser, PM_ERR_EMBDOC_TERM);

    comment->location.length = (uint32_t) (parser->current.end - comment_start);
    pm_list_append(&parser->comment_list, (pm_list_node_t *) comment);

    return PM_TOKEN_EOF;
}

/**
 * Set the current type to an ignored newline and then call the lex callback.
 * This happens in a couple places depending on whether or not we have already
 * lexed a comment.
 */
static PRISM_INLINE void
parser_lex_ignored_newline(pm_parser_t *parser) {
    parser->current.type = PM_TOKEN_IGNORED_NEWLINE;
    parser_lex_callback(parser);
}

/**
 * Returns true if the parser has lexed the last token on the current line.
*/
static bool
parser_end_of_line_p(const pm_parser_t *parser) {
    const uint8_t *cursor = parser->current.end;

    while (cursor < parser->end && *cursor != '\n' && *cursor != '#') {
        if (!pm_char_is_inline_whitespace(*cursor++)) return false;
    }

    return true;
}

/**
 * When we're about to return from lexing the current token, we need to flush
 * all of the content that we have pushed into the buffer into the current
 * string. If we haven't pushed anything into the buffer, this means that we
 * never found an escape sequence, so we can directly reference the bounds of
 * the current string. Either way, at the return of this function it is expected
 * that parser->current_string is established in such a way that it can be
 * attached to a node.
 */
static void
pm_token_buffer_flush(pm_parser_t *parser, const uint8_t *cursor) {
    if (cursor == NULL) {
        pm_string_shared_init(&parser->current_string, parser->current.start, parser->current.end);
    } else {
        pm_buffer_append_bytes(&parser->lex_buffer, cursor, (size_t) (parser->current.end - cursor));
        pm_lex_buffer_copy(parser);
    }
}

/**
 * When we've found an escape sequence, we need to copy everything up to this
 * point into the buffer because we're about to provide a string that has
 * different content than a direct slice of the source.
 *
 * It is expected that the parser's current token end will be pointing at one
 * byte past the backslash that starts the escape sequence.
 */
static void
pm_token_buffer_escape(pm_parser_t *parser, const uint8_t **cursor) {
    const uint8_t *start;
    if (*cursor == NULL) {
        pm_lex_buffer_start(&parser->lex_buffer);
        start = parser->current.start;
    } else {
        start = *cursor;
    }

    const uint8_t *end = parser->current.end - 1;
    PRISM_ASSERT(end >= start);
    pm_buffer_append_bytes(&parser->lex_buffer, start, (size_t) (end - start));

    *cursor = end;
}

/**
 * The token buffer for the content of a regular expression. It also records
 * each place where the content stops lining up with the source, so that errors
 * found while validating the content can be reported at their place in the
 * source.
 */
typedef struct {
    /** Where copying from the source should resume. */
    const uint8_t *cursor;

    /** The places recorded so far. */
    pm_regexp_offsets_t offsets;
} pm_regexp_token_buffer_t;

/**
 * Resume copying the content of a regular expression from the source at the
 * given cursor, after an escape, and record the place if the escape changed
 * the length of the content.
 *
 * Recording places is very rare. Only an escape or a line continuation that
 * changes the length of the content, such as `\/` or `\ca`, records one, so
 * most regular expressions record none and the rest record only a few. That is
 * why each content token gets its own array instead of reusing one, which also
 * keeps its places valid while later tokens are lexed.
 */
static PRISM_INLINE void
pm_regexp_token_buffer_resume(pm_parser_t *parser, pm_regexp_token_buffer_t *token_buffer, const uint8_t *cursor) {
    token_buffer->cursor = cursor;

    uint32_t content = U32(pm_buffer_length(&parser->lex_buffer));
    uint32_t source = U32(cursor - parser->start);
    pm_regexp_offsets_record(parser, &token_buffer->offsets, content, source, U32(parser->current.start - parser->start));
}

/**
 * Whether the content of a regular expression keeps the escape of the given
 * character exactly as it is written in the source. The regular expression
 * engine reads these escapes itself. The others are line endings, the escapes
 * that are written as bytes or code points, an escaped character that is not
 * ASCII, and an escaped terminator that the engine does not read as special,
 * whose backslash is left out.
 */
static PRISM_INLINE bool
pm_regexp_escape_kept_p(const pm_lex_mode_t *lex_mode, uint8_t peeked) {
    switch (peeked) {
        case '\r': case '\n': case 'c': case 'C': case 'M': case 'u': case 'x':
            return false;
        case '$': case ')': case '*': case '+': case '.': case '>':
        case '?': case ']': case '^': case '|': case '}':
            return true;
        default:
            return peeked < 0x80 && peeked != lex_mode->as.regexp.terminator;
    }
}

/**
 * Copy a braced Unicode escape up to its closing brace, the regexp terminator,
 * or the end of the current line, preserving its bytes including CRLF. A
 * closing brace belongs to the escape even when it is also the regexp
 * terminator. The regexp preprocessor validates the escape after handling
 * comments.
 */
static void
pm_regexp_lex_braced_unicode(pm_parser_t *parser, pm_buffer_t *buffer, uint8_t terminator) {
    const uint8_t *start = parser->current.end - 1;
    const uint8_t *cursor = parser->current.end + 2;
    const uint8_t breakpoints[PM_STRPBRK_CACHE_SIZE] = { '}', '\\', '\n', terminator, '\0' };

    while (cursor < parser->end) {
        cursor = pm_strpbrk(parser, cursor, breakpoints, parser->end - cursor, PM_STRPBRK_REGEXP);
        if (cursor == NULL) {
            cursor = parser->end;
            break;
        }

        uint8_t byte = *cursor;
        if (byte == '}') {
            cursor++;
            break;
        }
        if (byte == terminator) break;

        /* Leave multibyte characters for the next scan. */
        if (byte == '\\' && cursor + 1 < parser->end && cursor[1] < 0x80) cursor++;
        if (*cursor++ == '\n') {
            escape_consume_newline(parser, U32(cursor - parser->current.end));
            break;
        }
    }

    pm_buffer_append_bytes(buffer, start, (size_t) (cursor - start));
    /* A newline delimiter starts at CR even when the escape copied that CR. */
    if (terminator == '\n' && cursor[-1] == '\r' && peek_at(parser, cursor) == '\n') cursor--;
    parser->current.end = cursor;
}

/**
 * Copy the content of a regular expression into the current string, as
 * pm_lex_buffer_copy does, and give the parser its recorded places.
 */
static void
pm_regexp_token_buffer_copy(pm_parser_t *parser, pm_regexp_token_buffer_t *token_buffer) {
    pm_lex_buffer_copy(parser);
    parser->current_regexp_offsets = token_buffer->offsets;
}

/**
 * Flush the content of a regular expression into the current string, as
 * pm_token_buffer_flush does, and give the parser its recorded places.
 */
static void
pm_regexp_token_buffer_flush(pm_parser_t *parser, pm_regexp_token_buffer_t *token_buffer) {
    pm_token_buffer_flush(parser, token_buffer->cursor);
    parser->current_regexp_offsets = token_buffer->offsets;
}

/**
 * A nonblank line in a squiggly heredoc limits the common indentation.
 * Spaces count as one column and tabs advance to the next tab stop.
 */
static PRISM_INLINE void
pm_heredoc_update_common_whitespace(pm_parser_t *parser, const uint8_t *cursor, size_t *common_whitespace) {
    if (common_whitespace == NULL || *common_whitespace == 0) return;

    size_t whitespace = 0;
    while (cursor < parser->end) {
        if (*cursor == ' ') {
            whitespace++;
        } else if (*cursor == '\t') {
            whitespace = (whitespace / PM_TAB_WHITESPACE_SIZE + 1) * PM_TAB_WHITESPACE_SIZE;
        } else {
            break;
        }
        cursor++;
    }

    if (whitespace < *common_whitespace && !match_eol_at(parser, cursor)) {
        *common_whitespace = whitespace;
    }
}

/**
 * Lex past the delimiter of a percent literal. Handle newlines and heredocs
 * appropriately.
 */
static uint8_t
pm_lex_percent_delimiter(pm_parser_t *parser) {
    size_t eol_length = match_eol(parser);

    if (eol_length) {
        if (parser->heredoc_end) {
            // If we have already lexed a heredoc, then the newline has already
            // been added to the list. In this case we want to just flush the
            // heredoc end.
            parser_flush_heredoc_end(parser);
        } else {
            // Otherwise, we'll add the newline to the list of newlines.
            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current) + U32(eol_length));
        }

        uint8_t delimiter = *parser->current.end;

        // If our delimiter is \r\n, we want to treat it as if it's \n.
        // For example, %\r\nfoo\r\n should be "foo"
        if (eol_length == 2) {
            delimiter = *(parser->current.end + 1);
        }

        parser->current.end += eol_length;
        return delimiter;
    }

    return *parser->current.end++;
}

/**
 * This is a convenience macro that will set the current token type, call the
 * lex callback, and then return from the parser_lex function.
 */
#define LEX(token_type) parser->current.type = token_type; parser_lex_callback(parser); return

/**
 * Called when the parser requires a new token. The parser maintains a moving
 * window of two tokens at a time: parser.previous and parser.current. This
 * function will move the current token into the previous token and then
 * lex a new token into the current token.
 */
static void
parser_lex(pm_parser_t *parser) {
    PRISM_ASSERT(parser->current.end <= parser->end);
    parser->previous = parser->current;

    // This value mirrors cmd_state from CRuby.
    bool previous_command_start = parser->command_start;
    parser->command_start = false;

    // This is used to communicate to the newline lexing function that we've
    // already seen a comment.
    bool lexed_comment = false;

    // Here we cache the current value of the semantic token seen flag. This is
    // used to reset it in case we find a token that shouldn't flip this flag.
    unsigned int semantic_token_seen = parser->semantic_token_seen;

    // We'll jump to this label when we are about to encounter an EOF.
    // If we still have lex_modes on the stack, we pop them so that cleanup
    // can happen. For example, we should still continue parsing after a heredoc
    // identifier, even if the heredoc body was syntax invalid.
    switch_lex_modes:

    switch (parser->lex_modes.current->mode) {
        case PM_LEX_DEFAULT:
        case PM_LEX_EMBEXPR:
        case PM_LEX_EMBVAR:
            /* Scanning the contents of a literal does not mark a semantic
             * token. */
            parser->semantic_token_seen = true;

        // We have a specific named label here because we are going to jump back to
        // this location in the event that we have lexed a token that should not be
        // returned to the parser. This includes comments, ignored newlines, and
        // invalid tokens of some form.
        lex_next_token: {
            // If we have the special next_start pointer set, then we're going to jump
            // to that location and start lexing from there.
            if (parser->next_start != NULL) {
                parser->current.end = parser->next_start;
                parser->next_start = NULL;
            }

            // This value mirrors space_seen from CRuby. It tracks whether or not
            // space has been eaten before the start of the next token.
            bool space_seen = false;

            // First, we're going to skip past any whitespace at the front of the next
            // token. Skip runs of inline whitespace in bulk to avoid per-character
            // stores back to parser->current.end.
            bool chomping = true;
            while (chomping) {
                /* Skip the run of inline whitespace in bulk, then decide what
                 * to do based on the first byte after it. Handling both in a
                 * single pass avoids re-entering the scan when the run was
                 * non-empty, which is the common case. */
                {
                    static const uint8_t inline_whitespace[256] = {
                        [' '] = 1, ['\t'] = 1, ['\f'] = 1, ['\v'] = 1
                    };
                    const uint8_t *scan = parser->current.end;
                    while (scan < parser->end && inline_whitespace[*scan]) scan++;
                    if (scan > parser->current.end) {
                        parser->current.end = scan;
                        space_seen = true;
                    }
                    if (scan >= parser->end) break;
                }

                switch (*parser->current.end) {
                    case '\r':
                        if (peek_offset(parser, 1) == '\n') {
                            chomping = false;
                        } else {
                            pm_parser_warn(parser, PM_TOKEN_END(parser, &parser->current), 1, PM_WARN_UNEXPECTED_CARRIAGE_RETURN);
                            parser->current.end++;
                            space_seen = true;
                        }
                        break;
                    case '\\': {
                        size_t eol_length = match_eol_offset(parser, 1);
                        if (eol_length) {
                            space_seen = true;
                            if (parser->heredoc_end) {
                                parser->current.end = parser->heredoc_end;
                                parser->heredoc_end = NULL;
                            } else {
                                parser->current.end += eol_length + 1;
                                pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
                            }
                        } else if (pm_char_is_inline_whitespace(*parser->current.end)) {
                            parser->current.end += 2;
                        } else {
                            chomping = false;
                        }

                        break;
                    }
                    default:
                        chomping = false;
                        break;
                }
            }

            // Next, we'll set to start of this token to be the current end.
            parser->current.start = parser->current.end;

            // We'll check if we're at the end of the file. If we are, then we
            // need to return the EOF token.
            if (parser->current.end >= parser->source_end) {
                lex_eof:
                // We may be missing closing tokens. We should pop modes one by one
                // to do the appropriate cleanup like moving next_start for heredocs.
                // Only when no mode is remaining will we actually emit the EOF token.
                if (parser->lex_modes.current->mode != PM_LEX_DEFAULT) {
                    lex_mode_pop(parser);
                    goto switch_lex_modes;
                }

                // If we hit EOF, but the EOF came immediately after a newline,
                // set the start of the token to the newline.  This way any EOF
                // errors will be reported as happening on that line rather than
                // a line after.  For example "foo(\n" should report an error
                // on line 1 even though EOF technically occurs on line 2.
                if (parser->current.start > parser->start && (*(parser->current.start - 1) == '\n')) {
                    parser->current.start -= 1;
                }
                LEX(PM_TOKEN_EOF);
            }

            // Finally, we'll check the current character to determine the next
            // token.
            switch (*parser->current.end++) {
                case '\0':   // NUL or end of script
                case '\004': // ^D
                case '\032': // ^Z
                    parser->current.end--;
                    LEX(PM_TOKEN_EOF);

                case '#': { // comments
                    const uint8_t *ending = next_newline(parser->current.end, parser->end - parser->current.end);
                    parser->current.end = ending == NULL ? parser->end : ending;

                    // If we found a comment while lexing, then we're going to
                    // add it to the list of comments in the file and keep
                    // lexing.
                    pm_comment_t *comment = parser_comment(parser, PM_COMMENT_INLINE);
                    pm_list_append(&parser->comment_list, (pm_list_node_t *) comment);

                    parser->current.type = PM_TOKEN_COMMENT;
                    parser_lex_callback(parser);

                    /* A directive can set the encoding on the first line after
                     * a shebang, or on the first source line without a shebang.
                     */
                    bool accepts_encoding = (
                        !semantic_token_seen &&
                        !parser->encoding_locked &&
                        parser->start + parser->line_offsets.offsets[parser->line_offsets.size - 1] == parser->encoding_comment_start
                    );

                    if (
                        !parser_lex_magic_comment(parser, semantic_token_seen, accepts_encoding) &&
                        accepts_encoding && parser->current.end - parser->current.start >= 10
                    ) {
                        parser_lex_magic_comment_encoding(parser);
                    }

                    /* The comment does not include its terminating newline,
                     * which lexes through the newline handling below as its
                     * own token. A comment that ends the file has no newline,
                     * so the newline handling runs without one to emit. */
                    if (ending == NULL) {
                        lexed_comment = true;
                    } else {
                        parser->current.start = ending;
                        parser->current.end = ending + 1;
                    }
                }
                PRISM_FALLTHROUGH
                case '\r':
                case '\n': {
                    parser->semantic_token_seen = semantic_token_seen & 0x1;
                    size_t eol_length = match_eol_at(parser, parser->current.end - 1);

                    if (eol_length) {
                        // The only way you can have carriage returns in this
                        // particular loop is if you have a carriage return
                        // followed by a newline. In that case we'll just skip
                        // over the carriage return and continue lexing, in
                        // order to make it so that the newline token
                        // encapsulates both the carriage return and the
                        // newline. Note that we need to check that we haven't
                        // already lexed a comment here because that falls
                        // through into here as well.
                        if (!lexed_comment) {
                            parser->current.end += eol_length - 1; // skip CR
                        }

                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
                        }
                    }

                    if (parser->heredoc_end) {
                        parser_flush_heredoc_end(parser);
                    }

                    // If this is an ignored newline, then we can continue lexing after
                    // calling the callback with the ignored newline token.
                    switch (lex_state_ignored_p(parser)) {
                        case PM_IGNORED_NEWLINE_NONE:
                            break;
                        case PM_IGNORED_NEWLINE_LABELED:
                            if (parser->in_keyword_arg) {
                                if (!lexed_comment) {
                                    parser->current.type = PM_TOKEN_NEWLINE_TERMINATOR;
                                    parser_lex_callback(parser);
                                }

                                lex_state_set(parser, PM_LEX_STATE_BEG);
                                parser->command_start = true;
                                parser->current.type = PM_TOKEN_NEWLINE;
                                return;
                            }
                            PRISM_FALLTHROUGH
                        case PM_IGNORED_NEWLINE_ALL:
                            if (!lexed_comment) parser_lex_ignored_newline(parser);
                            lexed_comment = false;
                            goto lex_next_token;
                    }

                    // Here we need to look ahead and see if there is a call operator
                    // (either . or &.) that starts the next line. If there is, then this
                    // is going to become an ignored newline and we're going to instead
                    // return the call operator.
                    const uint8_t *next_content = parser->next_start == NULL ? parser->current.end : parser->next_start;
                    next_content += pm_strspn_inline_whitespace(next_content, parser->end - next_content);

                    if (next_content < parser->end) {
                        // If we hit a comment after a newline, then we're going to check
                        // if it's ignored or if it's followed by a method call ('.').
                        // If it is, then we're going to call the
                        // callback with an ignored newline and then continue lexing.
                        // Otherwise we'll return a regular newline.
                        if (next_content[0] == '#') {
                            // Here we look for a "." or "&." following a "\n".
                            const uint8_t *following = next_newline(next_content, parser->end - next_content);

                            while (following && (following + 1 < parser->end)) {
                                following++;
                                following += pm_strspn_inline_whitespace(following, parser->end - following);

                                // If this is not followed by a comment, then we can break out
                                // of this loop.
                                if (peek_at(parser, following) != '#') break;

                                // If there is a comment, then we need to find the end of the
                                // comment and continue searching from there.
                                following = next_newline(following, parser->end - following);
                            }

                            // If the lex state was ignored, we will lex the
                            // ignored newline.
                            if (lex_state_ignored_p(parser)) {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lexed_comment = false;
                                goto lex_next_token;
                            }

                            // If we hit a '.' or a '&.' we will lex the ignored
                            // newline.
                            if (following && (
                                (peek_at(parser, following) == '.') ||
                                (peek_at(parser, following) == '&' && peek_at(parser, following + 1) == '.')
                            )) {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lexed_comment = false;
                                goto lex_next_token;
                            }


                            // If we are parsing as CRuby 4.0 or later and we
                            // hit a '&&' or a '||' then we will lex the ignored
                            // newline.
                            if (
                                (parser->version >= PM_OPTIONS_VERSION_CRUBY_4_0) &&
                                following && (
                                    (peek_at(parser, following) == '&' && peek_at(parser, following + 1) == '&') ||
                                    (peek_at(parser, following) == '|' && peek_at(parser, following + 1) == '|') ||
                                    (
                                        peek_at(parser, following) == 'a' &&
                                        peek_at(parser, following + 1) == 'n' &&
                                        peek_at(parser, following + 2) == 'd' &&
                                        peek_at(parser, following + 3) != '!' &&
                                        peek_at(parser, following + 3) != '?' &&
                                        !char_is_identifier(parser, following + 3, parser->end - (following + 3))
                                    ) ||
                                    (
                                        peek_at(parser, following) == 'o' &&
                                        peek_at(parser, following + 1) == 'r' &&
                                        peek_at(parser, following + 2) != '!' &&
                                        peek_at(parser, following + 2) != '?' &&
                                        !char_is_identifier(parser, following + 2, parser->end - (following + 2))
                                    )
                                )
                            ) {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lexed_comment = false;
                                previous_command_start = false;
                                goto lex_next_token;
                            }
                        }

                        // If we hit a . after a newline, then we're in a call chain and
                        // we need to return the call operator.
                        if (next_content[0] == '.') {
                            /* A beginless range on the next line means this
                             * newline terminates the statement rather than
                             * continuing a method chain. */
                            if (peek_at(parser, next_content + 1) == '.') {
                                if (!lexed_comment) {
                                    parser->current.type = PM_TOKEN_NEWLINE_TERMINATOR;
                                    parser_lex_callback(parser);
                                }

                                lex_state_set(parser, PM_LEX_STATE_BEG);
                                parser->command_start = true;
                                parser->current.type = PM_TOKEN_NEWLINE;
                                return;
                            }

                            if (!lexed_comment) parser_lex_ignored_newline(parser);
                            lex_state_set(parser, PM_LEX_STATE_DOT);
                            parser->current.start = next_content;
                            parser->current.end = next_content + 1;
                            parser->next_start = NULL;
                            LEX(PM_TOKEN_DOT);
                        }

                        // If we hit a &. after a newline, then we're in a call chain and
                        // we need to return the call operator.
                        if (peek_at(parser, next_content) == '&' && peek_at(parser, next_content + 1) == '.') {
                            if (!lexed_comment) parser_lex_ignored_newline(parser);
                            lex_state_set(parser, PM_LEX_STATE_DOT);
                            parser->current.start = next_content;
                            parser->current.end = next_content + 2;
                            parser->next_start = NULL;
                            LEX(PM_TOKEN_AMPERSAND_DOT);
                        }

                        if (parser->version >= PM_OPTIONS_VERSION_CRUBY_4_0) {
                            // If we hit an && then we are in a logical chain
                            // and we need to return the logical operator.
                            if (peek_at(parser, next_content) == '&' && peek_at(parser, next_content + 1) == '&') {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lex_state_set(parser, PM_LEX_STATE_BEG);
                                parser->current.start = next_content;
                                parser->current.end = next_content + 2;
                                parser->next_start = NULL;
                                LEX(PM_TOKEN_AMPERSAND_AMPERSAND);
                            }

                            // If we hit a || then we are in a logical chain and
                            // we need to return the logical operator.
                            if (peek_at(parser, next_content) == '|' && peek_at(parser, next_content + 1) == '|') {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lex_state_set(parser, PM_LEX_STATE_BEG);
                                parser->current.start = next_content;
                                parser->current.end = next_content + 2;
                                parser->next_start = NULL;
                                LEX(PM_TOKEN_PIPE_PIPE);
                            }

                            /* Let the identifier lexer distinguish a leading
                             * logical keyword from a label such as `and:`. */
                            if (
                                peek_at(parser, next_content) == 'a' &&
                                peek_at(parser, next_content + 1) == 'n' &&
                                peek_at(parser, next_content + 2) == 'd' &&
                                peek_at(parser, next_content + 3) != '!' &&
                                peek_at(parser, next_content + 3) != '?' &&
                                !char_is_identifier(parser, next_content + 3, parser->end - (next_content + 3))
                            ) {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lexed_comment = false;
                                previous_command_start = false;
                                goto lex_next_token;
                            }

                            if (
                                peek_at(parser, next_content) == 'o' &&
                                peek_at(parser, next_content + 1) == 'r' &&
                                peek_at(parser, next_content + 2) != '!' &&
                                peek_at(parser, next_content + 2) != '?' &&
                                !char_is_identifier(parser, next_content + 2, parser->end - (next_content + 2))
                            ) {
                                if (!lexed_comment) parser_lex_ignored_newline(parser);
                                lexed_comment = false;
                                previous_command_start = false;
                                goto lex_next_token;
                            }
                        }
                    }

                    // At this point we know this is a regular newline, and we can set the
                    // necessary state and return the token.
                    lex_state_set(parser, PM_LEX_STATE_BEG);
                    parser->command_start = true;
                    parser->current.type = PM_TOKEN_NEWLINE;
                    if (!lexed_comment) parser_lex_callback(parser);
                    return;
                }

                // ,
                case ',':
                    if ((parser->previous.type == PM_TOKEN_COMMA) && (parser->enclosure_nesting > 0)) {
                        pm_parser_err_token_type(parser, &parser->current, PM_ERR_ARRAY_TERM, parser->current.type);
                    }

                    lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                    LEX(PM_TOKEN_COMMA);

                // (
                case '(': {
                    /* A parenthesis scanned at the beginning of an expression
                     * groups the expression it wraps, while one scanned in
                     * argument position with a preceding space wraps a command
                     * argument. Everything else opens an argument list. */
                    pm_token_type_t type = PM_TOKEN_PARENTHESIS_LEFT;

                    if (lex_state_beg_p(parser)) {
                        type = PM_TOKEN_PARENTHESIS_LEFT_GROUPING;
                    } else if (space_seen && (lex_state_arg_p(parser) || parser->lex_state == (PM_LEX_STATE_END | PM_LEX_STATE_LABEL))) {
                        type = PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES;
                    }

                    parser->enclosure_nesting++;
                    lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                    pm_enclosure_frame_push(parser);
                    LEX(type);
                }

                // )
                case ')':
                    parser->enclosure_nesting--;
                    lex_state_set(parser, PM_LEX_STATE_ENDFN);
                    pm_enclosure_frame_pop(parser);
                    LEX(PM_TOKEN_PARENTHESIS_RIGHT);

                // ;
                case ';':
                    lex_state_set(parser, PM_LEX_STATE_BEG);
                    parser->command_start = true;
                    LEX(PM_TOKEN_SEMICOLON);

                // [ [] []=
                case '[':
                    parser->enclosure_nesting++;
                    pm_token_type_t type = PM_TOKEN_BRACKET_LEFT;

                    if (lex_state_operator_p(parser)) {
                        if (match(parser, ']')) {
                            parser->enclosure_nesting--;
                            lex_state_set(parser, PM_LEX_STATE_ARG);
                            LEX(match(parser, '=') ? PM_TOKEN_BRACKET_LEFT_RIGHT_EQUAL : PM_TOKEN_BRACKET_LEFT_RIGHT);
                        }

                        lex_state_set(parser, PM_LEX_STATE_ARG | PM_LEX_STATE_LABEL);
                        LEX(type);
                    }

                    if (lex_state_beg_p(parser) || (lex_state_arg_p(parser) && (space_seen || lex_state_p(parser, PM_LEX_STATE_LABELED)))) {
                        type = PM_TOKEN_BRACKET_LEFT_ARRAY;
                    }

                    lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                    pm_enclosure_frame_push(parser);
                    LEX(type);

                // ]
                case ']':
                    parser->enclosure_nesting--;
                    lex_state_set(parser, PM_LEX_STATE_END);
                    pm_enclosure_frame_pop(parser);
                    LEX(PM_TOKEN_BRACKET_RIGHT);

                // {
                case '{': {
                    pm_token_type_t type = PM_TOKEN_BRACE_LEFT;

                    if (parser->enclosure_nesting == parser->lambda_enclosure_nesting) {
                        /* This { begins a lambda */
                        parser->command_start = true;
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        type = PM_TOKEN_LAMBDA_BEGIN;
                    } else if (lex_state_p(parser, PM_LEX_STATE_LABELED)) {
                        /* This { begins a hash literal */
                        lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                        type = PM_TOKEN_BRACE_LEFT_HASH;
                    } else if (lex_state_p(parser, PM_LEX_STATE_ARG_ANY | PM_LEX_STATE_END | PM_LEX_STATE_ENDFN)) {
                        /* This { begins a block */
                        parser->command_start = true;
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    } else if (lex_state_p(parser, PM_LEX_STATE_ENDARG)) {
                        /* This { begins a block following a parenthesized
                         * command argument */
                        parser->command_start = true;
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        type = PM_TOKEN_BRACE_LEFT_ARGUMENT;
                    } else {
                        /* This { begins a hash literal */
                        lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                        type = PM_TOKEN_BRACE_LEFT_HASH;
                    }

                    parser->enclosure_nesting++;
                    parser->brace_nesting++;
                    pm_enclosure_frame_push(parser);

                    LEX(type);
                }

                // }
                case '}':
                    parser->enclosure_nesting--;
                    pm_enclosure_frame_pop(parser);

                    if ((parser->lex_modes.current->mode == PM_LEX_EMBEXPR) && (parser->brace_nesting == 0)) {
                        lex_mode_pop(parser);

                        /* The literal resumes after its interpolation, and the
                         * encoding that literals inside the interpolation
                         * fixed is not the encoding of its next part. */
                        parser->explicit_encoding = NULL;
                        LEX(PM_TOKEN_EMBEXPR_END);
                    }

                    parser->brace_nesting--;
                    lex_state_set(parser, PM_LEX_STATE_END);
                    LEX(PM_TOKEN_BRACE_RIGHT);

                // * ** **= *=
                case '*': {
                    if (match(parser, '*')) {
                        if (match(parser, '=')) {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                            LEX(PM_TOKEN_STAR_STAR_EQUAL);
                        }

                        pm_token_type_t type = PM_TOKEN_STAR_STAR;

                        if (lex_state_spcarg_p(parser, space_seen)) {
                            pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_PREFIX_STAR_STAR);
                            type = PM_TOKEN_USTAR_STAR;
                        } else if (lex_state_beg_p(parser)) {
                            type = PM_TOKEN_USTAR_STAR;
                        } else if (ambiguous_operator_p(parser, space_seen)) {
                            PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "argument prefix");
                        }

                        if (lex_state_operator_p(parser)) {
                            lex_state_set(parser, PM_LEX_STATE_ARG);
                        } else {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                        }

                        LEX(type);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_STAR_EQUAL);
                    }

                    pm_token_type_t type = PM_TOKEN_STAR;

                    if (lex_state_spcarg_p(parser, space_seen)) {
                        pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_PREFIX_STAR);
                        type = PM_TOKEN_USTAR;
                    } else if (lex_state_beg_p(parser)) {
                        type = PM_TOKEN_USTAR;
                    } else if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "argument prefix");
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    LEX(type);
                }

                // ! != !~ !@
                case '!':
                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                        if (match(parser, '@')) {
                            LEX(PM_TOKEN_BANG);
                        }
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    if (match(parser, '=')) {
                        LEX(PM_TOKEN_BANG_EQUAL);
                    }

                    if (match(parser, '~')) {
                        LEX(PM_TOKEN_BANG_TILDE);
                    }

                    LEX(PM_TOKEN_BANG);

                // = => =~ == === =begin
                case '=':
                    if (
                        current_token_starts_line(parser) &&
                        (parser->current.end + 5 <= parser->end) &&
                        pm_memequal(parser->current.end, "begin", 5) &&
                        (
                            pm_char_is_whitespace(peek_offset(parser, 5)) ||
                            (peek_offset(parser, 5) == '\0') ||
                            (peek_offset(parser, 5) == '\004') || /* Ctrl-D */
                            (peek_offset(parser, 5) == '\032') /* Ctrl-Z */
                        )
                    ) {
                        pm_token_type_t type = lex_embdoc(parser);
                        if (type == PM_TOKEN_EOF) {
                            parser->current.start = parser->current.end;
                            goto lex_eof;
                        }

                        goto lex_next_token;
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    if (match(parser, '>')) {
                        LEX(PM_TOKEN_EQUAL_GREATER);
                    }

                    if (match(parser, '~')) {
                        LEX(PM_TOKEN_EQUAL_TILDE);
                    }

                    if (match(parser, '=')) {
                        LEX(match(parser, '=') ? PM_TOKEN_EQUAL_EQUAL_EQUAL : PM_TOKEN_EQUAL_EQUAL);
                    }

                    LEX(PM_TOKEN_EQUAL);

                // < << <<= <= <=>
                case '<':
                    if (match(parser, '<')) {
                        if (
                            !lex_state_p(parser, PM_LEX_STATE_DOT | PM_LEX_STATE_CLASS) &&
                            !lex_state_end_p(parser) &&
                            (!lex_state_p(parser, PM_LEX_STATE_ARG_ANY) || lex_state_p(parser, PM_LEX_STATE_LABELED) || space_seen)
                        ) {
                            const uint8_t *end = parser->current.end;

                            pm_heredoc_quote_t quote = PM_HEREDOC_QUOTE_NONE;
                            pm_heredoc_indent_t indent = PM_HEREDOC_INDENT_NONE;

                            if (match(parser, '-')) {
                                indent = PM_HEREDOC_INDENT_DASH;
                            }
                            else if (match(parser, '~')) {
                                indent = PM_HEREDOC_INDENT_TILDE;
                            }

                            if (match(parser, '`')) {
                                quote = PM_HEREDOC_QUOTE_BACKTICK;
                            }
                            else if (match(parser, '"')) {
                                quote = PM_HEREDOC_QUOTE_DOUBLE;
                            }
                            else if (match(parser, '\'')) {
                                quote = PM_HEREDOC_QUOTE_SINGLE;
                            }

                            const uint8_t *ident_start = parser->current.end;
                            size_t width = 0;

                            if (quote == PM_HEREDOC_QUOTE_NONE && (width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end)) == 0) {
                                parser->current.end = end;
                            } else {
                                if (quote == PM_HEREDOC_QUOTE_NONE) {
                                    parser->current.end += width;

                                    while ((width = char_is_identifier(parser, parser->current.end, parser->end - parser->current.end))) {
                                        parser->current.end += width;
                                    }
                                } else {
                                    // If we have quotes, then we're going to go until we find the
                                    // end quote.
                                    while ((parser->current.end < parser->end) && quote != (pm_heredoc_quote_t) (*parser->current.end)) {
                                        if (*parser->current.end == '\r' || *parser->current.end == '\n') break;
                                        parser->current.end++;
                                    }
                                }

                                size_t ident_length = (size_t) (parser->current.end - ident_start);
                                bool ident_error = false;

                                if (quote != PM_HEREDOC_QUOTE_NONE && !match(parser, (uint8_t) quote)) {
                                    pm_parser_err(parser, U32(ident_start - parser->start), U32(ident_length), PM_ERR_HEREDOC_IDENTIFIER);
                                    ident_error = true;
                                }

                                parser->explicit_encoding = NULL;
                                lex_mode_push(parser, (pm_lex_mode_t) {
                                    .mode = PM_LEX_HEREDOC,
                                    .as.heredoc = {
                                        .base = {
                                            .ident_start = ident_start,
                                            .ident_length = ident_length,
                                            .quote = quote,
                                            .indent = indent
                                        },
                                        .next_start = parser->current.end,
                                        .common_whitespace = NULL,
                                        .line_continuation = false
                                    }
                                });

                                if (parser->heredoc_end == NULL) {
                                    const uint8_t *body_start = next_newline(parser->current.end, parser->end - parser->current.end);

                                    if (body_start == NULL) {
                                        // If there is no newline after the heredoc identifier, then
                                        // this is not a valid heredoc declaration. In this case we
                                        // will add an error, but we will still return a heredoc
                                        // start.
                                        if (!ident_error) pm_parser_err_heredoc_term(parser, ident_start, ident_length);
                                        body_start = parser->end;
                                    } else {
                                        // Otherwise, we want to indicate that the body of the
                                        // heredoc starts on the character after the next newline.
                                        pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(body_start - parser->start + 1));
                                        body_start++;
                                    }

                                    parser->next_start = body_start;
                                } else {
                                    parser->next_start = parser->heredoc_end;
                                }

                                LEX(PM_TOKEN_HEREDOC_START);
                            }
                        }

                        if (match(parser, '=')) {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                            LEX(PM_TOKEN_LESS_LESS_EQUAL);
                        }

                        if (ambiguous_operator_p(parser, space_seen)) {
                            PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "here document");
                        }

                        if (lex_state_operator_p(parser)) {
                            lex_state_set(parser, PM_LEX_STATE_ARG);
                        } else {
                            if (lex_state_p(parser, PM_LEX_STATE_CLASS)) parser->command_start = true;
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                        }

                        LEX(PM_TOKEN_LESS_LESS);
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        if (lex_state_p(parser, PM_LEX_STATE_CLASS)) parser->command_start = true;
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    if (match(parser, '=')) {
                        if (match(parser, '>')) {
                            LEX(PM_TOKEN_LESS_EQUAL_GREATER);
                        }

                        LEX(PM_TOKEN_LESS_EQUAL);
                    }

                    LEX(PM_TOKEN_LESS);

                // > >> >>= >=
                case '>':
                    if (match(parser, '>')) {
                        if (lex_state_operator_p(parser)) {
                            lex_state_set(parser, PM_LEX_STATE_ARG);
                        } else {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                        }
                        LEX(match(parser, '=') ? PM_TOKEN_GREATER_GREATER_EQUAL : PM_TOKEN_GREATER_GREATER);
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    LEX(match(parser, '=') ? PM_TOKEN_GREATER_EQUAL : PM_TOKEN_GREATER);

                // double-quoted string literal
                case '"': {
                    bool label_allowed = (lex_state_p(parser, PM_LEX_STATE_LABEL | PM_LEX_STATE_ENDFN) && !previous_command_start) || lex_state_arg_p(parser);
                    lex_mode_push_string(parser, true, label_allowed, '\0', '"');
                    LEX(PM_TOKEN_STRING_BEGIN);
                }

                // xstring literal
                case '`': {
                    if (lex_state_p(parser, PM_LEX_STATE_FNAME)) {
                        lex_state_set(parser, PM_LEX_STATE_ENDFN);
                        LEX(PM_TOKEN_BACKTICK);
                    }

                    if (lex_state_p(parser, PM_LEX_STATE_DOT)) {
                        if (previous_command_start) {
                            lex_state_set(parser, PM_LEX_STATE_CMDARG);
                        } else {
                            lex_state_set(parser, PM_LEX_STATE_ARG);
                        }

                        LEX(PM_TOKEN_BACKTICK);
                    }

                    lex_mode_push_string(parser, true, false, '\0', '`');
                    LEX(PM_TOKEN_XSTRING_BEGIN);
                }

                // single-quoted string literal
                case '\'': {
                    bool label_allowed = (lex_state_p(parser, PM_LEX_STATE_LABEL | PM_LEX_STATE_ENDFN) && !previous_command_start) || lex_state_arg_p(parser);
                    lex_mode_push_string(parser, false, label_allowed, '\0', '\'');
                    LEX(PM_TOKEN_STRING_BEGIN);
                }

                // ? character literal
                case '?':
                    LEX(lex_question_mark(parser));

                // & && &&= &=
                case '&': {
                    if (match(parser, '&')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);

                        if (match(parser, '=')) {
                            LEX(PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL);
                        }

                        LEX(PM_TOKEN_AMPERSAND_AMPERSAND);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_AMPERSAND_EQUAL);
                    }

                    if (match(parser, '.')) {
                        lex_state_set(parser, PM_LEX_STATE_DOT);
                        LEX(PM_TOKEN_AMPERSAND_DOT);
                    }

                    pm_token_type_t type = PM_TOKEN_AMPERSAND;
                    if (lex_state_spcarg_p(parser, space_seen)) {
                        if ((peek(parser) != ':') || (peek_offset(parser, 1) == '\0')) {
                            pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_PREFIX_AMPERSAND);
                        } else {
                            const uint8_t delim = peek_offset(parser, 1);

                            if ((delim != '\'') && (delim != '"') && !char_is_identifier(parser, parser->current.end + 1, parser->end - (parser->current.end + 1))) {
                                pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_PREFIX_AMPERSAND);
                            }
                        }

                        type = PM_TOKEN_UAMPERSAND;
                    } else if (lex_state_beg_p(parser)) {
                        type = PM_TOKEN_UAMPERSAND;
                    } else if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "argument prefix");
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    LEX(type);
                }

                // | || ||= |=
                case '|':
                    if (match(parser, '|')) {
                        if (match(parser, '=')) {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                            LEX(PM_TOKEN_PIPE_PIPE_EQUAL);
                        }

                        if (lex_state_p(parser, PM_LEX_STATE_BEG)) {
                            parser->current.end--;
                            LEX(PM_TOKEN_PIPE);
                        }

                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_PIPE_PIPE);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_PIPE_EQUAL);
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
                    }

                    LEX(PM_TOKEN_PIPE);

                // + += +@
                case '+': {
                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);

                        if (match(parser, '@')) {
                            LEX(PM_TOKEN_UPLUS);
                        }

                        LEX(PM_TOKEN_PLUS);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_PLUS_EQUAL);
                    }

                    if (
                        lex_state_beg_p(parser) ||
                        (lex_state_spcarg_p(parser, space_seen) ? (pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_FIRST_ARGUMENT_PLUS), true) : false)
                    ) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);

                        if (pm_char_is_decimal_digit(peek(parser))) {
                            parser->current.end++;
                            pm_token_type_t type = lex_numeric(parser);
                            lex_state_set(parser, PM_LEX_STATE_END);
                            LEX(type);
                        }

                        LEX(PM_TOKEN_UPLUS);
                    }

                    if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "unary operator");
                    }

                    lex_state_set(parser, PM_LEX_STATE_BEG);
                    LEX(PM_TOKEN_PLUS);
                }

                // - -= -@
                case '-': {
                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);

                        if (match(parser, '@')) {
                            LEX(PM_TOKEN_UMINUS);
                        }

                        LEX(PM_TOKEN_MINUS);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_MINUS_EQUAL);
                    }

                    if (match(parser, '>')) {
                        lex_state_set(parser, PM_LEX_STATE_ENDFN);
                        LEX(PM_TOKEN_MINUS_GREATER);
                    }

                    bool spcarg = lex_state_spcarg_p(parser, space_seen);
                    bool is_beg = lex_state_beg_p(parser);
                    if (!is_beg && spcarg) {
                        pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_FIRST_ARGUMENT_MINUS);
                    }

                    if (is_beg || spcarg) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(pm_char_is_decimal_digit(peek(parser)) ? PM_TOKEN_UMINUS_NUM : PM_TOKEN_UMINUS);
                    }

                    if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "unary operator");
                    }

                    lex_state_set(parser, PM_LEX_STATE_BEG);
                    LEX(PM_TOKEN_MINUS);
                }

                // . .. ...
                case '.': {
                    bool beg_p = lex_state_beg_p(parser);

                    if (match(parser, '.')) {
                        if (match(parser, '.')) {
                            /* A nested def starts its own parameter list, even inside a default value. */
                            if (context_top(parser)->context == PM_CONTEXT_DEF_PARAMS) {
                                if (lex_state_p(parser, PM_LEX_STATE_END)) {
                                    lex_state_set(parser, PM_LEX_STATE_BEG);
                                } else {
                                    lex_state_set(parser, PM_LEX_STATE_ENDARG);
                                }
                                LEX(PM_TOKEN_UDOT_DOT_DOT);
                            }

                            if (parser->enclosure_nesting == 0 && parser_end_of_line_p(parser)) {
                                pm_parser_warn_token(parser, &parser->current, PM_WARN_DOT_DOT_DOT_EOL);
                            }

                            lex_state_set(parser, PM_LEX_STATE_BEG);
                            LEX(beg_p ? PM_TOKEN_UDOT_DOT_DOT : PM_TOKEN_DOT_DOT_DOT);
                        }

                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(beg_p ? PM_TOKEN_UDOT_DOT : PM_TOKEN_DOT_DOT);
                    }

                    lex_state_set(parser, PM_LEX_STATE_DOT);
                    LEX(PM_TOKEN_DOT);
                }

                // integer
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7':
                case '8':
                case '9': {
                    pm_token_type_t type = lex_numeric(parser);
                    lex_state_set(parser, PM_LEX_STATE_END);
                    LEX(type);
                }

                // :: symbol
                case ':':
                    if (match(parser, ':')) {
                        if (lex_state_beg_p(parser) || lex_state_p(parser, PM_LEX_STATE_CLASS) || (lex_state_p(parser, PM_LEX_STATE_ARG_ANY) && space_seen)) {
                            lex_state_set(parser, PM_LEX_STATE_BEG);
                            LEX(PM_TOKEN_UCOLON_COLON);
                        }

                        lex_state_set(parser, PM_LEX_STATE_DOT);
                        LEX(PM_TOKEN_COLON_COLON);
                    }

                    if (lex_state_end_p(parser) || pm_char_is_whitespace(peek(parser)) || peek(parser) == '#') {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_COLON);
                    }

                    if (peek(parser) == '"' || peek(parser) == '\'') {
                        lex_mode_push_string(parser, peek(parser) == '"', false, '\0', *parser->current.end);
                        parser->current.end++;
                    } else {
                        /*
                         * A quoted symbol clears its encoding by pushing a lex
                         * mode above. A bare symbol is lexed inline, so it
                         * clears the encoding here.
                         */
                        parser->explicit_encoding = NULL;
                    }

                    lex_state_set(parser, PM_LEX_STATE_FNAME);
                    LEX(PM_TOKEN_SYMBOL_BEGIN);

                // / /=
                case '/':
                    if (lex_state_beg_p(parser)) {
                        lex_mode_push_regexp(parser, '\0', '/');
                        LEX(PM_TOKEN_REGEXP_BEGIN);
                    }

                    if (match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_SLASH_EQUAL);
                    }

                    if (lex_state_spcarg_p(parser, space_seen)) {
                        // https://bugs.ruby-lang.org/issues/21994
                        if (parser->version <= PM_OPTIONS_VERSION_CRUBY_4_0) {
                            pm_parser_warn_token(parser, &parser->current, PM_WARN_AMBIGUOUS_SLASH);
                        }
                        lex_mode_push_regexp(parser, '\0', '/');
                        LEX(PM_TOKEN_REGEXP_BEGIN);
                    }

                    if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "regexp literal");
                    }

                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    LEX(PM_TOKEN_SLASH);

                // ^ ^=
                case '^':
                    if (lex_state_operator_p(parser)) {
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }
                    LEX(match(parser, '=') ? PM_TOKEN_CARET_EQUAL : PM_TOKEN_CARET);

                // ~ ~@
                case '~':
                    if (lex_state_operator_p(parser)) {
                        (void) match(parser, '@');
                        lex_state_set(parser, PM_LEX_STATE_ARG);
                    } else {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                    }

                    LEX(PM_TOKEN_TILDE);

                // % %= %i %I %q %Q %w %W
                case '%': {
                    // If there is no subsequent character then we have an
                    // invalid token. We're going to say it's the percent
                    // operator because we don't want to move into the string
                    // lex mode unnecessarily.
                    if ((lex_state_beg_p(parser) || lex_state_arg_p(parser)) && (parser->current.end >= parser->end)) {
                        pm_parser_err_current(parser, PM_ERR_INVALID_PERCENT_EOF);
                        LEX(PM_TOKEN_PERCENT);
                    }

                    if (!lex_state_beg_p(parser) && match(parser, '=')) {
                        lex_state_set(parser, PM_LEX_STATE_BEG);
                        LEX(PM_TOKEN_PERCENT_EQUAL);
                    } else if (
                        lex_state_beg_p(parser) ||
                        (lex_state_p(parser, PM_LEX_STATE_FITEM) && (peek(parser) == 's')) ||
                        lex_state_spcarg_p(parser, space_seen)
                    ) {
                        /* A % followed by a character that is not ASCII is an
                         * error. If an ASCII letter or digit follows it, that
                         * character is the type of the literal, as in %q(a).
                         * Any other character is the delimiter of a string. */
                        if (*parser->current.end >= 0x80) {
                            pm_parser_err_current(parser, PM_ERR_INVALID_PERCENT);
                            goto lex_next_token;
                        }

                        if (!pm_encoding_ascii_alnum_p(*parser->current.end)) {
                            const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                            lex_mode_push_string(parser, true, false, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                            LEX(PM_TOKEN_STRING_BEGIN);
                        }

                        // Delimiters for %-literals cannot be alphanumeric. We
                        // validate that here.
                        uint8_t delimiter = peek_offset(parser, 1);
                        if (delimiter >= 0x80 || pm_encoding_ascii_alnum_p(delimiter)) {
                            pm_parser_err_current(parser, PM_ERR_INVALID_PERCENT);
                            goto lex_next_token;
                        }

                        switch (peek(parser)) {
                            case 'i': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    lex_mode_push_list(parser, false, pm_lex_percent_delimiter(parser));
                                } else {
                                    lex_mode_push_list_eof(parser);
                                }

                                LEX(PM_TOKEN_PERCENT_LOWER_I);
                            }
                            case 'I': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    lex_mode_push_list(parser, true, pm_lex_percent_delimiter(parser));
                                } else {
                                    lex_mode_push_list_eof(parser);
                                }

                                LEX(PM_TOKEN_PERCENT_UPPER_I);
                            }
                            case 'r': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                                    lex_mode_push_regexp(parser, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                                } else {
                                    lex_mode_push_regexp(parser, '\0', '\0');
                                }

                                LEX(PM_TOKEN_REGEXP_BEGIN);
                            }
                            case 'q': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                                    lex_mode_push_string(parser, false, false, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                                } else {
                                    lex_mode_push_string_eof(parser);
                                }

                                LEX(PM_TOKEN_STRING_BEGIN);
                            }
                            case 'Q': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                                    lex_mode_push_string(parser, true, false, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                                } else {
                                    lex_mode_push_string_eof(parser);
                                }

                                LEX(PM_TOKEN_STRING_BEGIN);
                            }
                            case 's': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                                    lex_mode_push_string(parser, false, false, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                                    lex_state_set(parser, PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM);
                                } else {
                                    lex_mode_push_string_eof(parser);
                                }

                                LEX(PM_TOKEN_SYMBOL_BEGIN);
                            }
                            case 'w': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    lex_mode_push_list(parser, false, pm_lex_percent_delimiter(parser));
                                } else {
                                    lex_mode_push_list_eof(parser);
                                }

                                LEX(PM_TOKEN_PERCENT_LOWER_W);
                            }
                            case 'W': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    lex_mode_push_list(parser, true, pm_lex_percent_delimiter(parser));
                                } else {
                                    lex_mode_push_list_eof(parser);
                                }

                                LEX(PM_TOKEN_PERCENT_UPPER_W);
                            }
                            case 'x': {
                                parser->current.end++;

                                if (parser->current.end < parser->end) {
                                    const uint8_t delimiter = pm_lex_percent_delimiter(parser);
                                    lex_mode_push_string(parser, true, false, lex_mode_incrementor(delimiter), lex_mode_terminator(delimiter));
                                } else {
                                    lex_mode_push_string_eof(parser);
                                }

                                LEX(PM_TOKEN_PERCENT_LOWER_X);
                            }
                            default:
                                // If we get to this point, then we have a % that is completely
                                // unparsable. In this case we'll just drop it from the parser
                                // and skip past it and hope that the next token is something
                                // that we can parse.
                                pm_parser_err_current(parser, PM_ERR_INVALID_PERCENT);
                                goto lex_next_token;
                        }
                    }

                    if (ambiguous_operator_p(parser, space_seen)) {
                        PM_PARSER_WARN_AMBIGUOUS_BINARY_OPERATOR(parser, "string literal");
                    }

                    lex_state_set(parser, lex_state_operator_p(parser) ? PM_LEX_STATE_ARG : PM_LEX_STATE_BEG);
                    LEX(PM_TOKEN_PERCENT);
                }

                // global variable
                case '$': {
                    pm_token_type_t type = lex_global_variable(parser);

                    // If we're lexing an embedded variable, then we need to pop back into
                    // the parent lex context.
                    if (parser->lex_modes.current->mode == PM_LEX_EMBVAR) {
                        lex_mode_pop(parser);
                    }

                    lex_state_set(parser, PM_LEX_STATE_END);
                    LEX(type);
                }

                // instance variable, class variable
                case '@':
                    lex_state_set(parser, parser->lex_state & PM_LEX_STATE_FNAME ? PM_LEX_STATE_ENDFN : PM_LEX_STATE_END);
                    LEX(lex_at_variable(parser));

                default: {
                    if (*parser->current.start != '_') {
                        size_t width = char_is_identifier_start(parser, parser->current.start, parser->end - parser->current.start);

                        // If this isn't the beginning of an identifier, then
                        // it's an invalid token as we've exhausted all of the
                        // other options. We'll skip past it and return the next
                        // token after adding an appropriate error message.
                        if (!width) {
                            if (*parser->current.start >= 0x80) {
                                pm_diagnostic_list_append_byte(
                                    &parser->metadata_arena,
                                    &parser->error_list,
                                    PM_TOKEN_START(parser, &parser->current),
                                    PM_TOKEN_LENGTH(&parser->current),
                                    PM_ERR_INVALID_MULTIBYTE_CHARACTER,
                                    *parser->current.start
                                );
                            } else if (*parser->current.start == '\\') {
                                switch (peek_at(parser, parser->current.start + 1)) {
                                    case ' ':
                                        PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 2, "escaped space");
                                        break;
                                    case '\f':
                                        PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 2, "escaped form feed");
                                        break;
                                    case '\t':
                                        PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 2, "escaped horizontal tab");
                                        break;
                                    case '\v':
                                        PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 2, "escaped vertical tab");
                                        break;
                                    case '\r':
                                        if (peek_at(parser, parser->current.start + 2) != '\n') {
                                            PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 2, "escaped carriage return");
                                            break;
                                        }
                                        PRISM_FALLTHROUGH
                                    default:
                                        PM_PARSER_ERR_UNEXPECTED_BACKSLASH(parser, 1, "backslash");
                                        break;
                                }
                            } else if (char_is_ascii_printable(*parser->current.start)) {
                                pm_diagnostic_list_append_byte(
                                    &parser->metadata_arena,
                                    &parser->error_list,
                                    PM_TOKEN_START(parser, &parser->current),
                                    PM_TOKEN_LENGTH(&parser->current),
                                    PM_ERR_INVALID_PRINTABLE_CHARACTER,
                                    *parser->current.start
                                );
                            } else {
                                pm_diagnostic_list_append_byte(
                                    &parser->metadata_arena,
                                    &parser->error_list,
                                    PM_TOKEN_START(parser, &parser->current),
                                    PM_TOKEN_LENGTH(&parser->current),
                                    PM_ERR_INVALID_CHARACTER,
                                    *parser->current.start
                                );
                            }

                            goto lex_next_token;
                        }

                        parser->current.end = parser->current.start + width;
                    }

                    pm_token_type_t type = lex_identifier(parser, previous_command_start);

                    // If we've hit a __END__ and it was at the start of the
                    // line or the start of the file and it is followed by
                    // either a \n or a \r\n, then this is the last token of the
                    // file.
                    if (
                        ((parser->current.end - parser->current.start) == 7) &&
                        current_token_starts_line(parser) &&
                        pm_memequal(parser->current.start, "__END__", 7) &&
                        (parser->current.end == parser->end || match_eol(parser))
                    ) {
                        // Since we know we're about to add an __END__ comment,
                        // we know we need to add all of the newlines to get the
                        // correct column information for it.
                        const uint8_t *cursor = parser->current.end;
                        while ((cursor = next_newline(cursor, parser->end - cursor)) != NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(++cursor - parser->start));
                        }

                        parser->current.end = parser->end;
                        parser->current.type = PM_TOKEN___END__;
                        parser_lex_callback(parser);

                        parser->data_loc.start = PM_TOKEN_START(parser, &parser->current);
                        parser->data_loc.length = PM_TOKEN_LENGTH(&parser->current);

                        /* Recover at the end of the Ruby code, before the marker. */
                        parser->source_end = parser->current.start;
                        parser->current.end = parser->source_end;
                        goto lex_eof;
                    }

                    pm_lex_state_t last_state = parser->lex_state;

                    if (type == PM_TOKEN_IDENTIFIER || type == PM_TOKEN_CONSTANT || type == PM_TOKEN_METHOD_NAME) {
                        if (lex_state_p(parser, PM_LEX_STATE_BEG_ANY | PM_LEX_STATE_ARG_ANY | PM_LEX_STATE_DOT)) {
                            if (previous_command_start) {
                                lex_state_set(parser, PM_LEX_STATE_CMDARG);
                            } else {
                                lex_state_set(parser, PM_LEX_STATE_ARG);
                            }
                        } else if (parser->lex_state == PM_LEX_STATE_FNAME) {
                            lex_state_set(parser, PM_LEX_STATE_ENDFN);
                        } else {
                            lex_state_set(parser, PM_LEX_STATE_END);
                        }
                    }

                    if (
                        !(last_state & (PM_LEX_STATE_DOT | PM_LEX_STATE_FNAME)) &&
                        (type == PM_TOKEN_IDENTIFIER) &&
                        ((pm_parser_local_depth(parser, &parser->current) != -1) ||
                         pm_token_is_numbered_parameter(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current)))
                    ) {
                        lex_state_set(parser, PM_LEX_STATE_END | PM_LEX_STATE_LABEL);
                    }

                    LEX(type);
                }
            }
        }
        case PM_LEX_LIST: {
            if (parser->next_start != NULL) {
                parser->current.end = parser->next_start;
                parser->next_start = NULL;
            }

            // First we'll set the beginning of the token.
            parser->current.start = parser->current.end;

            pm_lex_mode_t *lex_mode = parser->lex_modes.current;

            // If there's any whitespace at the start of the list, then we're
            // going to trim it off the beginning and create a new token.
            size_t whitespace;

            if (lex_mode->as.list.terminator != '\n' && parser->heredoc_end) {
                whitespace = pm_strspn_inline_whitespace(parser->current.end, parser->end - parser->current.end);
                if (peek_offset(parser, (ptrdiff_t)whitespace) == '\n') {
                    whitespace += 1;
                }
            } else if (lex_mode->as.list.terminator == '\n') {
                // When the list delimiter is a newline (e.g. `%w` followed by a
                // newline), the newline is the terminator rather than a word
                // separator. We only trim inline whitespace here so that the
                // terminating newline is left for the terminator handling below.
                whitespace = pm_strspn_inline_whitespace(parser->current.end, parser->end - parser->current.end);
            } else {
                whitespace = pm_strspn_whitespace_newlines(parser->current.end, parser->end - parser->current.end, &parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
            }

            if (whitespace > 0) {
                parser->current.end += whitespace;
                if (peek_offset(parser, -1) == '\n') {
                    // mutates next_start
                    parser_flush_heredoc_end(parser);
                }

                lex_mode->as.list.started = true;
                lex_mode->as.list.separated = true;
                LEX(PM_TOKEN_WORDS_SEP);
            }

            // We'll check if we're at the end of the file. If we are, then we
            // need to return the EOF token.
            if (parser->current.end >= parser->source_end) {
                LEX(PM_TOKEN_EOF);
            }

            /* A word separator delimits the opener from the first word (or
             * from the terminator when the list is empty). The parser accepts
             * the words without it, so when the list does not start with
             * whitespace the implicit separator goes to the lex callback alone
             * and lexing continues on to the token the parser receives. */
            if (!lex_mode->as.list.started) {
                lex_mode->as.list.started = true;
                lex_mode->as.list.separated = true;
                parser->current.type = PM_TOKEN_WORDS_SEP_IMPLICIT;
                parser_lex_callback(parser);
            }

            // Here we'll get a list of the places where strpbrk should break,
            // and then find the first one.
            const uint8_t *breakpoints = lex_mode->as.list.breakpoints;
            const uint8_t *breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);

            // If we haven't found an escape yet, then this buffer will be
            // unallocated since we can refer directly to the source string.
            const uint8_t *token_cursor = NULL;

            while (breakpoint != NULL) {
                // If we hit whitespace, then we must have received content by
                // now, so we can return an element of the list. A whitespace
                // character that is also the terminator (e.g. a newline
                // delimiter) is handled by the terminator check below, not here.
                if (pm_char_is_whitespace(*breakpoint) && *breakpoint != lex_mode->as.list.terminator) {
                    parser->current.end = breakpoint;
                    pm_token_buffer_flush(parser, token_cursor);
                    lex_mode->as.list.separated = false;
                    LEX(PM_TOKEN_STRING_CONTENT);
                }

                // If we hit the terminator, we need to check which token to
                // return.
                if (*breakpoint == lex_mode->as.list.terminator) {
                    // If this terminator doesn't actually close the list, then
                    // we need to continue on past it.
                    if (lex_mode->as.list.nesting > 0) {
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                        lex_mode->as.list.nesting--;
                        continue;
                    }

                    // If we've hit the terminator and we've already skipped
                    // past content, then we can return a list node.
                    if (breakpoint > parser->current.start) {
                        parser->current.end = breakpoint;
                        pm_token_buffer_flush(parser, token_cursor);
                        lex_mode->as.list.separated = false;
                        LEX(PM_TOKEN_STRING_CONTENT);
                    }

                    /* A word separator delimits the last word from the
                     * terminator. The parser accepts the terminator without
                     * it, so when the list does not end with whitespace the
                     * implicit separator goes to the lex callback alone and
                     * lexing continues on to the terminator. */
                    if (!lex_mode->as.list.separated) {
                        lex_mode->as.list.separated = true;
                        parser->current.end = breakpoint;
                        parser->current.type = PM_TOKEN_WORDS_SEP_IMPLICIT;
                        parser_lex_callback(parser);
                    }

                    // Otherwise, switch back to the default state and return
                    // the end of the list.
                    parser->current.end = breakpoint + 1;

                    // If the terminator is a newline (i.e. the list delimiter
                    // was a newline), then we need to record it so that line
                    // numbers after the list remain accurate.
                    if (*breakpoint == '\n') {
                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
                        } else {
                            parser_flush_heredoc_end(parser);
                        }
                    }

                    lex_mode_pop(parser);
                    lex_state_set(parser, PM_LEX_STATE_END);
                    LEX(PM_TOKEN_STRING_END);
                }

                // If we hit a null byte, skip directly past it.
                if (*breakpoint == '\0') {
                    breakpoint = pm_strpbrk(parser, breakpoint + 1, breakpoints, parser->end - (breakpoint + 1), PM_STRPBRK_STRING);
                    continue;
                }

                // If we hit escapes, then we need to treat the next token
                // literally. In this case we'll skip past the next character
                // and find the next breakpoint.
                if (*breakpoint == '\\') {
                    parser->current.end = breakpoint + 1;

                    // If we've hit the end of the file, then break out of the
                    // loop by setting the breakpoint to NULL.
                    if (parser->current.end == parser->end) {
                        breakpoint = NULL;
                        continue;
                    }

                    pm_token_buffer_escape(parser, &token_cursor);
                    uint8_t peeked = peek(parser);

                    switch (peeked) {
                        case ' ':
                        case '\f':
                        case '\t':
                        case '\v':
                        case '\\':
                            pm_buffer_append_byte(&parser->lex_buffer, peeked);
                            parser->current.end++;
                            break;
                        case '\r':
                            parser->current.end++;
                            if (peek(parser) != '\n') {
                                pm_buffer_append_byte(&parser->lex_buffer, '\r');
                                break;
                            }
                        PRISM_FALLTHROUGH
                        case '\n':
                            pm_buffer_append_byte(&parser->lex_buffer, '\n');

                            if (parser->heredoc_end) {
                                // ... if we are on the same line as a heredoc,
                                // flush the heredoc and continue parsing after
                                // heredoc_end.
                                parser_flush_heredoc_end(parser);
                                pm_lex_buffer_copy(parser);
                                LEX(PM_TOKEN_STRING_CONTENT);
                            } else {
                                // ... else track the newline.
                                pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current) + 1);
                            }

                            parser->current.end++;
                            break;
                        default:
                            if (peeked == lex_mode->as.list.incrementor || peeked == lex_mode->as.list.terminator) {
                                pm_buffer_append_byte(&parser->lex_buffer, peeked);
                                parser->current.end++;
                            } else if (lex_mode->as.list.interpolation) {
                                escape_read(parser, &parser->lex_buffer, PM_ESCAPE_FLAG_NONE);

                                /* The escape consumed a newline with a heredoc body pending. */
                                if (parser->next_start != NULL) {
                                    pm_lex_buffer_copy(parser);
                                    lex_mode->as.list.separated = false;
                                    LEX(PM_TOKEN_STRING_CONTENT);
                                }
                            } else {
                                /* The next scan validates the character after the literal backslash. */
                                pm_buffer_append_byte(&parser->lex_buffer, '\\');
                            }

                            break;
                    }

                    token_cursor = parser->current.end;
                    breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                    continue;
                }

                // If we hit a #, then we will attempt to lex interpolation.
                if (*breakpoint == '#') {
                    pm_token_type_t type = lex_interpolation(parser, breakpoint);

                    if (!type) {
                        // If we haven't returned at this point then we had something
                        // that looked like an interpolated class or instance variable
                        // like "#@" but wasn't actually. In this case we'll just skip
                        // to the next breakpoint.
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                        continue;
                    }

                    if (type == PM_TOKEN_STRING_CONTENT) {
                        pm_token_buffer_flush(parser, token_cursor);
                    }

                    lex_mode->as.list.separated = false;
                    LEX(type);
                }

                // If we've hit the incrementor, then we need to skip past it
                // and find the next breakpoint.
                PRISM_ASSERT(*breakpoint == lex_mode->as.list.incrementor);
                parser->current.end = breakpoint + 1;
                breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                lex_mode->as.list.nesting++;
                continue;
            }

            /* With no breakpoint left, the rest of the file is content, so this
             * token runs to the end of the file. That keeps the last element of
             * a list that is not terminated in one piece. */
            parser->current.end = parser->end;
            pm_token_buffer_flush(parser, token_cursor);
            LEX(PM_TOKEN_STRING_CONTENT);
        }
        case PM_LEX_REGEXP: {
            // First, we'll set to start of this token to be the current end.
            if (parser->next_start == NULL) {
                parser->current.start = parser->current.end;
            } else {
                parser->current.start = parser->next_start;
                parser->current.end = parser->next_start;
                parser->next_start = NULL;
            }

            // We'll check if we're at the end of the file. If we are, then we
            // need to return the EOF token.
            if (parser->current.end >= parser->source_end) {
                LEX(PM_TOKEN_EOF);
            }

            // Get a reference to the current mode.
            pm_lex_mode_t *lex_mode = parser->lex_modes.current;

            // These are the places where we need to split up the content of the
            // regular expression. We'll use strpbrk to find the first of these
            // characters.
            const uint8_t *breakpoints = lex_mode->as.regexp.breakpoints;
            const uint8_t *breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
            pm_regexp_token_buffer_t token_buffer = { 0 };

            while (breakpoint != NULL) {
                uint8_t term = lex_mode->as.regexp.terminator;
                bool is_terminator = (*breakpoint == term);

                // If the terminator is newline, we need to consider \r\n _also_ a newline
                // For example: `%\nfoo\r\n`
                // The string should be "foo", not "foo\r"
                if (*breakpoint == '\r' && peek_at(parser, breakpoint + 1) == '\n') {
                    if (term == '\n') {
                        is_terminator = true;
                    }

                    // If the terminator is a CR, but we see a CRLF, we need to
                    // treat the CRLF as a newline, meaning this is _not_ the
                    // terminator
                    if (term == '\r') {
                        is_terminator = false;
                    }
                }

                // If we hit the terminator, we need to determine what kind of
                // token to return.
                if (is_terminator) {
                    if (lex_mode->as.regexp.nesting > 0) {
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                        lex_mode->as.regexp.nesting--;
                        continue;
                    }

                    // Here we've hit the terminator. If we have already consumed
                    // content then we need to return that content as string content
                    // first.
                    if (breakpoint > parser->current.start) {
                        parser->current.end = breakpoint;
                        pm_regexp_token_buffer_flush(parser, &token_buffer);
                        LEX(PM_TOKEN_STRING_CONTENT);
                    }

                    // Check here if we need to track the newline.
                    size_t eol_length = match_eol_at(parser, breakpoint);
                    if (eol_length) {
                        parser->current.end = breakpoint + eol_length;

                        // Track the newline if we're not in a heredoc that
                        // would have already have added the newline to the
                        // list.
                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
                        } else {
                            parser_flush_heredoc_end(parser);
                        }
                    } else {
                        parser->current.end = breakpoint + 1;
                    }

                    /* Since we've hit the terminator of the regular expression,
                     * we now need to parse the options. */
                    if (parser->next_start == NULL) {
                        parser->current.end += pm_strspn_regexp_option(parser->current.end, parser->end - parser->current.end);
                    } else {
                        /* A newline terminator with a heredoc body pending
                         * leaves the options on the line after that body. The
                         * token then starts on the newline ending the body, so
                         * that it is still a newline followed by the options. */
                        size_t options = pm_strspn_regexp_option(parser->next_start, parser->end - parser->next_start);

                        if (options > 0) {
                            parser->current.start = parser->next_start - 1;
                            parser->current.end = parser->next_start + options;
                            parser->next_start = NULL;
                        }
                    }

                    lex_mode_pop(parser);
                    lex_state_set(parser, PM_LEX_STATE_END);
                    LEX(PM_TOKEN_REGEXP_END);
                }

                // If we've hit the incrementor, then we need to skip past it
                // and find the next breakpoint.
                if (*breakpoint && *breakpoint == lex_mode->as.regexp.incrementor) {
                    parser->current.end = breakpoint + 1;
                    breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                    lex_mode->as.regexp.nesting++;
                    continue;
                }

                switch (*breakpoint) {
                    case '\0':
                        // If we hit a null byte, skip directly past it.
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                        break;
                    case '\r':
                        if (peek_at(parser, breakpoint + 1) != '\n') {
                            parser->current.end = breakpoint + 1;
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                            break;
                        }

                        breakpoint++;
                        parser->current.end = breakpoint;
                        pm_token_buffer_escape(parser, &token_buffer.cursor);
                        pm_regexp_token_buffer_resume(parser, &token_buffer, breakpoint);

                        PRISM_FALLTHROUGH
                    case '\n':
                        // If we've hit a newline, then we need to track that in
                        // the list of newlines.
                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(breakpoint - parser->start + 1));
                            parser->current.end = breakpoint + 1;
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                            break;
                        }

                        parser->current.end = breakpoint + 1;
                        parser_flush_heredoc_end(parser);
                        pm_regexp_token_buffer_flush(parser, &token_buffer);
                        LEX(PM_TOKEN_STRING_CONTENT);
                    case '\\': {
                        // If we hit escapes, then we need to treat the next
                        // token literally. In this case we'll skip past the
                        // next character and find the next breakpoint.
                        parser->current.end = breakpoint + 1;

                        /* A backslash at the end of the file escapes nothing,
                         * so it is left out of the content, and the regular
                         * expression is validated without it. */
                        if (parser->current.end == parser->end) {
                            pm_token_buffer_escape(parser, &token_buffer.cursor);
                            pm_regexp_token_buffer_resume(parser, &token_buffer, parser->end);
                            breakpoint = NULL;
                            break;
                        }

                        /* An escape that the content keeps as it is in the
                         * source needs no copy of the content, so the search
                         * continues past it. */
                        uint8_t peeked = peek(parser);

                        if (pm_regexp_escape_kept_p(lex_mode, peeked)) {
                            parser->current.end++;
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                            break;
                        }

                        pm_token_buffer_escape(parser, &token_buffer.cursor);

                        switch (peeked) {
                            case '\r':
                                parser->current.end++;
                                if (peek(parser) != '\n') {
                                    if (lex_mode->as.regexp.terminator != '\r') {
                                        pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                    }
                                    pm_buffer_append_byte(&parser->lex_buffer, '\r');
                                    break;
                                }
                            PRISM_FALLTHROUGH
                            case '\n':
                                if (parser->heredoc_end) {
                                    // ... if we are on the same line as a heredoc,
                                    // flush the heredoc and continue parsing after
                                    // heredoc_end.
                                    parser_flush_heredoc_end(parser);
                                    pm_regexp_token_buffer_copy(parser, &token_buffer);
                                    LEX(PM_TOKEN_STRING_CONTENT);
                                } else {
                                    // ... else track the newline.
                                    pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current) + 1);
                                }

                                parser->current.end++;
                                break;
                            case 'c':
                            case 'C':
                            case 'M':
                            case 'u':
                            case 'x':
                                if (peeked == 'u' && peek_offset(parser, 1) == '{') {
                                    pm_regexp_lex_braced_unicode(parser, &parser->lex_buffer, lex_mode->as.regexp.terminator);
                                } else {
                                    escape_read(parser, &parser->lex_buffer, PM_ESCAPE_FLAG_REGEXP);
                                }

                                /* The escape consumed a newline with a heredoc body pending. */
                                if (parser->next_start != NULL) {
                                    pm_regexp_token_buffer_copy(parser, &token_buffer);
                                    LEX(PM_TOKEN_STRING_CONTENT);
                                }

                                break;
                            default:
                                /* The backslash before the terminator is left
                                 * out. So is one before a character that is not
                                 * ASCII, which the search below reads as content
                                 * like any other. */
                                if (peeked == lex_mode->as.regexp.terminator) {
                                    pm_buffer_append_byte(&parser->lex_buffer, peeked);
                                    parser->current.end++;
                                }

                                break;
                        }

                        pm_regexp_token_buffer_resume(parser, &token_buffer, parser->current.end);
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                        break;
                    }
                    case '#': {
                        // If we hit a #, then we will attempt to lex
                        // interpolation.
                        pm_token_type_t type = lex_interpolation(parser, breakpoint);

                        if (!type) {
                            // If we haven't returned at this point then we had
                            // something that looked like an interpolated class or
                            // instance variable like "#@" but wasn't actually. In
                            // this case we'll just skip to the next breakpoint.
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_REGEXP);
                            break;
                        }

                        if (type == PM_TOKEN_STRING_CONTENT) {
                            pm_regexp_token_buffer_flush(parser, &token_buffer);
                        }

                        LEX(type);
                    }
                    default:
                        PRISM_ASSERT(false && "unreachable");
                        break;
                }
            }

            /* With no breakpoint left, the rest of the file is content, so this
             * token runs to the end of the file. That keeps the content of a
             * regular expression that is not terminated in one piece. */
            parser->current.end = parser->end;
            pm_regexp_token_buffer_flush(parser, &token_buffer);
            LEX(PM_TOKEN_STRING_CONTENT);
        }
        case PM_LEX_STRING: {
            // First, we'll set to start of this token to be the current end.
            if (parser->next_start == NULL) {
                parser->current.start = parser->current.end;
            } else {
                parser->current.start = parser->next_start;
                parser->current.end = parser->next_start;
                parser->next_start = NULL;
            }

            // We'll check if we're at the end of the file. If we are, then we need to
            // return the EOF token.
            if (parser->current.end >= parser->source_end) {
                LEX(PM_TOKEN_EOF);
            }

            // These are the places where we need to split up the content of the
            // string. We'll use strpbrk to find the first of these characters.
            pm_lex_mode_t *lex_mode = parser->lex_modes.current;
            const uint8_t *breakpoints = lex_mode->as.string.breakpoints;
            const uint8_t *breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);

            // If we haven't found an escape yet, then this buffer will be
            // unallocated since we can refer directly to the source string.
            const uint8_t *token_cursor = NULL;

            while (breakpoint != NULL) {
                // If we hit the incrementor, then we'll increment then nesting and
                // continue lexing.
                if (lex_mode->as.string.incrementor != '\0' && *breakpoint == lex_mode->as.string.incrementor) {
                    lex_mode->as.string.nesting++;
                    parser->current.end = breakpoint + 1;
                    breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                    continue;
                }

                uint8_t term = lex_mode->as.string.terminator;
                bool is_terminator = (*breakpoint == term);

                // If the terminator is newline, we need to consider \r\n _also_ a newline
                // For example: `%r\nfoo\r\n`
                // The string should be /foo/, not /foo\r/
                if (*breakpoint == '\r' && peek_at(parser, breakpoint + 1) == '\n') {
                    if (term == '\n') {
                        is_terminator = true;
                    }

                    // If the terminator is a CR, but we see a CRLF, we need to
                    // treat the CRLF as a newline, meaning this is _not_ the
                    // terminator
                    if (term == '\r') {
                        is_terminator = false;
                    }
                }

                // Note that we have to check the terminator here first because we could
                // potentially be parsing a % string that has a # character as the
                // terminator.
                if (is_terminator) {
                    // If this terminator doesn't actually close the string, then we need
                    // to continue on past it.
                    if (lex_mode->as.string.nesting > 0) {
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                        lex_mode->as.string.nesting--;
                        continue;
                    }

                    // Here we've hit the terminator. If we have already consumed content
                    // then we need to return that content as string content first.
                    if (breakpoint > parser->current.start) {
                        parser->current.end = breakpoint;
                        pm_token_buffer_flush(parser, token_cursor);
                        LEX(PM_TOKEN_STRING_CONTENT);
                    }

                    // Otherwise we need to switch back to the parent lex mode and
                    // return the end of the string.
                    size_t eol_length = match_eol_at(parser, breakpoint);
                    if (eol_length) {
                        parser->current.end = breakpoint + eol_length;

                        // Track the newline if we're not in a heredoc that
                        // would have already have added the newline to the
                        // list.
                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current));
                        }
                    } else {
                        parser->current.end = breakpoint + 1;
                    }

                    if (lex_mode->as.string.label_allowed && (peek(parser) == ':') && (peek_offset(parser, 1) != ':')) {
                        parser->current.end++;
                        lex_state_set(parser, PM_LEX_STATE_ARG | PM_LEX_STATE_LABELED);
                        lex_mode_pop(parser);
                        LEX(PM_TOKEN_LABEL_END);
                    }

                    // When the delimiter itself is a newline, we won't
                    // get a chance to flush heredocs in the usual places since
                    // the newline is already consumed.
                    if (term == '\n' && parser->heredoc_end) {
                        parser_flush_heredoc_end(parser);
                    }

                    lex_state_set(parser, PM_LEX_STATE_END);
                    lex_mode_pop(parser);
                    LEX(PM_TOKEN_STRING_END);
                }

                switch (*breakpoint) {
                    case '\0':
                        // Skip directly past the null character.
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                        break;
                    case '\r':
                        if (peek_at(parser, breakpoint + 1) != '\n') {
                            parser->current.end = breakpoint + 1;
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                            break;
                        }

                        // If we hit a \r\n sequence, then we need to treat it
                        // as a newline.
                        breakpoint++;
                        parser->current.end = breakpoint;
                        pm_token_buffer_escape(parser, &token_cursor);
                        token_cursor = breakpoint;

                        PRISM_FALLTHROUGH
                    case '\n':
                        // When we hit a newline, we need to flush any potential
                        // heredocs. Note that this has to happen after we check
                        // for the terminator in case the terminator is a
                        // newline character.
                        if (parser->heredoc_end == NULL) {
                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(breakpoint - parser->start + 1));
                            parser->current.end = breakpoint + 1;
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                            break;
                        }

                        parser->current.end = breakpoint + 1;
                        parser_flush_heredoc_end(parser);
                        pm_token_buffer_flush(parser, token_cursor);
                        LEX(PM_TOKEN_STRING_CONTENT);
                    case '\\': {
                        // Here we hit escapes.
                        parser->current.end = breakpoint + 1;

                        // If we've hit the end of the file, then break out of
                        // the loop by setting the breakpoint to NULL.
                        if (parser->current.end == parser->end) {
                            breakpoint = NULL;
                            continue;
                        }

                        pm_token_buffer_escape(parser, &token_cursor);
                        uint8_t peeked = peek(parser);

                        switch (peeked) {
                            case '\\':
                                pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                parser->current.end++;
                                break;
                            case '\r':
                                parser->current.end++;
                                if (peek(parser) != '\n') {
                                    if (!lex_mode->as.string.interpolation && term != '\r') {
                                        pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                    }
                                    pm_buffer_append_byte(&parser->lex_buffer, '\r');
                                    break;
                                }
                            PRISM_FALLTHROUGH
                            case '\n':
                                if (!lex_mode->as.string.interpolation) {
                                    pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                    pm_buffer_append_byte(&parser->lex_buffer, '\n');
                                }

                                if (parser->heredoc_end) {
                                    // ... if we are on the same line as a heredoc,
                                    // flush the heredoc and continue parsing after
                                    // heredoc_end.
                                    parser_flush_heredoc_end(parser);
                                    pm_lex_buffer_copy(parser);
                                    LEX(PM_TOKEN_STRING_CONTENT);
                                } else {
                                    // ... else track the newline.
                                    pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, PM_TOKEN_END(parser, &parser->current) + 1);
                                }

                                parser->current.end++;
                                break;
                            default:
                                if (lex_mode->as.string.incrementor != '\0' && peeked == lex_mode->as.string.incrementor) {
                                    pm_buffer_append_byte(&parser->lex_buffer, peeked);
                                    parser->current.end++;
                                } else if (lex_mode->as.string.terminator != '\0' && peeked == lex_mode->as.string.terminator) {
                                    pm_buffer_append_byte(&parser->lex_buffer, peeked);
                                    parser->current.end++;
                                } else if (lex_mode->as.string.interpolation) {
                                    escape_read(parser, &parser->lex_buffer, PM_ESCAPE_FLAG_NONE);

                                    /* The escape consumed a newline with a heredoc body pending. */
                                    if (parser->next_start != NULL) {
                                        pm_lex_buffer_copy(parser);
                                        LEX(PM_TOKEN_STRING_CONTENT);
                                    }
                                } else {
                                    /* The next scan validates the character after the literal backslash. */
                                    pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                }

                                break;
                        }

                        token_cursor = parser->current.end;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                        break;
                    }
                    case '#': {
                        pm_token_type_t type = lex_interpolation(parser, breakpoint);

                        if (!type) {
                            // If we haven't returned at this point then we had something that
                            // looked like an interpolated class or instance variable like "#@"
                            // but wasn't actually. In this case we'll just skip to the next
                            // breakpoint.
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, PM_STRPBRK_STRING);
                            break;
                        }

                        if (type == PM_TOKEN_STRING_CONTENT) {
                            pm_token_buffer_flush(parser, token_cursor);
                        }

                        LEX(type);
                    }
                    default:
                        PRISM_ASSERT(false && "unreachable");
                }
            }

            /* With no breakpoint left, the string is not terminated and the rest
             * of the file is content, so this token runs to the end of the file.
             * That keeps the content in one piece. */
            lex_mode->as.string.joined_at_eof = parser->current.end > parser->current.start && parser->current.end < parser->end;
            parser->current.end = parser->end;
            pm_token_buffer_flush(parser, token_cursor);
            LEX(PM_TOKEN_STRING_CONTENT);
        }
        case PM_LEX_HEREDOC: {
            // First, we'll set to start of this token.
            if (parser->next_start == NULL) {
                parser->current.start = parser->current.end;
            } else {
                parser->current.start = parser->next_start;
                parser->current.end = parser->next_start;
                parser->heredoc_end = NULL;
                parser->next_start = NULL;
            }

            // Now let's grab the information about the identifier off of the
            // current lex mode.
            pm_lex_mode_t *lex_mode = parser->lex_modes.current;
            pm_heredoc_lex_mode_t *heredoc_lex_mode = &lex_mode->as.heredoc.base;

            bool line_continuation = lex_mode->as.heredoc.line_continuation;
            lex_mode->as.heredoc.line_continuation = false;

            // We'll check if we're at the end of the file. If we are, then we
            // will add an error (because we weren't able to find the
            // terminator) but still continue parsing so that content after the
            // declaration of the heredoc can be parsed.
            if (parser->current.end >= parser->source_end) {
                pm_parser_err_heredoc_term(parser, heredoc_lex_mode->ident_start, heredoc_lex_mode->ident_length);
                parser->next_start = lex_mode->as.heredoc.next_start;
                parser->heredoc_end = parser->current.end;
                lex_state_set(parser, PM_LEX_STATE_END);
                lex_mode_pop(parser);
                LEX(PM_TOKEN_HEREDOC_END);
            }

            const uint8_t *ident_start = heredoc_lex_mode->ident_start;
            size_t ident_length = heredoc_lex_mode->ident_length;

            // If we are immediately following a newline and we have hit the
            // terminator, then we need to return the ending of the heredoc.
            if (current_token_starts_line(parser)) {
                const uint8_t *start = parser->current.start;

                if (!line_continuation && (start + ident_length <= parser->end)) {
                    const uint8_t *newline = next_newline(start, parser->end - start);
                    const uint8_t *ident_end = newline;
                    const uint8_t *terminator_end = newline;

                    if (newline == NULL) {
                        terminator_end = parser->end;
                        ident_end = parser->end;
                    } else {
                        terminator_end++;
                        if (newline[-1] == '\r') {
                            ident_end--; // Remove \r
                        }
                    }

                    /*
                     * The line on which we are looking for the terminator runs
                     * from `start` to `ident_end`. If that line is shorter than
                     * the identifier, the terminator cannot fit and we skip the
                     * match. This also keeps `terminator_start` from pointing
                     * before `start`.
                     */
                    if ((size_t) (ident_end - start) >= ident_length) {
                        const uint8_t *terminator_start = ident_end - ident_length;
                        const uint8_t *cursor = start;

                        if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_DASH || heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                            while (cursor < terminator_start && pm_char_is_inline_whitespace(*cursor)) {
                                cursor++;
                            }
                        }

                        if (cursor == terminator_start && pm_memequal(terminator_start, ident_start, ident_length)) {
                            if (newline != NULL) {
                                pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(newline - parser->start + 1));
                            }

                            parser->current.end = terminator_end;
                            parser->next_start = lex_mode->as.heredoc.next_start;
                            parser->heredoc_end = parser->current.end;

                            lex_state_set(parser, PM_LEX_STATE_END);
                            lex_mode_pop(parser);
                            LEX(PM_TOKEN_HEREDOC_END);
                        }
                    }
                }

                if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                    pm_heredoc_update_common_whitespace(parser, start, lex_mode->as.heredoc.common_whitespace);
                }
            }

            // Otherwise we'll be parsing string content. These are the places
            // where we need to split up the content of the heredoc. We'll use
            // strpbrk to find the first of these characters.
            uint8_t breakpoints[PM_STRPBRK_CACHE_SIZE] = "\r\n\\#";

            pm_heredoc_quote_t quote = heredoc_lex_mode->quote;
            /* Single-quoted heredocs preserve bytes without validating them. */
            pm_strpbrk_mode_t mode = (quote == PM_HEREDOC_QUOTE_SINGLE) ? PM_STRPBRK_RAW : PM_STRPBRK_STRING;
            if (quote == PM_HEREDOC_QUOTE_SINGLE) {
                breakpoints[3] = '\0';
            }

            const uint8_t *breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, mode);
            const uint8_t *token_cursor = NULL;
            bool was_line_continuation = false;

            while (breakpoint != NULL) {
                switch (*breakpoint) {
                    case '\0':
                        // Skip directly past the null character.
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, mode);
                        break;
                    case '\r':
                        parser->current.end = breakpoint + 1;

                        if (peek_at(parser, breakpoint + 1) != '\n') {
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, mode);
                            break;
                        }

                        // If we hit a \r\n sequence, then we want to replace it
                        // with a single \n character in the final string.
                        breakpoint++;
                        pm_token_buffer_escape(parser, &token_cursor);
                        token_cursor = breakpoint;

                        PRISM_FALLTHROUGH
                    case '\n': {
                        if (parser->heredoc_end != NULL && (parser->heredoc_end > breakpoint)) {
                            parser_flush_heredoc_end(parser);
                            parser->current.end = breakpoint + 1;
                            pm_token_buffer_flush(parser, token_cursor);
                            /* A continued line cannot hold this heredoc's terminator. */
                            lex_mode->as.heredoc.line_continuation = was_line_continuation;
                            LEX(PM_TOKEN_STRING_CONTENT);
                        }

                        pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(breakpoint - parser->start + 1));

                        // If we have a - or ~ heredoc, then we can match after
                        // some leading whitespace.
                        const uint8_t *start = breakpoint + 1;

                        if (!was_line_continuation && (start + ident_length <= parser->end)) {
                            // We want to match the terminator starting from the end of the line in case
                            // there is whitespace in the ident such as <<-'   DOC' or <<~'   DOC'.
                            const uint8_t *newline = next_newline(start, parser->end - start);

                            if (newline == NULL) {
                                newline = parser->end;
                            } else if (newline[-1] == '\r') {
                                newline--; // Remove \r
                            }

                            /*
                             * The line on which we are looking for the
                             * terminator runs from `start` to `newline`. If
                             * that line is shorter than the identifier the
                             * terminator cannot fit and we skip the match.
                             * This also keeps `terminator_start` from pointing
                             * before `start`.
                             */
                            if ((size_t) (newline - start) >= ident_length) {
                                // Start of a possible terminator.
                                const uint8_t *terminator_start = newline - ident_length;

                                // Cursor to check for the leading whitespace. We skip the
                                // leading whitespace if we have a - or ~ heredoc.
                                const uint8_t *cursor = start;

                                if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_DASH || heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                                    while (cursor < terminator_start && pm_char_is_inline_whitespace(*cursor)) {
                                        cursor++;
                                    }
                                }

                                if (cursor == terminator_start && pm_memequal(terminator_start, ident_start, ident_length)) {
                                    parser->current.end = breakpoint + 1;
                                    pm_token_buffer_flush(parser, token_cursor);
                                    LEX(PM_TOKEN_STRING_CONTENT);
                                }
                            }
                        }

                        // Split a squiggly heredoc into lines so each can be dedented.
                        if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                            parser->current.end = breakpoint + 1;
                            pm_token_buffer_flush(parser, token_cursor);
                            LEX(PM_TOKEN_STRING_CONTENT);
                        }

                        // Otherwise we hit a newline and it wasn't followed by
                        // a terminator, so we can continue parsing.
                        parser->current.end = breakpoint + 1;
                        breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, mode);
                        break;
                    }
                    case '\\': {
                        // If we hit an escape, then we need to skip past
                        // however many characters the escape takes up. However
                        // it's important that if \n or \r\n are escaped, we
                        // stop looping before the newline and not after the
                        // newline so that we can still potentially find the
                        // terminator of the heredoc.
                        parser->current.end = breakpoint + 1;

                        // If we've hit the end of the file, then break out of
                        // the loop by setting the breakpoint to NULL.
                        if (parser->current.end == parser->end) {
                            breakpoint = NULL;
                            continue;
                        }

                        pm_token_buffer_escape(parser, &token_cursor);
                        uint8_t peeked = peek(parser);

                        if (quote == PM_HEREDOC_QUOTE_SINGLE) {
                            switch (peeked) {
                                case '\r':
                                    parser->current.end++;
                                    if (peek(parser) != '\n') {
                                        pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                        pm_buffer_append_byte(&parser->lex_buffer, '\r');
                                        break;
                                    }
                                PRISM_FALLTHROUGH
                                case '\n':
                                    pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                    pm_buffer_append_byte(&parser->lex_buffer, '\n');
                                    token_cursor = parser->current.end + 1;
                                    breakpoint = parser->current.end;
                                    continue;
                                default:
                                    pm_buffer_append_byte(&parser->lex_buffer, '\\');
                                    break;
                            }
                        } else {
                            switch (peeked) {
                                case '\r':
                                    parser->current.end++;
                                    if (peek(parser) != '\n') {
                                        pm_buffer_append_byte(&parser->lex_buffer, '\r');
                                        break;
                                    }
                                PRISM_FALLTHROUGH
                                case '\n':
                                    // If we are in a tilde here, we should
                                    // break out of the loop and return the
                                    // string content.
                                    if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                                        const uint8_t *end = parser->current.end;

                                        if (parser->heredoc_end == NULL) {
                                            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(end - parser->start + 1));
                                        } else {
                                            parser_flush_heredoc_end(parser);
                                        }

                                        // Here we want the buffer to only
                                        // include up to the backslash.
                                        parser->current.end = breakpoint;
                                        pm_token_buffer_flush(parser, token_cursor);

                                        // Now we can advance the end of the
                                        // token past the newline.
                                        parser->current.end = end + 1;
                                        lex_mode->as.heredoc.line_continuation = true;
                                        LEX(PM_TOKEN_STRING_CONTENT);
                                    }

                                    was_line_continuation = true;
                                    token_cursor = parser->current.end + 1;
                                    breakpoint = parser->current.end;
                                    continue;
                                default:
                                    escape_read(parser, &parser->lex_buffer, PM_ESCAPE_FLAG_NONE);

                                    /* The escape consumed a newline with a heredoc
                                     * body pending, and the line it continues onto
                                     * cannot hold this heredoc's terminator. */
                                    if (parser->next_start != NULL) {
                                        /* Dedenting applies at the start of each
                                         * token, and the continued line is not
                                         * dedented, so it stays in this token. */
                                        if (heredoc_lex_mode->indent == PM_HEREDOC_INDENT_TILDE) {
                                            parser->current.end = parser->next_start;
                                            parser->next_start = NULL;
                                            break;
                                        }

                                        pm_lex_buffer_copy(parser);
                                        lex_mode->as.heredoc.line_continuation = true;
                                        LEX(PM_TOKEN_STRING_CONTENT);
                                    }

                                    break;
                            }
                        }

                        token_cursor = parser->current.end;
                        /* A continued heredoc can resume at __END__ within this token. */
                        breakpoint = pm_strpbrk(parser, token_cursor, breakpoints, parser->source_end - token_cursor, mode);
                        break;
                    }
                    case '#': {
                        pm_token_type_t type = lex_interpolation(parser, breakpoint);

                        if (!type) {
                            // If we haven't returned at this point then we had
                            // something that looked like an interpolated class
                            // or instance variable like "#@" but wasn't
                            // actually. In this case we'll just skip to the
                            // next breakpoint.
                            breakpoint = pm_strpbrk(parser, parser->current.end, breakpoints, parser->end - parser->current.end, mode);
                            break;
                        }

                        if (type == PM_TOKEN_STRING_CONTENT) {
                            pm_token_buffer_flush(parser, token_cursor);
                        }

                        LEX(type);
                    }
                    default:
                        PRISM_ASSERT(false && "unreachable");
                }

                was_line_continuation = false;
            }

            /* Return the remaining content of the unterminated heredoc. */
            parser->current.end = parser->source_end;
            pm_token_buffer_flush(parser, token_cursor);
            LEX(PM_TOKEN_STRING_CONTENT);
        }
    }

    PRISM_ASSERT(false && "unreachable");
}

#undef LEX

/******************************************************************************/
/* Parse functions                                                            */
/******************************************************************************/

/**
 * These are the various precedence rules. Because we are using a Pratt parser,
 * they are named binding power to represent the manner in which nodes are bound
 * together in the stack.
 *
 * We increment by 2 because we want to leave room for the infix operators to
 * specify their associativity by adding or subtracting one.
 */
typedef enum {
    PM_BINDING_POWER_UNSET =             0, // used to indicate this token cannot be used as an infix operator
    PM_BINDING_POWER_STATEMENT =         2,
    PM_BINDING_POWER_MODIFIER_RESCUE =   4, // rescue
    PM_BINDING_POWER_MODIFIER =          6, // if unless until while
    PM_BINDING_POWER_COMPOSITION =       8, // and or
    PM_BINDING_POWER_NOT =              10, // not
    PM_BINDING_POWER_MATCH =            12, // => in
    PM_BINDING_POWER_DEFINED =          14, // defined?
    PM_BINDING_POWER_MULTI_ASSIGNMENT = 16, // =
    PM_BINDING_POWER_ASSIGNMENT =       18, // = += -= *= /= %= &= |= ^= &&= ||= <<= >>= **=
    PM_BINDING_POWER_TERNARY =          20, // ?:
    PM_BINDING_POWER_RANGE =            22, // .. ...
    PM_BINDING_POWER_LOGICAL_OR =       24, // ||
    PM_BINDING_POWER_LOGICAL_AND =      26, // &&
    PM_BINDING_POWER_EQUALITY =         28, // <=> == === != =~ !~
    PM_BINDING_POWER_COMPARISON =       30, // > >= < <=
    PM_BINDING_POWER_BITWISE_OR =       32, // | ^
    PM_BINDING_POWER_BITWISE_AND =      34, // &
    PM_BINDING_POWER_SHIFT =            36, // << >>
    PM_BINDING_POWER_TERM =             38, // + -
    PM_BINDING_POWER_FACTOR =           40, // * / %
    PM_BINDING_POWER_UMINUS =           42, // -@
    PM_BINDING_POWER_EXPONENT =         44, // **
    PM_BINDING_POWER_UNARY =            46, // ! ~ +@
    PM_BINDING_POWER_INDEX =            48, // [] []=
    PM_BINDING_POWER_CALL =             50, // :: .
    PM_BINDING_POWER_MAX =              52
} pm_binding_power_t;

/**
 * This struct represents a set of binding powers used for a given token. They
 * are combined in this way to make it easier to represent associativity.
 */
typedef struct {
    /** The left binding power. */
    pm_binding_power_t left;

    /** The right binding power. */
    pm_binding_power_t right;

    /** Whether or not this token can be used as a binary operator. */
    bool binary;

    /**
     * Whether or not this token can be used as non-associative binary operator.
     * Non-associative operators (e.g. in and =>) need special treatment in parse_expression.
     */
    bool nonassoc;
} pm_binding_powers_t;

#define BINDING_POWER_ASSIGNMENT { PM_BINDING_POWER_UNARY, PM_BINDING_POWER_ASSIGNMENT, true, false }
#define LEFT_ASSOCIATIVE(precedence) { precedence, precedence + 1, true, false }
#define RIGHT_ASSOCIATIVE(precedence) { precedence, precedence, true, false }
#define NON_ASSOCIATIVE(precedence) { precedence, precedence + 1, true, true }
#define RIGHT_ASSOCIATIVE_UNARY(precedence) { precedence, precedence, false, false }

pm_binding_powers_t pm_binding_powers[PM_TOKEN_MAXIMUM] = {
    // rescue
    [PM_TOKEN_KEYWORD_RESCUE_MODIFIER] = { PM_BINDING_POWER_MODIFIER_RESCUE, PM_BINDING_POWER_COMPOSITION, true, false },

    // if unless until while
    [PM_TOKEN_KEYWORD_IF_MODIFIER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_MODIFIER),
    [PM_TOKEN_KEYWORD_UNLESS_MODIFIER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_MODIFIER),
    [PM_TOKEN_KEYWORD_UNTIL_MODIFIER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_MODIFIER),
    [PM_TOKEN_KEYWORD_WHILE_MODIFIER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_MODIFIER),

    // and or
    [PM_TOKEN_KEYWORD_AND] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPOSITION),
    [PM_TOKEN_KEYWORD_OR] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPOSITION),

    // => in
    [PM_TOKEN_EQUAL_GREATER] = NON_ASSOCIATIVE(PM_BINDING_POWER_MATCH),
    [PM_TOKEN_KEYWORD_IN] = NON_ASSOCIATIVE(PM_BINDING_POWER_MATCH),

    // &&= &= ^= = >>= <<= -= %= |= ||= += /= *= **=
    [PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_AMPERSAND_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_CARET_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_GREATER_GREATER_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_LESS_LESS_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_MINUS_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_PERCENT_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_PIPE_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_PIPE_PIPE_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_PLUS_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_SLASH_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_STAR_EQUAL] = BINDING_POWER_ASSIGNMENT,
    [PM_TOKEN_STAR_STAR_EQUAL] = BINDING_POWER_ASSIGNMENT,

    // ?:
    [PM_TOKEN_QUESTION_MARK] = RIGHT_ASSOCIATIVE(PM_BINDING_POWER_TERNARY),

    // .. ...
    [PM_TOKEN_DOT_DOT] = NON_ASSOCIATIVE(PM_BINDING_POWER_RANGE),
    [PM_TOKEN_DOT_DOT_DOT] = NON_ASSOCIATIVE(PM_BINDING_POWER_RANGE),
    [PM_TOKEN_UDOT_DOT] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_LOGICAL_OR),
    [PM_TOKEN_UDOT_DOT_DOT] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_LOGICAL_OR),

    // ||
    [PM_TOKEN_PIPE_PIPE] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_LOGICAL_OR),

    // &&
    [PM_TOKEN_AMPERSAND_AMPERSAND] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_LOGICAL_AND),

    // != !~ == === =~ <=>
    [PM_TOKEN_BANG_EQUAL] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),
    [PM_TOKEN_BANG_TILDE] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),
    [PM_TOKEN_EQUAL_EQUAL] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),
    [PM_TOKEN_EQUAL_EQUAL_EQUAL] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),
    [PM_TOKEN_EQUAL_TILDE] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),
    [PM_TOKEN_LESS_EQUAL_GREATER] = NON_ASSOCIATIVE(PM_BINDING_POWER_EQUALITY),

    // > >= < <=
    [PM_TOKEN_GREATER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPARISON),
    [PM_TOKEN_GREATER_EQUAL] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPARISON),
    [PM_TOKEN_LESS] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPARISON),
    [PM_TOKEN_LESS_EQUAL] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_COMPARISON),

    // ^ |
    [PM_TOKEN_CARET] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_BITWISE_OR),
    [PM_TOKEN_PIPE] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_BITWISE_OR),

    // &
    [PM_TOKEN_AMPERSAND] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_BITWISE_AND),

    // >> <<
    [PM_TOKEN_GREATER_GREATER] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_SHIFT),
    [PM_TOKEN_LESS_LESS] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_SHIFT),

    // - +
    [PM_TOKEN_MINUS] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_TERM),
    [PM_TOKEN_PLUS] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_TERM),

    // % / *
    [PM_TOKEN_PERCENT] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_FACTOR),
    [PM_TOKEN_SLASH] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_FACTOR),
    [PM_TOKEN_STAR] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_FACTOR),
    [PM_TOKEN_USTAR] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_FACTOR),

    // -@
    [PM_TOKEN_UMINUS] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_UMINUS),
    [PM_TOKEN_UMINUS_NUM] = { PM_BINDING_POWER_UMINUS, PM_BINDING_POWER_MAX, false, false },

    // **
    [PM_TOKEN_STAR_STAR] = RIGHT_ASSOCIATIVE(PM_BINDING_POWER_EXPONENT),
    [PM_TOKEN_USTAR_STAR] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_UNARY),

    // ! ~ +@
    [PM_TOKEN_BANG] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_UNARY),
    [PM_TOKEN_TILDE] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_UNARY),
    [PM_TOKEN_UPLUS] = RIGHT_ASSOCIATIVE_UNARY(PM_BINDING_POWER_UNARY),

    // [
    [PM_TOKEN_BRACKET_LEFT] = LEFT_ASSOCIATIVE(PM_BINDING_POWER_INDEX),

    // :: . &.
    [PM_TOKEN_COLON_COLON] = RIGHT_ASSOCIATIVE(PM_BINDING_POWER_CALL),
    [PM_TOKEN_DOT] = RIGHT_ASSOCIATIVE(PM_BINDING_POWER_CALL),
    [PM_TOKEN_AMPERSAND_DOT] = RIGHT_ASSOCIATIVE(PM_BINDING_POWER_CALL)
};

#undef BINDING_POWER_ASSIGNMENT
#undef LEFT_ASSOCIATIVE
#undef RIGHT_ASSOCIATIVE
#undef RIGHT_ASSOCIATIVE_UNARY

/**
 * Returns true if the current token is of the given type.
 */
static PRISM_INLINE bool
match1(const pm_parser_t *parser, pm_token_type_t type) {
    return parser->current.type == type;
}

/**
 * Returns true if the current token is of either of the given types.
 */
static PRISM_INLINE bool
match2(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2) {
    return match1(parser, type1) || match1(parser, type2);
}

/**
 * Returns true if the current token is any of the three given types.
 */
static PRISM_INLINE bool
match3(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_token_type_t type3) {
    return match1(parser, type1) || match1(parser, type2) || match1(parser, type3);
}

/**
 * Returns true if the current token is any of the four given types.
 */
static PRISM_INLINE bool
match4(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_token_type_t type3, pm_token_type_t type4) {
    return match1(parser, type1) || match1(parser, type2) || match1(parser, type3) || match1(parser, type4);
}

/**
 * Returns true if the current token is any of the five given types.
 */
static PRISM_INLINE bool
match5(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_token_type_t type3, pm_token_type_t type4, pm_token_type_t type5) {
    return match1(parser, type1) || match1(parser, type2) || match1(parser, type3) || match1(parser, type4) || match1(parser, type5);
}

/**
 * Returns true if the current token is any of the six given types.
 */
static PRISM_INLINE bool
match6(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_token_type_t type3, pm_token_type_t type4, pm_token_type_t type5, pm_token_type_t type6) {
    return match1(parser, type1) || match1(parser, type2) || match1(parser, type3) || match1(parser, type4) || match1(parser, type5) || match1(parser, type6);
}

/**
 * Returns true if the current token is any of the eight given types.
 */
static PRISM_INLINE bool
match8(const pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_token_type_t type3, pm_token_type_t type4, pm_token_type_t type5, pm_token_type_t type6, pm_token_type_t type7, pm_token_type_t type8) {
    return match1(parser, type1) || match1(parser, type2) || match1(parser, type3) || match1(parser, type4) || match1(parser, type5) || match1(parser, type6) || match1(parser, type7) || match1(parser, type8);
}

/**
 * If the current token is of the specified type, lex forward by one token and
 * return true. Otherwise, return false. For example:
 *
 *     if (accept1(parser, PM_TOKEN_COLON)) { ... }
 */
static bool
accept1(pm_parser_t *parser, pm_token_type_t type) {
    if (match1(parser, type)) {
        parser_lex(parser);
        return true;
    }
    return false;
}

/**
 * If the current token is either of the two given types, lex forward by one
 * token and return true. Otherwise return false.
 */
static PRISM_INLINE bool
accept2(pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2) {
    if (match2(parser, type1, type2)) {
        parser_lex(parser);
        return true;
    }
    return false;
}

/**
 * This function indicates that the parser expects a token in a specific
 * position. For example, if you're parsing a BEGIN block, you know that a { is
 * expected immediately after the keyword. In that case you would call this
 * function to indicate that that token should be found.
 *
 * If we didn't find the token that we were expecting, then we're going to add
 * an error to the parser's list of errors (to indicate that the tree is not
 * valid) and create an artificial token instead. This allows us to recover from
 * the fact that the token isn't present and continue parsing.
 */
static void
expect1(pm_parser_t *parser, pm_token_type_t type, pm_diagnostic_id_t diag_id) {
    if (accept1(parser, type)) return;

    const uint8_t *location = parser->previous.end;
    pm_parser_err(parser, U32(location - parser->start), 0, diag_id);

    parser->previous.start = location;
    parser->previous.type = 0;
}

/**
 * This function is the same as expect1, but it expects either of two token
 * types.
 */
static void
expect2(pm_parser_t *parser, pm_token_type_t type1, pm_token_type_t type2, pm_diagnostic_id_t diag_id) {
    if (accept2(parser, type1, type2)) return;

    const uint8_t *location = parser->previous.end;
    pm_parser_err(parser, U32(location - parser->start), 0, diag_id);

    parser->previous.start = location;
    parser->previous.type = 0;
}

/**
 * A special expect1 that expects a heredoc terminator and handles popping the
 * lex mode accordingly.
 */
static void
expect1_heredoc_term(pm_parser_t *parser, const uint8_t *ident_start, size_t ident_length) {
    if (match1(parser, PM_TOKEN_HEREDOC_END)) {
        lex_state_set(parser, PM_LEX_STATE_END);
        parser_lex(parser);
    } else {
        pm_parser_err_heredoc_term(parser, ident_start, ident_length);
        parser->previous.start = parser->previous.end;
        parser->previous.type = 0;
    }
}

/**
 * A special expect1 that attaches the error to the opening token location
 * rather than the current position. This is useful for errors about missing
 * closing tokens, where we want to point to the line with the opening token
 * (e.g., `def`, `class`, `if`, `{`) rather than the end of the file.
 */
static void
expect1_opening(pm_parser_t *parser, pm_token_type_t type, pm_diagnostic_id_t diag_id, const pm_token_t *opening) {
    if (accept1(parser, type)) return;

    const uint8_t *start = opening->start;
    pm_parser_err(parser, U32(start - parser->start), U32(opening->end - start), diag_id);

    parser->previous.start = parser->previous.end;
    parser->previous.type = 0;
}

/** Flags for controlling expression parsing behavior. */
#define PM_PARSE_ACCEPTS_COMMAND_CALL ((uint8_t) 0x1)
#define PM_PARSE_ACCEPTS_LABEL        ((uint8_t) 0x2)
#define PM_PARSE_ACCEPTS_DO_BLOCK     ((uint8_t) 0x4)
#define PM_PARSE_IN_ENDLESS_DEF       ((uint8_t) 0x8)

/* A stmt on the right of modifier_rescue leaves its own modifiers for the
 * enclosing statement. */
#define PM_PARSE_NO_STATEMENT_MODIFIERS ((uint8_t) 0x10)

/*
 * parse_arguments sets this on an expression directly in call_args, which
 * also supplies the operands of return, break, and next.
 *
 * The sole-command alternative of call_args is value_expr(command). In
 * `f(return g x do end.t)`, the return is therefore a void argument. When
 * PM_PARSE_ACCEPTS_DO_BLOCK is set, Prism recovers by parsing `g x do end.t`
 * as the return value. In `f((return g x do end.t))`, the inner parentheses
 * start a compstmt. There the jump can form a block_call and receive `.t`.
 * parse_arguments_list handles block binding for ordinary `fcall command_args`.
 *
 * Since Ruby 4.0, call_args also accepts def_endless_method(endless_command)
 * as its sole argument, as in `private def f = g x`. The first argument has
 * PM_PARSE_ACCEPTS_COMMAND_CALL, which allows that command body.
 */
#define PM_PARSE_CALL_ARGUMENT ((uint8_t) 0x20)

static PRISM_INLINE pm_reduction_t
pm_reduction(pm_node_t *node) {
    return (pm_reduction_t) { .node = node, .kind = PM_REDUCTION_DEFAULT };
}

static PRISM_INLINE pm_reduction_t
pm_statement_reduction(pm_node_t *node) {
    return (pm_reduction_t) { .node = node, .kind = PM_REDUCTION_STATEMENT };
}

/* Keyword and/or, bare not, and ! command_call produce an expr. Diagnose a
 * tighter operator if this parse will consume it, as in `!f x do end.tail + y`.
 * A following match belongs to the caller. Assignment diagnoses its target. */
static pm_reduction_t
pm_logical_expression_reduction(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t binding_power) {
    pm_binding_powers_t next = pm_binding_powers[parser->current.type];

    if (
        next.binary &&
        next.left > PM_BINDING_POWER_MATCH &&
        next.left >= binding_power &&
        next.right != PM_BINDING_POWER_ASSIGNMENT
    ) {
        pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->current.type);
    }

    return (pm_reduction_t) { .node = node, .kind = PM_REDUCTION_EXPRESSION };
}

static PRISM_INLINE pm_reduction_t
pm_call_reduction(pm_node_t *node, const pm_arguments_t *arguments) {
    return (pm_reduction_t) { .node = node, .kind = arguments->kind };
}

/* Continue a recovered call chain through a call operator. When another
 * operator binds more tightly than and/or, leave it for the enclosing parse. */
static enum pm_reduction_kind
pm_error_recovery_block_call_kind(const pm_parser_t *parser) {
    pm_binding_power_t left = pm_binding_powers[parser->current.type].left;
    if (left == PM_BINDING_POWER_CALL) return PM_REDUCTION_ERROR_RECOVERY_BLOCK_CALL;
    return left > PM_BINDING_POWER_COMPOSITION ? PM_REDUCTION_COMMAND : PM_REDUCTION_DEFAULT;
}

static pm_reduction_t
pm_chained_call_reduction(pm_parser_t *parser, pm_reduction_t receiver, pm_node_t *node, const pm_arguments_t *arguments) {
    /* block_call call_op2 operation2 command_args completes a command.
     * Parenthesized arguments or an attached block can continue the chain. */
    if (
        PM_REDUCTION_KIND(receiver) == PM_REDUCTION_BLOCK_CALL &&
        (arguments->kind == PM_REDUCTION_DEFAULT || (arguments->block != NULL && PM_NODE_TYPE_P(arguments->block, PM_BLOCK_NODE)))
    ) {
        /* Ruby 4.1 added block_call call_op2 operation2 command_args cmd_brace_block. */
        if (arguments->kind == PM_REDUCTION_BRACE_COMMAND && parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
            pm_parser_err_node(parser, arguments->block, PM_ERR_ARGUMENT_UNEXPECTED_BLOCK);
        }

        return (pm_reduction_t) { .node = node, .kind = PM_REDUCTION_BLOCK_CALL };
    }

    if (PM_REDUCTION_KIND(receiver) == PM_REDUCTION_ERROR_RECOVERY_BLOCK_CALL && arguments->kind == PM_REDUCTION_DEFAULT) {
        return (pm_reduction_t) { .node = node, .kind = pm_error_recovery_block_call_kind(parser) };
    }

    return pm_call_reduction(node, arguments);
}

static pm_statements_node_t *
parse_statements(pm_parser_t *parser, pm_context_t context, uint16_t depth);

static pm_reduction_t
parse_expression(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth);

static pm_reduction_t
parse_expression_infixes(pm_parser_t *parser, pm_reduction_t left, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth);

static pm_node_t *
parse_heredoc(pm_parser_t *parser, uint16_t depth, const pm_encoding_t **trailing_encoding);

static pm_node_t *
parse_variable(pm_parser_t *parser, const pm_token_t *name);

/* Resource failure must preserve the same token/context ownership as ordinary
 * syntax recovery. In particular, do not consume an enclosing terminator or
 * leave an unparsed heredoc's lexer mode pending. */
static pm_node_t *
parse_resource_recovery(pm_parser_t *parser, uint16_t depth) {
    if (depth >= PRISM_DEPTH_MAXIMUM) {
        pm_parser_err_current(parser, PM_ERR_NESTING_TOO_DEEP);
    } else {
        pm_parser_err_stack_exhausted(parser, PM_TOKEN_START(parser, &parser->current), PM_TOKEN_LENGTH(&parser->current));
    }

    pm_location_t location;
    if (match1(parser, PM_TOKEN_HEREDOC_START)) {
        pm_token_t opening = parser->current;
        PRISM_ASSERT(parser->lex_modes.current->mode == PM_LEX_HEREDOC);

        /* Discard the heredoc without recursing. */
        parser->lex_modes.current->as.heredoc.base.quote = PM_HEREDOC_QUOTE_SINGLE;

        do {
            parser_lex(parser);
        } while (!match2(parser, PM_TOKEN_HEREDOC_END, PM_TOKEN_EOF));

        if (match1(parser, PM_TOKEN_HEREDOC_END)) {
            lex_state_set(parser, PM_LEX_STATE_END);
            parser_lex(parser);
        }

        parser->previous = opening;
        location = TOK2LOC(parser, &opening);
    } else {
        location = PM_LOCATION_INIT(PM_TOKEN_END(parser, &parser->previous), 0);
    }

    /* Skipping a heredoc can expose the terminator of an enclosing context.
     * Leave that token for its owner when unwinding. */
    if (context_recoverable(parser, &parser->current)) parser->recovering = true;

    return UP(pm_error_recovery_node_create(parser, location.start, location.length));
}

/* Discard an unexpected token without abandoning lexer state owned by it.
 * A heredoc opener has already pushed its lex mode and scheduled a source
 * jump, so its body must be consumed before resuming on the declaration line. */
static void
parse_discard_token(pm_parser_t *parser, uint16_t depth) {
    if (match1(parser, PM_TOKEN_HEREDOC_START)) {
        (void) parse_heredoc(parser, depth, NULL);
    } else {
        parser_lex(parser);
    }
}

/**
 * This is a wrapper of parse_expression, which also checks whether the
 * resulting node is a value expression.
 */
static pm_node_t *
parse_value_expression(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    pm_node_t *node = parse_expression(parser, binding_power, flags, diag_id, depth).node;
    pm_assert_value_expression(parser, node);
    return node;
}

/**
 * This function controls whether or not we will attempt to parse an expression
 * beginning at the subsequent token. It is used when we are in a context where
 * an expression is optional.
 *
 * For example, looking at a range object when we've already lexed the operator,
 * we need to know if we should attempt to parse an expression on the right.
 *
 * For another example, if we've parsed an identifier or a method call and we do
 * not have parentheses, then the next token may be the start of an argument or
 * it may not.
 *
 * CRuby parsers that are generated would resolve this by using a lookahead and
 * potentially backtracking. We attempt to do this by just looking at the next
 * token and making a decision based on that. I am not sure if this is going to
 * work in all cases, it may need to be refactored later. But it appears to work
 * for now.
 */
static PRISM_INLINE bool
token_begins_expression_p(pm_token_type_t type) {
    switch (type) {
        case PM_TOKEN_EQUAL_GREATER:
        case PM_TOKEN_KEYWORD_IN:
            // We need to special case this because it is a binary operator that
            // should not be marked as beginning an expression.
            return false;
        case PM_TOKEN_BRACE_RIGHT:
        case PM_TOKEN_BRACKET_RIGHT:
        case PM_TOKEN_COLON:
        case PM_TOKEN_COMMA:
        case PM_TOKEN_EMBEXPR_END:
        case PM_TOKEN_EOF:
        case PM_TOKEN_HEREDOC_END:
        case PM_TOKEN_LAMBDA_BEGIN:
        case PM_TOKEN_KEYWORD_DO:
        case PM_TOKEN_KEYWORD_DO_BLOCK:
        case PM_TOKEN_KEYWORD_DO_LAMBDA:
        case PM_TOKEN_KEYWORD_DO_LOOP:
        case PM_TOKEN_KEYWORD_END:
        case PM_TOKEN_KEYWORD_ELSE:
        case PM_TOKEN_KEYWORD_ELSIF:
        case PM_TOKEN_KEYWORD_ENSURE:
        case PM_TOKEN_KEYWORD_THEN:
        case PM_TOKEN_KEYWORD_RESCUE:
        case PM_TOKEN_KEYWORD_WHEN:
        case PM_TOKEN_NEWLINE:
        case PM_TOKEN_PARENTHESIS_RIGHT:
        case PM_TOKEN_SEMICOLON:
            // The reason we need this short-circuit is because we're using the
            // binding powers table to tell us if the subsequent token could
            // potentially be the start of an expression. If there _is_ a binding
            // power for one of these tokens, then we should remove it from this list
            // and let it be handled by the default case below.
            PRISM_ASSERT(pm_binding_powers[type].left == PM_BINDING_POWER_UNSET);
            return false;
        case PM_TOKEN_UAMPERSAND:
            // This is a special case because this unary operator cannot appear
            // as a general operator, it only appears in certain circumstances.
            return false;
        case PM_TOKEN_UCOLON_COLON:
        case PM_TOKEN_UMINUS:
        case PM_TOKEN_UMINUS_NUM:
        case PM_TOKEN_UPLUS:
        case PM_TOKEN_BANG:
        case PM_TOKEN_TILDE:
        case PM_TOKEN_UDOT_DOT:
        case PM_TOKEN_UDOT_DOT_DOT:
            // These unary tokens actually do have binding power associated with them
            // so that we can correctly place them into the precedence order. But we
            // want them to be marked as beginning an expression, so we need to
            // special case them here.
            return true;
        default:
            return pm_binding_powers[type].left == PM_BINDING_POWER_UNSET;
    }
}

/**
 * Returns true if the given token can begin a pattern element. This is the
 * set of tokens that can begin an expression plus the tokens that begin
 * pattern-only constructs — `*` (rest patterns), `**` (keyword rest
 * patterns), and `^` (pin patterns) — which are binary operator tokens in
 * expression contexts and therefore excluded from token_begins_expression_p.
 *
 * When a token fails this predicate at a decision point, the pattern ends
 * there and the token is left for the enclosing context to accept or reject.
 * This mirrors the grammar, whose pattern reductions (`p_top_expr_body:
 * p_expr ','`, `p_kw: p_kw_label`, `p_kwargs: p_kwarg ','`) fire by default
 * on any token that cannot start a pattern. Tokens that pass this predicate
 * but are invalid in the specific context (e.g. `**` in an array pattern)
 * are rejected by the pattern parser itself with a more targeted diagnostic.
 */
static PRISM_INLINE bool
token_begins_pattern_p(pm_token_type_t type) {
    return (
        token_begins_expression_p(type) ||
        type == PM_TOKEN_USTAR ||
        type == PM_TOKEN_USTAR_STAR ||
        type == PM_TOKEN_CARET
    );
}

/**
 * Returns true if the given token can begin an argument in an unparenthesized
 * argument list. This is the set of tokens that can begin an expression plus
 * the prefix operators that only appear in argument position — `&` (block
 * arguments), `*` (splats), and `**` (keyword splats) — which are excluded
 * from token_begins_expression_p.
 */
static PRISM_INLINE bool
token_begins_argument_p(pm_token_type_t type) {
    return (
        token_begins_expression_p(type) ||
        type == PM_TOKEN_UAMPERSAND ||
        type == PM_TOKEN_USTAR ||
        type == PM_TOKEN_USTAR_STAR
    );
}

/**
 * Parse an expression with the given binding power that may be optionally
 * prefixed by the * operator.
 */
static pm_reduction_t
parse_starred_expression(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    if (accept1(parser, PM_TOKEN_USTAR)) {
        pm_token_t operator = parser->previous;
        pm_node_t *expression = NULL;

        /* In mrhs, a non-final arg_splat may forward anonymous rest arguments. */
        if (match1(parser, PM_TOKEN_COMMA)) {
            pm_parser_scope_forwarding_positionals_check(parser, &operator);
        } else {
            expression = parse_value_expression(parser, binding_power, (uint8_t) (flags & PM_PARSE_ACCEPTS_DO_BLOCK), PM_ERR_EXPECT_EXPRESSION_AFTER_STAR, (uint16_t) (depth + 1));
        }

        return pm_reduction(UP(pm_splat_node_create(parser, &operator, expression)));
    }

    pm_reduction_t value = parse_expression(parser, binding_power, flags, diag_id, depth);
    pm_assert_value_expression(parser, value.node);
    return value;
}

/* Block-exit validation and implicit-parameter diagnostics depend on the order
 * of the remaining nodes. */
static void
pm_scratch_node_list_remove(pm_scratch_node_list_t *list, const pm_node_t *node) {
    for (uint32_t index = 0; index < list->size; index++) {
        if (list->nodes[index] == node) {
            list->size--;
            for (; index < list->size; index++) {
                list->nodes[index] = list->nodes[index + 1];
            }
            return;
        }
    }
}

static pm_visit_result_t
pm_node_unreference_each(const pm_node_t *node, void *data) {
    pm_parser_t *parser = (pm_parser_t *) data;

    switch (PM_NODE_TYPE(node)) {
        /* When we are about to destroy a set of nodes that could potentially
         * contain block exits for the current scope, we need to check if they
         * are contained in the list of block exits and remove them if they are.
         */
        case PM_BREAK_NODE:
        case PM_NEXT_NODE:
        case PM_REDO_NODE:
            pm_scratch_node_list_remove(parser->current_block_exits, node);
            /* The arguments can themselves contain block exits. */
            return PM_VISIT_DESCEND;
        /* When an implicit local variable is written to or targeted, it becomes
         * a regular, named local variable. This branch removes it from the list
         * of implicit parameters when that happens. */
        case PM_LOCAL_VARIABLE_READ_NODE:
        case PM_IT_LOCAL_VARIABLE_READ_NODE:
            pm_scratch_node_list_remove(&parser->current_scope->implicit_parameters, node);
            return PM_VISIT_SKIP;
        default:
            return PM_VISIT_DESCEND;
    }
}

/**
 * When we are about to destroy a set of nodes that could potentially be
 * referenced by one or more lists on the parser, then remove them from those
 * lists so we don't get a use-after-free.
 */
static void
pm_node_unreference(pm_parser_t *parser, const pm_node_t *node) {
    pm_visit_node(node, pm_node_unreference_each, parser);
}

/**
 * Convert the name of a method into the corresponding write method name. For
 * example, foo would be turned into foo=.
 */
static void
parse_write_name(pm_parser_t *parser, pm_constant_id_t *name_field) {
    // The method name needs to change. If we previously had
    // foo, we now need foo=. In this case we'll allocate a new
    // owned string, copy the previous method name in, and
    // append an =.
    pm_constant_t *constant = pm_constant_pool_id_to_constant(&parser->constant_pool, *name_field);
    size_t length = constant->length;
    uint8_t *name = PM_ARENA_ALLOC_ARRAY(parser->arena, uint8_t, length + 1);

    memcpy(name, constant->start, length);
    name[length] = '=';

    *name_field = pm_constant_pool_insert_owned(&parser->metadata_arena, &parser->constant_pool, name, length + 1);
}

/**
 * Certain expressions are not targetable, but in order to provide a better
 * experience we give a specific error message. In order to maintain as much
 * information in the tree as possible, we replace them with local variable
 * writes.
 */
static pm_node_t *
parse_unwriteable_target(pm_parser_t *parser, pm_node_t *target) {
    switch (PM_NODE_TYPE(target)) {
        case PM_SOURCE_ENCODING_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_ENCODING); break;
        case PM_FALSE_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_FALSE); break;
        case PM_SOURCE_FILE_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_FILE); break;
        case PM_SOURCE_LINE_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_LINE); break;
        case PM_NIL_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_NIL); break;
        case PM_SELF_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_SELF); break;
        case PM_TRUE_NODE: pm_parser_err_node(parser, target, PM_ERR_EXPRESSION_NOT_WRITABLE_TRUE); break;
        default: break;
    }

    pm_constant_id_t name = pm_parser_constant_id_raw(parser, parser->start + PM_NODE_START(target), parser->start + PM_NODE_END(target));
    pm_local_variable_target_node_t *result = pm_local_variable_target_node_create(parser, &target->location, name, 0);

    return UP(result);
}

/**
 * Convert the given node into a valid target node.
 *
 * @param multiple Whether or not this target is part of a larger set of
 *   targets. If it is, then the &. operator is not allowed.
 * @param splat Whether or not this target is a child of a splat target. If it
 *   is, then fewer patterns are allowed.
 */
static pm_node_t *
parse_target(pm_parser_t *parser, pm_node_t *target, bool multiple, bool splat_parent) {
    switch (PM_NODE_TYPE(target)) {
        case PM_ERROR_RECOVERY_NODE:
            return target;
        case PM_SOURCE_ENCODING_NODE:
        case PM_FALSE_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_SOURCE_LINE_NODE:
        case PM_NIL_NODE:
        case PM_SELF_NODE:
        case PM_TRUE_NODE: {
            // In these special cases, we have specific error messages and we
            // will replace them with local variable writes.
            return parse_unwriteable_target(parser, target);
        }
        case PM_CLASS_VARIABLE_READ_NODE:
            PRISM_ASSERT(sizeof(pm_class_variable_target_node_t) == sizeof(pm_class_variable_read_node_t));
            target->type = PM_CLASS_VARIABLE_TARGET_NODE;
            return target;
        case PM_CONSTANT_PATH_NODE:
            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, target, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            PRISM_ASSERT(sizeof(pm_constant_path_target_node_t) == sizeof(pm_constant_path_node_t));
            target->type = PM_CONSTANT_PATH_TARGET_NODE;

            return target;
        case PM_CONSTANT_READ_NODE:
            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, target, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            PRISM_ASSERT(sizeof(pm_constant_target_node_t) == sizeof(pm_constant_read_node_t));
            target->type = PM_CONSTANT_TARGET_NODE;

            return target;
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            pm_parser_err_node_content(parser, target, PM_ERR_WRITE_TARGET_READONLY);
            return UP(pm_error_recovery_node_create_unexpected(parser, target));
        case PM_GLOBAL_VARIABLE_READ_NODE:
            PRISM_ASSERT(sizeof(pm_global_variable_target_node_t) == sizeof(pm_global_variable_read_node_t));
            target->type = PM_GLOBAL_VARIABLE_TARGET_NODE;
            return target;
        case PM_LOCAL_VARIABLE_READ_NODE: {
            if (pm_token_is_numbered_parameter(parser, PM_NODE_START(target), PM_NODE_LENGTH(target))) {
                pm_parser_err_node_content(parser, target, PM_ERR_PARAMETER_NUMBERED_RESERVED);
                pm_node_unreference(parser, target);
            }

            const pm_local_variable_read_node_t *cast = (const pm_local_variable_read_node_t *) target;
            PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, cast->name) == (int) cast->depth);
            pm_locals_unread(parser, cast->name);

            PRISM_ASSERT(sizeof(pm_local_variable_target_node_t) == sizeof(pm_local_variable_read_node_t));
            target->type = PM_LOCAL_VARIABLE_TARGET_NODE;

            return target;
        }
        case PM_IT_LOCAL_VARIABLE_READ_NODE: {
            pm_constant_id_t name = pm_parser_local_add_constant(parser, "it", 2);
            pm_node_t *node = UP(pm_local_variable_target_node_create(parser, &target->location, name, 0));

            pm_node_unreference(parser, target);

            return node;
        }
        case PM_INSTANCE_VARIABLE_READ_NODE:
            PRISM_ASSERT(sizeof(pm_instance_variable_target_node_t) == sizeof(pm_instance_variable_read_node_t));
            target->type = PM_INSTANCE_VARIABLE_TARGET_NODE;
            return target;
        case PM_MULTI_TARGET_NODE:
            if (splat_parent) {
                // Multi target is not accepted in all positions. If this is one
                // of them, then we need to add an error.
                pm_parser_err_node(parser, target, PM_ERR_WRITE_TARGET_UNEXPECTED);
            }

            return target;
        case PM_SPLAT_NODE: {
            pm_splat_node_t *splat = (pm_splat_node_t *) target;

            if (splat->expression != NULL) {
                splat->expression = parse_target(parser, splat->expression, multiple, true);
            }

            return UP(splat);
        }
        case PM_CALL_NODE: {
            pm_call_node_t *call = (pm_call_node_t *) target;

            // If we have no arguments to the call node and we need this to be a
            // target then this is either a method call or a local variable
            // write.
            if (pm_call_node_writable_p(parser, call)) {
                if (call->receiver == NULL) {
                    // When we get here, we have a local variable write, because it
                    // was previously marked as a method call but now we have an =.
                    // This looks like:
                    //
                    //     foo = 1
                    //
                    // When it was parsed in the prefix position, foo was seen as a
                    // method call with no receiver and no arguments. Now we have an
                    // =, so we know it's a local variable write.
                    pm_location_t message_loc = call->message_loc;
                    pm_constant_id_t name = pm_parser_local_add_location(parser, &message_loc, 0);

                    return UP(pm_local_variable_target_node_create(parser, &message_loc, name, 0));
                }

                if (multiple && PM_NODE_FLAG_P(call, PM_CALL_NODE_FLAGS_SAFE_NAVIGATION)) {
                    pm_parser_err_node(parser, (const pm_node_t *) call, PM_ERR_UNEXPECTED_SAFE_NAVIGATION);
                }

                parse_write_name(parser, &call->name);
                return UP(pm_call_target_node_create(parser, call));
            }

            // If there is no call operator and the message is "[]" then this is
            // an aref expression, and we can transform it into an aset
            // expression.
            if (pm_call_node_index_target_p(call)) {
                return UP(pm_index_target_node_create(parser, call));
            }
        }
        PRISM_FALLTHROUGH
        default:
            /* Keep an invalid expression out of fields that require a target. */
            pm_parser_err_node(parser, target, PM_ERR_WRITE_TARGET_UNEXPECTED);
            return UP(pm_error_recovery_node_create_unexpected(parser, target));
    }
}

/* A statement target needs an assignment. Nested targets can also end at
 * a delimiter owned by the immediately enclosing target list or for loop. */
static void
parse_target_terminator(pm_parser_t *parser, pm_node_t *target, bool statement) {
    if (statement && match1(parser, PM_TOKEN_EQUAL)) return;

    switch (context_top(parser)->context) {
        case PM_CONTEXT_MULTI_TARGET:
            /* A grouped target can end a list or be followed by another item. */
            if (match5(parser, PM_TOKEN_COMMA, PM_TOKEN_PARENTHESIS_RIGHT, PM_TOKEN_NEWLINE, PM_TOKEN_EQUAL, PM_TOKEN_KEYWORD_IN)) return;
            break;
        case PM_CONTEXT_FOR_INDEX:
            if (match2(parser, PM_TOKEN_COMMA, PM_TOKEN_KEYWORD_IN)) return;
            break;
        case PM_CONTEXT_PARENS:
            if (statement) {
                accept1(parser, PM_TOKEN_NEWLINE);
                if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) return;
            }
            break;
        default:
            break;
    }

    pm_parser_err_node(parser, target, PM_ERR_WRITE_TARGET_UNEXPECTED);
}

/**
 * Potentially wrap a constant write node in a shareable constant node depending
 * on the current state.
 */
static pm_node_t *
parse_shareable_constant_write(pm_parser_t *parser, pm_node_t *write) {
    pm_shareable_constant_value_t shareable_constant = pm_parser_scope_shareable_constant_get(parser);

    if (shareable_constant != PM_SCOPE_SHAREABLE_CONSTANT_NONE) {
        return UP(pm_shareable_constant_node_create(parser, write, shareable_constant));
    }

    return write;
}

/**
 * Convert the given node into a valid write node.
 */
static pm_node_t *
parse_write(pm_parser_t *parser, pm_node_t *target, pm_token_t *operator, pm_node_t *value) {
    switch (PM_NODE_TYPE(target)) {
        case PM_ERROR_RECOVERY_NODE:
            return target;
        case PM_CLASS_VARIABLE_READ_NODE: {
            pm_class_variable_write_node_t *node = pm_class_variable_write_node_create(parser, (pm_class_variable_read_node_t *) target, operator, value);
            return UP(node);
        }
        case PM_CONSTANT_PATH_NODE: {
            pm_node_t *node = UP(pm_constant_path_write_node_create(parser, (pm_constant_path_node_t *) target, operator, value));

            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, node, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            return parse_shareable_constant_write(parser, node);
        }
        case PM_CONSTANT_READ_NODE: {
            pm_node_t *node = UP(pm_constant_write_node_create(parser, (pm_constant_read_node_t *) target, operator, value));

            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, node, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            return parse_shareable_constant_write(parser, node);
        }
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            pm_parser_err_node_content(parser, target, PM_ERR_WRITE_TARGET_READONLY);
            PRISM_FALLTHROUGH
        case PM_GLOBAL_VARIABLE_READ_NODE: {
            pm_global_variable_write_node_t *node = pm_global_variable_write_node_create(parser, target, operator, value);
            return UP(node);
        }
        case PM_LOCAL_VARIABLE_READ_NODE: {
            pm_local_variable_read_node_t *local_read = (pm_local_variable_read_node_t *) target;

            pm_location_t location = target->location;
            pm_constant_id_t name = local_read->name;
            uint32_t depth = local_read->depth;
            pm_scope_t *scope = pm_parser_scope_find(parser, depth);

            if (pm_token_is_numbered_parameter(parser, PM_NODE_START(target), PM_NODE_LENGTH(target))) {
                pm_diagnostic_id_t diag_id = (scope->parameters & PM_SCOPE_PARAMETERS_NUMBERED_FOUND) ? PM_ERR_EXPRESSION_NOT_WRITABLE_NUMBERED : PM_ERR_PARAMETER_NUMBERED_RESERVED;
                pm_parser_err_node_content(parser, target, diag_id);
                pm_node_unreference(parser, target);
            }

            PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, name) == (int) depth);
            pm_locals_unread(parser, name);

            return UP(pm_local_variable_write_node_create(parser, name, depth, value, &location, operator));
        }
        case PM_IT_LOCAL_VARIABLE_READ_NODE: {
            pm_constant_id_t name = pm_parser_local_add_constant(parser, "it", 2);
            pm_node_t *node = UP(pm_local_variable_write_node_create(parser, name, 0, value, &target->location, operator));

            pm_node_unreference(parser, target);

            return node;
        }
        case PM_INSTANCE_VARIABLE_READ_NODE: {
            pm_node_t *write_node = UP(pm_instance_variable_write_node_create(parser, (pm_instance_variable_read_node_t *) target, operator, value));
            return write_node;
        }
        case PM_MULTI_TARGET_NODE:
            return UP(pm_multi_write_node_create(parser, (pm_multi_target_node_t *) target, operator, value));
        case PM_SPLAT_NODE: {
            pm_splat_node_t *splat = (pm_splat_node_t *) target;

            if (splat->expression != NULL) {
                splat->expression = parse_write(parser, splat->expression, operator, value);
            }

            pm_multi_targets_t targets = { 0 };
            pm_multi_targets_append(parser, &targets, UP(splat));
            pm_multi_target_node_t *multi_target = pm_multi_target_node_create(parser, &targets, NULL, NULL);

            return UP(pm_multi_write_node_create(parser, multi_target, operator, value));
        }
        case PM_CALL_NODE: {
            pm_call_node_t *call = (pm_call_node_t *) target;

            // If we have no arguments to the call node and we need this to be a
            // target then this is either a method call or a local variable
            // write.
            if (pm_call_node_writable_p(parser, call)) {
                if (call->receiver == NULL) {
                    // When we get here, we have a local variable write, because it
                    // was previously marked as a method call but now we have an =.
                    // This looks like:
                    //
                    //     foo = 1
                    //
                    // When it was parsed in the prefix position, foo was seen as a
                    // method call with no receiver and no arguments. Now we have an
                    // =, so we know it's a local variable write.
                    pm_location_t message_loc = call->message_loc;

                    pm_refute_numbered_parameter_at(parser, message_loc);
                    pm_parser_local_add_location(parser, &message_loc, 0);

                    pm_constant_id_t constant_id = pm_parser_constant_id_raw(parser, parser->start + PM_LOCATION_START(&message_loc), parser->start + PM_LOCATION_END(&message_loc));
                    target = UP(pm_local_variable_write_node_create(parser, constant_id, 0, value, &message_loc, operator));

                    return target;
                }

                /* Turn an attribute read such as `foo.bar` into `foo.bar = value`. */
                pm_arguments_node_t *arguments = pm_arguments_node_single_create(parser, value);
                call->arguments = arguments;
                PM_NODE_LENGTH_SET_NODE(call, arguments);
                call->equal_loc = TOK2LOC(parser, operator);

                parse_write_name(parser, &call->name);
                pm_node_flag_set(UP(call), PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE | pm_implicit_array_write_flags(value, PM_CALL_NODE_FLAGS_IMPLICIT_ARRAY));

                return UP(call);
            }

            // If there is no call operator and the message is "[]" then this is
            // an aref expression, and we can transform it into an aset
            // expression.
            if (pm_call_node_index_target_p(call)) {
                call->arguments = pm_arguments_node_extend(parser, call->arguments, value);
                PM_NODE_LENGTH_SET_NODE(target, value);

                // Replace the name with "[]=".
                call->name = pm_parser_constant_id_constant(parser, "[]=", 3);
                call->equal_loc = TOK2LOC(parser, operator);

                // Ensure that the arguments for []= don't contain keywords
                pm_index_arguments_check(parser, call->arguments, call->block);
                pm_node_flag_set(UP(call), PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE | pm_implicit_array_write_flags(value, PM_CALL_NODE_FLAGS_IMPLICIT_ARRAY));

                return target;
            }

            // If there are arguments on the call node, then it can't be a
            // method call ending with = or a local variable write, so it must
            // be a syntax error. In this case we'll fall through to our default
            // handling. We need to free the value that we parsed because there
            // is no way for us to attach it to the tree at this point.
            //
            // Since it is possible for the value to contain an implicit
            // parameter somewhere in its subtree, we need to walk it and remove
            // any implicit parameters from the list of implicit parameters for
            // the current scope.
            pm_node_unreference(parser, value);
        }
        PRISM_FALLTHROUGH
        default:
            // In this case we have a node that we don't know how to convert into a
            // target. We need to treat it as an error. For now, we'll mark it as an
            // error and just skip right past it.
            pm_parser_err_token(parser, operator, PM_ERR_WRITE_TARGET_UNEXPECTED);
            return target;
    }
}

/**
 * Certain expressions are not writable, but in order to provide a better
 * experience we give a specific error message. In order to maintain as much
 * information in the tree as possible, we replace them with local variable
 * writes.
 */
static pm_node_t *
parse_unwriteable_write(pm_parser_t *parser, pm_node_t *target, const pm_token_t *equals, pm_node_t *value) {
    switch (PM_NODE_TYPE(target)) {
        case PM_SOURCE_ENCODING_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_ENCODING); break;
        case PM_FALSE_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_FALSE); break;
        case PM_SOURCE_FILE_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_FILE); break;
        case PM_SOURCE_LINE_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_LINE); break;
        case PM_NIL_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_NIL); break;
        case PM_SELF_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_SELF); break;
        case PM_TRUE_NODE: pm_parser_err_token(parser, equals, PM_ERR_EXPRESSION_NOT_WRITABLE_TRUE); break;
        default: break;
    }

    const uint8_t *start = parser->start + PM_NODE_START(target);
    const uint8_t *end = start + PM_NODE_LENGTH(target);

    pm_constant_id_t name = pm_parser_constant_id_raw(parser, start, end);
    int depth = pm_parser_local_depth_constant_id(parser, name);

    if (depth == -1) {
        pm_parser_local_add(parser, name, start, end, 1);
        depth = 0;
    }

    return UP(pm_local_variable_write_node_create(parser, name, (uint32_t) depth, value, &target->location, equals));
}

/**
 * Parse a list of targets for assignment. This is used in the case of a for
 * loop or a multi-assignment. For example, in the following code:
 *
 *     for foo, bar in baz
 *         ^^^^^^^^
 *
 * The targets are `foo` and `bar`. A multi-target node can also contain
 * just a rest target, as in `for *foo in baz`.
 */
static pm_node_t *
parse_targets(pm_parser_t *parser, pm_node_t *first_target, pm_binding_power_t binding_power, uint16_t depth) {
    bool has_rest = PM_NODE_TYPE_P(first_target, PM_SPLAT_NODE);

    pm_multi_targets_t targets = { 0 };
    pm_multi_targets_append(parser, &targets, parse_target(parser, first_target, true, false));

    while (accept1(parser, PM_TOKEN_COMMA)) {
        if (accept1(parser, PM_TOKEN_USTAR)) {
            // Here we have a splat operator. It can have a name or be
            // anonymous. It can be the final target or be in the middle if
            // there haven't been any others yet.
            if (has_rest) {
                pm_parser_err_previous(parser, PM_ERR_MULTI_ASSIGN_MULTI_SPLATS);
            }

            pm_token_t star_operator = parser->previous;
            pm_node_t *name = NULL;

            if (token_begins_expression_p(parser->current.type)) {
                name = parse_expression(parser, binding_power, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_STAR, (uint16_t) (depth + 1)).node;
                name = parse_target(parser, name, true, true);
            }

            pm_node_t *splat = UP(pm_splat_node_create(parser, &star_operator, name));
            pm_multi_targets_append(parser, &targets, splat);
            has_rest = true;
        } else if (match1(parser, PM_TOKEN_PARENTHESIS_LEFT_GROUPING)) {
            context_push(parser, PM_CONTEXT_MULTI_TARGET);
            pm_node_t *target = parse_expression(parser, binding_power, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_COMMA, (uint16_t) (depth + 1)).node;
            target = parse_target(parser, target, true, false);

            pm_multi_targets_append(parser, &targets, target);
            context_pop(parser);
        } else if (token_begins_expression_p(parser->current.type)) {
            pm_node_t *target = parse_expression(parser, binding_power, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_COMMA, (uint16_t) (depth + 1)).node;
            target = parse_target(parser, target, true, false);

            pm_multi_targets_append(parser, &targets, target);
        } else if (!match1(parser, PM_TOKEN_EOF)) {
            // If we get here, then we have a trailing , in a multi target node.
            // We'll add an implicit rest node to represent this.
            pm_node_t *rest = UP(pm_implicit_rest_node_create(parser, &parser->previous));
            pm_multi_targets_append(parser, &targets, rest);
            break;
        }
    }

    return UP(pm_multi_target_node_create(parser, &targets, NULL, NULL));
}

/**
 * Parse a list of targets and validate that it is in a valid position for
 * assignment.
 */
static pm_node_t *
parse_targets_validate(pm_parser_t *parser, pm_node_t *first_target, pm_binding_power_t binding_power, uint16_t depth) {
    pm_node_t *result = parse_targets(parser, first_target, binding_power, depth);

    parse_target_terminator(parser, result, true);
    return result;
}

/* Consume optional terminators before a statement list and record whether
 * they include a leading empty statement. */
static pm_node_flags_t
parse_statements_leading_terminators(pm_parser_t *parser) {
    pm_node_flags_t flags = 0;
    while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
        if (parser->previous.type == PM_TOKEN_SEMICOLON) flags = PM_STATEMENTS_FLAGS_LEADING_SEMICOLON;
    }
    return flags;
}

/**
 * When we hit an expression that could contain block exits, we need to stash
 * the previous set and create a new one.
 */
static pm_scratch_node_list_t *
push_block_exits(pm_parser_t *parser, pm_scratch_node_list_t *current_block_exits) {
    pm_scratch_node_list_t *previous_block_exits = parser->current_block_exits;
    parser->current_block_exits = current_block_exits;
    return previous_block_exits;
}

/**
 * If we did not match a trailing while/until and this was the last chance to do
 * so, then all of the block exits in the list are invalid and we need to add an
 * error for each of them.
 */
static void
flush_block_exits(pm_parser_t *parser, pm_scratch_node_list_t *previous_block_exits) {
    pm_node_t *block_exit;
    PM_NODE_LIST_FOREACH(parser->current_block_exits, index, block_exit) {
        pm_location_t keyword_loc;
        switch (PM_NODE_TYPE(block_exit)) {
            case PM_BREAK_NODE: keyword_loc = ((const pm_break_node_t *) block_exit)->keyword_loc; break;
            case PM_NEXT_NODE: keyword_loc = ((const pm_next_node_t *) block_exit)->keyword_loc; break;
            case PM_REDO_NODE: keyword_loc = block_exit->location; break;
            default: PRISM_ASSERT(false && "unreachable"); continue;
        }

        pm_diagnostic_list_append_slice(
            &parser->metadata_arena,
            &parser->error_list,
            PM_NODE_START(block_exit),
            PM_NODE_LENGTH(block_exit),
            PM_ERR_INVALID_BLOCK_EXIT,
            (pm_string_t) { .source = parser->start + keyword_loc.start, .length = keyword_loc.length }
        );
    }

    parser->current_block_exits = previous_block_exits;
}

/* Carry pending jumps into the enclosing expression. Only the parser that
 * consumes a loop modifier can tell which statement it applies to. */
static void
pop_block_exits(pm_parser_t *parser, pm_scratch_node_list_t *previous_block_exits) {
    pm_scratch_node_list_concat(&parser->scratch_arena, previous_block_exits, parser->current_block_exits);
    parser->current_block_exits = previous_block_exits;
}

static pm_node_t *
parse_preexe(pm_parser_t *parser, bool statement_list, uint16_t depth) {
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    pm_context_t context = context_top(parser)->context;
    if (context != PM_CONTEXT_MAIN && context != PM_CONTEXT_PREEXE) {
        pm_parser_err_current(parser, PM_ERR_BEGIN_UPCASE_TOPLEVEL);
    } else if (!statement_list) {
        pm_parser_err_current(parser, PM_ERR_STATEMENT_PREEXE_BEGIN);
    }

    pm_token_t keyword = parser->current;
    parser_lex(parser);

    expect1(parser, PM_TOKEN_BRACE_LEFT, PM_ERR_BEGIN_UPCASE_BRACE);
    pm_token_t opening = parser->previous;
    pm_statements_node_t *statements = parse_statements(parser, PM_CONTEXT_PREEXE, (uint16_t) (depth + 1));

    expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_BEGIN_UPCASE_TERM, &opening);

    flush_block_exits(parser, previous_block_exits);
    pm_node_t *node = UP(pm_pre_execution_node_create(parser, &keyword, &opening, statements, &parser->previous));
    return statement_list ? node : UP(pm_error_recovery_node_create_unexpected(parser, node));
}

/* A loop modifier can claim every pending exit in this statement. Keep exits
 * from preceding statements separate, including those in heredoc bodies
 * that appear later in the source. */
static PRISM_INLINE pm_node_t *
parse_statement(pm_parser_t *parser, uint16_t depth) {
    /* BEGIN belongs to a statement list and has its own scope for block exits. */
    if (match1(parser, PM_TOKEN_KEYWORD_BEGIN_UPCASE)) {
        if (PRISM_UNLIKELY(depth >= PRISM_DEPTH_MAXIMUM || pm_parser_stack_exhausted(parser))) {
            return parse_resource_recovery(parser, depth);
        }
        return parse_preexe(parser, true, depth);
    }

    pm_scratch_node_list_t *outer = parser->current_block_exits;
    pm_scratch_node_list_t exits = { 0 };
    bool has_previous_exits = outer->size != 0;
    if (PRISM_UNLIKELY(has_previous_exits)) parser->current_block_exits = &exits;

    pm_node_t *statement = parse_expression(parser, PM_BINDING_POWER_STATEMENT, PM_PARSE_ACCEPTS_COMMAND_CALL | PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_CANNOT_PARSE_EXPRESSION, depth).node;

    if (PRISM_UNLIKELY(has_previous_exits)) {
        pm_scratch_node_list_concat(&parser->scratch_arena, outer, &exits);
        parser->current_block_exits = outer;
    }

    return statement;
}

/**
 * Parse a list of statements separated by newlines or semicolons.
 */
static pm_statements_node_t *
parse_statements(pm_parser_t *parser, pm_context_t context, uint16_t depth) {
    pm_statements_t body = { .flags = parse_statements_leading_terminators(parser) };

    // If we have a terminator, then we can just return NULL.
    if (context_terminator(context, &parser->current)) return NULL;

    // At this point we know we have at least one statement, and that it
    // immediately follows the current token.
    context_push(parser, context);

    while (true) {
        pm_node_t *node = parse_statement(parser, (uint16_t) (depth + 1));
        pm_statements_body_append(parser, &body, node, true);

        // If we're recovering from a syntax error, then we need to stop parsing
        // the statements now.
        if (parser->recovering) {
            // If this is the level of context where the recovery has happened,
            // then we can mark the parser as done recovering.
            if (context_terminator(context, &parser->current)) parser->recovering = false;
            break;
        }

        // If we have a terminator, then we will parse all consecutive
        // terminators and then continue parsing the statements list.
        if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
            // If we have a terminator, then we will continue parsing the
            // statements list.
            while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON));
            if (context_terminator(context, &parser->current)) break;

            // Now we can continue parsing the list of statements.
            continue;
        }

        // At this point we have a list of statements that are not terminated by
        // a newline or semicolon. At this point we need to check if we're at
        // the end of the statements list. If we are, then we should break out
        // of the loop.
        if (context_terminator(context, &parser->current)) break;

        // At this point, we have a syntax error, because the statement was not
        // terminated by a newline or semicolon, and we're not at the end of the
        // statements list. Ideally we should scan forward to determine if we
        // should insert a missing terminator or break out of parsing the
        // statements list at this point.
        //
        // We don't have that yet, so instead we'll do a more naive approach. If
        // we were unable to parse an expression, then we will skip past this
        // token and continue parsing the statements list. Otherwise we'll add
        // an error and continue parsing the statements list.
        if (PM_NODE_TYPE_P(node, PM_ERROR_RECOVERY_NODE)) {
            parse_discard_token(parser, depth);

            // If we are at the end of the file, then we need to stop parsing
            // the statements entirely at this point. Mark the parser as
            // recovering, as we know that EOF closes the top-level context, and
            // then break out of the loop.
            if (match1(parser, PM_TOKEN_EOF)) {
                parser->recovering = true;
                break;
            }

            while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON));
            if (context_terminator(context, &parser->current)) break;
        } else if (!accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_EOF)) {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->current.type);
            parser->previous.start = parser->previous.end;
            parser->previous.type = 0;
        }
    }

    context_pop(parser);

    bool last_value = true;
    if (context == PM_CONTEXT_ENSURE) {
        pm_context_t owner = context_top(parser)->context;
        last_value = owner != PM_CONTEXT_BEGIN && owner != PM_CONTEXT_DEF;
    }

    pm_statements_node_t *statements = pm_statements_node_create(parser, &body);
    pm_void_statements_check(parser, statements, last_value);

    return statements;
}

/**
 * Append the warning for a hash key that is overwritten by a later occurrence.
 */
static void
pm_hash_key_duplicated_warn(pm_parser_t *parser, const pm_node_t *duplicated, const pm_node_t *node) {
    pm_buffer_t buffer = { 0 };
    pm_static_literal_inspect(&buffer, parser, duplicated);

    pm_diagnostic_list_append_slice_line(
        &parser->metadata_arena,
        &parser->warning_list,
        duplicated->location.start,
        duplicated->location.length,
        PM_WARN_DUPLICATED_HASH_KEY,
        pm_diagnostic_slice(pm_buffer_value(&buffer), pm_buffer_length(&buffer)),
        pm_line_offset_list_line(&parser->line_offsets, PM_NODE_START(node), parser->start_line)
    );

    pm_buffer_cleanup(&buffer);
}

/**
 * Add a node to a set of static literals that holds a set of hash keys. If the
 * node is a duplicate, then add an appropriate warning.
 */
static void
pm_hash_key_static_literals_add(pm_parser_t *parser, pm_static_literals_t *literals, pm_node_t *node) {
    const pm_node_t *duplicated = pm_static_literals_add(parser, literals, node, true);

    if (duplicated != NULL) {
        pm_hash_key_duplicated_warn(parser, duplicated, node);
    }
}

/**
 * Add the keys of a hash literal splatted directly into another hash with **
 * to the outer hash's set of keys, as if they were written in place. A key
 * whose previous occurrence starts at or past boundary (the start of the
 * splatted hash) is still replaced but not warned about again: that pair was
 * already warned about when the splatted hash was parsed.
 */
static void
pm_hash_key_static_literals_merge(pm_parser_t *parser, pm_static_literals_t *literals, const pm_hash_node_t *hash, uint32_t boundary) {
    const pm_node_list_t *elements = &hash->elements;

    for (size_t index = 0; index < elements->size; index++) {
        pm_node_t *element = elements->nodes[index];

        switch (PM_NODE_TYPE(element)) {
            case PM_ASSOC_NODE: {
                pm_node_t *key = ((pm_assoc_node_t *) element)->key;
                const pm_node_t *duplicated = pm_static_literals_add(parser, literals, key, true);

                if (duplicated != NULL && PM_NODE_START(duplicated) < boundary) {
                    pm_hash_key_duplicated_warn(parser, duplicated, key);
                }

                break;
            }
            case PM_ASSOC_SPLAT_NODE: {
                const pm_node_t *value = ((pm_assoc_splat_node_t *) element)->value;

                if (value != NULL && PM_NODE_TYPE_P(value, PM_HASH_NODE)) {
                    pm_hash_key_static_literals_merge(parser, literals, (const pm_hash_node_t *) value, boundary);
                }

                break;
            }
            default:
                break;
        }
    }
}

/**
 * Add a node to a set of static literals that holds a set of hash keys. If the
 * node is a duplicate, then add an appropriate warning.
 */
static void
pm_when_clause_static_literals_add(pm_parser_t *parser, pm_static_literals_t *literals, pm_node_t *node) {
    pm_node_t *previous;

    if ((previous = pm_static_literals_add(parser, literals, node, false)) != NULL) {
        pm_diagnostic_list_append_line_line(
            &parser->metadata_arena,
            &parser->warning_list,
            PM_NODE_START(node),
            PM_NODE_LENGTH(node),
            PM_WARN_DUPLICATED_WHEN_CLAUSE,
            pm_line_offset_list_line(&parser->line_offsets, PM_NODE_START(node), parser->start_line),
            pm_line_offset_list_line(&parser->line_offsets, PM_NODE_START(previous), parser->start_line)
        );
    }
}

/**
 * Parse all of the elements of a hash, appending them to the given open list.
 * Return true if a double splat was found.
 */
static bool
parse_assocs(pm_parser_t *parser, pm_static_literals_t *literals, pm_hash_elements_t *elements, uint16_t depth) {
    bool contains_keyword_splat = false;

    while (true) {
        pm_node_t *element;

        switch (parser->current.type) {
            case PM_TOKEN_USTAR_STAR: {
                parser_lex(parser);
                pm_token_t operator = parser->previous;
                pm_node_t *value = NULL;

                if (token_begins_expression_p(parser->current.type)) {
                    value = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_SPLAT_HASH, (uint16_t) (depth + 1));

                    /* If the splatted value is itself a hash literal, its keys
                     * become part of this hash for the duplicate key warning. */
                    if (value != NULL && PM_NODE_TYPE_P(value, PM_HASH_NODE)) {
                        pm_hash_key_static_literals_merge(parser, literals, (const pm_hash_node_t *) value, PM_NODE_START(value));
                    }
                } else {
                    pm_parser_scope_forwarding_keywords_check(parser, &operator);
                }

                element = UP(pm_assoc_splat_node_create(parser, value, &operator));
                contains_keyword_splat = true;
                break;
            }
            case PM_TOKEN_LABEL: {
                pm_token_t label = parser->current;
                parser_lex(parser);

                pm_node_t *key = UP(pm_symbol_node_label_create(parser, &label));
                pm_hash_key_static_literals_add(parser, literals, key);

                pm_node_t *value = NULL;

                if (token_begins_expression_p(parser->current.type)) {
                    value = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_HASH_EXPRESSION_AFTER_LABEL, (uint16_t) (depth + 1));
                } else {
                    pm_token_t identifier = { .type = PM_TOKEN_IDENTIFIER, .start = label.start, .end = label.end - 1 };
                    bool constant = pm_encoding_isupper_char(parser->encoding, identifier.start, identifier.end - identifier.start, parser->version);
                    bool invalid = identifier.end[-1] == '!' || identifier.end[-1] == '?';

                    if (invalid) {
                        pm_parser_err_token_content(parser, &identifier, constant ? PM_ERR_INVALID_CONSTANT_READ : PM_ERR_INVALID_LOCAL_VARIABLE_READ);
                    }

                    if (constant) {
                        identifier.type = PM_TOKEN_CONSTANT;
                        value = UP(pm_constant_read_node_create(parser, &identifier));
                    } else {
                        value = invalid ? NULL : parse_variable(parser, &identifier);
                        if (value == NULL) {
                            value = UP(pm_call_node_variable_call_create(parser, &identifier));
                            if (!invalid) pm_node_flag_set(value, PM_CALL_NODE_FLAGS_VARIABLE_CALL);
                        }
                    }

                    value->location.length++;
                    value = UP(pm_implicit_node_create(parser, value));
                }

                element = UP(pm_assoc_node_create(parser, key, NULL, value));
                break;
            }
            default: {
                pm_node_t *key = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_LABEL, PM_ERR_HASH_KEY, (uint16_t) (depth + 1));

                pm_hash_key_static_literals_add(parser, literals, key);

                pm_token_t operator = { 0 };
                if (PM_NODE_TYPE_P(key, PM_PARENTHESES_NODE) && (parser->start + key->location.start + key->location.length) == parser->current.start && accept1(parser, PM_TOKEN_COLON)) {
                    // Computed hash key (expr): — no => needed
                } else if (!pm_symbol_node_label_p(parser, key)) {
                    expect1(parser, PM_TOKEN_EQUAL_GREATER, PM_ERR_HASH_ROCKET);
                    operator = parser->previous;
                }

                pm_node_t *value = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_HASH_VALUE, (uint16_t) (depth + 1));
                element = UP(pm_assoc_node_create(parser, key, NTOK2PTR(operator), value));
                break;
            }
        }

        pm_hash_elements_append(parser, elements, element);

        // If there's no comma after the element, then we're done.
        if (!accept1(parser, PM_TOKEN_COMMA)) break;

        // If the next element starts with a label or a **, then we know we have
        // another element in the hash, so we'll continue parsing.
        if (match2(parser, PM_TOKEN_USTAR_STAR, PM_TOKEN_LABEL)) continue;

        // Otherwise we need to check if the subsequent token begins an expression.
        // If it does, then we'll continue parsing.
        if (token_begins_expression_p(parser->current.type)) continue;

        // Otherwise by default we will exit out of this loop.
        break;
    }

    return contains_keyword_splat;
}

static PRISM_INLINE bool
argument_allowed_for_bare_hash(pm_parser_t *parser, pm_node_t *argument) {
    if (pm_symbol_node_label_p(parser, argument)) {
        return true;
    }

    switch (PM_NODE_TYPE(argument)) {
        case PM_CALL_NODE: {
            pm_call_node_t *cast = (pm_call_node_t *) argument;
            if (cast->opening_loc.length == 0 && cast->arguments != NULL) {
                if (PM_NODE_FLAG_P(cast->arguments, PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORDS | PM_ARGUMENTS_NODE_FLAGS_CONTAINS_SPLAT)) {
                    return false;
                }
                if (cast->block != NULL) {
                    return false;
                }
            }
            break;
        }
        default: break;
    }
    return accept1(parser, PM_TOKEN_EQUAL_GREATER);
}

/**
 * Append an argument to a list of arguments.
 */
static PRISM_INLINE void
parse_arguments_append(pm_parser_t *parser, pm_arguments_t *arguments, pm_node_t *argument) {
    if (arguments->list.size == 0) {
        arguments->list_loc.start = PM_NODE_START(argument);
    }

    if (PM_LOCATION_END(&arguments->list_loc) < PM_NODE_END(argument)) {
        arguments->list_loc.length = PM_NODE_END(argument) - arguments->list_loc.start;
    }

    pm_arguments_flags_update(&arguments->list_flags, argument);
    pm_node_list_open_append(&parser->node_chunks, &arguments->list, argument);
}

/**
 * Determine if a given call node looks like a "command", which means it has
 * arguments but does not have parentheses.
 */
static PRISM_INLINE bool
pm_call_node_command_p(const pm_call_node_t *node) {
    return (
        (node->opening_loc.length == 0) &&
        (node->block == NULL || PM_NODE_TYPE_P(node->block, PM_BLOCK_ARGUMENT_NODE)) &&
        (node->arguments != NULL || node->block != NULL)
    );
}

/**
 * Returns true if the given node is a command-style call (a method call without
 * parentheses that has arguments), excluding operator calls (e.g., a + b) which
 * satisfy the same structural criteria but are not commands.
 */
static bool
pm_command_call_value_p(const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        /* A jump with call_args can be the command body of an endless def. */
        case PM_RETURN_NODE:
            return ((const pm_return_node_t *) node)->arguments != NULL;
        case PM_BREAK_NODE:
            return ((const pm_break_node_t *) node)->arguments != NULL;
        case PM_NEXT_NODE:
            return ((const pm_next_node_t *) node)->arguments != NULL;
        case PM_CALL_NODE: {
            const pm_call_node_t *call = (const pm_call_node_t *) node;

            /* Command-style calls (e.g., foo bar, obj.foo bar). Attribute
             * writes (e.g., a.b = 1) are not commands. */
            if (pm_call_node_command_p(call) && !PM_NODE_FLAG_P(node, PM_CALL_NODE_FLAGS_ATTRIBUTE_WRITE) && (call->receiver == NULL || call->call_operator_loc.length > 0)) {
                return true;
            }

            /* A `!` or `not` prefix wrapping a command call (e.g., `!foo bar`,
             * `not foo bar`) is also a command-call value. */
            if (call->receiver != NULL && call->arguments == NULL && call->opening_loc.length == 0 && call->call_operator_loc.length == 0) {
                return pm_command_call_value_p(call->receiver);
            }

            return false;
        }
        case PM_SUPER_NODE: {
            /* A command-style super (no parens). A super carrying a do-block is
             * a block call which permits chaining. */
            const pm_super_node_t *cast = (const pm_super_node_t *) node;
            return cast->lparen_loc.length == 0 &&
                   (cast->arguments != NULL || cast->block != NULL) &&
                   !(cast->block != NULL && PM_NODE_TYPE_P(cast->block, PM_BLOCK_NODE));
        }
        case PM_YIELD_NODE: {
            const pm_yield_node_t *cast = (const pm_yield_node_t *) node;
            return cast->lparen_loc.length == 0 && cast->arguments != NULL;
        }
        case PM_RESCUE_MODIFIER_NODE:
            return pm_command_call_value_p(((const pm_rescue_modifier_node_t *) node)->expression);
        default:
            return false;
    }
}

/**
 * A command must be the sole argument or the entire RHS of a write. Most
 * commands consume a comma in their own arguments. Brace commands, block
 * calls, nested command assignments and endless methods can finish before it.
 */
static bool
pm_command_before_comma_p(enum pm_reduction_kind kind) {
    switch (kind) {
        case PM_REDUCTION_BRACE_COMMAND:
        case PM_REDUCTION_BLOCK_CALL:
        case PM_REDUCTION_COMMAND_ASSIGNMENT:
            return true;
        default:
            return false;
    }
}

/**
 * Required parameters on method, block, and lambda declarations can be
 * destructured using parentheses. This looks like:
 *
 *     def foo((bar, baz))
 *     end
 *
 *
 * Destructuring can be nested, and splats are allowed to group arguments.
 */
static pm_node_t *
parse_required_destructured_parameter(pm_parser_t *parser, uint16_t depth) {
    if (PRISM_UNLIKELY(depth >= PRISM_DEPTH_MAXIMUM || pm_parser_stack_exhausted(parser))) {
        return parse_resource_recovery(parser, depth);
    }

    expect1(parser, PM_TOKEN_PARENTHESIS_LEFT_GROUPING, PM_ERR_EXPECT_LPAREN_REQ_PARAMETER);

    pm_token_t lparen = parser->previous;
    pm_multi_targets_t targets = { 0 };

    do {
        pm_node_t *param;

        // If we get here then we have a trailing comma, which isn't allowed in
        // the grammar. In other places, multi targets _do_ allow trailing
        // commas, so here we'll assume this is a mistake of the user not
        // knowing it's not allowed here.
        if ((targets.rest == NULL ? targets.nodes.size : targets.rest_index) > 0 && match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
            param = UP(pm_implicit_rest_node_create(parser, &parser->previous));
            pm_multi_targets_append(parser, &targets, param);
            pm_parser_err_current(parser, PM_ERR_PARAMETER_WILD_LOOSE_COMMA);
            break;
        }

        if (match1(parser, PM_TOKEN_PARENTHESIS_LEFT_GROUPING)) {
            param = parse_required_destructured_parameter(parser, (uint16_t) (depth + 1));
        } else if (accept1(parser, PM_TOKEN_USTAR)) {
            pm_token_t star = parser->previous;
            pm_node_t *value = NULL;

            if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
                pm_token_t name = parser->previous;
                value = UP(pm_required_parameter_node_create(parser, &name));
                if (pm_parser_parameter_name_check(parser, &name)) {
                    pm_node_flag_set_repeated_parameter(value);
                }
                pm_parser_local_add_token(parser, &name, 1);
            }

            param = UP(pm_splat_node_create(parser, &star, value));
        } else {
            expect1(parser, PM_TOKEN_IDENTIFIER, PM_ERR_EXPECT_IDENT_REQ_PARAMETER);
            pm_token_t name = parser->previous;

            param = UP(pm_required_parameter_node_create(parser, &name));
            if (pm_parser_parameter_name_check(parser, &name)) {
                pm_node_flag_set_repeated_parameter(param);
            }
            pm_parser_local_add_token(parser, &name, 1);
        }

        pm_multi_targets_append(parser, &targets, param);
    } while (accept1(parser, PM_TOKEN_COMMA));

    accept1(parser, PM_TOKEN_NEWLINE);
    expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN_REQ_PARAMETER);

    return UP(pm_multi_target_node_create(parser, &targets, &lparen, &parser->previous));
}

/**
 * This represents the different order states we can be in when parsing
 * method parameters.
 */
typedef enum {
    PM_PARAMETERS_NO_CHANGE = 0, // Extra state for tokens that should not change the state
    PM_PARAMETERS_ORDER_NOTHING_AFTER = 1,
    PM_PARAMETERS_ORDER_KEYWORDS_REST,
    PM_PARAMETERS_ORDER_KEYWORDS,
    PM_PARAMETERS_ORDER_REST,
    PM_PARAMETERS_ORDER_AFTER_OPTIONAL,
    PM_PARAMETERS_ORDER_OPTIONAL,
    PM_PARAMETERS_ORDER_NAMED,
    PM_PARAMETERS_ORDER_NONE,
} pm_parameters_order_t;

/**
 * This matches parameters tokens with parameters state.
 */
static pm_parameters_order_t parameters_ordering[PM_TOKEN_MAXIMUM] = {
    [0] = PM_PARAMETERS_NO_CHANGE,
    [PM_TOKEN_UAMPERSAND] = PM_PARAMETERS_ORDER_NOTHING_AFTER,
    [PM_TOKEN_AMPERSAND] = PM_PARAMETERS_ORDER_NOTHING_AFTER,
    [PM_TOKEN_UDOT_DOT_DOT] = PM_PARAMETERS_ORDER_NOTHING_AFTER,
    [PM_TOKEN_IDENTIFIER] = PM_PARAMETERS_ORDER_NAMED,
    [PM_TOKEN_PARENTHESIS_LEFT_GROUPING] = PM_PARAMETERS_ORDER_NAMED,
    [PM_TOKEN_EQUAL] = PM_PARAMETERS_ORDER_OPTIONAL,
    [PM_TOKEN_LABEL] = PM_PARAMETERS_ORDER_KEYWORDS,
    [PM_TOKEN_USTAR] = PM_PARAMETERS_ORDER_REST,
    [PM_TOKEN_STAR] = PM_PARAMETERS_ORDER_REST,
    [PM_TOKEN_USTAR_STAR] = PM_PARAMETERS_ORDER_KEYWORDS_REST,
    [PM_TOKEN_STAR_STAR] = PM_PARAMETERS_ORDER_KEYWORDS_REST
};

/**
 * Check if current parameter follows valid parameters ordering. If not it adds
 * an error to the list without stopping the parsing, otherwise sets the
 * parameters state to the one corresponding to the current parameter.
 *
 * It returns true if it was successful, and false otherwise.
 */
static bool
update_parameter_state(pm_parser_t *parser, pm_token_t *token, pm_parameters_order_t *current) {
    pm_parameters_order_t state = parameters_ordering[token->type];
    if (state == PM_PARAMETERS_NO_CHANGE) return true;

    /* Required positional parameters after an optional or rest parameter are
     * posts. Remember whether there was a rest parameter for a later `...`. */
    if (*current == PM_PARAMETERS_ORDER_OPTIONAL && state == PM_PARAMETERS_ORDER_NAMED) {
        *current = PM_PARAMETERS_ORDER_AFTER_OPTIONAL;
        return true;
    }

    if (*current == PM_PARAMETERS_ORDER_AFTER_OPTIONAL || *current == PM_PARAMETERS_ORDER_REST) {
        if (state == PM_PARAMETERS_ORDER_NAMED) return true;
        if (state == PM_PARAMETERS_ORDER_REST) {
            pm_parser_err_token(parser, token, PM_ERR_PARAMETER_STAR);
            return false;
        }
    }

    if (token->type == PM_TOKEN_UDOT_DOT_DOT && (*current >= PM_PARAMETERS_ORDER_KEYWORDS_REST && *current <= PM_PARAMETERS_ORDER_REST)) {
        pm_parser_err_token(parser, token, *current == PM_PARAMETERS_ORDER_REST ? PM_ERR_PARAMETER_FORWARDING_AFTER_REST : PM_ERR_PARAMETER_ORDER);
        return false;
    } else if (*current == PM_PARAMETERS_ORDER_NOTHING_AFTER || state > *current) {
        // We know what transition we failed on, so we can provide a better error here.
        pm_parser_err_token(parser, token, PM_ERR_PARAMETER_ORDER);
        return false;
    }

    if (state < *current) *current = state;
    return true;
}

static PRISM_INLINE void
parse_parameters_handle_trailing_comma(
    pm_parser_t *parser,
    pm_parameters_t *params,
    pm_parameters_order_t order,
    bool in_block,
    bool allows_trailing_comma
) {
    if (!allows_trailing_comma) {
        pm_parser_err_previous(parser, PM_ERR_PARAMETER_WILD_LOOSE_COMMA);
        return;
    }

    if (in_block) {
        if (order >= PM_PARAMETERS_ORDER_NAMED) {
            // foo do |bar,|; end
            pm_node_t *param = UP(pm_implicit_rest_node_create(parser, &parser->previous));

            if (params->rest == NULL) {
                pm_parameters_rest_set(params, param);
            } else {
                pm_parser_err_node(parser, UP(param), PM_ERR_PARAMETER_SPLAT_MULTI);
                pm_parameters_posts_append(parser, params, UP(param));
            }
        } else {
            // foo do |*bar,|; end
            pm_parser_err_previous(parser, PM_ERR_PARAMETER_WILD_LOOSE_COMMA);
        }
    } else {
        /* Ruby 4.1 allows a trailing comma in a method's f_args, except
         * after a block or forwarding parameter. https://bugs.ruby-lang.org/issues/19107 */
        if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1 || order == PM_PARAMETERS_ORDER_NOTHING_AFTER) {
            pm_parser_err_previous(parser, PM_ERR_PARAMETER_WILD_LOOSE_COMMA);
        }
    }
}

/**
 * Parse a list of parameters on a method definition.
 */
static pm_parameters_node_t *
parse_parameters(
    pm_parser_t *parser,
    pm_binding_power_t binding_power,
    bool uses_parentheses,
    bool allows_trailing_comma,
    bool allows_forwarding_parameters,
    bool accepts_blocks_in_defaults,
    bool in_block,
    pm_diagnostic_id_t diag_id_forwarding,
    uint16_t depth
) {
    pm_do_loop_stack_push(parser, false);

    pm_parameters_t params = { 0 };
    pm_parameters_order_t order = PM_PARAMETERS_ORDER_NONE;

    while (true) {
        bool parsing = true;

        switch (parser->current.type) {
            case PM_TOKEN_PARENTHESIS_LEFT_GROUPING: {
                update_parameter_state(parser, &parser->current, &order);
                pm_node_t *param = parse_required_destructured_parameter(parser, (uint16_t) (depth + 1));

                if (order > PM_PARAMETERS_ORDER_AFTER_OPTIONAL) {
                    pm_parameters_requireds_append(parser, &params, param);
                } else {
                    pm_parameters_posts_append(parser, &params, param);
                }
                break;
            }
            case PM_TOKEN_UAMPERSAND:
            case PM_TOKEN_AMPERSAND: {
                update_parameter_state(parser, &parser->current, &order);
                parser_lex(parser);

                pm_token_t operator = parser->previous;
                pm_node_t *param;

                if (parser->version >= PM_OPTIONS_VERSION_CRUBY_4_1 && accept1(parser, PM_TOKEN_KEYWORD_NIL)) {
                    param = (pm_node_t *) pm_no_block_parameter_node_create(parser, &operator, &parser->previous);
                } else {
                    pm_token_t name = {0};

                    bool repeated = false;
                    if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
                        name = parser->previous;
                        repeated = pm_parser_parameter_name_check(parser, &name);
                        pm_parser_local_add_token(parser, &name, 1);
                    } else {
                        parser->current_scope->parameters |= PM_SCOPE_PARAMETERS_FORWARDING_BLOCK;
                    }

                    param = (pm_node_t *) pm_block_parameter_node_create(parser, NTOK2PTR(name), &operator);
                    if (repeated) {
                        pm_node_flag_set_repeated_parameter(param);
                    }
                }

                if (params.block == NULL) {
                    pm_parameters_block_set(&params, param);
                } else {
                    pm_parser_err_node(parser, param, PM_ERR_PARAMETER_BLOCK_MULTI);
                    pm_parameters_posts_append(parser, &params, UP(pm_error_recovery_node_create_unexpected(parser, param)));
                }

                break;
            }
            case PM_TOKEN_UDOT_DOT_DOT: {
                if (!allows_forwarding_parameters) {
                    pm_parser_err_current(parser, diag_id_forwarding);
                }

                bool succeeded = update_parameter_state(parser, &parser->current, &order);
                parser_lex(parser);

                parser->current_scope->parameters |= PM_SCOPE_PARAMETERS_FORWARDING_ALL;
                pm_forwarding_parameter_node_t *param = pm_forwarding_parameter_node_create(parser, &parser->previous);

                if (params.keyword_rest != NULL) {
                    // If we already have a keyword rest parameter, then we replace it with the
                    // forwarding parameter and move the keyword rest parameter to the posts list.
                    pm_node_t *keyword_rest = params.keyword_rest;
                    pm_parameters_posts_append(parser, &params, UP(pm_error_recovery_node_create_unexpected(parser, keyword_rest)));
                    if (succeeded) pm_parser_err_previous(parser, PM_ERR_PARAMETER_UNEXPECTED_FWD);
                    params.keyword_rest = NULL;
                }

                pm_parameters_keyword_rest_set(&params, UP(param));
                break;
            }
            case PM_TOKEN_CLASS_VARIABLE:
            case PM_TOKEN_IDENTIFIER:
            case PM_TOKEN_CONSTANT:
            case PM_TOKEN_INSTANCE_VARIABLE:
            case PM_TOKEN_GLOBAL_VARIABLE:
            case PM_TOKEN_METHOD_NAME: {
                parser_lex(parser);
                switch (parser->previous.type) {
                    case PM_TOKEN_CONSTANT:
                        pm_parser_err_previous(parser, PM_ERR_ARGUMENT_FORMAL_CONSTANT);
                        break;
                    case PM_TOKEN_INSTANCE_VARIABLE:
                        pm_parser_err_previous(parser, PM_ERR_ARGUMENT_FORMAL_IVAR);
                        break;
                    case PM_TOKEN_GLOBAL_VARIABLE:
                        pm_parser_err_previous(parser, PM_ERR_ARGUMENT_FORMAL_GLOBAL);
                        break;
                    case PM_TOKEN_CLASS_VARIABLE:
                        pm_parser_err_previous(parser, PM_ERR_ARGUMENT_FORMAL_CLASS);
                        break;
                    case PM_TOKEN_METHOD_NAME:
                        pm_parser_err_previous(parser, PM_ERR_PARAMETER_METHOD_NAME);
                        break;
                    default: break;
                }

                if (parser->current.type == PM_TOKEN_EQUAL) {
                    update_parameter_state(parser, &parser->current, &order);
                } else {
                    update_parameter_state(parser, &parser->previous, &order);
                }

                pm_token_t name = parser->previous;
                bool repeated = pm_parser_parameter_name_check(parser, &name);
                pm_parser_local_add_token(parser, &name, 1);

                if (match1(parser, PM_TOKEN_EQUAL)) {
                    pm_token_t operator = parser->current;
                    context_push(parser, PM_CONTEXT_DEFAULT_PARAMS);
                    parser_lex(parser);

                    pm_constant_id_t name_id = pm_parser_constant_id_token(parser, &name);
                    uint32_t reads = parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 ? pm_locals_reads(parser, name_id) : 0;

                    if (accepts_blocks_in_defaults) pm_accepts_block_stack_push(parser, true);
                    pm_node_t *value = parse_value_expression(parser, binding_power, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_PARAMETER_NO_DEFAULT, (uint16_t) (depth + 1));
                    if (accepts_blocks_in_defaults) pm_accepts_block_stack_pop(parser);

                    pm_optional_parameter_node_t *param = pm_optional_parameter_node_create(parser, &name, &operator, value);

                    if (repeated) {
                        pm_node_flag_set_repeated_parameter(UP(param));
                    }
                    pm_parameters_optionals_append(parser, &params, param);

                    // If the value of the parameter increased the number of
                    // reads of that parameter, then we need to warn that we
                    // have a circular definition.
                    if ((parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3) && (pm_locals_reads(parser, name_id) != reads)) {
                        pm_parser_err_token_content(parser, &name, PM_ERR_PARAMETER_CIRCULAR);
                    }

                    context_pop(parser);

                    // If parsing the value of the parameter resulted in error recovery,
                    // then we can put a missing node in its place and stop parsing the
                    // parameters entirely now.
                    if (parser->recovering) {
                        parsing = false;
                        break;
                    }
                } else if (order > PM_PARAMETERS_ORDER_AFTER_OPTIONAL) {
                    pm_required_parameter_node_t *param = pm_required_parameter_node_create(parser, &name);
                    if (repeated) {
                        pm_node_flag_set_repeated_parameter(UP(param));
                    }
                    pm_parameters_requireds_append(parser, &params, UP(param));
                } else {
                    pm_required_parameter_node_t *param = pm_required_parameter_node_create(parser, &name);
                    if (repeated) {
                        pm_node_flag_set_repeated_parameter(UP(param));
                    }
                    pm_parameters_posts_append(parser, &params, UP(param));
                }

                break;
            }
            case PM_TOKEN_LABEL: {
                update_parameter_state(parser, &parser->current, &order);

                context_push(parser, PM_CONTEXT_DEFAULT_PARAMS);

                pm_token_t name = parser->current;
                pm_token_t local = name;
                local.end -= 1;

                if (parser->encoding_changed ? pm_encoding_isupper_char(parser->encoding, local.start, local.end - local.start, parser->version) : pm_encoding_utf_8_isupper_char(local.start, local.end - local.start, parser->version)) {
                    pm_parser_err(parser, PM_TOKEN_START(parser, &local), PM_TOKEN_LENGTH(&local), PM_ERR_ARGUMENT_FORMAL_CONSTANT);
                } else if (local.end[-1] == '!' || local.end[-1] == '?') {
                    pm_parser_err_token_content(parser, &local, PM_ERR_INVALID_LOCAL_VARIABLE_WRITE);
                }

                bool repeated = pm_parser_parameter_name_check(parser, &local);
                /* Make the parameter visible before lexing its default. */
                pm_parser_local_add_token(parser, &local, 1);
                parser_lex(parser);

                switch (parser->current.type) {
                    case PM_TOKEN_COMMA:
                    case PM_TOKEN_NEWLINE:
                    case PM_TOKEN_PARENTHESIS_RIGHT:
                    case PM_TOKEN_PIPE: {
                        context_pop(parser);

                        pm_node_t *param = UP(pm_required_keyword_parameter_node_create(parser, &name));
                        if (repeated) {
                            pm_node_flag_set_repeated_parameter(param);
                        }

                        pm_parameters_keywords_append(parser, &params, param);
                        break;
                    }
                    case PM_TOKEN_SEMICOLON: {
                        context_pop(parser);

                        if (uses_parentheses) {
                            parsing = false;
                            break;
                        }

                        pm_node_t *param = UP(pm_required_keyword_parameter_node_create(parser, &name));
                        if (repeated) {
                            pm_node_flag_set_repeated_parameter(param);
                        }

                        pm_parameters_keywords_append(parser, &params, param);
                        break;
                    }
                    default: {
                        pm_node_t *param;

                        if (token_begins_expression_p(parser->current.type)) {
                            pm_constant_id_t name_id = pm_parser_constant_id_token(parser, &local);
                            uint32_t reads = parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 ? pm_locals_reads(parser, name_id) : 0;

                            if (accepts_blocks_in_defaults) pm_accepts_block_stack_push(parser, true);
                            pm_node_t *value = parse_value_expression(parser, binding_power, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_PARAMETER_NO_DEFAULT_KW, (uint16_t) (depth + 1));
                            if (accepts_blocks_in_defaults) pm_accepts_block_stack_pop(parser);

                            if (parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 && (pm_locals_reads(parser, name_id) != reads)) {
                                pm_parser_err_token_content(parser, &local, PM_ERR_PARAMETER_CIRCULAR);
                            }

                            param = UP(pm_optional_keyword_parameter_node_create(parser, &name, value));
                        }
                        else {
                            param = UP(pm_required_keyword_parameter_node_create(parser, &name));
                        }

                        if (repeated) {
                            pm_node_flag_set_repeated_parameter(param);
                        }

                        context_pop(parser);
                        pm_parameters_keywords_append(parser, &params, param);

                        // If parsing the value of the parameter resulted in error recovery,
                        // then we can put a missing node in its place and stop parsing the
                        // parameters entirely now.
                        if (parser->recovering) {
                            parsing = false;
                            break;
                        }
                    }
                }

                break;
            }
            case PM_TOKEN_USTAR:
            case PM_TOKEN_STAR: {
                update_parameter_state(parser, &parser->current, &order);
                parser_lex(parser);

                pm_token_t operator = parser->previous;
                pm_token_t name = { 0 };
                bool repeated = false;

                if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
                    name = parser->previous;
                    repeated = pm_parser_parameter_name_check(parser, &name);
                    pm_parser_local_add_token(parser, &name, 1);
                } else {
                    parser->current_scope->parameters |= PM_SCOPE_PARAMETERS_FORWARDING_POSITIONALS;
                }

                pm_node_t *param = UP(pm_rest_parameter_node_create(parser, &operator, NTOK2PTR(name)));
                if (repeated) {
                    pm_node_flag_set_repeated_parameter(param);
                }

                if (params.rest == NULL) {
                    pm_parameters_rest_set(&params, param);
                } else {
                    pm_parser_err_node(parser, param, PM_ERR_PARAMETER_SPLAT_MULTI);
                    pm_parameters_posts_append(parser, &params, param);
                }

                break;
            }
            case PM_TOKEN_STAR_STAR:
            case PM_TOKEN_USTAR_STAR: {
                pm_parameters_order_t previous_order = order;
                update_parameter_state(parser, &parser->current, &order);
                parser_lex(parser);

                pm_token_t operator = parser->previous;
                pm_node_t *param;

                if (accept1(parser, PM_TOKEN_KEYWORD_NIL)) {
                    if (previous_order <= PM_PARAMETERS_ORDER_KEYWORDS) {
                        pm_parser_err_previous(parser, PM_ERR_PARAMETER_UNEXPECTED_NO_KW);
                    }

                    param = UP(pm_no_keywords_parameter_node_create(parser, &operator, &parser->previous));
                } else {
                    pm_token_t name = { 0 };

                    bool repeated = false;
                    if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
                        name = parser->previous;
                        repeated = pm_parser_parameter_name_check(parser, &name);
                        pm_parser_local_add_token(parser, &name, 1);
                    } else {
                        parser->current_scope->parameters |= PM_SCOPE_PARAMETERS_FORWARDING_KEYWORDS;
                    }

                    param = UP(pm_keyword_rest_parameter_node_create(parser, &operator, NTOK2PTR(name)));
                    if (repeated) {
                        pm_node_flag_set_repeated_parameter(param);
                    }
                }

                if (params.keyword_rest == NULL) {
                    pm_parameters_keyword_rest_set(&params, param);
                } else {
                    pm_parser_err_node(parser, param, PM_ERR_PARAMETER_ASSOC_SPLAT_MULTI);
                    pm_parameters_posts_append(parser, &params, UP(pm_error_recovery_node_create_unexpected(parser, param)));
                }

                break;
            }
            default:
                if (parser->previous.type == PM_TOKEN_COMMA) {
                    parse_parameters_handle_trailing_comma(parser, &params, order, in_block, allows_trailing_comma);
                }

                parsing = false;
                break;
        }

        // If we hit some kind of issue while parsing the parameter, this would
        // have been set to false. In that case, we need to break out of the
        // loop.
        if (!parsing) break;

        bool accepted_newline = false;
        if (uses_parentheses) {
            accepted_newline = accept1(parser, PM_TOKEN_NEWLINE);
        }

        if (accept1(parser, PM_TOKEN_COMMA)) {
            // If there was a comma, but we also accepted a newline, then this
            // is a syntax error.
            if (accepted_newline) {
                pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
            }
        } else {
            // If there was no comma, then we're done parsing parameters.
            break;
        }
    }

    pm_do_loop_stack_pop(parser);

    // If we don't have any parameters, return `NULL` instead of an empty `ParametersNode`.
    if (params.location.length == 0) {
        return NULL;
    }

    return pm_parameters_node_create(parser, &params);
}

/**
 * Accepts a parser returns the index of the last newline in the file that was
 * ecorded before the current token within the newline list.
 */
static size_t
token_newline_index(const pm_parser_t *parser) {
    if (parser->heredoc_end == NULL) {
        // This is the common case. In this case we can look at the previously
        // recorded newline in the newline list and subtract from the current
        // offset.
        return parser->line_offsets.size - 1;
    } else {
        // This is unlikely. This is the case that we have already parsed the
        // start of a heredoc, so we cannot rely on looking at the previous
        // offset of the newline list, and instead must go through the whole
        // process of a binary search for the line number.
        return (size_t) pm_line_offset_list_line(&parser->line_offsets, PM_TOKEN_START(parser, &parser->current), 0);
    }
}

/**
 * Accepts a parser, a newline index, and a token and returns the column. The
 * important piece of this is that it expands tabs out to the next tab stop.
 */
static int64_t
token_column(const pm_parser_t *parser, size_t newline_index, const pm_token_t *token, bool break_on_non_space) {
    const uint8_t *cursor = parser->start + parser->line_offsets.offsets[newline_index];
    const uint8_t *end = token->start;

    // Skip over the BOM if it is present.
    if (
        newline_index == 0 &&
        parser->start[0] == 0xef &&
        parser->start[1] == 0xbb &&
        parser->start[2] == 0xbf
    ) cursor += 3;

    int64_t column = 0;
    for (; cursor < end; cursor++) {
        switch (*cursor) {
            case '\t':
                column = ((column / PM_TAB_WHITESPACE_SIZE) + 1) * PM_TAB_WHITESPACE_SIZE;
                break;
            case ' ':
                column++;
                break;
            default:
                column++;
                if (break_on_non_space) return -1;
                break;
        }
    }

    return column;
}

/**
 * Accepts a parser, two newline indices, and pointers to two tokens. This
 * function warns if the indentation of the two tokens does not match.
 */
static void
parser_warn_indentation_mismatch(pm_parser_t *parser, size_t opening_newline_index, const pm_token_t *opening_token, bool if_after_else, bool allow_indent) {
    // If these warnings are disabled (unlikely), then we can just return.
    if (!parser->warn_mismatched_indentation) return;

    // If the tokens are on the same line, we do not warn.
    size_t closing_newline_index = token_newline_index(parser);
    if (opening_newline_index == closing_newline_index) return;

    // If the opening token has anything other than spaces or tabs before it,
    // then we do not warn. This is unless we are matching up an `if`/`end` pair
    // and the `if` immediately follows an `else` keyword.
    int64_t opening_column = token_column(parser, opening_newline_index, opening_token, !if_after_else);
    if (!if_after_else && (opening_column == -1)) return;

    // Get a reference to the closing token off the current parser. This assumes
    // that the caller has placed this in the correct position.
    pm_token_t *closing_token = &parser->current;

    // If the tokens are at the same indentation, we do not warn.
    int64_t closing_column = token_column(parser, closing_newline_index, closing_token, true);
    if ((closing_column == -1) || (opening_column == closing_column)) return;

    // If the closing column is greater than the opening column and we are
    // allowing indentation, then we do not warn.
    if (allow_indent && (closing_column > opening_column)) return;

    // Otherwise, add a warning.
    pm_diagnostic_list_append_slice_slice_line(
        &parser->metadata_arena,
        &parser->warning_list,
        PM_TOKEN_START(parser, closing_token),
        PM_TOKEN_LENGTH(closing_token),
        PM_WARN_INDENTATION_MISMATCH,
        pm_diagnostic_slice(closing_token->start, PM_TOKEN_LENGTH(closing_token)),
        pm_diagnostic_slice(opening_token->start, PM_TOKEN_LENGTH(opening_token)),
        pm_line_offset_list_line_number(opening_newline_index, parser->start_line)
    );
}

/**
 * Parse the rescue clauses and optional else and ensure clauses of a bodystmt.
 */
static PRISM_INLINE void
parse_rescues(pm_parser_t *parser, size_t opening_newline_index, const pm_token_t *opening, pm_begin_node_t *parent_node, pm_context_t owner, uint16_t depth) {
    /* Each clause handles its own delimiters from here to the end of the body. */
    context_push(parser, owner);
    parser->contexts[parser->context_depth].scope_only = true;
    pm_rescue_node_t *current = NULL;

    while (match1(parser, PM_TOKEN_KEYWORD_RESCUE)) {
        if (opening != NULL) parser_warn_indentation_mismatch(parser, opening_newline_index, opening, false, false);

        /* A call in the exception list can take a block even inside a command argument. */
        pm_accepts_block_stack_push(parser, true);
        parser_lex(parser);

        pm_token_t rescue_keyword = parser->previous;
        pm_node_list_t exceptions = { 0 };
        pm_token_t operator = { 0 };
        pm_node_t *reference = NULL;
        pm_token_t then_keyword = { 0 };
        pm_statements_node_t *statements = NULL;

        /* The exception expressions and the assignment target run in the handler's scope. */
        if (!match3(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_TOKEN_KEYWORD_THEN)) {
            context_push(parser, PM_CONTEXT_RESCUE_HEADER);
            if (token_begins_expression_p(parser->current.type) || match1(parser, PM_TOKEN_USTAR)) {
                do {
                    pm_node_t *expression = parse_starred_expression(parser, PM_BINDING_POWER_DEFINED, false, PM_ERR_RESCUE_EXPRESSION, (uint16_t) (depth + 1)).node;
                    pm_node_list_open_append(&parser->node_chunks, &exceptions, expression);
                } while (accept1(parser, PM_TOKEN_COMMA));
            }

            if (accept1(parser, PM_TOKEN_EQUAL_GREATER)) {
                operator = parser->previous;
                reference = parse_expression(parser, PM_BINDING_POWER_INDEX, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_RESCUE_VARIABLE, (uint16_t) (depth + 1)).node;
                reference = parse_target(parser, reference, false, false);
            }
            if (parser->recovering && context_terminator(PM_CONTEXT_RESCUE_HEADER, &parser->current)) {
                parser->recovering = false;
            }
            context_pop(parser);
        }

        if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
            if (accept1(parser, PM_TOKEN_KEYWORD_THEN)) {
                then_keyword = parser->previous;
            }
        } else {
            expect1(parser, PM_TOKEN_KEYWORD_THEN, PM_ERR_RESCUE_TERM);
            then_keyword = parser->previous;
        }

        if (!match3(parser, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_ENSURE, PM_TOKEN_KEYWORD_END)) {
            statements = parse_statements(parser, PM_CONTEXT_RESCUE, (uint16_t) (depth + 1));
            accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
        }

        pm_accepts_block_stack_pop(parser);
        pm_rescue_node_t *rescue = pm_rescue_node_create(parser, &rescue_keyword, &exceptions, NTOK2PTR(operator), reference, NTOK2PTR(then_keyword), statements);

        if (current == NULL) {
            pm_begin_node_rescue_clause_set(parent_node, rescue);
        } else {
            pm_rescue_node_subsequent_set(current, rescue);
        }

        current = rescue;
    }

    // The end node locations on rescue nodes will not be set correctly
    // since we won't know the end until we've found all subsequent
    // clauses. This sets the end location on all rescues once we know it.
    if (current != NULL) {
        pm_rescue_node_t *clause = parent_node->rescue_clause;

        while (clause != NULL) {
            PM_NODE_LENGTH_SET_NODE(clause, current);
            clause = clause->subsequent;
        }
    }

    pm_token_t else_keyword;
    if (match1(parser, PM_TOKEN_KEYWORD_ELSE)) {
        if (opening != NULL) parser_warn_indentation_mismatch(parser, opening_newline_index, opening, false, false);
        opening_newline_index = token_newline_index(parser);

        else_keyword = parser->current;
        opening = &else_keyword;

        parser_lex(parser);

        pm_statements_node_t *else_statements = NULL;
        if (!match2(parser, PM_TOKEN_KEYWORD_END, PM_TOKEN_KEYWORD_ENSURE)) {
            pm_accepts_block_stack_push(parser, true);
            else_statements = parse_statements(parser, PM_CONTEXT_RESCUE_ELSE, (uint16_t) (depth + 1));
            pm_accepts_block_stack_pop(parser);

            accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
        }

        pm_else_node_t *else_clause = pm_else_node_create(parser, &else_keyword, else_statements, &parser->current);
        pm_begin_node_else_clause_set(parent_node, else_clause);

        // If we don't have a `current` rescue node, then this is a dangling
        // else, and it's an error.
        if (current == NULL) pm_parser_err_node(parser, UP(else_clause), PM_ERR_BEGIN_LONELY_ELSE);
    }

    if (match1(parser, PM_TOKEN_KEYWORD_ENSURE)) {
        if (opening != NULL) parser_warn_indentation_mismatch(parser, opening_newline_index, opening, false, false);
        pm_token_t ensure_keyword = parser->current;

        parser_lex(parser);

        pm_statements_node_t *ensure_statements = NULL;
        if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
            pm_accepts_block_stack_push(parser, true);
            ensure_statements = parse_statements(parser, PM_CONTEXT_ENSURE, (uint16_t) (depth + 1));
            pm_accepts_block_stack_pop(parser);

            accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
        }

        pm_ensure_node_t *ensure_clause = pm_ensure_node_create(parser, &ensure_keyword, ensure_statements, &parser->current);
        pm_begin_node_ensure_clause_set(parent_node, ensure_clause);
    }

    if (match1(parser, PM_TOKEN_KEYWORD_END)) {
        if (opening != NULL) parser_warn_indentation_mismatch(parser, opening_newline_index, opening, false, false);
        pm_begin_node_end_keyword_set(parser, parent_node, &parser->current);
    } else {
        pm_token_t end_keyword = (pm_token_t) { .type = PM_TOKEN_KEYWORD_END, .start = parser->previous.end, .end = parser->previous.end };
        pm_begin_node_end_keyword_set(parser, parent_node, &end_keyword);
    }

    context_pop(parser);
}

/**
 * Parse a set of rescue clauses with an implicit begin (for example when on a
 * class, module, def, etc.).
 */
static pm_begin_node_t *
parse_implicit_begin(pm_parser_t *parser, size_t opening_newline_index, const pm_token_t *opening, const uint8_t *start, pm_statements_node_t *statements, pm_context_t owner, uint16_t depth) {
    pm_begin_node_t *node = pm_begin_node_create(parser, NULL, statements);
    parse_rescues(parser, opening_newline_index, opening, node, owner, (uint16_t) (depth + 1));

    node->base.location.start = U32(start - parser->start);
    PM_NODE_LENGTH_SET_TOKEN(parser, node, &parser->current);

    return node;
}

/* Parse the bodystmt of a class, singleton class, module, or method definition. */
static pm_node_t *
parse_body(pm_parser_t *parser, pm_context_t context, size_t opening_newline_index, const pm_token_t *opening, uint16_t depth) {
    pm_statements_node_t *statements = NULL;
    if (!match4(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_END)) {
        pm_accepts_block_stack_push(parser, true);
        statements = parse_statements(parser, context, depth);
        pm_accepts_block_stack_pop(parser);
    }

    pm_node_t *body = UP(statements);
    /* Method and module bodies also handle an else without a preceding rescue here. */
    bool lonely_else = (context == PM_CONTEXT_DEF || context == PM_CONTEXT_MODULE) && match1(parser, PM_TOKEN_KEYWORD_ELSE);
    if (lonely_else || match2(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE)) {
        body = UP(parse_implicit_begin(parser, opening_newline_index, opening, opening->start, statements, context, depth));
    } else {
        parser_warn_indentation_mismatch(parser, opening_newline_index, opening, false, false);
    }

    return body;
}

/**
 * Parse a list of parameters and local on a block definition.
 */
static pm_block_parameters_node_t *
parse_block_parameters(
    pm_parser_t *parser,
    bool allows_trailing_comma,
    const pm_token_t *opening,
    bool is_lambda_literal,
    bool accepts_blocks_in_defaults,
    uint16_t depth
) {
    pm_parameters_node_t *parameters = NULL;
    if (!match1(parser, PM_TOKEN_SEMICOLON)) {
        /* parse.y enters the lambda's block-exit scope before f_larglist. */
        context_push(parser, is_lambda_literal ? PM_CONTEXT_LAMBDA_PARAMETERS : PM_CONTEXT_BLOCK_PARAMETERS);
        parameters = parse_parameters(
            parser,
            is_lambda_literal ? PM_BINDING_POWER_DEFINED : PM_BINDING_POWER_INDEX,
            false,
            allows_trailing_comma,
            false,
            accepts_blocks_in_defaults,
            true,
            is_lambda_literal ? PM_ERR_ARGUMENT_NO_FORWARDING_ELLIPSES_LAMBDA : PM_ERR_ARGUMENT_NO_FORWARDING_ELLIPSES_BLOCK,
            (uint16_t) (depth + 1)
        );
        context_pop(parser);
    }

    pm_node_list_t locals = { 0 };
    if (opening != NULL) {
        accept1(parser, PM_TOKEN_NEWLINE);

        if (accept1(parser, PM_TOKEN_SEMICOLON)) {
            do {
                switch (parser->current.type) {
                    case PM_TOKEN_CONSTANT:
                        pm_parser_err_current(parser, PM_ERR_ARGUMENT_FORMAL_CONSTANT);
                        parser_lex(parser);
                        break;
                    case PM_TOKEN_INSTANCE_VARIABLE:
                        pm_parser_err_current(parser, PM_ERR_ARGUMENT_FORMAL_IVAR);
                        parser_lex(parser);
                        break;
                    case PM_TOKEN_GLOBAL_VARIABLE:
                        pm_parser_err_current(parser, PM_ERR_ARGUMENT_FORMAL_GLOBAL);
                        parser_lex(parser);
                        break;
                    case PM_TOKEN_CLASS_VARIABLE:
                        pm_parser_err_current(parser, PM_ERR_ARGUMENT_FORMAL_CLASS);
                        parser_lex(parser);
                        break;
                    default:
                        expect1(parser, PM_TOKEN_IDENTIFIER, PM_ERR_BLOCK_PARAM_LOCAL_VARIABLE);
                        break;
                }

                bool repeated = pm_parser_parameter_name_check(parser, &parser->previous);
                pm_parser_local_add_token(parser, &parser->previous, 1);

                pm_block_local_variable_node_t *local = pm_block_local_variable_node_create(parser, &parser->previous);
                if (repeated) pm_node_flag_set_repeated_parameter(UP(local));

                pm_node_list_open_append(&parser->node_chunks, &locals, UP(local));
            } while (accept1(parser, PM_TOKEN_COMMA));
        }
    }

    return pm_block_parameters_node_create(parser, parameters, opening, &locals);
}

/**
 * Return true if any of the visible scopes to the current context are using
 * numbered parameters.
 */
static bool
outer_scope_using_numbered_parameters_p(pm_parser_t *parser) {
    for (pm_scope_t *scope = parser->current_scope->previous; scope != NULL && !scope->closed; scope = scope->previous) {
        if (scope->parameters & PM_SCOPE_PARAMETERS_NUMBERED_FOUND) return true;
    }

    return false;
}

/**
 * These are the names of the various numbered parameters. We have them here so
 * that when we insert them into the constant pool we can use a constant string
 * and not have to allocate.
 */
static const char * const pm_numbered_parameter_names[] = {
    "_1", "_2", "_3", "_4", "_5", "_6", "_7", "_8", "_9"
};

/**
 * Return the node that should be used in the parameters field of a block-like
 * (block or lambda) node, depending on the kind of parameters that were
 * declared in the current scope.
 */
static pm_node_t *
parse_blocklike_parameters(pm_parser_t *parser, pm_node_t *parameters, const pm_token_t *opening, const pm_token_t *closing) {
    pm_scratch_node_list_t *implicit_parameters = &parser->current_scope->implicit_parameters;

    // If we have ordinary parameters, then we will return them as the set of
    // parameters.
    if (parameters != NULL) {
        // If we also have implicit parameters, then this is an error.
        if (implicit_parameters->size > 0) {
            pm_node_t *node = implicit_parameters->nodes[0];

            if (PM_NODE_TYPE_P(node, PM_LOCAL_VARIABLE_READ_NODE)) {
                pm_parser_err_node(parser, node, PM_ERR_NUMBERED_PARAMETER_ORDINARY);
            } else if (PM_NODE_TYPE_P(node, PM_IT_LOCAL_VARIABLE_READ_NODE)) {
                pm_parser_err_node(parser, node, PM_ERR_IT_NOT_ALLOWED_ORDINARY);
            } else {
                PRISM_ASSERT(false && "unreachable");
            }
        }

        return parameters;
    }

    // If we don't have any implicit parameters, then the set of parameters is
    // NULL.
    if (implicit_parameters->size == 0) {
        return NULL;
    }

    // If we don't have ordinary parameters, then we now must validate our set
    // of implicit parameters. We can only have numbered parameters or it, but
    // they cannot be mixed.
    uint8_t numbered_parameter = 0;
    bool it_parameter = false;

    for (size_t index = 0; index < implicit_parameters->size; index++) {
        pm_node_t *node = implicit_parameters->nodes[index];

        if (PM_NODE_TYPE_P(node, PM_LOCAL_VARIABLE_READ_NODE)) {
            if (it_parameter) {
                pm_parser_err_node(parser, node, PM_ERR_NUMBERED_PARAMETER_IT);
            } else if (outer_scope_using_numbered_parameters_p(parser)) {
                pm_parser_err_node(parser, node, PM_ERR_NUMBERED_PARAMETER_OUTER_BLOCK);
            } else if (parser->current_scope->parameters & PM_SCOPE_PARAMETERS_NUMBERED_INNER) {
                pm_parser_err_node(parser, node, PM_ERR_NUMBERED_PARAMETER_INNER_BLOCK);
            } else {
                // The location of a shorthand hash value also includes the colon.
                PRISM_ASSERT(PM_NODE_LENGTH(node) >= 2 && pm_token_is_numbered_parameter(parser, PM_NODE_START(node), 2));
                numbered_parameter = MAX(numbered_parameter, (uint8_t) (parser->start[node->location.start + 1] - '0'));
            }
        } else if (PM_NODE_TYPE_P(node, PM_IT_LOCAL_VARIABLE_READ_NODE)) {
            if (numbered_parameter > 0) {
                pm_parser_err_node(parser, node, PM_ERR_IT_NOT_ALLOWED_NUMBERED);
            } else {
                it_parameter = true;
            }
        }
    }

    if (numbered_parameter > 0) {
        // Go through the parent scopes and mark them as being disallowed from
        // using numbered parameters because this inner scope is using them.
        for (pm_scope_t *scope = parser->current_scope->previous; scope != NULL && !scope->closed; scope = scope->previous) {
            scope->parameters |= PM_SCOPE_PARAMETERS_NUMBERED_INNER;
        }
        return UP(pm_numbered_parameters_node_create(parser, opening, closing, numbered_parameter));
    }

    if (it_parameter) {
        return UP(pm_it_parameters_node_create(parser, opening, closing));
    }

    return NULL;
}

/**
 * Parse a block.
 */
static pm_block_node_t *
parse_block(pm_parser_t *parser, uint16_t depth) {
    pm_token_t opening = parser->previous;
    accept1(parser, PM_TOKEN_NEWLINE);

    /* A brace block is delimited by `{`/`}`, whose block-accepting frame is
     * managed by the lexer. A `do`/`end` block is delimited by keywords, so we
     * push the frame here (covering the block parameters and body) and pop it
     * before consuming `end`, mirroring parse.y's `do_body` rule. */
    bool do_block = opening.type != PM_TOKEN_BRACE_LEFT && opening.type != PM_TOKEN_BRACE_LEFT_ARGUMENT;
    if (do_block) pm_accepts_block_stack_push(parser, true);
    pm_parser_scope_push(parser, false);

    pm_block_parameters_node_t *block_parameters = NULL;

    if (accept1(parser, PM_TOKEN_PIPE)) {
        pm_token_t block_parameters_opening = parser->previous;
        if (match1(parser, PM_TOKEN_PIPE)) {
            block_parameters = pm_block_parameters_node_create(parser, NULL, &block_parameters_opening, &((pm_node_list_t) { 0 }));
            parser->command_start = true;
            parser_lex(parser);
        } else {
            block_parameters = parse_block_parameters(parser, true, &block_parameters_opening, false, true, (uint16_t) (depth + 1));
            accept1(parser, PM_TOKEN_NEWLINE);
            parser->command_start = true;
            expect1(parser, PM_TOKEN_PIPE, PM_ERR_BLOCK_PARAM_PIPE_TERM);
        }

        pm_block_parameters_node_closing_set(parser, block_parameters, &parser->previous);
    }

    accept1(parser, PM_TOKEN_NEWLINE);
    pm_node_t *statements = NULL;

    if (!do_block) {
        if (!match1(parser, PM_TOKEN_BRACE_RIGHT)) {
            statements = UP(parse_statements(parser, PM_CONTEXT_BLOCK_BRACES, (uint16_t) (depth + 1)));
        }

        expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_BLOCK_TERM_BRACE, &opening);
    } else {
        if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
            if (!match3(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_ENSURE)) {
                statements = UP(parse_statements(parser, PM_CONTEXT_BLOCK_KEYWORDS, (uint16_t) (depth + 1)));
            }

            if (match2(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE)) {
                PRISM_ASSERT(statements == NULL || PM_NODE_TYPE_P(statements, PM_STATEMENTS_NODE));
                statements = UP(parse_implicit_begin(parser, 0, NULL, opening.start, (pm_statements_node_t *) statements, PM_CONTEXT_BLOCK_KEYWORDS, (uint16_t) (depth + 1)));
            }
        }

        /* Pop the `do`/`end` frame before consuming `end` so the token
         * following the block is lexed in the enclosing context. */
        pm_accepts_block_stack_pop(parser);
        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_BLOCK_TERM_END, &opening);
    }

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, pm_parser_scope_toplevel_p(parser));
    pm_node_t *parameters = parse_blocklike_parameters(parser, UP(block_parameters), &opening, &parser->previous);

    pm_parser_scope_pop(parser);
    return pm_block_node_create(parser, &locals, &opening, parameters, statements, &parser->previous);
}

/* At a statement or delimited argument boundary no enclosing command can
 * take a remaining cmd_brace_block. Recover its whole body. */
static void
parse_unexpected_command_block(pm_parser_t *parser, pm_node_t *node, uint16_t depth) {
    pm_block_node_t *block = parse_block(parser, depth);
    pm_parser_err_node(parser, UP(block), PM_ERR_ARGUMENT_UNEXPECTED_BLOCK);

    if (PM_NODE_TYPE_P(node, PM_SUPER_NODE) && ((pm_super_node_t *) node)->block == NULL) {
        ((pm_super_node_t *) node)->block = UP(block);
        PM_NODE_LENGTH_SET_NODE(node, block);
    } else {
        pm_node_unreference(parser, UP(block));
    }
}

/* Parse a beginless range after consuming its operator. */
static pm_range_node_t *
parse_range(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->previous;

    pm_node_t *right = parse_expression(parser, pm_binding_powers[operator.type].left, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;

    /* Unary .. and ... are special because these are non-associative operators
     * that can also be unary operators. In this case we need to explicitly
     * reject code that has a .. or ... that follows this expression. */
    if (match2(parser, PM_TOKEN_DOT_DOT, PM_TOKEN_DOT_DOT_DOT)) {
        pm_parser_err_current(parser, PM_ERR_UNEXPECTED_RANGE_OPERATOR);
    }

    return pm_range_node_create(parser, NULL, &operator, right);
}

/**
 * Parse a list of arguments. A command can be the sole argument of another
 * command, in which case the caller also needs its reduction kind.
 */
static enum pm_reduction_kind
parse_arguments(pm_parser_t *parser, pm_arguments_t *arguments, bool accepts_forwarding, pm_token_type_t terminator, uint8_t flags, uint16_t depth) {
    pm_binding_power_t binding_power = pm_binding_powers[parser->current.type].left;

    // First we need to check if the next token is one that could be the start
    // of an argument. If it's not, then we can just return.
    if (
        match2(parser, terminator, PM_TOKEN_EOF) ||
        (binding_power != PM_BINDING_POWER_UNSET && binding_power < PM_BINDING_POWER_RANGE) ||
        context_terminator(context_top(parser)->context, &parser->current)
    ) {
        return PM_REDUCTION_DEFAULT;
    }

    enum pm_reduction_kind argument_kind = PM_REDUCTION_DEFAULT;
    bool parsed_first_argument = false;
    bool parsed_bare_hash = false;
    bool parsed_block_argument = false;
    bool parsed_forwarding_arguments = false;

    while (!match1(parser, PM_TOKEN_EOF)) {
        argument_kind = PM_REDUCTION_DEFAULT;
        if (parsed_forwarding_arguments) {
            pm_parser_err_current(parser, PM_ERR_ARGUMENT_AFTER_FORWARDING_ELLIPSES);
        }

        pm_node_t *argument = NULL;

        switch (parser->current.type) {
            case PM_TOKEN_USTAR_STAR:
            case PM_TOKEN_LABEL: {
                if (parsed_bare_hash) {
                    pm_parser_err_current(parser, PM_ERR_ARGUMENT_BARE_HASH);
                }

                pm_hash_elements_t elements = { 0 };
                pm_static_literals_t hash_keys = { 0 };
                bool contains_keyword_splat = parse_assocs(parser, &hash_keys, &elements, (uint16_t) (depth + 1));
                argument = UP(pm_keyword_hash_node_create(parser, &elements));

                parse_arguments_append(parser, arguments, argument);

                pm_node_flags_t node_flags = PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORDS;
                if (contains_keyword_splat) node_flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORD_SPLAT;
                arguments->list_flags |= node_flags;

                pm_static_literals_free(&hash_keys);
                parsed_bare_hash = true;

                break;
            }
            case PM_TOKEN_UAMPERSAND: {
                parser_lex(parser);
                pm_token_t operator = parser->previous;
                pm_node_t *expression = NULL;

                if (token_begins_expression_p(parser->current.type)) {
                    expression = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_ARGUMENT, (uint16_t) (depth + 1));
                } else {
                    pm_parser_scope_forwarding_block_check(parser, &operator);
                }

                argument = UP(pm_block_argument_node_create(parser, &operator, expression));
                if (parsed_block_argument) {
                    parse_arguments_append(parser, arguments, argument);
                } else {
                    arguments->block = argument;
                }

                if (match1(parser, PM_TOKEN_COMMA)) {
                    pm_parser_err_current(parser, PM_ERR_ARGUMENT_AFTER_BLOCK);
                }

                parsed_block_argument = true;
                break;
            }
            case PM_TOKEN_USTAR: {
                parser_lex(parser);
                pm_token_t operator = parser->previous;
                pm_node_t *expression = NULL;

                if (token_begins_expression_p(parser->current.type)) {
                    expression = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_SPLAT, (uint16_t) (depth + 1));
                } else {
                    pm_parser_scope_forwarding_positionals_check(parser, &operator);
                }

                argument = UP(pm_splat_node_create(parser, &operator, expression));
                if (parsed_bare_hash) pm_parser_err_node(parser, argument, PM_ERR_ARGUMENT_SPLAT_AFTER_ASSOC_SPLAT);
                parse_arguments_append(parser, arguments, argument);
                break;
            }
            case PM_TOKEN_UDOT_DOT_DOT: {
                if (accepts_forwarding) {
                    parser_lex(parser);

                    if (!token_begins_expression_p(parser->current.type)) {
                        pm_parser_scope_forwarding_all_check(parser, &parser->previous);
                        if (parsed_first_argument && terminator == PM_TOKEN_EOF) {
                            pm_parser_err_previous(parser, PM_ERR_ARGUMENT_FORWARDING_UNBOUND);
                        }

                        argument = UP(pm_forwarding_arguments_node_create(parser, &parser->previous));
                        parse_arguments_append(parser, arguments, argument);
                        arguments->list_flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_FORWARDING;
                        arguments->has_forwarding = true;
                        parsed_forwarding_arguments = true;
                        break;
                    }

                    /* With a right operand, ... begins an ordinary range argument. */
                    uint8_t range_flags = flags & PM_PARSE_ACCEPTS_DO_BLOCK;
                    pm_reduction_t range = pm_reduction(UP(parse_range(parser, range_flags, (uint16_t) (depth + 1))));
                    pm_reduction_t parsed = parse_expression_infixes(parser, range, PM_BINDING_POWER_DEFINED, range_flags, (uint16_t) (depth + 1));
                    argument = parsed.node;
                    argument_kind = PM_REDUCTION_KIND(parsed);
                }
            }
            PRISM_FALLTHROUGH
            default: {
                if (argument == NULL) {
                    /* The first argument may be a command call, and since Ruby
                     * 4.0 also an endless method with a command body
                     * (`private def f = foo 1`), either of which must then be
                     * the sole argument. */
                    uint8_t argument_flags = (uint8_t) (PM_PARSE_CALL_ARGUMENT | PM_PARSE_ACCEPTS_LABEL | (flags & PM_PARSE_ACCEPTS_DO_BLOCK));
                    if (!parsed_first_argument) argument_flags |= PM_PARSE_ACCEPTS_COMMAND_CALL;
                    pm_reduction_t parsed = parse_expression(parser, PM_BINDING_POWER_DEFINED, argument_flags, PM_ERR_EXPECT_ARGUMENT, (uint16_t) (depth + 1));
                    argument = parsed.node;
                    argument_kind = PM_REDUCTION_KIND(parsed);
                }

                pm_assert_value_expression(parser, argument);

                bool contains_keywords = false;
                bool contains_keyword_splat = false;

                if (argument_allowed_for_bare_hash(parser, argument)) {
                    if (parsed_bare_hash) {
                        pm_parser_err_previous(parser, PM_ERR_ARGUMENT_BARE_HASH);
                    }

                    /* A hash key must be an argument (`arg`). A command call or
                     * block call (e.g. `Foo::Bar { } => v`, `foo bar do end =>
                     * v`) is not an argument, so reject it as a key. Plain
                     * command calls never reach here as a key because they
                     * absorb the `=>` into their own arguments first.
                     */
                    if (pm_command_before_comma_p(argument_kind) || pm_command_call_value_p(argument)) {
                        pm_parser_err_token_type(parser, &parser->previous, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->previous.type);
                    }

                    pm_token_t operator = { 0 };
                    if (parser->previous.type == PM_TOKEN_EQUAL_GREATER) {
                        operator = parser->previous;
                    }

                    pm_hash_elements_t elements = { 0 };
                    contains_keywords = true;

                    // Create the set of static literals for this hash.
                    pm_static_literals_t hash_keys = { 0 };
                    pm_hash_key_static_literals_add(parser, &hash_keys, argument);

                    // Finish parsing the one we are part way through.
                    pm_node_t *value = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_HASH_VALUE, (uint16_t) (depth + 1));
                    argument = UP(pm_assoc_node_create(parser, argument, NTOK2PTR(operator), value));

                    pm_hash_elements_append(parser, &elements, argument);

                    // Then parse more if we have a comma
                    if (accept1(parser, PM_TOKEN_COMMA) && (
                        token_begins_expression_p(parser->current.type) ||
                        match2(parser, PM_TOKEN_USTAR_STAR, PM_TOKEN_LABEL)
                    )) {
                        contains_keyword_splat = parse_assocs(parser, &hash_keys, &elements, (uint16_t) (depth + 1));
                    }

                    argument = UP(pm_keyword_hash_node_create(parser, &elements));
                    argument_kind = PM_REDUCTION_DEFAULT;

                    pm_static_literals_free(&hash_keys);
                    parsed_bare_hash = true;
                }

                if (terminator != PM_TOKEN_EOF && accept1(parser, PM_TOKEN_BRACE_LEFT_ARGUMENT)) {
                    parse_unexpected_command_block(parser, argument, (uint16_t) (depth + 1));
                }
                parse_arguments_append(parser, arguments, argument);

                pm_node_flags_t node_flags = 0;
                if (contains_keywords) node_flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORDS;
                if (contains_keyword_splat) node_flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORD_SPLAT;
                arguments->list_flags |= node_flags;

                break;
            }
        }

        parsed_first_argument = true;

        // If parsing the argument failed, we need to stop parsing arguments.
        if (pm_error_recovery_node_missing_p(argument) || parser->recovering) break;

        // If the terminator of these arguments is not EOF, then we have a
        // specific token we're looking for. In that case we can accept a
        // newline here because it is not functioning as a statement terminator.
        bool accepted_newline = false;
        if (terminator != PM_TOKEN_EOF) {
            accepted_newline = accept1(parser, PM_TOKEN_NEWLINE);
        }

        if (parser->previous.type == PM_TOKEN_COMMA && parsed_bare_hash) {
            // If we previously were on a comma and we just parsed a bare hash,
            // then we want to continue parsing arguments. This is because the
            // comma was grabbed up by the hash parser.
        } else if (accept1(parser, PM_TOKEN_COMMA)) {
            // If there was a comma, then we need to check if we also accepted a
            // newline. If we did, then this is a syntax error.
            if (accepted_newline) {
                pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
            }

            // If this is a command call and an argument takes a block,
            // there can be no further arguments. For example,
            // `foo(bar 1 do end, 2)` should be rejected.
            if (PM_NODE_TYPE_P(argument, PM_CALL_NODE)) {
                pm_call_node_t *call = (pm_call_node_t *) argument;
                if (call->opening_loc.length == 0 && call->arguments != NULL && call->block != NULL) {
                    pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
                    break;
                }
            }

            if (pm_command_before_comma_p(argument_kind)) {
                pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
            }
        } else {
            // If there is no comma at the end of the argument list then we're
            // done parsing arguments and can break out of this loop.
            break;
        }

        // If we hit the terminator, then that means we have a trailing comma so
        // we can accept that output as well.
        if (match1(parser, terminator)) {
            // A forwarding `...` argument must be the last argument and cannot
            // be followed by a trailing comma, e.g. `foo(...,)`. A comma
            // followed by another argument is already rejected at the top of
            // this loop, so the only case left to reject here is the trailing
            // one.
            if (parsed_forwarding_arguments) {
                pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
            }

            break;
        }
    }

    return arguments->list.size == 1 && arguments->block == NULL ? argument_kind : PM_REDUCTION_DEFAULT;
}

/**
 * Returns the flags to parse arguments with inside of the delimiters of a call
 * (`foo(...)`) or an index (`foo[...]`).
 *
 * Since Ruby 3.4, a command call with a `do` block is accepted as the only
 * argument inside the parentheses of a call, as in `foo(bar baz do end)`. Inside
 * the brackets of an index, as in `foo[bar baz do end]`, it is accepted only by
 * Ruby 3.4 and 4.0, whose default parser (prism) shipped accepting it. Ruby 3.3
 * uses parse.y, which rejects both. See https://bugs.ruby-lang.org/issues/21168.
 */
static uint8_t
parse_delimited_arguments_flags(const pm_parser_t *parser, uint8_t flags, bool index) {
    if (parser->version >= PM_OPTIONS_VERSION_CRUBY_3_4 && (!index || parser->version <= PM_OPTIONS_VERSION_CRUBY_4_0)) {
        return (uint8_t) (flags | PM_PARSE_ACCEPTS_DO_BLOCK);
    }

    return (uint8_t) (flags & ~PM_PARSE_ACCEPTS_DO_BLOCK);
}

typedef enum {
    PM_ARGUMENTS_METHOD,
    PM_ARGUMENTS_SUPER,
    PM_ARGUMENTS_YIELD
} pm_arguments_kind_t;

/* Parse paren_args after consuming '('. The caller decides whether a
 * literal block can follow the closing parenthesis. */
static void
parse_paren_args(pm_parser_t *parser, pm_arguments_t *arguments, bool full_arguments, uint8_t flags, uint16_t depth) {
    arguments->opening_loc = TOK2LOC(parser, &parser->previous);

    if (!accept1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
        parse_arguments(parser, arguments, full_arguments, PM_TOKEN_PARENTHESIS_RIGHT, parse_delimited_arguments_flags(parser, flags, false), (uint16_t) (depth + 1));

        /* Yield uses call_args, which excludes a trailing comma. */
        if (!full_arguments && parser->previous.type == PM_TOKEN_COMMA) {
            pm_parser_err_token_type(parser, &parser->previous, PM_ERR_EXPECT_ARGUMENT, parser->current.type);
        }

        if (!accept1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_ARGUMENT_TERM_PAREN, parser->current.type);
            parser->previous.start = parser->previous.end;
            parser->previous.type = 0;
        }
    }

    arguments->closing_loc = TOK2LOC(parser, &parser->previous);
}

/**
 * Parse a list of arguments and their surrounding parentheses if they are
 * present. It returns true if it found any pieces of arguments (parentheses,
 * arguments, or blocks).
 *
 * Methods and super use opt_call_args inside parentheses. Yield uses
 * call_args, which excludes argument forwarding, a trailing comma and blocks.
 */
static bool
parse_arguments_list(pm_parser_t *parser, pm_arguments_t *arguments, pm_arguments_kind_t kind, uint8_t flags, uint16_t depth) {
    bool full_arguments = kind != PM_ARGUMENTS_YIELD;

    /* Fast path: if the current token can't begin an expression and isn't
     * a parenthesis, block opener, or splat/block-pass operator, there are
     * no arguments to parse. */
    if (
        !token_begins_expression_p(parser->current.type) &&
        !match6(parser, PM_TOKEN_PARENTHESIS_LEFT, PM_TOKEN_KEYWORD_DO, PM_TOKEN_KEYWORD_DO_BLOCK, PM_TOKEN_USTAR, PM_TOKEN_USTAR_STAR, PM_TOKEN_UAMPERSAND)
    ) {
        return false;
    }

    bool found = false;

    if (accept1(parser, PM_TOKEN_PARENTHESIS_LEFT)) {
        parse_paren_args(parser, arguments, full_arguments, flags, depth);
        found = true;
    } else if ((flags & PM_PARSE_ACCEPTS_COMMAND_CALL) && token_begins_argument_p(parser->current.type) && !match1(parser, PM_TOKEN_BRACE_LEFT)) {
        found |= true;

        /* The command-args frame does not accept blocks, so that a trailing
         * `do` binds to this command rather than to an argument. Mirroring
         * parse.y's `command_args` rule: when the first argument begins with an
         * opening delimiter, the lexer has already pushed that delimiter's
         * (block-accepting) frame. We must push the command-args frame beneath
         * it, so pop the delimiter frame, push the command-args frame, and then
         * restore the delimiter frame on top (the delimiter's closing token
         * will pop it back off during argument parsing). */
        bool lookahead_delimiter = match5(parser, PM_TOKEN_PARENTHESIS_LEFT, PM_TOKEN_PARENTHESIS_LEFT_GROUPING, PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES, PM_TOKEN_BRACKET_LEFT, PM_TOKEN_BRACKET_LEFT_ARRAY);
        if (lookahead_delimiter) pm_accepts_block_stack_pop(parser);
        pm_accepts_block_stack_push(parser, false);
        if (lookahead_delimiter) pm_accepts_block_stack_push(parser, true);

        /* A trailing command do block belongs to this call. A statement
         * inside an argument, such as a case clause body, can take its own. */
        enum pm_reduction_kind argument_kind = parse_arguments(parser, arguments, full_arguments, PM_TOKEN_EOF, 0, (uint16_t) (depth + 1));

        /* A block argument alone counts for a method or super. Yield
         * discards it during recovery, leaving a bare yield. */
        if (arguments->list.size > 0 || (full_arguments && arguments->block != NULL)) arguments->kind = PM_REDUCTION_COMMAND;

        // If we have done with the arguments and still not consumed the comma,
        // then we have a trailing comma where we need to check whether it is
        // allowed or not.
        if (parser->previous.type == PM_TOKEN_COMMA && !match1(parser, PM_TOKEN_SEMICOLON)) {
            pm_parser_err_token_type(parser, &parser->previous, PM_ERR_EXPECT_ARGUMENT, parser->current.type);
        }

        /* Symmetrically, if the command arguments are followed by a brace block
         * (`m args { }`), the lexer has already pushed that block's frame. Pop
         * it, pop the command-args frame beneath it, and restore the block
         * frame so the block's `}` still pops it. This mirrors the `tLBRACE_ARG`
         * lookahead handling in parse.y's `command_args` rule. */
        bool lookahead_brace = match2(parser, PM_TOKEN_BRACE_LEFT, PM_TOKEN_BRACE_LEFT_ARGUMENT);
        if (lookahead_brace) pm_accepts_block_stack_pop(parser);
        pm_accepts_block_stack_pop(parser);
        if (lookahead_brace) pm_accepts_block_stack_push(parser, true);

        /* A sole cmd_brace_block argument reduces at '}' before parse.y
         * lexes 'do'. Only an enclosing command_args frame makes that 'do'
         * a command block. Super and yield also reduce without lookahead. */
        if (argument_kind == PM_REDUCTION_BRACE_COMMAND && match1(parser, PM_TOKEN_KEYWORD_DO_BLOCK)) {
            bool accepts_block = pm_accepts_block_stack_p(parser);
            if (accepts_block) flags &= (uint8_t) ~PM_PARSE_ACCEPTS_DO_BLOCK;
            if (accepts_block || kind != PM_ARGUMENTS_METHOD) arguments->kind = PM_REDUCTION_BRACE_COMMAND;
        }
    }

    // If we're at the end of the arguments, we can now check if there is a block
    // node that starts with a {. If there is, then we can parse it and add it to
    // the arguments.
    if (full_arguments) {
        pm_block_node_t *block = NULL;
        bool has_command_arguments = arguments->kind != PM_REDUCTION_DEFAULT;

        /* Only a method command can take a cmd_brace_block. In
         * `outer super (x) {}` the brace belongs to outer. */
        if (kind == PM_ARGUMENTS_METHOD && has_command_arguments && accept1(parser, PM_TOKEN_BRACE_LEFT_ARGUMENT)) {
            found = true;
            arguments->kind = PM_REDUCTION_BRACE_COMMAND;
            block = parse_block(parser, (uint16_t) (depth + 1));
        } else if (accept1(parser, PM_TOKEN_BRACE_LEFT)) {
            found |= true;
            block = parse_block(parser, (uint16_t) (depth + 1));
            arguments->kind = has_command_arguments ? pm_error_recovery_block_call_kind(parser) : PM_REDUCTION_DEFAULT;
            pm_arguments_validate_block(parser, arguments, block);
        } else if (!has_command_arguments && accept1(parser, PM_TOKEN_KEYWORD_DO)) {
            found |= true;
            block = parse_block(parser, (uint16_t) (depth + 1));
        } else if (has_command_arguments && (flags & PM_PARSE_ACCEPTS_DO_BLOCK) && accept1(parser, PM_TOKEN_KEYWORD_DO_BLOCK)) {
            found |= true;
            arguments->kind = PM_REDUCTION_BLOCK_CALL;
            block = parse_block(parser, (uint16_t) (depth + 1));
        }

        if (block != NULL) {
            if (arguments->block == NULL && !arguments->has_forwarding) {
                arguments->block = UP(block);
            } else {
                pm_parser_err_node(parser, UP(block), PM_ERR_ARGUMENT_BLOCK_MULTI);

                if (arguments->block != NULL) {
                    parse_arguments_append(parser, arguments, arguments->block);
                }
                arguments->block = UP(block);
            }
        }
    }

    return found;
}

/**
 * Check that the return is allowed in the current context. If it isn't, add an
 * error to the parser.
 */
static void
ensure_valid_return(pm_parser_t *parser, pm_node_t *node) {
    for (const pm_context_frame_t *frame = context_top(parser); frame->context != PM_CONTEXT_NONE; frame--) {
        switch (frame->context) {
            case PM_CONTEXT_RESCUE_ELSE:
            case PM_CONTEXT_ENSURE:
            case PM_CONTEXT_RESCUE:
            case PM_CONTEXT_RESCUE_HEADER:
            case PM_CONTEXT_BEGIN:
            case PM_CONTEXT_CASE_IN:
            case PM_CONTEXT_CASE_WHEN:
            case PM_CONTEXT_DEFAULT_PARAMS:
            case PM_CONTEXT_DEFINED:
            case PM_CONTEXT_ELSE:
            case PM_CONTEXT_ELSIF:
            case PM_CONTEXT_EMBEXPR:
            case PM_CONTEXT_FOR_INDEX:
            case PM_CONTEXT_FOR:
            case PM_CONTEXT_IF:
            case PM_CONTEXT_LOOP_PREDICATE:
            case PM_CONTEXT_MAIN:
            case PM_CONTEXT_MULTI_TARGET:
            case PM_CONTEXT_PARENS:
            case PM_CONTEXT_POSTEXE:
            case PM_CONTEXT_PREDICATE:
            case PM_CONTEXT_PREEXE:
            case PM_CONTEXT_RESCUE_MODIFIER:
            case PM_CONTEXT_TERNARY:
            case PM_CONTEXT_UNLESS:
            case PM_CONTEXT_UNTIL:
            case PM_CONTEXT_WHILE:
                // Keep iterating up the lists of contexts, because returns can
                // see through these.
                continue;
            case PM_CONTEXT_SCLASS:
                /* Since Ruby 3.4, a singleton class permits return when it
                 * opens in a method. Its body starts a fresh class scope. */
                if (parser->version >= PM_OPTIONS_VERSION_CRUBY_3_4 && !context_def_p(frame - 1)) {
                    pm_parser_err_node(parser, node, PM_ERR_RETURN_INVALID);
                }
                return;
            case PM_CONTEXT_CLASS:
            case PM_CONTEXT_MODULE:
                // These contexts are invalid for a return.
                pm_parser_err_node(parser, node, PM_ERR_RETURN_INVALID);
                return;
            case PM_CONTEXT_BLOCK_BRACES:
            case PM_CONTEXT_BLOCK_KEYWORDS:
            case PM_CONTEXT_BLOCK_PARAMETERS:
            case PM_CONTEXT_DEF_PARAMS:
            case PM_CONTEXT_DEF:
            case PM_CONTEXT_LAMBDA_BRACES:
            case PM_CONTEXT_LAMBDA_DO_END:
            case PM_CONTEXT_LAMBDA_PARAMETERS:
                // These contexts are valid for a return, and we should not
                // continue to loop.
                return;
            case PM_CONTEXT_NONE:
            case PM_CONTEXT_MAXIMUM:
                // This case should never happen.
                PRISM_ASSERT(false && "unreachable");
                break;
        }
    }
}

/**
 * Check that the block exit (next, break, redo) is allowed in the current
 * context. If it isn't, add an error to the parser.
 */
static void
ensure_valid_jump(pm_parser_t *parser, pm_node_t *node) {
    for (const pm_context_frame_t *frame = context_top(parser); frame->context != PM_CONTEXT_NONE; frame--) {
        switch (frame->context) {
            case PM_CONTEXT_BLOCK_BRACES:
            case PM_CONTEXT_BLOCK_KEYWORDS:
            case PM_CONTEXT_BLOCK_PARAMETERS:
            case PM_CONTEXT_DEFINED:
            case PM_CONTEXT_FOR:
            case PM_CONTEXT_FOR_INDEX:
            case PM_CONTEXT_LAMBDA_BRACES:
            case PM_CONTEXT_LAMBDA_DO_END:
            case PM_CONTEXT_LAMBDA_PARAMETERS:
            case PM_CONTEXT_LOOP_PREDICATE:
            case PM_CONTEXT_UNTIL:
            case PM_CONTEXT_WHILE:
                // These are the good cases. We're allowed to have a block exit
                // in these contexts.
                return;
            case PM_CONTEXT_POSTEXE:
                /* Ruby 4.1 checks block exits in END. */
                if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) return;
            PRISM_FALLTHROUGH
            case PM_CONTEXT_DEF:
            case PM_CONTEXT_DEF_PARAMS:
            case PM_CONTEXT_MAIN:
            case PM_CONTEXT_PREEXE:
            case PM_CONTEXT_SCLASS:
                /* A surrounding defined? can be outside this scope. */
                if (pm_parser_context_p(parser, PM_CONTEXT_DEFINED)) return;

                /* Defer the error because a trailing while or until can make this exit valid. */
                PRISM_ASSERT(parser->current_block_exits != NULL);
                pm_scratch_node_list_append(&parser->scratch_arena, parser->current_block_exits, node);
                return;
            case PM_CONTEXT_RESCUE_ELSE:
            case PM_CONTEXT_ENSURE:
            case PM_CONTEXT_RESCUE:
            case PM_CONTEXT_RESCUE_HEADER:
            case PM_CONTEXT_BEGIN:
            case PM_CONTEXT_CASE_IN:
            case PM_CONTEXT_CASE_WHEN:
            case PM_CONTEXT_CLASS:
            case PM_CONTEXT_DEFAULT_PARAMS:
            case PM_CONTEXT_ELSE:
            case PM_CONTEXT_ELSIF:
            case PM_CONTEXT_EMBEXPR:
            case PM_CONTEXT_IF:
            case PM_CONTEXT_MODULE:
            case PM_CONTEXT_MULTI_TARGET:
            case PM_CONTEXT_PARENS:
            case PM_CONTEXT_PREDICATE:
            case PM_CONTEXT_RESCUE_MODIFIER:
            case PM_CONTEXT_TERNARY:
            case PM_CONTEXT_UNLESS:
                // In these contexts we should continue walking up the list of
                // contexts.
                break;
            case PM_CONTEXT_NONE:
            case PM_CONTEXT_MAXIMUM:
                // This case should never happen.
                PRISM_ASSERT(false && "unreachable");
                break;
        }
    }
}

static PRISM_INLINE pm_node_t *
parse_predicate(pm_parser_t *parser, pm_binding_power_t binding_power, pm_context_t context, pm_token_t *then_keyword, uint16_t depth) {
    context_push(parser, PM_CONTEXT_PREDICATE);
    pm_diagnostic_id_t error_id = context == PM_CONTEXT_IF ? PM_ERR_CONDITIONAL_IF_PREDICATE : PM_ERR_CONDITIONAL_UNLESS_PREDICATE;
    pm_node_t *predicate = parse_value_expression(parser, binding_power, PM_PARSE_ACCEPTS_COMMAND_CALL | PM_PARSE_ACCEPTS_DO_BLOCK, error_id, (uint16_t) (depth + 1));

    // Predicates are closed by a term, a "then", or a term and then a "then".
    bool predicate_closed = accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);

    if (accept1(parser, PM_TOKEN_KEYWORD_THEN)) {
        predicate_closed = true;
        *then_keyword = parser->previous;
    }

    if (!predicate_closed) {
        pm_parser_err_current(parser, PM_ERR_CONDITIONAL_PREDICATE_TERM);
    }

    context_pop(parser);
    return predicate;
}

static PRISM_INLINE pm_node_t *
parse_conditional(pm_parser_t *parser, pm_context_t context, size_t opening_newline_index, bool if_after_else, uint16_t depth) {
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    pm_token_t keyword = parser->previous;
    pm_token_t then_keyword = { 0 };

    pm_node_t *predicate = parse_predicate(parser, PM_BINDING_POWER_COMPOSITION, context, &then_keyword, (uint16_t) (depth + 1));
    pm_statements_node_t *statements = NULL;

    /* Conditional branches inherit the enclosing command-argument state for `do`. */
    if (!match3(parser, PM_TOKEN_KEYWORD_ELSIF, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_END)) {
        statements = parse_statements(parser, context, (uint16_t) (depth + 1));
        accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
    }

    pm_node_t *parent = NULL;

    switch (context) {
        case PM_CONTEXT_IF:
            parent = UP(pm_if_node_create(parser, &keyword, predicate, NTOK2PTR(then_keyword), statements, NULL, NULL));
            break;
        case PM_CONTEXT_UNLESS:
            parent = UP(pm_unless_node_create(parser, &keyword, predicate, NTOK2PTR(then_keyword), statements));
            break;
        default:
            PRISM_ASSERT(false && "unreachable");
            break;
    }

    pm_node_t *current = parent;

    // Parse any number of elsif clauses. This will form a linked list of if
    // nodes pointing to each other from the top.
    if (context == PM_CONTEXT_IF) {
        while (match1(parser, PM_TOKEN_KEYWORD_ELSIF)) {
            if (parser_end_of_line_p(parser)) {
                pm_parser_warn_token_content(parser, &parser->current, PM_WARN_KEYWORD_EOL);
            }

            parser_warn_indentation_mismatch(parser, opening_newline_index, &keyword, false, false);
            pm_token_t elsif_keyword = parser->current;
            parser_lex(parser);

            pm_node_t *predicate = parse_predicate(parser, PM_BINDING_POWER_COMPOSITION, PM_CONTEXT_ELSIF, &then_keyword, (uint16_t) (depth + 1));
            pm_statements_node_t *statements = parse_statements(parser, PM_CONTEXT_ELSIF, (uint16_t) (depth + 1));
            accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);

            pm_node_t *elsif = UP(pm_if_node_create(parser, &elsif_keyword, predicate, NTOK2PTR(then_keyword), statements, NULL, NULL));
            ((pm_if_node_t *) current)->subsequent = elsif;
            current = elsif;
        }
    }

    if (match1(parser, PM_TOKEN_KEYWORD_ELSE)) {
        parser_warn_indentation_mismatch(parser, opening_newline_index, &keyword, false, false);
        opening_newline_index = token_newline_index(parser);

        parser_lex(parser);
        pm_token_t else_keyword = parser->previous;

        pm_statements_node_t *else_statements = parse_statements(parser, PM_CONTEXT_ELSE, (uint16_t) (depth + 1));

        accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
        parser_warn_indentation_mismatch(parser, opening_newline_index, &else_keyword, false, false);
        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_CONDITIONAL_TERM_ELSE, &keyword);

        pm_else_node_t *else_node = pm_else_node_create(parser, &else_keyword, else_statements, &parser->previous);

        switch (context) {
            case PM_CONTEXT_IF:
                ((pm_if_node_t *) current)->subsequent = UP(else_node);
                break;
            case PM_CONTEXT_UNLESS:
                ((pm_unless_node_t *) parent)->else_clause = else_node;
                break;
            default:
                PRISM_ASSERT(false && "unreachable");
                break;
        }
    } else {
        parser_warn_indentation_mismatch(parser, opening_newline_index, &keyword, if_after_else, false);
        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_CONDITIONAL_TERM, &keyword);
    }

    // Set the appropriate end location for all of the nodes in the subtree.
    switch (context) {
        case PM_CONTEXT_IF: {
            pm_node_t *current = parent;
            bool recursing = true;

            while (recursing) {
                switch (PM_NODE_TYPE(current)) {
                    case PM_IF_NODE:
                        pm_if_node_end_keyword_loc_set(parser, (pm_if_node_t *) current, &parser->previous);
                        current = ((pm_if_node_t *) current)->subsequent;
                        recursing = current != NULL;
                        break;
                    case PM_ELSE_NODE:
                        pm_else_node_end_keyword_loc_set(parser, (pm_else_node_t *) current, &parser->previous);
                        recursing = false;
                        break;
                    default: {
                        recursing = false;
                        break;
                    }
                }
            }
            break;
        }
        case PM_CONTEXT_UNLESS:
            pm_unless_node_end_keyword_loc_set(parser, (pm_unless_node_t *) parent, &parser->previous);
            break;
        default:
            PRISM_ASSERT(false && "unreachable");
            break;
    }

    pop_block_exits(parser, previous_block_exits);
    return parent;
}

/**
 * This macro allows you to define a case statement for all of the keywords.
 * It's meant to be used in a switch statement.
 */
#define PM_CASE_KEYWORD PM_TOKEN_KEYWORD___ENCODING__: case PM_TOKEN_KEYWORD___FILE__: case PM_TOKEN_KEYWORD___LINE__: \
    case PM_TOKEN_KEYWORD_ALIAS: case PM_TOKEN_KEYWORD_AND: case PM_TOKEN_KEYWORD_BEGIN: case PM_TOKEN_KEYWORD_BEGIN_UPCASE: \
    case PM_TOKEN_KEYWORD_BREAK: case PM_TOKEN_KEYWORD_CASE: case PM_TOKEN_KEYWORD_CLASS: case PM_TOKEN_KEYWORD_DEF: \
    case PM_TOKEN_KEYWORD_DEFINED: case PM_TOKEN_KEYWORD_DO: case PM_TOKEN_KEYWORD_DO_BLOCK: case PM_TOKEN_KEYWORD_DO_LAMBDA: case PM_TOKEN_KEYWORD_DO_LOOP: case PM_TOKEN_KEYWORD_ELSE: \
    case PM_TOKEN_KEYWORD_ELSIF: case PM_TOKEN_KEYWORD_END: case PM_TOKEN_KEYWORD_END_UPCASE: case PM_TOKEN_KEYWORD_ENSURE: \
    case PM_TOKEN_KEYWORD_FALSE: case PM_TOKEN_KEYWORD_FOR: case PM_TOKEN_KEYWORD_IF: case PM_TOKEN_KEYWORD_IN: \
    case PM_TOKEN_KEYWORD_MODULE: case PM_TOKEN_KEYWORD_NEXT: case PM_TOKEN_KEYWORD_NIL: case PM_TOKEN_KEYWORD_NOT: \
    case PM_TOKEN_KEYWORD_OR: case PM_TOKEN_KEYWORD_REDO: case PM_TOKEN_KEYWORD_RESCUE: case PM_TOKEN_KEYWORD_RETRY: \
    case PM_TOKEN_KEYWORD_RETURN: case PM_TOKEN_KEYWORD_SELF: case PM_TOKEN_KEYWORD_SUPER: case PM_TOKEN_KEYWORD_THEN: \
    case PM_TOKEN_KEYWORD_TRUE: case PM_TOKEN_KEYWORD_UNDEF: case PM_TOKEN_KEYWORD_UNLESS: case PM_TOKEN_KEYWORD_UNTIL: \
    case PM_TOKEN_KEYWORD_WHEN: case PM_TOKEN_KEYWORD_WHILE: case PM_TOKEN_KEYWORD_YIELD

/**
 * This macro allows you to define a case statement for all of the operators.
 * It's meant to be used in a switch statement.
 */
#define PM_CASE_OPERATOR PM_TOKEN_AMPERSAND: case PM_TOKEN_BACKTICK: case PM_TOKEN_BANG_EQUAL: \
    case PM_TOKEN_BANG_TILDE: case PM_TOKEN_BANG: case PM_TOKEN_BRACKET_LEFT_RIGHT_EQUAL: \
    case PM_TOKEN_BRACKET_LEFT_RIGHT: case PM_TOKEN_CARET: case PM_TOKEN_EQUAL_EQUAL_EQUAL: case PM_TOKEN_EQUAL_EQUAL: \
    case PM_TOKEN_EQUAL_TILDE: case PM_TOKEN_GREATER_EQUAL: case PM_TOKEN_GREATER_GREATER: case PM_TOKEN_GREATER: \
    case PM_TOKEN_LESS_EQUAL_GREATER: case PM_TOKEN_LESS_EQUAL: case PM_TOKEN_LESS_LESS: case PM_TOKEN_LESS: \
    case PM_TOKEN_MINUS: case PM_TOKEN_PERCENT: case PM_TOKEN_PIPE: case PM_TOKEN_PLUS: case PM_TOKEN_SLASH: \
    case PM_TOKEN_STAR_STAR: case PM_TOKEN_STAR: case PM_TOKEN_TILDE: case PM_TOKEN_UAMPERSAND: case PM_TOKEN_UMINUS: \
    case PM_TOKEN_UMINUS_NUM: case PM_TOKEN_UPLUS: case PM_TOKEN_USTAR: case PM_TOKEN_USTAR_STAR

/**
 * This macro allows you to define a case statement for all of the token types
 * that represent the beginning of nodes that are "primitives" in a pattern
 * matching expression.
 */
#define PM_CASE_PRIMITIVE PM_TOKEN_INTEGER: case PM_TOKEN_INTEGER_IMAGINARY: case PM_TOKEN_INTEGER_RATIONAL: \
    case PM_TOKEN_INTEGER_RATIONAL_IMAGINARY: case PM_TOKEN_FLOAT: case PM_TOKEN_FLOAT_IMAGINARY: \
    case PM_TOKEN_FLOAT_RATIONAL: case PM_TOKEN_FLOAT_RATIONAL_IMAGINARY: case PM_TOKEN_SYMBOL_BEGIN: \
    case PM_TOKEN_REGEXP_BEGIN: case PM_TOKEN_XSTRING_BEGIN: case PM_TOKEN_PERCENT_LOWER_X: case PM_TOKEN_PERCENT_LOWER_I: \
    case PM_TOKEN_PERCENT_LOWER_W: case PM_TOKEN_PERCENT_UPPER_I: case PM_TOKEN_PERCENT_UPPER_W: \
    case PM_TOKEN_STRING_BEGIN: case PM_TOKEN_KEYWORD_NIL: case PM_TOKEN_KEYWORD_SELF: case PM_TOKEN_KEYWORD_TRUE: \
    case PM_TOKEN_KEYWORD_FALSE: case PM_TOKEN_KEYWORD___FILE__: case PM_TOKEN_KEYWORD___LINE__: \
    case PM_TOKEN_KEYWORD___ENCODING__: case PM_TOKEN_MINUS_GREATER: case PM_TOKEN_HEREDOC_START: \
    case PM_TOKEN_UMINUS_NUM: case PM_TOKEN_CHARACTER_LITERAL

/**
 * This macro allows you to define a case statement for all of the token types
 * that could begin a parameter.
 */
#define PM_CASE_PARAMETER PM_TOKEN_UAMPERSAND: case PM_TOKEN_AMPERSAND: case PM_TOKEN_UDOT_DOT_DOT: \
    case PM_TOKEN_IDENTIFIER: case PM_TOKEN_LABEL: case PM_TOKEN_USTAR: case PM_TOKEN_STAR: case PM_TOKEN_STAR_STAR: \
    case PM_TOKEN_USTAR_STAR: case PM_TOKEN_CONSTANT: case PM_TOKEN_INSTANCE_VARIABLE: case PM_TOKEN_GLOBAL_VARIABLE: \
    case PM_TOKEN_CLASS_VARIABLE

/**
 * This macro allows you to define a case statement for all of the nodes that
 * can be transformed into write targets.
 */
#define PM_CASE_WRITABLE PM_CLASS_VARIABLE_READ_NODE: case PM_CONSTANT_PATH_NODE: \
    case PM_CONSTANT_READ_NODE: case PM_GLOBAL_VARIABLE_READ_NODE: case PM_LOCAL_VARIABLE_READ_NODE: \
    case PM_INSTANCE_VARIABLE_READ_NODE: case PM_MULTI_TARGET_NODE: case PM_BACK_REFERENCE_READ_NODE: \
    case PM_NUMBERED_REFERENCE_READ_NODE: case PM_IT_LOCAL_VARIABLE_READ_NODE

// Assert here that the flags are the same so that we can safely switch the type
// of the node without having to move the flags.
PM_STATIC_ASSERT(__LINE__, ((int) PM_STRING_FLAGS_FORCED_UTF8_ENCODING) == ((int) PM_ENCODING_FLAGS_FORCED_UTF8_ENCODING), "Expected the flags to match.");

/**
 * If the encoding was explicitly set through the lexing process, then we need
 * to potentially mark the string's flags to indicate how to encode it.
 */
static PRISM_INLINE pm_node_flags_t
parse_unescaped_encoding(const pm_parser_t *parser, const pm_encoding_t *explicit_encoding) {
    if (explicit_encoding != NULL) {
        if (explicit_encoding == PM_ENCODING_UTF_8_ENTRY) {
            // If the there's an explicit encoding and it's using a UTF-8 escape
            // sequence, then mark the string as UTF-8.
            return PM_STRING_FLAGS_FORCED_UTF8_ENCODING;
        } else if (parser->encoding == PM_ENCODING_US_ASCII_ENTRY) {
            // If there's a non-UTF-8 escape sequence being used, then the
            // string uses the source encoding, unless the source is marked as
            // US-ASCII. In that case the string is forced as ASCII-8BIT in
            // order to keep the string valid.
            return PM_STRING_FLAGS_FORCED_BINARY_ENCODING;
        }
    }
    return 0;
}

/**
 * Parse a node that is part of a string. If the subsequent tokens cannot be
 * parsed as a string part, then NULL is returned.
 */
static pm_node_t *
parse_string_part(pm_parser_t *parser, uint16_t depth) {
    switch (parser->current.type) {
        // Here the lexer has returned to us plain string content. In this case
        // we'll create a string node that has no opening or closing and return that
        // as the part. These kinds of parts look like:
        //
        //     "aaa #{bbb} #@ccc ddd"
        //      ^^^^      ^     ^^^^
        case PM_TOKEN_STRING_CONTENT: {
            pm_node_t *node = UP(pm_string_node_create_current_string(parser, NULL, &parser->current, NULL));
            pm_node_flag_set(node, parse_unescaped_encoding(parser, parser->explicit_encoding));

            parser_lex(parser);
            return node;
        }
        // Here the lexer has returned the beginning of an embedded expression. In
        // that case we'll parse the inner statements and return that as the part.
        // These kinds of parts look like:
        //
        //     "aaa #{bbb} #@ccc ddd"
        //          ^^^^^^
        case PM_TOKEN_EMBEXPR_BEGIN: {
            // Ruby disallows seeing encoding around interpolation in strings,
            // even though it is known at parse time.
            parser->explicit_encoding = NULL;

            pm_lex_state_t state = parser->lex_state;
            int brace_nesting = parser->brace_nesting;

            parser->brace_nesting = 0;
            lex_state_set(parser, PM_LEX_STATE_BEG);
            parser_lex(parser);

            pm_token_t opening = parser->previous;
            pm_statements_node_t *statements = NULL;

            if (!match3(parser, PM_TOKEN_EMBEXPR_END, PM_TOKEN_HEREDOC_END, PM_TOKEN_EOF)) {
                statements = parse_statements(parser, PM_CONTEXT_EMBEXPR, (uint16_t) (depth + 1));
            }

            parser->brace_nesting = brace_nesting;
            lex_state_set(parser, state);
            expect1(parser, PM_TOKEN_EMBEXPR_END, PM_ERR_EMBEXPR_END);

            // If this set of embedded statements only contains a single
            // statement, then Ruby does not consider it as a possible statement
            // that could emit a line event.
            if (statements != NULL && statements->body.size == 1) {
                pm_node_flag_unset(statements->body.nodes[0], PM_NODE_FLAG_NEWLINE);
            }

            return UP(pm_embedded_statements_node_create(parser, &opening, statements, &parser->previous));
        }

        // Here the lexer has returned the beginning of an embedded variable.
        // In that case we'll parse the variable and create an appropriate node
        // for it and then return that node. These kinds of parts look like:
        //
        //     "aaa #{bbb} #@ccc ddd"
        //                 ^^^^^
        case PM_TOKEN_EMBVAR: {
            // Ruby disallows seeing encoding around interpolation in strings,
            // even though it is known at parse time.
            parser->explicit_encoding = NULL;

            lex_state_set(parser, PM_LEX_STATE_BEG);
            parser_lex(parser);

            pm_token_t operator = parser->previous;
            pm_node_t *variable;

            switch (parser->current.type) {
                // In this case a back reference is being interpolated. We'll
                // create a global variable read node.
                case PM_TOKEN_BACK_REFERENCE:
                    parser_lex(parser);
                    variable = UP(pm_back_reference_read_node_create(parser, &parser->previous));
                    break;
                // In this case an nth reference is being interpolated. We'll
                // create a global variable read node.
                case PM_TOKEN_NUMBERED_REFERENCE:
                    parser_lex(parser);
                    variable = UP(pm_numbered_reference_read_node_create(parser, &parser->previous));
                    break;
                // In this case a global variable is being interpolated. We'll
                // create a global variable read node.
                case PM_TOKEN_GLOBAL_VARIABLE:
                    parser_lex(parser);
                    variable = UP(pm_global_variable_read_node_create(parser, &parser->previous));
                    break;
                // In this case an instance variable is being interpolated.
                // We'll create an instance variable read node.
                case PM_TOKEN_INSTANCE_VARIABLE:
                    parser_lex(parser);
                    variable = UP(pm_instance_variable_read_node_create(parser, &parser->previous));
                    break;
                // In this case a class variable is being interpolated. We'll
                // create a class variable read node.
                case PM_TOKEN_CLASS_VARIABLE:
                    parser_lex(parser);
                    variable = UP(pm_class_variable_read_node_create(parser, &parser->previous));
                    break;
                // We can hit here if we got an invalid token. In that case
                // we'll not attempt to lex this token and instead just return a
                // missing node.
                default:
                    expect1(parser, PM_TOKEN_IDENTIFIER, PM_ERR_EMBVAR_INVALID);
                    variable = UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0));
                    break;
            }

            return UP(pm_embedded_variable_node_create(parser, &operator, variable));
        }
        default:
            parse_discard_token(parser, depth);
            pm_parser_err_previous(parser, PM_ERR_CANNOT_PARSE_STRING_PART);
            return NULL;
    }
}

/**
 * When creating a symbol, unary operators that cannot be binary operators
 * automatically drop trailing `@` characters. This happens at the parser level,
 * such that `~@` is parsed as `~` and `!@` is parsed as `!`. We do that here.
 */
static const uint8_t *
parse_operator_symbol_name(const pm_token_t *name) {
    switch (name->type) {
        case PM_TOKEN_TILDE:
        case PM_TOKEN_BANG:
            if (name->end[-1] == '@') return name->end - 1;
        PRISM_FALLTHROUGH
        default:
            return name->end;
    }
}

static pm_node_t *
parse_operator_symbol(pm_parser_t *parser, const pm_token_t *opening, pm_lex_state_t next_state) {
    pm_symbol_node_t *symbol = pm_symbol_node_create(parser, opening, &parser->current, NULL);
    const uint8_t *end = parse_operator_symbol_name(&parser->current);

    if (next_state != PM_LEX_STATE_NONE) lex_state_set(parser, next_state);
    parser_lex(parser);

    pm_string_shared_init(&symbol->unescaped, parser->previous.start, end);
    pm_node_flag_set(UP(symbol), PM_SYMBOL_FLAGS_FORCED_US_ASCII_ENCODING);

    return UP(symbol);
}

typedef enum {
    PM_STRING_CONCAT_NEUTRAL,
    PM_STRING_CONCAT_SIGNIFICANT,
    PM_STRING_CONCAT_INVALID
} pm_string_concat_result_t;

typedef struct {
    pm_node_list_t list;
    const pm_encoding_t *encoding;
    bool invalid_encoding;
    bool dedent;
} pm_string_parts_t;

static PRISM_INLINE pm_string_concat_result_t pm_string_parts_append(pm_parser_t *parser, pm_string_parts_t *parts, pm_node_t *part);
static pm_node_t *pm_string_parts_to_symbol(pm_parser_t *parser, const pm_token_t *opening, pm_string_parts_t *parts, const pm_token_t *closing);

/**
 * Parse a symbol node. This function will get called immediately after finding
 * a symbol opening token. This handles parsing bare symbols and interpolated
 * symbols.
 */
static pm_node_t *
parse_symbol(pm_parser_t *parser, pm_lex_state_t next_state, uint16_t depth) {
    pm_lex_mode_t lex_mode = *parser->lex_modes.current;
    parser_lex(parser);

    const pm_token_t opening = parser->previous;

    if (lex_mode.mode != PM_LEX_STRING) {
        /* A bare symbol ends an expression unless alias expects another name. */
        lex_state_set(parser, next_state == PM_LEX_STATE_NONE ? PM_LEX_STATE_END : next_state);

        switch (parser->current.type) {
            case PM_CASE_OPERATOR:
                return parse_operator_symbol(parser, &opening, PM_LEX_STATE_NONE);
            case PM_TOKEN_IDENTIFIER:
            case PM_TOKEN_CONSTANT:
            case PM_TOKEN_INSTANCE_VARIABLE:
            case PM_TOKEN_METHOD_NAME:
            case PM_TOKEN_CLASS_VARIABLE:
            case PM_TOKEN_GLOBAL_VARIABLE:
            case PM_TOKEN_NUMBERED_REFERENCE:
            case PM_TOKEN_BACK_REFERENCE:
            case PM_CASE_KEYWORD:
                parser_lex(parser);
                break;
            default:
                expect2(parser, PM_TOKEN_IDENTIFIER, PM_TOKEN_METHOD_NAME, PM_ERR_SYMBOL_INVALID);
                break;
        }

        pm_symbol_node_t *symbol = pm_symbol_node_create(parser, &opening, &parser->previous, NULL);
        pm_string_shared_init(&symbol->unescaped, parser->previous.start, parser->previous.end);
        pm_node_flag_set(UP(symbol), parse_symbol_encoding(parser, parser->explicit_encoding, &parser->previous, &symbol->unescaped, false));

        return UP(symbol);
    }

    if (lex_mode.as.string.interpolation) {
        // If we have the end of the symbol, then we can return an empty symbol.
        if (match1(parser, PM_TOKEN_STRING_END)) {
            if (next_state != PM_LEX_STATE_NONE) lex_state_set(parser, next_state);
            parser_lex(parser);
            pm_token_t content = {
                .type = PM_TOKEN_STRING_CONTENT,
                .start = parser->previous.start,
                .end = parser->previous.start
            };

            return UP(pm_symbol_node_create(parser, &opening, &content, &parser->previous));
        }

        // Now we can parse the first part of the symbol.
        pm_node_t *part = parse_string_part(parser, (uint16_t) (depth + 1));

        // If we got a string part, then it's possible that we could transform
        // what looks like an interpolated symbol into a regular symbol.
        if (part && PM_NODE_TYPE_P(part, PM_STRING_NODE) && match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
            if (next_state != PM_LEX_STATE_NONE) lex_state_set(parser, next_state);
            expect1(parser, PM_TOKEN_STRING_END, PM_ERR_SYMBOL_TERM_INTERPOLATED);

            return UP(pm_string_node_to_symbol_node(parser, (pm_string_node_t *) part, &opening, &parser->previous));
        }

        pm_string_parts_t parts = { 0 };
        if (part) pm_string_parts_append(parser, &parts, part);

        while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
            if ((part = parse_string_part(parser, (uint16_t) (depth + 1))) != NULL) {
                pm_string_parts_append(parser, &parts, part);
            }
        }

        if (next_state != PM_LEX_STATE_NONE) lex_state_set(parser, next_state);
        if (match1(parser, PM_TOKEN_EOF)) {
            pm_parser_err_token(parser, &opening, PM_ERR_SYMBOL_TERM_INTERPOLATED);
            return pm_string_parts_to_symbol(parser, &opening, &parts, NULL);
        }

        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_SYMBOL_TERM_INTERPOLATED);
        return pm_string_parts_to_symbol(parser, &opening, &parts, &parser->previous);
    }

    pm_token_t content;
    pm_string_t unescaped;

    if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
        content = parser->current;
        unescaped = parser->current_string;
        parser_lex(parser);

        // If we have two string contents in a row, then the content of this
        // symbol is split because of heredoc contents. This looks like:
        //
        // <<A; :'a
        // A
        // b'
        //
        // In this case, the best way we have to represent this is as an
        // interpolated string node, so that's what we'll do here.
        if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
            pm_node_list_t parts = { 0 };
            pm_node_t *part = UP(pm_string_node_create_unescaped(parser, NULL, &content, NULL, &unescaped));
            pm_node_list_open_append(&parser->node_chunks, &parts, part);

            part = UP(pm_string_node_create_unescaped(parser, NULL, &parser->current, NULL, &parser->current_string));
            pm_node_list_open_append(&parser->node_chunks, &parts, part);

            if (next_state != PM_LEX_STATE_NONE) {
                lex_state_set(parser, next_state);
            }

            parser_lex(parser);
            expect1(parser, PM_TOKEN_STRING_END, PM_ERR_SYMBOL_TERM_DYNAMIC);

            return UP(pm_interpolated_symbol_node_create(parser, &opening, &opening, &parts, &parser->previous));
        }
    } else {
        content = (pm_token_t) { .type = PM_TOKEN_STRING_CONTENT, .start = parser->previous.end, .end = parser->previous.end };
        pm_string_shared_init(&unescaped, content.start, content.end);
    }

    if (next_state != PM_LEX_STATE_NONE) {
        lex_state_set(parser, next_state);
    }

    const pm_token_t *closing = NULL;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_SYMBOL_TERM_DYNAMIC);
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_SYMBOL_TERM_DYNAMIC);
        closing = &parser->previous;
    }

    return UP(pm_symbol_node_create_unescaped(parser, &opening, &content, closing, &unescaped, parse_symbol_encoding(parser, parser->explicit_encoding, &content, &unescaped, false)));
}

/**
 * Parse an argument to undef which can either be a bare word, a symbol, a
 * constant, or an interpolated symbol.
 */
static PRISM_INLINE pm_node_t *
parse_undef_argument(pm_parser_t *parser, uint16_t depth) {
    switch (parser->current.type) {
        case PM_CASE_OPERATOR:
            return parse_operator_symbol(parser, NULL, PM_LEX_STATE_NONE);
        case PM_CASE_KEYWORD:
        case PM_TOKEN_CONSTANT:
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME: {
            parser_lex(parser);

            pm_symbol_node_t *symbol = pm_symbol_node_create(parser, NULL, &parser->previous, NULL);
            pm_string_shared_init(&symbol->unescaped, parser->previous.start, parser->previous.end);
            pm_node_flag_set(UP(symbol), parse_symbol_encoding(parser, parser->explicit_encoding, &parser->previous, &symbol->unescaped, false));

            return UP(symbol);
        }
        case PM_TOKEN_SYMBOL_BEGIN:
            return parse_symbol(parser, PM_LEX_STATE_NONE, (uint16_t) (depth + 1));
        default:
            pm_parser_err_current(parser, PM_ERR_UNDEF_ARGUMENT);
            return UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0));
    }
}

/**
 * Parse an argument to alias which can either be a bare word, a symbol, an
 * interpolated symbol or a global variable. If this is the first argument, then
 * we need to set the lex state to PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM
 * between the first and second arguments.
 */
static PRISM_INLINE pm_node_t *
parse_alias_argument(pm_parser_t *parser, bool first, uint16_t depth) {
    switch (parser->current.type) {
        case PM_CASE_OPERATOR:
            return parse_operator_symbol(parser, NULL, first ? PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM : PM_LEX_STATE_NONE);
        case PM_CASE_KEYWORD:
        case PM_TOKEN_CONSTANT:
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME: {
            if (first) lex_state_set(parser, PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM);
            parser_lex(parser);

            pm_symbol_node_t *symbol = pm_symbol_node_create(parser, NULL, &parser->previous, NULL);
            pm_string_shared_init(&symbol->unescaped, parser->previous.start, parser->previous.end);
            pm_node_flag_set(UP(symbol), parse_symbol_encoding(parser, parser->explicit_encoding, &parser->previous, &symbol->unescaped, false));

            return UP(symbol);
        }
        case PM_TOKEN_SYMBOL_BEGIN:
            return parse_symbol(parser, first ? PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM : PM_LEX_STATE_NONE, (uint16_t) (depth + 1));
        case PM_TOKEN_BACK_REFERENCE:
            parser_lex(parser);
            return UP(pm_back_reference_read_node_create(parser, &parser->previous));
        case PM_TOKEN_NUMBERED_REFERENCE:
            parser_lex(parser);
            return UP(pm_numbered_reference_read_node_create(parser, &parser->previous));
        case PM_TOKEN_GLOBAL_VARIABLE:
            parser_lex(parser);
            return UP(pm_global_variable_read_node_create(parser, &parser->previous));
        default:
            pm_parser_err_current(parser, PM_ERR_ALIAS_ARGUMENT);
            return UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0));
    }
}

/**
 * Resolve an identifier to a local variable or implicit parameter read.
 * Return NULL if the name is a method call.
 */
static pm_node_t *
parse_variable(pm_parser_t *parser, const pm_token_t *name) {
    pm_constant_id_t name_id = pm_parser_constant_id_token(parser, name);
    int depth;
    bool is_numbered_param = pm_token_is_numbered_parameter(parser, PM_TOKEN_START(parser, name), PM_TOKEN_LENGTH(name));

    if (!is_numbered_param && ((depth = pm_parser_local_depth_constant_id(parser, name_id)) != -1)) {
        return UP(pm_local_variable_read_node_create_constant_id(parser, name, name_id, (uint32_t) depth, false));
    }

    pm_scope_t *current_scope = parser->current_scope;
    if (!current_scope->closed && !(current_scope->parameters & PM_SCOPE_PARAMETERS_IMPLICIT_DISALLOWED)) {
        if (is_numbered_param) {
            // When you use a numbered parameter, it implies the existence of
            // all of the locals that exist before it. For example, referencing
            // _2 means that _1 must exist. Therefore here we loop through all
            // of the possibilities and add them into the constant pool.
            uint8_t maximum = (uint8_t) (name->start[1] - '0');
            for (uint8_t number = 1; number <= maximum; number++) {
                pm_parser_local_add_constant(parser, pm_numbered_parameter_names[number - 1], 2);
            }

            if (!match1(parser, PM_TOKEN_EQUAL)) {
                parser->current_scope->parameters |= PM_SCOPE_PARAMETERS_NUMBERED_FOUND;
            }

            pm_node_t *node = UP(pm_local_variable_read_node_create_constant_id(parser, name, name_id, 0, false));
            pm_scratch_node_list_append(&parser->scratch_arena, &current_scope->implicit_parameters, node);

            return node;
        } else if ((parser->version >= PM_OPTIONS_VERSION_CRUBY_3_4) && pm_token_is_it(name->start, name->end)) {
            pm_node_t *node = UP(pm_it_local_variable_read_node_create(parser, name));
            pm_scratch_node_list_append(&parser->scratch_arena, &current_scope->implicit_parameters, node);

            return node;
        }
    }

    return NULL;
}

/**
 * Parse an identifier into either a local variable read or a call.
 */
static pm_node_t *
parse_variable_call(pm_parser_t *parser) {
    pm_node_flags_t flags = 0;

    if (!match1(parser, PM_TOKEN_PARENTHESIS_LEFT) && (parser->previous.end[-1] != '!') && (parser->previous.end[-1] != '?')) {
        pm_node_t *node = parse_variable(parser, &parser->previous);
        if (node != NULL) return node;
        flags |= PM_CALL_NODE_FLAGS_VARIABLE_CALL;
    }

    pm_call_node_t *node = pm_call_node_variable_call_create(parser, &parser->previous);
    pm_node_flag_set(UP(node), flags);

    return UP(node);
}

/**
 * Parse the method definition name based on the current token available on the
 * parser. If it does not match a valid method definition name, then a missing
 * token is returned.
 */
static PRISM_INLINE pm_token_t
parse_method_definition_name(pm_parser_t *parser) {
    switch (parser->current.type) {
        case PM_CASE_KEYWORD:
        case PM_TOKEN_CONSTANT:
        case PM_TOKEN_METHOD_NAME:
            parser_lex(parser);
            return parser->previous;
        case PM_TOKEN_IDENTIFIER:
            pm_refute_numbered_parameter_at(parser, TOK2LOC(parser, &parser->current));
            parser_lex(parser);
            return parser->previous;
        case PM_CASE_OPERATOR:
            lex_state_set(parser, PM_LEX_STATE_ENDFN);
            parser_lex(parser);
            return parser->previous;
        default:
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_DEF_NAME, parser->current.type);
            return (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    }
}

static void
parse_heredoc_dedent_string(pm_arena_t *arena, pm_string_t *string, size_t common_whitespace) {
    const uint8_t *source = pm_string_source(string);
    size_t length = pm_string_length(string);
    size_t trimmed_whitespace = 0;

    while (length && trimmed_whitespace < common_whitespace) {
        if (*source == ' ') {
            trimmed_whitespace++;
        } else if (*source == '\t') {
            // Keep a tab that would extend past the common indentation.
            trimmed_whitespace = (trimmed_whitespace / PM_TAB_WHITESPACE_SIZE + 1) * PM_TAB_WHITESPACE_SIZE;
            if (trimmed_whitespace > common_whitespace) break;
        } else {
            break;
        }

        source++;
        length--;
    }

    if (length) {
        const uint8_t *dedented = pm_arena_memdup(arena, source, length, PRISM_ALIGNOF(uint8_t));
        pm_string_init(string, dedented, length);
    } else {
        *string = PM_STRING_EMPTY;
    }
}

/**
 * If we end up trimming all of the whitespace from a node and it isn't
 * part of a line continuation, then we'll drop it from the list entirely.
 */
static PRISM_INLINE bool
heredoc_dedent_discard_string_node(pm_parser_t *parser, pm_string_node_t *string_node) {
    if (string_node->unescaped.length == 0) {
        const uint8_t *cursor = parser->start + PM_LOCATION_START(&string_node->content_loc);
        return pm_memchr_boundary(cursor, '\\', string_node->content_loc.length, parser->encoding) == NULL;
    }
    return false;
}

static bool
pm_string_concat_literal_encoding(const pm_node_t *value, const pm_encoding_t *source_encoding, const pm_encoding_t **encoding) {
    if (value == NULL) {
        return false;
    }

    if (PM_NODE_TYPE_P(value, PM_STRING_NODE)) {
        const pm_string_node_t *string = (const pm_string_node_t *) value;
        *encoding = pm_string_ascii_only_p(&string->unescaped) ? NULL : pm_string_node_encoding(string, source_encoding);
        return true;
    }

    if (!PM_NODE_TYPE_P(value, PM_INTERPOLATED_STRING_NODE)) {
        return false;
    }

    switch (value->flags & PM_STRING_CONCAT_ENCODING_MASK) {
        case PM_STRING_CONCAT_ENCODING_ASCII_ONLY:
            *encoding = NULL;
            return true;
        case PM_STRING_CONCAT_ENCODING_SOURCE:
            *encoding = source_encoding;
            return true;
        case PM_STRING_CONCAT_ENCODING_UTF8:
            *encoding = PM_ENCODING_UTF_8_ENTRY;
            return true;
        case PM_STRING_CONCAT_ENCODING_BINARY:
            *encoding = PM_ENCODING_ASCII_8BIT_ENTRY;
            return true;
        default:
            return false;
    }
}

/* Check one operand in a run of literal string parts. */
static pm_string_concat_result_t
pm_string_concat_encoding(pm_parser_t *parser, const pm_node_t *part, const pm_encoding_t **left) {
    const pm_node_t *value = part;
    if (PM_NODE_TYPE_P(part, PM_EMBEDDED_STATEMENTS_NODE)) {
        value = pm_statements_node_single_expression_unwrap(((const pm_embedded_statements_node_t *) part)->statements);
    }

    const pm_encoding_t *right = NULL;
    if (!pm_string_concat_literal_encoding(value, parser->encoding, &right)) {
        *left = NULL;
        return PM_STRING_CONCAT_SIGNIFICANT;
    }

    if (right == NULL) return PM_STRING_CONCAT_NEUTRAL;
    if (pm_encoding_concat(left, right)) return PM_STRING_CONCAT_SIGNIFICANT;

    pm_diagnostic_list_append_slice_slice(
        &parser->metadata_arena, &parser->error_list, part->location.start, part->location.length,
        PM_ERR_STRING_CONCATENATION_ENCODING, pm_encoding_string(*left), pm_encoding_string(right)
    );

    /* The next operand starts a fresh run after an incompatible pair. */
    *left = NULL;
    return PM_STRING_CONCAT_INVALID;
}

/**
 * Trim the common indentation and check the encodings of consecutive literal
 * parts. Return false on the first incompatible pair, after finishing the trim.
 */
static bool
parse_heredoc_dedent(pm_parser_t *parser, pm_node_list_t *nodes, size_t common_whitespace, const pm_encoding_t **encoding) {
    bool valid_encoding = true;

    // The next node should be dedented if it's the first node in the list or if
    // it follows a string node.
    bool dedent_next = true;

    // Iterate over all nodes, and trim whitespace accordingly. We're going to
    // keep around two indices: a read and a write.
    uint32_t write_index = 0;

    pm_node_t *node;
    PM_NODE_LIST_FOREACH(nodes, read_index, node) {
        if (parser->encoding_changed && valid_encoding) {
            valid_encoding = pm_string_concat_encoding(parser, node, encoding) != PM_STRING_CONCAT_INVALID;
        }

        // We're not manipulating child nodes that aren't strings. In this case
        // we'll skip past it and indicate that the subsequent node should not
        // be dedented.
        if (!PM_NODE_TYPE_P(node, PM_STRING_NODE)) {
            nodes->nodes[write_index++] = node;
            dedent_next = false;
            continue;
        }

        pm_string_node_t *string_node = ((pm_string_node_t *) node);
        if (dedent_next) {
            parse_heredoc_dedent_string(parser->arena, &string_node->unescaped, common_whitespace);
        }

        if (heredoc_dedent_discard_string_node(parser, string_node)) {
        } else {
            nodes->nodes[write_index++] = node;
        }

        // We always dedent the next node if it follows a string node.
        dedent_next = true;
    }

    nodes->size = write_index;
    return valid_encoding;
}

/**
 * Return a string content token at a particular location that is empty.
 */
static pm_token_t
parse_strings_empty_content(const uint8_t *location) {
    return (pm_token_t) { .type = PM_TOKEN_STRING_CONTENT, .start = location, .end = location };
}

/* Check the join in source order and return the result for its first part. */
static PRISM_INLINE pm_string_concat_result_t
pm_string_parts_append_operand(pm_parser_t *parser, pm_string_parts_t *parts, pm_node_t *part, const pm_node_t *first, const pm_node_t *last) {
    pm_string_concat_result_t result = PM_STRING_CONCAT_NEUTRAL;
    if (parser->encoding_changed) {
        if (first != NULL) result = pm_string_concat_encoding(parser, first, &parts->encoding);
        if (result == PM_STRING_CONCAT_INVALID) {
            parts->invalid_encoding = true;
        } else if (first == NULL || first != last) {
            /* Interpolation separates the leading text from the trailing text. */
            parts->encoding = NULL;
            if (last != NULL) pm_string_concat_encoding(parser, last, &parts->encoding);
        }
    }

    pm_node_list_open_append(&parser->node_chunks, &parts->list, part);
    return result;
}

static PRISM_INLINE pm_string_concat_result_t
pm_string_parts_append(pm_parser_t *parser, pm_string_parts_t *parts, pm_node_t *part) {
    return pm_string_parts_append_operand(parser, parts, part, part, part);
}

static void
pm_interpolated_string_node_static_flags_clear(pm_node_t *node) {
    pm_node_flag_unset(
        node,
        PM_NODE_FLAG_STATIC_LITERAL | PM_INTERPOLATED_STRING_NODE_FLAGS_STATIC_VALUE |
        PM_INTERPOLATED_STRING_NODE_FLAGS_FROZEN | PM_INTERPOLATED_STRING_NODE_FLAGS_MUTABLE
    );
}

static pm_node_t *
pm_string_parts_to_string(pm_parser_t *parser, const pm_token_t *opening, pm_string_parts_t *parts, const pm_token_t *closing) {
    pm_node_t *node = UP(pm_interpolated_string_node_create(parser, opening, &parts->list, closing, parts->dedent));

    if (parts->invalid_encoding) {
        pm_interpolated_string_node_static_flags_clear(node);
    }

    return node;
}

static pm_node_t *
pm_string_parts_to_symbol(pm_parser_t *parser, const pm_token_t *opening, pm_string_parts_t *parts, const pm_token_t *closing) {
    /* Only validate the joined bytes of a quoted symbol once it is closed. */
    const pm_token_t *error_token = closing != NULL ? opening : NULL;
    /* A %I element has no opener of its own. Report errors on its last part. */
    if (opening == NULL) error_token = &parser->previous;
    pm_node_t *node = UP(pm_interpolated_symbol_node_create(parser, opening, error_token, &parts->list, closing));
    if (parts->invalid_encoding) pm_node_flag_unset(node, PM_NODE_FLAG_STATIC_LITERAL);
    return node;
}

/**
 * Parse a set of strings that could be concatenated together.
 */
static PRISM_INLINE pm_node_t *
parse_strings(pm_parser_t *parser, pm_node_t *current, const pm_encoding_t *current_encoding, bool accepts_label, uint16_t depth) {
    PRISM_ASSERT(parser->current.type == PM_TOKEN_STRING_BEGIN);
    pm_string_parts_t container = { .encoding = current_encoding };
    const pm_node_t *current_tail = current;
    bool plain_literals = true;

    while (match1(parser, PM_TOKEN_STRING_BEGIN)) {
        pm_node_t *node = NULL;
        pm_node_t *first_part = NULL;

        // Here we have found a string literal. We'll parse it and add it to
        // the list of strings.
        const pm_lex_mode_t *lex_mode = parser->lex_modes.current;
        PRISM_ASSERT(lex_mode->mode == PM_LEX_STRING);
        bool lex_interpolation = lex_mode->as.string.interpolation;
        bool label_allowed = lex_mode->as.string.label_allowed && accepts_label;

        pm_token_t opening = parser->current;
        parser_lex(parser);

        /* Lexing the value after a quoted label can set a new explicit encoding. */
        const pm_encoding_t *explicit_encoding = parser->explicit_encoding;

        if (match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
            expect1(parser, PM_TOKEN_STRING_END, PM_ERR_STRING_LITERAL_EOF);
            // If we get here, then we have an end immediately after a
            // start. In that case we'll create an empty content token and
            // return an uninterpolated string.
            pm_token_t content = parse_strings_empty_content(parser->previous.start);
            pm_string_node_t *string = pm_string_node_create(parser, &opening, &content, &parser->previous);

            pm_string_shared_init(&string->unescaped, content.start, content.end);
            node = UP(string);
        } else if (accept1(parser, PM_TOKEN_LABEL_END)) {
            // If we get here, then we have an end of a label immediately
            // after a start. In that case we'll create an empty symbol
            // node.
            pm_symbol_node_t *symbol = pm_symbol_node_create(parser, &opening, NULL, &parser->previous);
            pm_string_shared_init(&symbol->unescaped, parser->previous.start, parser->previous.start);
            node = UP(symbol);

            if (!label_allowed) pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_LABEL);
        } else if (!lex_interpolation) {
            // If we don't accept interpolation then we expect the string to
            // start with a single string content node.
            pm_string_t unescaped;
            pm_token_t content;

            if (match1(parser, PM_TOKEN_EOF)) {
                unescaped = PM_STRING_EMPTY;
                content = (pm_token_t) { .type = PM_TOKEN_STRING_CONTENT, .start = parser->start, .end = parser->start };
            } else {
                unescaped = parser->current_string;
                expect1(parser, PM_TOKEN_STRING_CONTENT, PM_ERR_EXPECT_STRING_CONTENT);
                content = parser->previous;
            }

            /* A pending heredoc can split a single-quoted string or label
             * into multiple content tokens with separate source locations. */
            if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
                pm_node_list_t parts = { 0 };
                pm_node_t *part = UP(pm_string_node_create_unescaped(parser, NULL, &content, NULL, &unescaped));
                pm_node_list_open_append(&parser->node_chunks, &parts, part);

                do {
                    part = UP(pm_string_node_create_current_string(parser, NULL, &parser->current, NULL));
                    pm_node_list_open_append(&parser->node_chunks, &parts, part);
                    parser_lex(parser);
                } while (match1(parser, PM_TOKEN_STRING_CONTENT));

                if (accept1(parser, PM_TOKEN_LABEL_END)) {
                    node = UP(pm_interpolated_symbol_node_create(parser, &opening, &opening, &parts, &parser->previous));
                    if (!label_allowed) pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_LABEL);
                } else {
                    expect1(parser, PM_TOKEN_STRING_END, PM_ERR_STRING_LITERAL_EOF);
                    node = UP(pm_interpolated_string_node_create(parser, &opening, &parts, &parser->previous, false));
                }
            } else if (accept1(parser, PM_TOKEN_LABEL_END)) {
                node = UP(pm_symbol_node_create_unescaped(parser, &opening, &content, &parser->previous, &unescaped, parse_symbol_encoding(parser, explicit_encoding, &content, &unescaped, true)));
                if (!label_allowed) pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_LABEL);
            } else if (match1(parser, PM_TOKEN_EOF)) {
                pm_parser_err_token(parser, &opening, PM_ERR_STRING_LITERAL_EOF);
                node = UP(pm_string_node_create_unescaped(parser, &opening, &content, &parser->current, &unescaped));
            } else if (accept1(parser, PM_TOKEN_STRING_END)) {
                node = UP(pm_string_node_create_unescaped(parser, &opening, &content, &parser->previous, &unescaped));
            } else {
                pm_parser_err_token_type(parser, &parser->previous, PM_ERR_STRING_LITERAL_TERM, parser->previous.type);
                parser->previous.start = parser->previous.end;
                parser->previous.type = 0;
                node = UP(pm_string_node_create_unescaped(parser, &opening, &content, &parser->previous, &unescaped));
            }
        } else if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
            // In this case we've hit string content so we know the string
            // at least has something in it. We'll need to check if the
            // following token is the end (in which case we can return a
            // plain string) or if it's not then it has interpolation.
            pm_token_t content = parser->current;
            pm_string_t unescaped = parser->current_string;
            bool joined_at_eof = lex_mode->as.string.joined_at_eof;
            parser_lex(parser);

            if (match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
                node = UP(pm_string_node_create_unescaped(parser, &opening, &content, &parser->current, &unescaped));
                pm_node_flag_set(node, parse_unescaped_encoding(parser, explicit_encoding));

                if (!accept1(parser, PM_TOKEN_STRING_END)) {
                    if (joined_at_eof) {
                        /* Keep the diagnostic used when the lexer returned
                         * this content in multiple parts. */
                        pm_parser_err_token(parser, &opening, PM_ERR_STRING_INTERPOLATED_TERM);
                    } else {
                        /* Point at the last line of content when the string
                         * ends in a newline. */
                        const uint8_t *location = parser->previous.end;
                        if (location > parser->start && location[-1] == '\n') location--;
                        pm_parser_err(parser, U32(location - parser->start), 0, PM_ERR_STRING_LITERAL_EOF);
                    }

                    parser->previous.start = parser->previous.end;
                    parser->previous.type = 0;
                }
            } else if (accept1(parser, PM_TOKEN_LABEL_END)) {
                node = UP(pm_symbol_node_create_unescaped(parser, &opening, &content, &parser->previous, &unescaped, parse_symbol_encoding(parser, explicit_encoding, &content, &unescaped, true)));
                if (!label_allowed) pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_LABEL);
            } else {
                first_part = UP(pm_string_node_create_unescaped(parser, NULL, &parser->previous, NULL, &unescaped));
                pm_node_flag_set(first_part, parse_unescaped_encoding(parser, explicit_encoding));
            }
        }

        const pm_node_t *last_part = node;
        if (node == NULL) {
            /* Interpolated strings can start with literal text or with an interpolation. */
            pm_string_parts_t parts = { 0 };
            if (first_part != NULL) {
                if (pm_string_parts_append(parser, &parts, first_part) == PM_STRING_CONCAT_NEUTRAL) first_part = NULL;
                last_part = first_part;
            }

            while (!match3(parser, PM_TOKEN_STRING_END, PM_TOKEN_LABEL_END, PM_TOKEN_EOF)) {
                pm_node_t *part = parse_string_part(parser, (uint16_t) (depth + 1));
                if (part != NULL && pm_string_parts_append(parser, &parts, part) != PM_STRING_CONCAT_NEUTRAL) {
                    if (first_part == NULL) first_part = part;
                    last_part = part;
                }
            }

            /* An all-ASCII operand carries the previous encoding through. */
            if (first_part == NULL && parts.list.size > 0) {
                first_part = pm_node_list_open_last(&parts.list);
                last_part = first_part;
            }
            if (parts.invalid_encoding) {
                first_part = NULL;
                if (parts.encoding == NULL) last_part = NULL;
            }

            if (accept1(parser, PM_TOKEN_LABEL_END)) {
                node = pm_string_parts_to_symbol(parser, &opening, &parts, &parser->previous);
                if (!label_allowed) pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_LABEL);
            } else if (match1(parser, PM_TOKEN_EOF)) {
                pm_parser_err_token(parser, &opening, PM_ERR_STRING_INTERPOLATED_TERM);
                node = pm_string_parts_to_string(parser, &opening, &parts, &parser->current);
            } else {
                expect1(parser, PM_TOKEN_STRING_END, PM_ERR_STRING_INTERPOLATED_TERM);
                node = pm_string_parts_to_string(parser, &opening, &parts, &parser->previous);
            }
        } else {
            first_part = node;
        }

        if (current == NULL) {
            // If the node we just parsed is a symbol node, then we can't
            // concatenate it with anything else, so we can now return that
            // node.
            if (PM_NODE_TYPE_P(node, PM_SYMBOL_NODE) || PM_NODE_TYPE_P(node, PM_INTERPOLATED_SYMBOL_NODE)) {
                return node;
            }

            // If we don't already have a node, then it's fine and we can just
            // set the result to be the node we just parsed.
            current = node;
            current_tail = last_part;
        } else {
            // Otherwise we need to check the type of the node we just parsed.
            // If it cannot be concatenated with the previous node, then we'll
            // need to add a syntax error.
            if (!PM_NODE_TYPE_P(node, PM_STRING_NODE)) {
                plain_literals = false;
                if (!PM_NODE_TYPE_P(node, PM_INTERPOLATED_STRING_NODE)) {
                    pm_parser_err_node(parser, node, PM_ERR_STRING_CONCATENATION);
                    first_part = NULL;
                    last_part = NULL;
                }
            }

            // If we haven't already started the parts of our container for
            // concatenation, we'll do that now.
            if (container.list.size == 0) {
                if (!PM_NODE_TYPE_P(current, PM_STRING_NODE)) {
                    plain_literals = false;
                    if (!PM_NODE_TYPE_P(current, PM_INTERPOLATED_STRING_NODE)) {
                        pm_parser_err_node(parser, current, PM_ERR_STRING_CONCATENATION);
                    }
                }

                /* A multipart heredoc supplies the encoding of its trailing literal text. */
                if (parser->encoding_changed && container.encoding == NULL && current_tail != NULL) {
                    pm_string_concat_encoding(parser, current_tail, &container.encoding);
                }
                pm_node_list_open_append(&parser->node_chunks, &container.list, current);
            }

            pm_string_parts_append_operand(parser, &container, node, first_part, last_part);
        }
    }

    if (container.list.size > 0) {
        pm_node_t *node = pm_string_parts_to_string(parser, NULL, &container, NULL);

        if (parser->encoding_changed && plain_literals) {
            pm_node_flags_t flag = PM_STRING_CONCAT_ENCODING_SOURCE;

            if (container.encoding == NULL) {
                flag = PM_STRING_CONCAT_ENCODING_ASCII_ONLY;
            } else if (container.encoding == PM_ENCODING_UTF_8_ENTRY) {
                flag = PM_STRING_CONCAT_ENCODING_UTF8;
            } else if (container.encoding == PM_ENCODING_ASCII_8BIT_ENTRY) {
                flag = PM_STRING_CONCAT_ENCODING_BINARY;
            }

            pm_node_flag_set(node, flag);
        }

        return node;
    }

    return current;
}

#define PM_PARSE_PATTERN_SINGLE 0
#define PM_PARSE_PATTERN_TOP 1
#define PM_PARSE_PATTERN_MULTI 2

static pm_node_t *
parse_pattern(pm_parser_t *parser, pm_constant_id_set_t *captures, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth);

/**
 * Add the newly created local to the set of captures for this pattern matching
 * expression. If it is duplicated from a previous local, then we'll need to add
 * an error to the parser.
 */
static void
parse_pattern_capture(pm_parser_t *parser, pm_constant_id_set_t *captures, pm_constant_id_t capture, const pm_location_t *location) {
    /* Skip this capture if it starts with an underscore. */
    const pm_constant_t *name = pm_constant_pool_id_to_constant(&parser->constant_pool, capture);
    if (name->length && name->start[0] == '_') return;

    if (!pm_constant_id_set_insert(&parser->scratch_arena, captures, capture)) {
        pm_parser_err(parser, location->start, location->length, PM_ERR_PATTERN_CAPTURE_DUPLICATE);
    }
}

/**
 * Accept any number of constants joined by :: delimiters.
 */
static pm_node_t *
parse_pattern_constant_path(pm_parser_t *parser, pm_constant_id_set_t *captures, pm_node_t *node, uint16_t depth) {
    // Now, if there are any :: operators that follow, parse them as constant
    // path nodes.
    while (accept1(parser, PM_TOKEN_COLON_COLON)) {
        pm_token_t delimiter = parser->previous;
        expect1(parser, PM_TOKEN_CONSTANT, PM_ERR_CONSTANT_PATH_COLON_COLON_CONSTANT);
        node = UP(pm_constant_path_node_create(parser, node, &delimiter, &parser->previous));
    }

    // If there is a [ or ( that follows, then this is part of a larger pattern
    // expression. We'll parse the inner pattern here, then modify the returned
    // inner pattern with our constant path attached.
    if (!match2(parser, PM_TOKEN_BRACKET_LEFT, PM_TOKEN_PARENTHESIS_LEFT)) {
        return node;
    }

    pm_token_t opening;
    pm_token_t closing;
    pm_node_t *inner = NULL;

    if (accept1(parser, PM_TOKEN_BRACKET_LEFT)) {
        opening = parser->previous;
        accept1(parser, PM_TOKEN_NEWLINE);

        if (!accept1(parser, PM_TOKEN_BRACKET_RIGHT)) {
            inner = parse_pattern(parser, captures, PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_BRACKET, (uint16_t) (depth + 1));
            accept1(parser, PM_TOKEN_NEWLINE);
            expect1_opening(parser, PM_TOKEN_BRACKET_RIGHT, PM_ERR_PATTERN_TERM_BRACKET, &opening);
        }

        closing = parser->previous;
    } else {
        parser_lex(parser);
        opening = parser->previous;
        accept1(parser, PM_TOKEN_NEWLINE);

        if (!accept1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
            inner = parse_pattern(parser, captures, PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_PAREN, (uint16_t) (depth + 1));
            accept1(parser, PM_TOKEN_NEWLINE);
            expect1_opening(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_PATTERN_TERM_PAREN, &opening);
        }

        closing = parser->previous;
    }

    if (!inner) {
        // If there was no inner pattern, then we have something like Foo() or
        // Foo[]. In that case we'll create an array pattern with no requireds.
        return UP(pm_array_pattern_node_constant_create(parser, node, &opening, NULL, &closing));
    }

    // Now that we have the inner pattern, check to see if it's an array, find,
    // or hash pattern. If it is, then we'll attach our constant path to it if
    // it doesn't already have a constant. If it's not one of those node types
    // or it does have a constant, then we'll create an array pattern.
    switch (PM_NODE_TYPE(inner)) {
        case PM_ARRAY_PATTERN_NODE: {
            pm_array_pattern_node_t *pattern_node = (pm_array_pattern_node_t *) inner;

            if (pattern_node->constant == NULL && pattern_node->opening_loc.length == 0) {
                PM_NODE_START_SET_NODE(pattern_node, node);
                PM_NODE_LENGTH_SET_TOKEN(parser, pattern_node, &closing);

                pattern_node->constant = node;
                pattern_node->opening_loc = TOK2LOC(parser, &opening);
                pattern_node->closing_loc = TOK2LOC(parser, &closing);

                return UP(pattern_node);
            }

            break;
        }
        case PM_FIND_PATTERN_NODE: {
            pm_find_pattern_node_t *pattern_node = (pm_find_pattern_node_t *) inner;

            if (pattern_node->constant == NULL && pattern_node->opening_loc.length == 0) {
                PM_NODE_START_SET_NODE(pattern_node, node);
                PM_NODE_LENGTH_SET_TOKEN(parser, pattern_node, &closing);

                pattern_node->constant = node;
                pattern_node->opening_loc = TOK2LOC(parser, &opening);
                pattern_node->closing_loc = TOK2LOC(parser, &closing);

                return UP(pattern_node);
            }

            break;
        }
        case PM_HASH_PATTERN_NODE: {
            pm_hash_pattern_node_t *pattern_node = (pm_hash_pattern_node_t *) inner;

            if (pattern_node->constant == NULL && pattern_node->opening_loc.length == 0) {
                PM_NODE_START_SET_NODE(pattern_node, node);
                PM_NODE_LENGTH_SET_TOKEN(parser, pattern_node, &closing);

                pattern_node->constant = node;
                pattern_node->opening_loc = TOK2LOC(parser, &opening);
                pattern_node->closing_loc = TOK2LOC(parser, &closing);

                return UP(pattern_node);
            }

            break;
        }
        default:
            break;
    }

    // If we got here, then we didn't return one of the inner patterns by
    // attaching its constant. In this case we'll create an array pattern and
    // attach our constant to it.
    return UP(pm_array_pattern_node_constant_create(parser, node, &opening, inner, &closing));
}

/**
 * Parse a rest pattern.
 */
static pm_splat_node_t *
parse_pattern_rest(pm_parser_t *parser, pm_constant_id_set_t *captures) {
    PRISM_ASSERT(parser->previous.type == PM_TOKEN_USTAR);
    pm_token_t operator = parser->previous;
    pm_node_t *name = NULL;

    // Rest patterns don't necessarily have a name associated with them. So we
    // will check for that here. If they do, then we'll add it to the local
    // table since this pattern will cause it to become a local variable.
    if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
        pm_constant_id_t constant_id = pm_parser_constant_id_token(parser, &parser->previous);

        int depth;
        if ((depth = pm_parser_local_depth_constant_id(parser, constant_id)) == -1) {
            pm_parser_local_add(parser, constant_id, parser->previous.start, parser->previous.end, 0);
        }

        pm_location_t previous_loc = TOK2LOC(parser, &parser->previous);
        parse_pattern_capture(parser, captures, constant_id, &previous_loc);
        name = UP(pm_local_variable_target_node_create(
            parser,
            &previous_loc,
            constant_id,
            (uint32_t) (depth == -1 ? 0 : depth)
        ));
    }

    // Finally we can return the created node.
    return pm_splat_node_create(parser, &operator, name);
}

/**
 * Parse a keyword rest node.
 */
static pm_node_t *
parse_pattern_keyword_rest(pm_parser_t *parser, pm_constant_id_set_t *captures) {
    PRISM_ASSERT(parser->current.type == PM_TOKEN_USTAR_STAR);
    parser_lex(parser);

    pm_token_t operator = parser->previous;
    pm_node_t *value = NULL;

    if (accept1(parser, PM_TOKEN_KEYWORD_NIL)) {
        return UP(pm_no_keywords_parameter_node_create(parser, &operator, &parser->previous));
    }

    if (accept1(parser, PM_TOKEN_IDENTIFIER)) {
        pm_constant_id_t constant_id = pm_parser_constant_id_token(parser, &parser->previous);

        int depth;
        if ((depth = pm_parser_local_depth_constant_id(parser, constant_id)) == -1) {
            pm_parser_local_add(parser, constant_id, parser->previous.start, parser->previous.end, 0);
        }

        pm_location_t previous_loc = TOK2LOC(parser, &parser->previous);
        parse_pattern_capture(parser, captures, constant_id, &previous_loc);
        value = UP(pm_local_variable_target_node_create(
            parser,
            &previous_loc,
            constant_id,
            (uint32_t) (depth == -1 ? 0 : depth)
        ));
    }

    return UP(pm_assoc_splat_node_create(parser, value, &operator));
}

/**
 * Check that the slice of the source given by the bounds parameters constitutes
 * a valid local variable name.
 */
static bool
pm_slice_is_valid_local(const pm_parser_t *parser, const uint8_t *start, const uint8_t *end) {
    ptrdiff_t length = end - start;
    if (length == 0) return false;

    // First ensure that it starts with a valid identifier starting character.
    size_t width = char_is_identifier_start(parser, start, end - start);
    if (width == 0) return false;

    // Next, ensure that it's not an uppercase character.
    if (parser->encoding_changed) {
        if (pm_encoding_isupper_char(parser->encoding, start, length, parser->version)) return false;
    } else {
        if (pm_encoding_utf_8_isupper_char(start, length, parser->version)) return false;
    }

    // Next, iterate through all of the bytes of the string to ensure that they
    // are all valid identifier characters.
    const uint8_t *cursor = start + width;
    while ((width = char_is_identifier(parser, cursor, end - cursor))) cursor += width;
    return cursor == end;
}

/**
 * Create an implicit node for the value of a hash pattern that has omitted the
 * value. This will use an implicit local variable target.
 */
static pm_node_t *
parse_pattern_hash_implicit_value(pm_parser_t *parser, pm_constant_id_set_t *captures, pm_symbol_node_t *key) {
    const pm_location_t *value_loc = &key->content_loc;
    const uint8_t *name = pm_string_source(&key->unescaped);
    size_t length = pm_string_length(&key->unescaped);

    /* A non-ASCII Unicode escape names a UTF-8 symbol, even in another source encoding. */
    if ((PM_NODE_FLAG_P(key, PM_SYMBOL_FLAGS_FORCED_UTF8_ENCODING) && parser->encoding != PM_ENCODING_UTF_8_ENTRY) ||
        !pm_slice_is_valid_local(parser, name, name + length)) {
        pm_parser_err_node(parser, UP(key), PM_ERR_PATTERN_HASH_KEY_LOCALS);

        if (length && (name[length - 1] == '!' || name[length - 1] == '?')) {
            pm_diagnostic_list_append_slice(
                &parser->metadata_arena,
                &parser->error_list,
                value_loc->start,
                value_loc->length,
                PM_ERR_INVALID_LOCAL_VARIABLE_WRITE,
                pm_diagnostic_slice(name, length)
            );
        }

        return UP(pm_error_recovery_node_create(parser, value_loc->start, value_loc->length));
    }

    const uint8_t *start = parser->start + value_loc->start;
    pm_constant_id_t constant_id = (name == start)
        ? pm_parser_constant_id_raw(parser, start, start + length)
        : pm_parser_constant_insert(parser, name, length);

    int depth = pm_parser_local_depth_constant_id(parser, constant_id);
    if (depth == -1) {
        pm_locals_write(parser, constant_id, value_loc->start, value_loc->length, 0);
    }

    parse_pattern_capture(parser, captures, constant_id, value_loc);
    pm_local_variable_target_node_t *target = pm_local_variable_target_node_create(
        parser,
        value_loc,
        constant_id,
        (uint32_t) (depth == -1 ? 0 : depth)
    );

    return UP(pm_implicit_node_create(parser, UP(target)));
}

/**
 * Add a node to the list of keys for a hash pattern, and if it is a duplicate
 * then add an error to the parser.
 */
static void
parse_pattern_hash_key(pm_parser_t *parser, pm_static_literals_t *keys, pm_node_t *node) {
    if (pm_static_literals_add(parser, keys, node, true) != NULL) {
        pm_parser_err_node(parser, node, PM_ERR_PATTERN_HASH_KEY_DUPLICATE);
    }
}

/**
 * Parse a hash pattern.
 */
static pm_hash_pattern_node_t *
parse_pattern_hash(pm_parser_t *parser, pm_constant_id_set_t *captures, pm_node_t *first_node, uint16_t depth) {
    pm_node_list_t assocs = { 0 };
    pm_static_literals_t keys = { 0 };
    pm_node_t *rest = NULL;

    switch (PM_NODE_TYPE(first_node)) {
        case PM_ASSOC_SPLAT_NODE:
        case PM_NO_KEYWORDS_PARAMETER_NODE:
            rest = first_node;
            break;
        case PM_INTERPOLATED_SYMBOL_NODE:
        case PM_SYMBOL_NODE: {
            if (pm_symbol_node_label_p(parser, first_node)) {
                if (PM_NODE_TYPE_P(first_node, PM_INTERPOLATED_SYMBOL_NODE)) {
                    pm_parser_err_node(parser, first_node, PM_ERR_PATTERN_HASH_KEY_INTERPOLATED);
                } else {
                    parse_pattern_hash_key(parser, &keys, first_node);
                }

                pm_node_t *value;

                /*
                 * The label has an implicit value when the next token cannot
                 * begin a pattern, mirroring the grammar's `p_kw: p_kw_label`
                 * reduction.
                 */
                if (!token_begins_pattern_p(parser->current.type)) {
                    if (PM_NODE_TYPE_P(first_node, PM_SYMBOL_NODE)) {
                        value = parse_pattern_hash_implicit_value(parser, captures, (pm_symbol_node_t *) first_node);
                    } else {
                        value = UP(pm_error_recovery_node_create(parser, PM_NODE_END(first_node), 0));
                    }
                } else {
                    // Here we have a value for the first assoc in the list, so
                    // we will parse it now.
                    value = parse_pattern(parser, captures, PM_PARSE_PATTERN_SINGLE, PM_ERR_PATTERN_EXPRESSION_AFTER_KEY, (uint16_t) (depth + 1));
                }

                pm_node_t *assoc = UP(pm_assoc_node_create(parser, first_node, NULL, value));
                pm_node_list_open_append(&parser->node_chunks, &assocs, assoc);
                break;
            }
        }
        PRISM_FALLTHROUGH
        default: {
            // If we get anything else, then this is an error. For this we'll
            // create a missing node for the value and create an assoc node for
            // the first node in the list.
            pm_diagnostic_id_t diag_id = PM_NODE_TYPE_P(first_node, PM_INTERPOLATED_SYMBOL_NODE) ? PM_ERR_PATTERN_HASH_KEY_INTERPOLATED : PM_ERR_PATTERN_HASH_KEY_LABEL;
            pm_parser_err_node(parser, first_node, diag_id);

            pm_node_t *value = UP(pm_error_recovery_node_create(parser, PM_NODE_START(first_node), PM_NODE_LENGTH(first_node)));
            pm_node_t *assoc = UP(pm_assoc_node_create(parser, first_node, NULL, value));

            pm_node_list_open_append(&parser->node_chunks, &assocs, assoc);
            break;
        }
    }

    // If there are any other assocs, then we'll parse them now.
    while (accept1(parser, PM_TOKEN_COMMA)) {
        /*
         * A trailing comma ends the pattern when the next token cannot begin
         * another element, mirroring the grammar's `p_kwargs: p_kwarg ','`
         * reduction.
         */
        if (!token_begins_pattern_p(parser->current.type)) {
            // Trailing commas are not allowed to follow a rest pattern.
            if (rest != NULL) {
                pm_parser_err_token(parser, &parser->current, PM_ERR_PATTERN_EXPRESSION_AFTER_REST);
            }

            break;
        }

        if (match1(parser, PM_TOKEN_USTAR_STAR)) {
            pm_node_t *assoc = parse_pattern_keyword_rest(parser, captures);

            if (rest == NULL) {
                rest = assoc;
            } else {
                pm_parser_err_node(parser, assoc, PM_ERR_PATTERN_EXPRESSION_AFTER_REST);
                pm_node_list_open_append(&parser->node_chunks, &assocs, assoc);
            }
        } else {
            pm_node_t *key;

            if (match1(parser, PM_TOKEN_STRING_BEGIN)) {
                key = parse_strings(parser, NULL, NULL, true, (uint16_t) (depth + 1));

                if (PM_NODE_TYPE_P(key, PM_INTERPOLATED_SYMBOL_NODE)) {
                    pm_parser_err_node(parser, key, PM_ERR_PATTERN_HASH_KEY_INTERPOLATED);
                } else if (!pm_symbol_node_label_p(parser, key)) {
                    pm_parser_err_node(parser, key, PM_ERR_PATTERN_LABEL_AFTER_COMMA);
                }
            } else if (accept1(parser, PM_TOKEN_LABEL)) {
                key = UP(pm_symbol_node_label_create(parser, &parser->previous));
            } else {
                expect1(parser, PM_TOKEN_LABEL, PM_ERR_PATTERN_LABEL_AFTER_COMMA);

                pm_token_t label = { .type = PM_TOKEN_LABEL, .start = parser->previous.end, .end = parser->previous.end };
                key = UP(pm_symbol_node_create(parser, NULL, &label, NULL));
            }

            parse_pattern_hash_key(parser, &keys, key);
            pm_node_t *value = NULL;

            /*
             * The label has an implicit value when the next token cannot
             * begin a pattern, mirroring the grammar's `p_kw: p_kw_label`
             * reduction.
             */
            if (!token_begins_pattern_p(parser->current.type)) {
                if (PM_NODE_TYPE_P(key, PM_SYMBOL_NODE)) {
                    value = parse_pattern_hash_implicit_value(parser, captures, (pm_symbol_node_t *) key);
                } else {
                    value = UP(pm_error_recovery_node_create(parser, PM_NODE_END(key), 0));
                }
            } else {
                value = parse_pattern(parser, captures, PM_PARSE_PATTERN_SINGLE, PM_ERR_PATTERN_EXPRESSION_AFTER_KEY, (uint16_t) (depth + 1));
            }

            pm_node_t *assoc = UP(pm_assoc_node_create(parser, key, NULL, value));

            if (rest != NULL) {
                pm_parser_err_node(parser, assoc, PM_ERR_PATTERN_EXPRESSION_AFTER_REST);
            }

            pm_node_list_open_append(&parser->node_chunks, &assocs, assoc);
        }
    }

    pm_hash_pattern_node_t *node = pm_hash_pattern_node_node_list_create(parser, &assocs, rest);

    pm_static_literals_free(&keys);
    return node;
}

/**
 * Parse a pattern expression primitive.
 */
static pm_node_t *
parse_pattern_primitive(pm_parser_t *parser, pm_constant_id_set_t *captures, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    switch (parser->current.type) {
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME: {
            parser_lex(parser);
            pm_constant_id_t constant_id = pm_parser_constant_id_token(parser, &parser->previous);

            int depth;
            if ((depth = pm_parser_local_depth_constant_id(parser, constant_id)) == -1) {
                pm_parser_local_add(parser, constant_id, parser->previous.start, parser->previous.end, 0);
            }

            pm_location_t previous_loc = TOK2LOC(parser, &parser->previous);
            parse_pattern_capture(parser, captures, constant_id, &previous_loc);
            return UP(pm_local_variable_target_node_create(
                parser,
                &previous_loc,
                constant_id,
                (uint32_t) (depth == -1 ? 0 : depth)
            ));
        }
        case PM_TOKEN_BRACKET_LEFT_ARRAY: {
            pm_token_t opening = parser->current;
            parser_lex(parser);

            if (accept1(parser, PM_TOKEN_BRACKET_RIGHT)) {
                // If we have an empty array pattern, then we'll just return a new
                // array pattern node.
                return UP(pm_array_pattern_node_bracket_create(parser, &opening, NULL, &parser->previous));
            }

            // Otherwise, we'll parse the inner pattern, then deal with it depending
            // on the type it returns.
            pm_node_t *inner = parse_pattern(parser, captures, PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_BRACKET, (uint16_t) (depth + 1));

            accept1(parser, PM_TOKEN_NEWLINE);
            expect1_opening(parser, PM_TOKEN_BRACKET_RIGHT, PM_ERR_PATTERN_TERM_BRACKET, &opening);
            pm_token_t closing = parser->previous;

            switch (PM_NODE_TYPE(inner)) {
                case PM_ARRAY_PATTERN_NODE: {
                    pm_array_pattern_node_t *pattern_node = (pm_array_pattern_node_t *) inner;
                    if (pattern_node->opening_loc.length == 0) {
                        PM_NODE_START_SET_TOKEN(parser, pattern_node, &opening);
                        PM_NODE_LENGTH_SET_TOKEN(parser, pattern_node, &closing);

                        pattern_node->opening_loc = TOK2LOC(parser, &opening);
                        pattern_node->closing_loc = TOK2LOC(parser, &closing);

                        return UP(pattern_node);
                    }

                    break;
                }
                case PM_FIND_PATTERN_NODE: {
                    pm_find_pattern_node_t *pattern_node = (pm_find_pattern_node_t *) inner;
                    if (pattern_node->opening_loc.length == 0) {
                        PM_NODE_START_SET_TOKEN(parser, pattern_node, &opening);
                        PM_NODE_LENGTH_SET_TOKEN(parser, pattern_node, &closing);

                        pattern_node->opening_loc = TOK2LOC(parser, &opening);
                        pattern_node->closing_loc = TOK2LOC(parser, &closing);

                        return UP(pattern_node);
                    }

                    break;
                }
                default:
                    break;
            }

            return UP(pm_array_pattern_node_bracket_create(parser, &opening, inner, &closing));
        }
        case PM_TOKEN_BRACE_LEFT_HASH: {
            bool previous_in_keyword_arg = parser->in_keyword_arg;
            parser->in_keyword_arg = false;

            pm_token_t opening = parser->current;
            parser_lex(parser);

            pm_node_t *first_node = NULL;
            switch (parser->current.type) {
                case PM_TOKEN_BRACE_RIGHT:
                    break;
                case PM_TOKEN_LABEL:
                    parser_lex(parser);
                    first_node = UP(pm_symbol_node_label_create(parser, &parser->previous));
                    break;
                case PM_TOKEN_USTAR_STAR:
                    first_node = parse_pattern_keyword_rest(parser, captures);
                    break;
                case PM_TOKEN_STRING_BEGIN:
                    first_node = parse_expression(parser, PM_BINDING_POWER_MAX, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_LABEL, PM_ERR_PATTERN_HASH_KEY_LABEL, (uint16_t) (depth + 1)).node;
                    break;
                default:
                    /* Leave an enclosing terminator to its owner. Consuming a
                     * heredoc end here can rewind past the opening brace. */
                    if (context_recoverable(parser, &parser->current) != PM_CONTEXT_NONE) break;

                    pm_parser_err_token_type(parser, &parser->current, PM_ERR_PATTERN_HASH_KEY, parser->current.type);
                    parse_discard_token(parser, depth);
                    first_node = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &parser->previous), PM_TOKEN_LENGTH(&parser->previous)));
                    break;
            }

            pm_hash_pattern_node_t *node;
            if (first_node == NULL) {
                expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_PATTERN_TERM_BRACE, &opening);
                node = pm_hash_pattern_node_empty_create(parser, &opening, &parser->previous);
            } else {
                node = parse_pattern_hash(parser, captures, first_node, (uint16_t) (depth + 1));

                accept1(parser, PM_TOKEN_NEWLINE);
                expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_PATTERN_TERM_BRACE, &opening);
                pm_token_t closing = parser->previous;

                PM_NODE_START_SET_TOKEN(parser, node, &opening);
                PM_NODE_LENGTH_SET_TOKEN(parser, node, &closing);

                node->opening_loc = TOK2LOC(parser, &opening);
                node->closing_loc = TOK2LOC(parser, &closing);
            }

            parser->in_keyword_arg = previous_in_keyword_arg;
            return UP(node);
        }
        case PM_TOKEN_UDOT_DOT:
        case PM_TOKEN_UDOT_DOT_DOT: {
            pm_token_t operator = parser->current;
            parser_lex(parser);

            // Since we have a unary range operator, we need to parse the subsequent
            // expression as the right side of the range.
            switch (parser->current.type) {
                case PM_CASE_PRIMITIVE: {
                    pm_node_t *right = parse_expression(parser, PM_BINDING_POWER_MAX, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_PATTERN_EXPRESSION_AFTER_RANGE, (uint16_t) (depth + 1)).node;
                    return UP(pm_range_node_create(parser, NULL, &operator, right));
                }
                default: {
                    pm_parser_err_token(parser, &operator, PM_ERR_PATTERN_EXPRESSION_AFTER_RANGE);
                    pm_node_t *right = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &operator), PM_TOKEN_LENGTH(&operator)));
                    return UP(pm_range_node_create(parser, NULL, &operator, right));
                }
            }
        }
        case PM_CASE_PRIMITIVE: {
            pm_node_t *node = parse_expression(parser, PM_BINDING_POWER_MAX, flags, diag_id, (uint16_t) (depth + 1)).node;

            // If we found a label, we need to immediately return to the caller.
            if (pm_symbol_node_label_p(parser, node)) return node;

            // Now that we have a primitive, we need to check if it's part of a range.
            if (accept2(parser, PM_TOKEN_DOT_DOT, PM_TOKEN_DOT_DOT_DOT)) {
                pm_token_t operator = parser->previous;

                // Now that we have the operator, we need to check if this is followed
                // by another expression. If it is, then we will create a full range
                // node. Otherwise, we'll create an endless range.
                switch (parser->current.type) {
                    case PM_CASE_PRIMITIVE: {
                        pm_node_t *right = parse_expression(parser, PM_BINDING_POWER_MAX, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_PATTERN_EXPRESSION_AFTER_RANGE, (uint16_t) (depth + 1)).node;
                        return UP(pm_range_node_create(parser, node, &operator, right));
                    }
                    default:
                        return UP(pm_range_node_create(parser, node, &operator, NULL));
                }
            }

            return node;
        }
        case PM_TOKEN_CARET: {
            parser_lex(parser);
            pm_token_t operator = parser->previous;

            // At this point we have a pin operator. We need to check the subsequent
            // expression to determine if it's a variable or an expression.
            switch (parser->current.type) {
                case PM_TOKEN_IDENTIFIER: {
                    parser_lex(parser);
                    pm_node_t *variable = parse_variable(parser, &parser->previous);

                    if (variable == NULL) {
                        pm_parser_err_token_content(parser, &parser->previous, PM_ERR_NO_LOCAL_VARIABLE);
                        variable = UP(pm_local_variable_read_node_missing_create(parser, &parser->previous, 0));
                    }

                    return UP(pm_pinned_variable_node_create(parser, &operator, variable));
                }
                case PM_TOKEN_INSTANCE_VARIABLE: {
                    parser_lex(parser);
                    pm_node_t *variable = UP(pm_instance_variable_read_node_create(parser, &parser->previous));

                    return UP(pm_pinned_variable_node_create(parser, &operator, variable));
                }
                case PM_TOKEN_CLASS_VARIABLE: {
                    parser_lex(parser);
                    pm_node_t *variable = UP(pm_class_variable_read_node_create(parser, &parser->previous));

                    return UP(pm_pinned_variable_node_create(parser, &operator, variable));
                }
                case PM_TOKEN_GLOBAL_VARIABLE: {
                    parser_lex(parser);
                    pm_node_t *variable = UP(pm_global_variable_read_node_create(parser, &parser->previous));

                    return UP(pm_pinned_variable_node_create(parser, &operator, variable));
                }
                case PM_TOKEN_PARENTHESIS_LEFT_GROUPING: {
                    pm_token_t lparen = parser->current;
                    parser_lex(parser);

                    pm_node_t *expression = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_PATTERN_EXPRESSION_AFTER_PIN, (uint16_t) (depth + 1));
                    accept1(parser, PM_TOKEN_NEWLINE);
                    expect1_opening(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_PATTERN_TERM_PAREN, &lparen);
                    return UP(pm_pinned_expression_node_create(parser, expression, &operator, &lparen, &parser->previous));
                }
                default: {
                    // If we get here, then we have a pin operator followed by something
                    // not understood. We'll create a missing node and return that.
                    pm_parser_err_token(parser, &operator, PM_ERR_PATTERN_EXPRESSION_AFTER_PIN);
                    pm_node_t *variable = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &operator), PM_TOKEN_LENGTH(&operator)));
                    return UP(pm_pinned_variable_node_create(parser, &operator, variable));
                }
            }
        }
        case PM_TOKEN_UCOLON_COLON: {
            pm_token_t delimiter = parser->current;
            parser_lex(parser);

            expect1(parser, PM_TOKEN_CONSTANT, PM_ERR_CONSTANT_PATH_COLON_COLON_CONSTANT);
            pm_constant_path_node_t *node = pm_constant_path_node_create(parser, NULL, &delimiter, &parser->previous);

            return parse_pattern_constant_path(parser, captures, UP(node), (uint16_t) (depth + 1));
        }
        case PM_TOKEN_CONSTANT: {
            pm_token_t constant = parser->current;
            parser_lex(parser);

            pm_node_t *node = UP(pm_constant_read_node_create(parser, &constant));
            return parse_pattern_constant_path(parser, captures, node, (uint16_t) (depth + 1));
        }
        default:
            pm_parser_err_current(parser, diag_id);
            return UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0));
    }
}

/**
 * Add an error for each variable captured by the given pattern. Only descend
 * into nodes that make up the pattern itself: a lambda, a string interpolation,
 * or a pinned expression can contain local variable targets of its own that
 * are not captures of this pattern. A nested alternation is not visited
 * either: its operands were already checked when it was parsed.
 */
static pm_visit_result_t
parse_pattern_alternation_error_each(const pm_node_t *node, void *data) {
    pm_parser_t *parser = (pm_parser_t *) data;

    switch (PM_NODE_TYPE(node)) {
        case PM_LOCAL_VARIABLE_TARGET_NODE: {
            /* Underscore-prefixed names are not captures, see parse_pattern_capture. */
            const pm_constant_t *name = pm_constant_pool_id_to_constant(&parser->constant_pool, ((const pm_local_variable_target_node_t *) node)->name);
            if (name->length && name->start[0] != '_') {
                pm_parser_err(parser, PM_NODE_START(node), PM_NODE_LENGTH(node), PM_ERR_PATTERN_CAPTURE_IN_ALTERNATIVE);
            }
            return PM_VISIT_SKIP;
        }
        case PM_ARRAY_PATTERN_NODE:
        case PM_ASSOC_NODE:
        case PM_ASSOC_SPLAT_NODE:
        case PM_CAPTURE_PATTERN_NODE:
        case PM_FIND_PATTERN_NODE:
        case PM_HASH_PATTERN_NODE:
        case PM_IMPLICIT_NODE:
        case PM_PARENTHESES_NODE:
        case PM_SPLAT_NODE:
            return PM_VISIT_DESCEND;
        default:
            return PM_VISIT_SKIP;
    }
}

/**
 * Called when we are in an alternation and a variable has been captured
 * somewhere in the pattern. That capture may be outside of the given node, so
 * this only adds errors for the captures that are actually inside of it.
 */
static void
parse_pattern_alternation_error(pm_parser_t *parser, const pm_node_t *node) {
    pm_visit_node(node, parse_pattern_alternation_error_each, parser);
}

/**
 * Parse any number of primitives joined by alternation and ended optionally by
 * assignment.
 */
static pm_node_t *
parse_pattern_primitives(pm_parser_t *parser, pm_constant_id_set_t *captures, pm_node_t *first_node, pm_diagnostic_id_t diag_id, uint16_t depth) {
    pm_node_t *node = first_node;
    bool alternation = false;

    while ((node == NULL) || (alternation = accept1(parser, PM_TOKEN_PIPE))) {
        if (alternation && !PM_NODE_TYPE_P(node, PM_ALTERNATION_PATTERN_NODE) && captures->size) {
            parse_pattern_alternation_error(parser, node);
        }

        switch (parser->current.type) {
            case PM_TOKEN_IDENTIFIER:
            case PM_TOKEN_BRACKET_LEFT_ARRAY:
            case PM_TOKEN_BRACE_LEFT_HASH:
            case PM_TOKEN_CARET:
            case PM_TOKEN_CONSTANT:
            case PM_TOKEN_UCOLON_COLON:
            case PM_TOKEN_UDOT_DOT:
            case PM_TOKEN_UDOT_DOT_DOT:
            case PM_CASE_PRIMITIVE: {
                if (!alternation) {
                    node = parse_pattern_primitive(parser, captures, PM_PARSE_ACCEPTS_DO_BLOCK, diag_id, (uint16_t) (depth + 1));
                } else {
                    pm_token_t operator = parser->previous;
                    pm_node_t *right = parse_pattern_primitive(parser, captures, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_PATTERN_EXPRESSION_AFTER_PIPE, (uint16_t) (depth + 1));

                    if (captures->size) parse_pattern_alternation_error(parser, right);
                    node = UP(pm_alternation_pattern_node_create(parser, node, right, &operator));
                }

                break;
            }
            case PM_TOKEN_PARENTHESIS_LEFT_GROUPING:
            case PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES: {
                pm_token_t operator = parser->previous;
                pm_token_t opening = parser->current;
                parser_lex(parser);

                pm_node_t *body = parse_pattern(parser, captures, PM_PARSE_PATTERN_SINGLE, PM_ERR_PATTERN_EXPRESSION_AFTER_PAREN, (uint16_t) (depth + 1));
                accept1(parser, PM_TOKEN_NEWLINE);
                expect1_opening(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_PATTERN_TERM_PAREN, &opening);
                pm_node_t *right = UP(pm_parentheses_node_create(parser, &opening, body, &parser->previous, 0));

                if (!alternation) {
                    node = right;
                } else {
                    if (captures->size) parse_pattern_alternation_error(parser, right);
                    node = UP(pm_alternation_pattern_node_create(parser, node, right, &operator));
                }

                break;
            }
            default: {
                pm_parser_err_current(parser, diag_id);
                pm_node_t *right = UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0));

                if (!alternation) {
                    node = right;
                } else {
                    if (captures->size) parse_pattern_alternation_error(parser, right);
                    node = UP(pm_alternation_pattern_node_create(parser, node, right, &parser->previous));
                }

                break;
            }
        }
    }

    // If we have an =>, then we are assigning this pattern to a variable.
    // In this case we should create an assignment node.
    while (accept1(parser, PM_TOKEN_EQUAL_GREATER)) {
        pm_token_t operator = parser->previous;
        expect1(parser, PM_TOKEN_IDENTIFIER, PM_ERR_PATTERN_IDENT_AFTER_HROCKET);

        pm_constant_id_t constant_id = pm_parser_constant_id_token(parser, &parser->previous);
        int depth;

        if ((depth = pm_parser_local_depth_constant_id(parser, constant_id)) == -1) {
            pm_parser_local_add(parser, constant_id, parser->previous.start, parser->previous.end, 0);
        }

        pm_location_t previous_loc = TOK2LOC(parser, &parser->previous);
        parse_pattern_capture(parser, captures, constant_id, &previous_loc);
        pm_local_variable_target_node_t *target = pm_local_variable_target_node_create(
            parser,
            &previous_loc,
            constant_id,
            (uint32_t) (depth == -1 ? 0 : depth)
        );

        node = UP(pm_capture_pattern_node_create(parser, node, target, &operator));
    }

    return node;
}

/**
 * Parse a pattern matching expression.
 */
static pm_node_t *
parse_pattern(pm_parser_t *parser, pm_constant_id_set_t *captures, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    /* Nested patterns recurse back into parse_pattern without passing through
     * parse_expression, so this cycle needs its own depth check. */
    if (PRISM_UNLIKELY(depth >= PRISM_DEPTH_MAXIMUM || pm_parser_stack_exhausted(parser))) {
        return parse_resource_recovery(parser, depth);
    }

    pm_node_t *node = NULL;

    bool leading_rest = false;
    bool trailing_rest = false;

    switch (parser->current.type) {
        case PM_TOKEN_LABEL: {
            parser_lex(parser);
            pm_node_t *key = UP(pm_symbol_node_label_create(parser, &parser->previous));
            node = UP(parse_pattern_hash(parser, captures, key, (uint16_t) (depth + 1)));

            if (!(flags & PM_PARSE_PATTERN_TOP)) {
                pm_parser_err_node(parser, node, PM_ERR_PATTERN_HASH_IMPLICIT);
            }

            return node;
        }
        case PM_TOKEN_USTAR_STAR: {
            node = parse_pattern_keyword_rest(parser, captures);
            node = UP(parse_pattern_hash(parser, captures, node, (uint16_t) (depth + 1)));

            if (!(flags & PM_PARSE_PATTERN_TOP)) {
                pm_parser_err_node(parser, node, PM_ERR_PATTERN_HASH_IMPLICIT);
            }

            return node;
        }
        case PM_TOKEN_STRING_BEGIN: {
            /* A quoted label at the start of a pattern can introduce a hash pattern. */
            node = parse_pattern_primitive(parser, captures, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_LABEL, diag_id, (uint16_t) (depth + 1));

            if (pm_symbol_node_label_p(parser, node)) {
                node = UP(parse_pattern_hash(parser, captures, node, (uint16_t) (depth + 1)));

                if (!(flags & PM_PARSE_PATTERN_TOP)) {
                    pm_parser_err_node(parser, node, PM_ERR_PATTERN_HASH_IMPLICIT);
                }

                return node;
            }

            node = parse_pattern_primitives(parser, captures, node, diag_id, (uint16_t) (depth + 1));
            break;
        }
        case PM_TOKEN_USTAR: {
            if (flags & (PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI)) {
                parser_lex(parser);
                node = UP(parse_pattern_rest(parser, captures));
                leading_rest = true;
                break;
            }
        }
        PRISM_FALLTHROUGH
        default:
            node = parse_pattern_primitives(parser, captures, NULL, diag_id, (uint16_t) (depth + 1));
            break;
    }

    if ((flags & PM_PARSE_PATTERN_MULTI) && match1(parser, PM_TOKEN_COMMA)) {
        // If we have a comma, then we are now parsing either an array pattern
        // or a find pattern. We need to parse all of the patterns, put them
        // into a big list, and then determine which type of node we have.
        pm_node_list_t nodes = { 0 };
        pm_node_list_open_append(&parser->node_chunks, &nodes, node);

        // Gather up all of the patterns into the list.
        while (accept1(parser, PM_TOKEN_COMMA)) {
            /*
             * A trailing comma ends the pattern when the next token cannot
             * begin another pattern element, leaving the token for the
             * enclosing context to accept or reject.
             */
            if (!token_begins_pattern_p(parser->current.type)) {
                // A trailing comma forms an implicit rest pattern (`[a,]` is
                // `[a, *]`). If a rest pattern has already been parsed, then
                // this is a second rest, which is not allowed (e.g. `[a, *b,]`
                // or `x => a, *b,`).
                if (trailing_rest) {
                    pm_parser_err_previous(parser, PM_ERR_PATTERN_REST);
                }

                node = UP(pm_implicit_rest_node_create(parser, &parser->previous));
                pm_node_list_open_append(&parser->node_chunks, &nodes, node);
                trailing_rest = true;
                break;
            }

            if (accept1(parser, PM_TOKEN_USTAR)) {
                node = UP(parse_pattern_rest(parser, captures));

                // If we have already parsed a splat pattern, then this is an
                // error. We will continue to parse the rest of the patterns,
                // but we will indicate it as an error.
                if (trailing_rest) {
                    pm_parser_err_previous(parser, PM_ERR_PATTERN_REST);
                }

                trailing_rest = true;
            } else {
                node = parse_pattern_primitives(parser, captures, NULL, PM_ERR_PATTERN_EXPRESSION_AFTER_COMMA, (uint16_t) (depth + 1));
            }

            pm_node_list_open_append(&parser->node_chunks, &nodes, node);
        }

        pm_node_list_finalize(&parser->node_chunks, parser->arena, &nodes);

        // If the first pattern and the last pattern are rest patterns, then we
        // will call this a find pattern, regardless of how many rest patterns
        // are in between because we know we already added the appropriate
        // errors. Otherwise we will create an array pattern.
        if (leading_rest && PM_NODE_TYPE_P(nodes.nodes[nodes.size - 1], PM_SPLAT_NODE)) {
            node = UP(pm_find_pattern_node_create(parser, &nodes));

            if (nodes.size == 2) {
                pm_parser_err_node(parser, node, PM_ERR_PATTERN_FIND_MISSING_INNER);
            }
        } else {
            node = UP(pm_array_pattern_node_node_list_create(parser, &nodes));

            if (leading_rest && trailing_rest) {
                pm_parser_err_node(parser, node, PM_ERR_PATTERN_ARRAY_MULTIPLE_RESTS);
            }
        }
    } else if (leading_rest) {
        // Otherwise, if we parsed a single splat pattern, then we know we have
        // an array pattern, so we can go ahead and create that node.
        node = UP(pm_array_pattern_node_rest_create(parser, node));
    }

    return node;
}

/**
 * Incorporate a negative sign into a numeric node by subtracting 1 character
 * from its start bounds. If it's a compound node, then we will recursively
 * apply this function to its value.
 */
static PRISM_INLINE void
parse_negative_numeric(pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_INTEGER_NODE: {
            pm_integer_node_t *cast = (pm_integer_node_t *) node;
            cast->base.location.start--;
            cast->base.location.length++;
            cast->value.negative = true;
            break;
        }
        case PM_FLOAT_NODE: {
            pm_float_node_t *cast = (pm_float_node_t *) node;
            cast->base.location.start--;
            cast->base.location.length++;
            cast->value = -cast->value;
            break;
        }
        case PM_RATIONAL_NODE: {
            pm_rational_node_t *cast = (pm_rational_node_t *) node;
            cast->base.location.start--;
            cast->base.location.length++;
            cast->numerator.negative = true;
            break;
        }
        case PM_IMAGINARY_NODE:
            node->location.start--;
            node->location.length++;
            parse_negative_numeric(((pm_imaginary_node_t *) node)->numeric);
            break;
        default:
            PRISM_ASSERT(false && "unreachable");
            break;
    }
}

/**
 * Append an error to the error list on the parser using the given diagnostic
 * ID. This function is a specialization that handles formatting the specific
 * kind of error that is being appended.
 */
static void
pm_parser_err_prefix(pm_parser_t *parser, pm_diagnostic_id_t diag_id) {
    switch (diag_id) {
        case PM_ERR_HASH_KEY: {
            pm_parser_err_token_type(parser, &parser->previous, diag_id, parser->previous.type);
            break;
        }
        case PM_ERR_HASH_VALUE:
        case PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR: {
            pm_parser_err_token_type(parser, &parser->current, diag_id, parser->current.type);
            break;
        }
        case PM_ERR_UNARY_RECEIVER: {
            pm_diagnostic_list_append_slice_byte(
                &parser->metadata_arena,
                &parser->error_list,
                PM_TOKEN_START(parser, &parser->previous),
                PM_TOKEN_LENGTH(&parser->previous),
                diag_id,
                pm_token_string(parser->current.type),
                parser->previous.start[0]
            );
            break;
        }
        case PM_ERR_UNARY_DISALLOWED:
        case PM_ERR_EXPECT_ARGUMENT: {
            pm_parser_err_token_type(parser, &parser->current, diag_id, parser->current.type);
            break;
        }
        default:
            pm_parser_err_previous(parser, diag_id);
            break;
    }
}

/**
 * Ensures that the current retry token is valid in the current context.
 */
static void
ensure_valid_retry(pm_parser_t *parser, const pm_node_t *node) {
    pm_diagnostic_id_t diagnostic = PM_ERR_INVALID_RETRY_WITHOUT_RESCUE;
    bool same_scope = true;

    for (const pm_context_frame_t *frame = context_top(parser); frame->context != PM_CONTEXT_NONE; frame--) {
        switch (frame->context) {
            case PM_CONTEXT_DEFINED:
                return;
            case PM_CONTEXT_RESCUE:
            case PM_CONTEXT_RESCUE_HEADER:
            case PM_CONTEXT_RESCUE_MODIFIER:
                if (same_scope) return;
                PRISM_FALLTHROUGH
            case PM_CONTEXT_POSTEXE:
            case PM_CONTEXT_CLASS:
            case PM_CONTEXT_DEF:
            case PM_CONTEXT_DEF_PARAMS:
            case PM_CONTEXT_MAIN:
            case PM_CONTEXT_MODULE:
            case PM_CONTEXT_PREEXE:
            case PM_CONTEXT_SCLASS:
                /* A surrounding defined? can be outside this scope. */
                if (!pm_parser_context_p(parser, PM_CONTEXT_DEFINED)) pm_parser_err_node(parser, node, diagnostic);
                return;
            case PM_CONTEXT_RESCUE_ELSE:
                if (diagnostic == PM_ERR_INVALID_RETRY_WITHOUT_RESCUE) diagnostic = PM_ERR_INVALID_RETRY_AFTER_ELSE;
                break;
            case PM_CONTEXT_ENSURE:
                /* An ensure handler has its own instruction sequence. */
                same_scope = false;
                if (diagnostic == PM_ERR_INVALID_RETRY_WITHOUT_RESCUE) diagnostic = PM_ERR_INVALID_RETRY_AFTER_ENSURE;
                break;
            case PM_CONTEXT_NONE:
            case PM_CONTEXT_MAXIMUM:
                // This case should never happen.
                PRISM_ASSERT(false && "unreachable");
                break;
            case PM_CONTEXT_BLOCK_BRACES:
            case PM_CONTEXT_BLOCK_KEYWORDS:
            case PM_CONTEXT_BLOCK_PARAMETERS:
            case PM_CONTEXT_FOR:
            case PM_CONTEXT_FOR_INDEX:
            case PM_CONTEXT_LAMBDA_BRACES:
            case PM_CONTEXT_LAMBDA_DO_END:
            case PM_CONTEXT_LAMBDA_PARAMETERS:
                /* These execute in a block instruction sequence. Keep looking
                 * outward for parse.y's lexical retry diagnostic. */
                same_scope = false;
                break;
            case PM_CONTEXT_BEGIN:
            case PM_CONTEXT_CASE_IN:
            case PM_CONTEXT_CASE_WHEN:
            case PM_CONTEXT_DEFAULT_PARAMS:
            case PM_CONTEXT_ELSE:
            case PM_CONTEXT_ELSIF:
            case PM_CONTEXT_EMBEXPR:
            case PM_CONTEXT_IF:
            case PM_CONTEXT_LOOP_PREDICATE:
            case PM_CONTEXT_MULTI_TARGET:
            case PM_CONTEXT_PARENS:
            case PM_CONTEXT_PREDICATE:
            case PM_CONTEXT_TERNARY:
            case PM_CONTEXT_UNLESS:
            case PM_CONTEXT_UNTIL:
            case PM_CONTEXT_WHILE:
                // In these contexts we should continue walking up the list of
                // contexts.
                break;
        }
    }
}

/**
 * Parse a case expression (the `case` keyword). This handles both case-when and
 * case-in (pattern matching) forms.
 */
static pm_node_t *
parse_case(pm_parser_t *parser, uint16_t depth) {
    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);

    pm_token_t case_keyword = parser->previous;
    pm_node_t *predicate = NULL;

    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
        while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON));
        predicate = NULL;
    } else if (match3(parser, PM_TOKEN_KEYWORD_WHEN, PM_TOKEN_KEYWORD_IN, PM_TOKEN_KEYWORD_END)) {
        predicate = NULL;
     } else if (!token_begins_expression_p(parser->current.type)) {
        predicate = NULL;
    } else {
        predicate = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CASE_EXPRESSION_AFTER_CASE, (uint16_t) (depth + 1));
        while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON));
    }

    if (match1(parser, PM_TOKEN_KEYWORD_END)) {
        parser_warn_indentation_mismatch(parser, opening_newline_index, &case_keyword, false, false);
        parser_lex(parser);
        pop_block_exits(parser, previous_block_exits);
        pm_parser_err_token(parser, &case_keyword, PM_ERR_CASE_MISSING_CONDITIONS);

        pm_node_list_t conditions = { 0 };
        return UP(pm_case_node_create(parser, &case_keyword, predicate, &conditions, NULL, &parser->previous));
    }

    /* The keyword after the predicate decides whether this is a case-when or a
     * case-in node, and so whether the conditions are when or in nodes. */
    pm_node_list_t conditions = { 0 };
    bool case_when = match1(parser, PM_TOKEN_KEYWORD_WHEN);

    if (case_when) {
        pm_static_literals_t literals = { 0 };

        /* At this point we've seen a when keyword, so we know this is a
         * case-when node. We will continue to parse the when nodes until we hit
         * the end of the list. */
        while (match1(parser, PM_TOKEN_KEYWORD_WHEN)) {
            parser_warn_indentation_mismatch(parser, opening_newline_index, &case_keyword, false, true);
            parser_lex(parser);

            pm_token_t when_keyword = parser->previous;
            pm_node_list_t when_conditions = { 0 };
            pm_token_t then_keyword = { 0 };
            pm_statements_node_t *statements = NULL;

            do {
                if (accept1(parser, PM_TOKEN_USTAR)) {
                    pm_token_t operator = parser->previous;
                    pm_node_t *expression = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_STAR, (uint16_t) (depth + 1));

                    pm_splat_node_t *splat_node = pm_splat_node_create(parser, &operator, expression);
                    pm_node_list_open_append(&parser->node_chunks, &when_conditions, UP(splat_node));

                    if (pm_error_recovery_node_missing_p(expression)) break;
                } else {
                    pm_node_t *condition = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_CASE_EXPRESSION_AFTER_WHEN, (uint16_t) (depth + 1));
                    pm_node_list_open_append(&parser->node_chunks, &when_conditions, condition);

                    /* If we found a missing node, then this is a syntax error
                     * and we should stop looping. */
                    if (pm_error_recovery_node_missing_p(condition)) break;

                    /* If this is a string node, then we need to mark it as
                     * frozen because when clause strings are frozen. */
                    if (PM_NODE_TYPE_P(condition, PM_STRING_NODE)) {
                        pm_node_flag_set_frozen_string(condition);
                    } else if (PM_NODE_TYPE_P(condition, PM_SOURCE_FILE_NODE) && parser->version < PM_OPTIONS_VERSION_CRUBY_4_1) {
                        pm_node_flag_set(condition, PM_NODE_FLAG_STATIC_LITERAL);
                    }

                    pm_when_clause_static_literals_add(parser, &literals, condition);
                }
            } while (accept1(parser, PM_TOKEN_COMMA));

            if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
                if (accept1(parser, PM_TOKEN_KEYWORD_THEN)) {
                    then_keyword = parser->previous;
                }
            } else {
                expect1(parser, PM_TOKEN_KEYWORD_THEN, PM_ERR_EXPECT_WHEN_DELIMITER);
                then_keyword = parser->previous;
            }

            if (!match3(parser, PM_TOKEN_KEYWORD_WHEN, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_END)) {
                statements = parse_statements(parser, PM_CONTEXT_CASE_WHEN, (uint16_t) (depth + 1));
            }

            pm_when_node_t *when_node = pm_when_node_create(parser, &when_keyword, &when_conditions, NTOK2PTR(then_keyword), statements);
            pm_node_list_open_append(&parser->node_chunks, &conditions, UP(when_node));
        }

        pm_static_literals_free(&literals);
    } else {
        /* If this is a case-match node (i.e., it is a pattern matching case
         * statement) then we must have a predicate. */
        if (predicate == NULL) {
            pm_parser_err_token(parser, &case_keyword, PM_ERR_CASE_MATCH_MISSING_PREDICATE);
        }

        /* At this point we expect that we're parsing a case-in node. We will
         * continue to parse the in nodes until we hit the end of the list. */
        while (match1(parser, PM_TOKEN_KEYWORD_IN)) {
            parser_warn_indentation_mismatch(parser, opening_newline_index, &case_keyword, false, true);

            bool previous_in_keyword_arg = parser->in_keyword_arg;
            parser->in_keyword_arg = true;

            lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
            parser->command_start = false;
            parser_lex(parser);

            pm_token_t in_keyword = parser->previous;
            pm_constant_id_set_t captures = { 0 };
            pm_node_t *pattern;
            pm_token_t then_keyword = { 0 };
            pm_statements_node_t *statements = NULL;

            pattern = parse_pattern(parser, &captures, PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_IN, (uint16_t) (depth + 1));

            /* Since we're in the top-level of the case-in node we need to check
             * for guard clauses in the form of `if` or `unless` statements. */
            if (accept1(parser, PM_TOKEN_KEYWORD_IF_MODIFIER)) {
                pm_token_t keyword = parser->previous;
                pm_node_t *predicate = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CONDITIONAL_IF_PREDICATE, (uint16_t) (depth + 1));
                pattern = UP(pm_if_node_modifier_create(parser, pattern, &keyword, predicate));
            } else if (accept1(parser, PM_TOKEN_KEYWORD_UNLESS_MODIFIER)) {
                pm_token_t keyword = parser->previous;
                pm_node_t *predicate = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CONDITIONAL_UNLESS_PREDICATE, (uint16_t) (depth + 1));
                pattern = UP(pm_unless_node_modifier_create(parser, pattern, &keyword, predicate));
            }

            /* The guard is part of p_top_expr and inherits its newline handling. */
            parser->in_keyword_arg = previous_in_keyword_arg;
            if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
                if (accept1(parser, PM_TOKEN_KEYWORD_THEN)) {
                    then_keyword = parser->previous;
                }
            } else {
                expect1(parser, PM_TOKEN_KEYWORD_THEN, PM_ERR_EXPECT_IN_DELIMITER);
                then_keyword = parser->previous;
            }

            if (!match3(parser, PM_TOKEN_KEYWORD_IN, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_END)) {
                statements = parse_statements(parser, PM_CONTEXT_CASE_IN, (uint16_t) (depth + 1));
            }

            pm_node_t *condition = UP(pm_in_node_create(parser, pattern, statements, &in_keyword, NTOK2PTR(then_keyword)));
            pm_node_list_open_append(&parser->node_chunks, &conditions, condition);
        }
    }

    /* If we didn't parse any conditions (in or when) then we need to indicate
     * that we have an error. */
    if (conditions.size == 0) {
        pm_parser_err_token(parser, &case_keyword, PM_ERR_CASE_MISSING_CONDITIONS);
    }

    accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
    pm_else_node_t *else_clause = NULL;

    if (accept1(parser, PM_TOKEN_KEYWORD_ELSE)) {
        pm_token_t else_keyword = parser->previous;

        if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
            else_clause = pm_else_node_create(parser, &else_keyword, parse_statements(parser, PM_CONTEXT_ELSE, (uint16_t) (depth + 1)), &parser->current);
        } else {
            else_clause = pm_else_node_create(parser, &else_keyword, NULL, &parser->current);
        }
    }

    parser_warn_indentation_mismatch(parser, opening_newline_index, &case_keyword, false, false);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_CASE_TERM, &case_keyword);

    pm_node_t *node;
    if (case_when) {
        node = UP(pm_case_node_create(parser, &case_keyword, predicate, &conditions, else_clause, &parser->previous));
    } else {
        node = UP(pm_case_match_node_create(parser, &case_keyword, predicate, &conditions, else_clause, &parser->previous));
    }

    pop_block_exits(parser, previous_block_exits);
    return node;
}

/**
 * Parse a class definition expression (the `class` keyword). This handles both
 * regular class definitions and singleton class definitions (`class << expr`).
 */
static pm_node_t *
parse_class(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);

    pm_token_t class_keyword = parser->previous;

    if (accept1(parser, PM_TOKEN_LESS_LESS)) {
        pm_token_t operator = parser->previous;
        pm_node_t *expression = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_EXPECT_EXPRESSION_AFTER_LESS_LESS, (uint16_t) (depth + 1));

        /* The header uses the enclosing loop context. The body starts a new one. */
        pm_scratch_node_list_t current_block_exits = { 0 };
        pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);
        pm_do_loop_stack_push(parser, false);
        pm_parser_scope_push(parser, true);
        if (!accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_SINGLETON_CLASS_DELIMITER, parser->current.type);
        }

        pm_node_t *statements = parse_body(parser, PM_CONTEXT_SCLASS, opening_newline_index, &class_keyword, (uint16_t) (depth + 1));

        pm_do_loop_stack_pop(parser);
        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_CLASS_TERM, &class_keyword);

        pm_constant_id_list_t locals;
        pm_locals_order(parser, &locals, false);

        pm_parser_scope_pop(parser);

        flush_block_exits(parser, previous_block_exits);
        return UP(pm_singleton_class_node_create(parser, &locals, &class_keyword, &operator, expression, statements, &parser->previous));
    }

    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);
    pm_node_t *constant_path = parse_expression(parser, PM_BINDING_POWER_INDEX, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_CLASS_NAME, (uint16_t) (depth + 1)).node;
    pm_token_t name = parser->previous;
    /* parse_expression already reported a missing name. */
    if (name.type != PM_TOKEN_CONSTANT && !PM_NODE_TYPE_P(constant_path, PM_ERROR_RECOVERY_NODE)) {
        pm_parser_err_token(parser, &name, PM_ERR_CLASS_NAME);
    }

    pm_token_t inheritance_operator = { 0 };
    pm_node_t *superclass;

    if (match1(parser, PM_TOKEN_LESS)) {
        inheritance_operator = parser->current;
        lex_state_set(parser, PM_LEX_STATE_BEG);

        parser->command_start = true;
        parser_lex(parser);

        superclass = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CLASS_SUPERCLASS, (uint16_t) (depth + 1));
    } else {
        superclass = NULL;
    }

    pm_do_loop_stack_push(parser, false);
    pm_parser_scope_push(parser, true);

    if (inheritance_operator.start != NULL) {
        expect2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_ERR_CLASS_UNEXPECTED_END);
    }
    pm_node_t *statements = parse_body(parser, PM_CONTEXT_CLASS, opening_newline_index, &class_keyword, (uint16_t) (depth + 1));

    pm_do_loop_stack_pop(parser);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_CLASS_TERM, &class_keyword);

    if (context_def_p(context_top(parser))) {
        pm_parser_err_token(parser, &class_keyword, PM_ERR_CLASS_IN_METHOD);
    }

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, false);

    pm_parser_scope_pop(parser);

    if (!PM_NODE_TYPE_P(constant_path, PM_CONSTANT_PATH_NODE) && !(PM_NODE_TYPE_P(constant_path, PM_CONSTANT_READ_NODE))) {
        /* The name token check above already reported a non-constant name. */
        if (name.type == PM_TOKEN_CONSTANT) pm_parser_err_node(parser, constant_path, PM_ERR_CLASS_NAME);
        if (!PM_NODE_TYPE_P(constant_path, PM_ERROR_RECOVERY_NODE)) {
            constant_path = UP(pm_error_recovery_node_create_unexpected(parser, constant_path));
        }
    }

    pop_block_exits(parser, previous_block_exits);
    return UP(pm_class_node_create(parser, &locals, &class_keyword, constant_path, &name, NTOK2PTR(inheritance_operator), superclass, statements, &parser->previous));
}

/* Both endless_arg and endless_command take a left-associative chain of
 * rescue modifiers. Each handler is an arg. */
static pm_node_t *
parse_endless_rescues(pm_parser_t *parser, pm_node_t *body, uint8_t flags, uint16_t depth) {
    while (accept1(parser, PM_TOKEN_KEYWORD_RESCUE_MODIFIER)) {
        pm_token_t keyword = parser->previous;
        context_push(parser, PM_CONTEXT_RESCUE_MODIFIER);
        pm_node_t *value = parse_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_RESCUE_MODIFIER_VALUE, (uint16_t) (depth + 1)).node;
        context_pop(parser);
        body = UP(pm_rescue_modifier_node_create(parser, body, &keyword, value));
    }

    return body;
}

/* Block parameters take a primary_value immediately after '=' or a keyword
 * label. Nested arguments use their own precedence, even when they share
 * the parameter context. */
static bool
block_parameter_default_p(const pm_parser_t *parser, pm_binding_power_t binding_power) {
    return (
        binding_power == PM_BINDING_POWER_INDEX &&
        context_top(parser)->context == PM_CONTEXT_DEFAULT_PARAMS &&
        (parser->previous.type == PM_TOKEN_EQUAL || parser->previous.type == PM_TOKEN_LABEL)
    );
}

/**
 * Parse a method definition expression (the `def` keyword).
 */
static pm_reduction_t
parse_def(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    bool block_default = block_parameter_default_p(parser, binding_power);
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    pm_token_t def_keyword = parser->current;
    size_t opening_newline_index = token_newline_index(parser);

    pm_node_t *receiver = NULL;
    pm_token_t operator = { 0 };
    pm_token_t name;

    /* This context is necessary for lexing `...` in a bare params correctly. It
     * must be pushed before lexing the first param, so it is here. */
    context_push(parser, PM_CONTEXT_DEF_PARAMS);
    parser_lex(parser);

    /* This will be false if the method name is not a valid identifier but could
     * be followed by an operator. */
    bool valid_name = true;

    switch (parser->current.type) {
        case PM_CASE_OPERATOR:
            pm_parser_scope_push(parser, true);
            lex_state_set(parser, PM_LEX_STATE_ENDFN);
            parser_lex(parser);

            name = parser->previous;
            break;
        case PM_TOKEN_IDENTIFIER: {
            parser_lex(parser);

            if (match2(parser, PM_TOKEN_DOT, PM_TOKEN_COLON_COLON)) {
                if (parser->previous.end[-1] == '=') {
                    pm_parser_err_previous(parser, PM_ERR_DEF_RECEIVER_SETTER);
                }
                receiver = parse_variable_call(parser);

                pm_parser_scope_push(parser, true);
                lex_state_set(parser, PM_LEX_STATE_FNAME);
                parser_lex(parser);

                operator = parser->previous;
                name = parse_method_definition_name(parser);
            } else {
                pm_refute_numbered_parameter_at(parser, TOK2LOC(parser, &parser->previous));
                pm_parser_scope_push(parser, true);

                name = parser->previous;
            }

            break;
        }
        case PM_TOKEN_INSTANCE_VARIABLE:
        case PM_TOKEN_CLASS_VARIABLE:
        case PM_TOKEN_GLOBAL_VARIABLE:
            valid_name = false;
            PRISM_FALLTHROUGH
        case PM_TOKEN_CONSTANT:
        case PM_TOKEN_KEYWORD_NIL:
        case PM_TOKEN_KEYWORD_SELF:
        case PM_TOKEN_KEYWORD_TRUE:
        case PM_TOKEN_KEYWORD_FALSE:
        case PM_TOKEN_KEYWORD___FILE__:
        case PM_TOKEN_KEYWORD___LINE__:
        case PM_TOKEN_KEYWORD___ENCODING__: {
            pm_parser_scope_push(parser, true);
            parser_lex(parser);

            pm_token_t identifier = parser->previous;

            if (match2(parser, PM_TOKEN_DOT, PM_TOKEN_COLON_COLON)) {
                lex_state_set(parser, PM_LEX_STATE_FNAME);
                parser_lex(parser);
                operator = parser->previous;

                switch (identifier.type) {
                    case PM_TOKEN_CONSTANT:
                        receiver = UP(pm_constant_read_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_INSTANCE_VARIABLE:
                        receiver = UP(pm_instance_variable_read_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_CLASS_VARIABLE:
                        receiver = UP(pm_class_variable_read_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_GLOBAL_VARIABLE:
                        receiver = UP(pm_global_variable_read_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD_NIL:
                        receiver = UP(pm_nil_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD_SELF:
                        receiver = UP(pm_self_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD_TRUE:
                        receiver = UP(pm_true_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD_FALSE:
                        receiver = UP(pm_false_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD___FILE__:
                        receiver = UP(pm_source_file_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD___LINE__:
                        receiver = UP(pm_source_line_node_create(parser, &identifier));
                        break;
                    case PM_TOKEN_KEYWORD___ENCODING__:
                        receiver = UP(pm_source_encoding_node_create(parser, &identifier));
                        break;
                    default:
                        break;
                }

                name = parse_method_definition_name(parser);
            } else {
                if (!valid_name) {
                    pm_parser_err_token_type(parser, &identifier, PM_ERR_DEF_NAME, identifier.type);
                }

                name = identifier;
            }
            break;
        }
        case PM_TOKEN_PARENTHESIS_LEFT: {
            /* The current context is `PM_CONTEXT_DEF_PARAMS`, however the inner
             * expression of this parenthesis should not be processed under this
             * context. Thus, the context is popped here. */
            context_pop(parser);
            lex_state_set(parser, PM_LEX_STATE_BEG);
            parser_lex(parser);

            pm_token_t lparen = parser->previous;
            pm_node_t *expression = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_DEF_RECEIVER, (uint16_t) (depth + 1));

            accept1(parser, PM_TOKEN_NEWLINE);
            expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);
            pm_token_t rparen = parser->previous;

            lex_state_set(parser, PM_LEX_STATE_FNAME);
            expect2(parser, PM_TOKEN_DOT, PM_TOKEN_COLON_COLON, PM_ERR_DEF_RECEIVER_TERM);

            operator = parser->previous;
            receiver = UP(pm_parentheses_node_create(parser, &lparen, expression, &rparen, 0));

            /* To push `PM_CONTEXT_DEF_PARAMS` again is for the same reason as
             * described the above. */
            pm_parser_scope_push(parser, true);
            context_push(parser, PM_CONTEXT_DEF_PARAMS);
            name = parse_method_definition_name(parser);
            break;
        }
        default:
            pm_parser_scope_push(parser, true);
            name = parse_method_definition_name(parser);
            break;
    }

    pm_token_t lparen = { 0 };
    pm_token_t rparen = { 0 };
    pm_parameters_node_t *params;

    bool accept_endless_def = true;
    switch (parser->current.type) {
        case PM_TOKEN_PARENTHESIS_LEFT: {
            parser_lex(parser);
            lparen = parser->previous;

            if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
                params = NULL;
            } else {
                params = parse_parameters(
                    parser,
                    PM_BINDING_POWER_DEFINED,
                    true,
                    true,
                    true,
                    true,
                    false,
                    PM_ERR_ARGUMENT_NO_FORWARDING_ELLIPSES,
                    (uint16_t) (depth + 1)
                );
            }

            lex_state_set(parser, PM_LEX_STATE_BEG);
            parser->command_start = true;

            context_pop(parser);
            if (!accept1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
                pm_parser_err_token_type(parser, &parser->current, PM_ERR_DEF_PARAMS_TERM_PAREN, parser->current.type);
                parser->previous.start = parser->previous.end;
                parser->previous.type = 0;
            }

            rparen = parser->previous;
            break;
        }
        case PM_CASE_PARAMETER: {
            /* Bare f_arglist enables keyword-argument newlines throughout f_args. */
            bool previous_in_keyword_arg = parser->in_keyword_arg;
            parser->in_keyword_arg = true;

            /* The first label has already been lexed. */
            if (parser->current.type == PM_TOKEN_LABEL) {
                lex_state_set(parser, parser->lex_state | PM_LEX_STATE_LABEL);
            }

            params = parse_parameters(
                parser,
                PM_BINDING_POWER_DEFINED,
                false,
                true,
                true,
                true,
                false,
                PM_ERR_ARGUMENT_NO_FORWARDING_ELLIPSES,
                (uint16_t) (depth + 1)
            );
            parser->in_keyword_arg = previous_in_keyword_arg;

            /* Reject `def * = 1` and similar. We have to specifically check for
             * them because they create ambiguity with optional arguments. */
            accept_endless_def = false;

            context_pop(parser);
            break;
        }
        default: {
            params = NULL;
            context_pop(parser);
            break;
        }
    }

    enum pm_reduction_kind kind = PM_REDUCTION_DEFAULT;
    pm_node_t *statements = NULL;
    pm_token_t equal = { 0 };
    pm_token_t end_keyword = { 0 };

    if (accept1(parser, PM_TOKEN_EQUAL)) {
        if (token_is_setter_name(&name)) {
            pm_parser_err_token(parser, &name, PM_ERR_DEF_ENDLESS_SETTER);
        }
        if (!accept_endless_def) {
            pm_parser_err_previous(parser, PM_ERR_DEF_ENDLESS_PARAMETERS);
        }
        if (block_default) {
            pm_diagnostic_list_append_slice(
                &parser->metadata_arena,
                &parser->error_list,
                PM_TOKEN_START(parser, &def_keyword),
                PM_TOKENS_LENGTH(&def_keyword, &parser->previous),
                PM_ERR_UNEXPECTED_PARAMETER_DEFAULT_VALUE,
                PM_STRING_LITERAL("endless method definition")
            );
        }
        equal = parser->previous;

        context_push(parser, PM_CONTEXT_DEF);
        pm_do_loop_stack_push(parser, false);

        /* An endless command definition can be a statement, a single-target
         * assignment RHS, or (since 4.0) the sole argument of a call. */
        bool accepts_command_body = (
            binding_power == PM_BINDING_POWER_STATEMENT ||
            binding_power == PM_BINDING_POWER_ASSIGNMENT ||
            ((flags & PM_PARSE_CALL_ARGUMENT) && parser->version >= PM_OPTIONS_VERSION_CRUBY_4_0)
        );
        uint8_t command_flags = accepts_command_body ? (flags & PM_PARSE_ACCEPTS_COMMAND_CALL) : 0;

        /* Inside a def body, we push true onto the accepts_block_stack so that
         * `do` is lexed as PM_TOKEN_KEYWORD_DO (which can only start a block
         * for primary-level constructs, not commands). During command argument
         * parsing, the stack is pushed to false, causing `do` to be lexed as
         * PM_TOKEN_KEYWORD_DO_BLOCK, which is not consumed inside the endless
         * def body and instead left for the outer context. A method definition
         * opens a fresh context all the way through its rescue modifier, so
         * this frame spans the rescue modifier value as well: the `do` in
         * `baz def f = a rescue z do end` lexes as a plain keyword that
         * attaches to `z` rather than to `baz`. */
        pm_accepts_block_stack_push(parser, true);
        pm_reduction_t body = parse_expression(parser, PM_BINDING_POWER_DEFINED + 1, command_flags | PM_PARSE_IN_ENDLESS_DEF, PM_ERR_DEF_ENDLESS, (uint16_t) (depth + 1));

        /* parse.y reduces the sole brace-command argument in `super A::B {}`
         * before reading `do`. Prism already has that token as lookahead. */
        bool brace_command_do = PM_REDUCTION_KIND(body) == PM_REDUCTION_BRACE_COMMAND && match1(parser, PM_TOKEN_KEYWORD_DO_BLOCK);
        pm_node_t *statement = parse_endless_rescues(parser, body.node, flags, depth);

        if (brace_command_do || match1(parser, PM_TOKEN_KEYWORD_DO)) {
            parser_lex(parser);
            pm_block_node_t *block = parse_block(parser, (uint16_t) (depth + 1));
            pm_parser_err_node(parser, UP(block), PM_ERR_DEF_ENDLESS_DO_BLOCK);
        }

        pm_accepts_block_stack_pop(parser);

        /* Rescue modifiers preserve the body's endless_arg or endless_command
         * production. Only an endless_command makes the definition a command_asgn. */
        switch (PM_REDUCTION_KIND(body)) {
            case PM_REDUCTION_COMMAND:
            case PM_REDUCTION_BRACE_COMMAND:
            case PM_REDUCTION_JUMP:
                kind = PM_REDUCTION_COMMAND_ASSIGNMENT;
                break;
            case PM_REDUCTION_COMMAND_ASSIGNMENT:
                /* A command_asgn cannot itself be an endless method body. */
                pm_diagnostic_list_append_slice(
                    &parser->metadata_arena,
                    &parser->error_list,
                    PM_NODE_START(body.node),
                    PM_NODE_LENGTH(body.node),
                    PM_ERR_EXPECT_EOL_AFTER_STATEMENT,
                    pm_token_string(parser->current.type)
                );
                break;
            default:
                break;
        }

        statements = UP(pm_statements_node_single_create(parser, statement, false));
        pm_do_loop_stack_pop(parser);
        context_pop(parser);
    } else {
        if (lparen.start == NULL) {
            lex_state_set(parser, PM_LEX_STATE_BEG);
            parser->command_start = true;
            expect2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_ERR_DEF_PARAMS_TERM);
        }

        pm_accepts_block_stack_push(parser, true);
        pm_do_loop_stack_push(parser, false);

        statements = parse_body(parser, PM_CONTEXT_DEF, opening_newline_index, &def_keyword, (uint16_t) (depth + 1));

        pm_accepts_block_stack_pop(parser);
        pm_do_loop_stack_pop(parser);

        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_DEF_TERM, &def_keyword);
        end_keyword = parser->previous;
    }

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, false);
    pm_parser_scope_pop(parser);

    /* If the final character is `@` as is the case when defining methods to
     * override the unary operators, we should ignore the @ in the same way we
     * do for symbols. */
    pm_constant_id_t name_id = pm_parser_constant_id_raw(parser, name.start, parse_operator_symbol_name(&name));

    flush_block_exits(parser, previous_block_exits);

    pm_def_node_t *node = pm_def_node_create(
        parser,
        name_id,
        &name,
        receiver,
        params,
        statements,
        &locals,
        &def_keyword,
        NTOK2PTR(operator),
        NTOK2PTR(lparen),
        NTOK2PTR(rparen),
        NTOK2PTR(equal),
        NTOK2PTR(end_keyword)
    );

    return (pm_reduction_t) { .node = UP(node), .kind = kind };
}

/**
 * Parse a module definition expression (the `module` keyword).
 */
static pm_node_t *
parse_module(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);
    pm_token_t module_keyword = parser->previous;

    pm_node_t *constant_path = parse_expression(parser, PM_BINDING_POWER_INDEX, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_MODULE_NAME, (uint16_t) (depth + 1)).node;
    pm_token_t name;

    /* If we can recover from a syntax error that occurred while parsing the
     * name of the module, then we'll handle that here. */
    if (PM_NODE_TYPE_P(constant_path, PM_ERROR_RECOVERY_NODE)) {
        pop_block_exits(parser, previous_block_exits);

        pm_token_t missing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
        return UP(pm_module_node_create(parser, NULL, &module_keyword, constant_path, &missing, NULL, &missing));
    }

    while (accept1(parser, PM_TOKEN_COLON_COLON)) {
        pm_token_t double_colon = parser->previous;

        expect1(parser, PM_TOKEN_CONSTANT, PM_ERR_CONSTANT_PATH_COLON_COLON_CONSTANT);
        constant_path = UP(pm_constant_path_node_create(parser, constant_path, &double_colon, &parser->previous));
    }

    /* Here we retrieve the name of the module. If it wasn't a constant, then
     * it's possible that `module foo` was passed, which is a syntax error. We
     * handle that here as well. */
    name = parser->previous;
    if (name.type != PM_TOKEN_CONSTANT) {
        pm_parser_err_token(parser, &name, PM_ERR_MODULE_NAME);
    }

    if (!PM_NODE_TYPE_P(constant_path, PM_CONSTANT_READ_NODE) && !PM_NODE_TYPE_P(constant_path, PM_CONSTANT_PATH_NODE) && !PM_NODE_TYPE_P(constant_path, PM_ERROR_RECOVERY_NODE)) {
        if (name.type == PM_TOKEN_CONSTANT) pm_parser_err_node(parser, constant_path, PM_ERR_MODULE_NAME);
        constant_path = UP(pm_error_recovery_node_create_unexpected(parser, constant_path));
    }

    pm_do_loop_stack_push(parser, false);
    pm_parser_scope_push(parser, true);
    pm_node_t *statements = parse_body(parser, PM_CONTEXT_MODULE, opening_newline_index, &module_keyword, (uint16_t) (depth + 1));

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, false);

    pm_parser_scope_pop(parser);
    pm_do_loop_stack_pop(parser);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_MODULE_TERM, &module_keyword);

    if (context_def_p(context_top(parser))) {
        pm_parser_err_token(parser, &module_keyword, PM_ERR_MODULE_IN_METHOD);
    }

    pop_block_exits(parser, previous_block_exits);

    return UP(pm_module_node_create(parser, &locals, &module_keyword, constant_path, &name, statements, &parser->previous));
}

/**
 * Parse a parenthesized expression, which could be a grouping, a multi-target
 * assignment, or a set of statements.
 */
static pm_node_t *
parse_parentheses(pm_parser_t *parser, pm_binding_power_t binding_power, uint16_t depth) {
    pm_token_t opening = parser->current;

    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    parser_lex(parser);
    pm_node_flags_t statement_flags = parse_statements_leading_terminators(parser);
    pm_node_flags_t paren_flags = statement_flags ? PM_PARENTHESES_NODE_FLAGS_MULTIPLE_STATEMENTS : 0;

    /* If this is the end of the file or we match a right parenthesis, then we
     * have an empty parentheses node, and we can immediately return. */
    if (match2(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_TOKEN_EOF)) {
        /* A command argument group sets EXPR_ENDARG before its ')' is
         * consumed, even when the group is empty, so that a following '{' is
         * scanned as a block brace. */
        if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT) && opening.type == PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES) {
            lex_state_set(parser, PM_LEX_STATE_ENDARG);
        }

        expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);
        pop_block_exits(parser, previous_block_exits);
        return UP(pm_parentheses_node_create(parser, &opening, NULL, &parser->previous, paren_flags));
    }

    /* Otherwise, we're going to parse the first statement in the list of
     * statements within the parentheses. */
    context_push(parser, PM_CONTEXT_PARENS);
    pm_node_t *statement = parse_statement(parser, (uint16_t) (depth + 1));
    context_pop(parser);

    bool bare_target = PM_NODE_TYPE_P(statement, PM_MULTI_TARGET_NODE) || PM_NODE_TYPE_P(statement, PM_SPLAT_NODE);

    /* A leading semicolon introduces a statement list, where a multiple
     * assignment target needs an assignment. */
    if ((paren_flags & PM_PARENTHESES_NODE_FLAGS_MULTIPLE_STATEMENTS) && bare_target) {
        pm_parser_err_node(parser, statement, PM_ERR_WRITE_TARGET_UNEXPECTED);
    }

    /* Determine if this statement is followed by a terminator. In the case of a
     * single statement, this is fine. But in the case of multiple statements
     * it's required. */
    bool terminator_found = false;

    if (accept1(parser, PM_TOKEN_SEMICOLON)) {
        terminator_found = true;
        paren_flags |= PM_PARENTHESES_NODE_FLAGS_MULTIPLE_STATEMENTS;
    } else if (accept1(parser, PM_TOKEN_NEWLINE)) {
        terminator_found = true;
    }

    if (terminator_found) {
        while (true) {
            if (accept1(parser, PM_TOKEN_SEMICOLON)) {
                paren_flags |= PM_PARENTHESES_NODE_FLAGS_MULTIPLE_STATEMENTS;
            } else if (!accept1(parser, PM_TOKEN_NEWLINE)) {
                break;
            }
        }
    }

    /* If we hit a right parenthesis, then we're done parsing the parentheses
     * node, and we can check which kind of node we should return. */
    if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
        if (opening.type == PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES) {
            lex_state_set(parser, PM_LEX_STATE_ENDARG);
        }

        parser_lex(parser);
        pop_block_exits(parser, previous_block_exits);

        if (opening.type == PM_TOKEN_PARENTHESIS_LEFT_GROUPING && bare_target) {
            /* If we have a single statement and are ending on a right
             * parenthesis, then we need to check if this is possibly a multiple
             * target node. */
            pm_multi_target_node_t *multi_target;

            if (PM_NODE_TYPE_P(statement, PM_MULTI_TARGET_NODE) && ((pm_multi_target_node_t *) statement)->lparen_loc.length == 0) {
                multi_target = (pm_multi_target_node_t *) statement;
                multi_target->lparen_loc = TOK2LOC(parser, &opening);
                multi_target->rparen_loc = TOK2LOC(parser, &parser->previous);
                PM_NODE_START_SET_TOKEN(parser, multi_target, &opening);
                PM_NODE_LENGTH_SET_TOKEN(parser, multi_target, &parser->previous);
            } else {
                pm_multi_targets_t targets = { 0 };
                pm_multi_targets_append(parser, &targets, statement);
                multi_target = pm_multi_target_node_create(parser, &targets, &opening, &parser->previous);
            }

            pm_node_t *result;
            if (match1(parser, PM_TOKEN_COMMA) && (binding_power == PM_BINDING_POWER_STATEMENT)) {
                result = parse_targets(parser, UP(multi_target), PM_BINDING_POWER_INDEX, (uint16_t) (depth + 1));
            } else {
                result = UP(multi_target);
            }

            parse_target_terminator(parser, result, binding_power == PM_BINDING_POWER_STATEMENT);
            return result;
        }

        if (bare_target) {
            /* A spaced argument parenthesis contains statements. A bare
             * target list would need an assignment before the closing ')'. */
            pm_parser_err(parser, PM_TOKEN_START(parser, &opening), PM_TOKENS_LENGTH(&opening, &parser->previous), PM_ERR_WRITE_TARGET_UNEXPECTED);
            statement = UP(pm_error_recovery_node_create_unexpected(parser, statement));
        }

        /* The parentheses contain a single statement. */
        pm_statements_node_t *statements = pm_statements_node_single_create(parser, statement, true);
        pm_node_flag_set(UP(statements), statement_flags);
        return UP(pm_parentheses_node_create(parser, &opening, UP(statements), &parser->previous, paren_flags));
    }

    /* If we have more than one statement in the set of parentheses, then we are
     * going to parse all of them as a list of statements. We'll do that here.
     */
    context_push(parser, PM_CONTEXT_PARENS);
    paren_flags |= PM_PARENTHESES_NODE_FLAGS_MULTIPLE_STATEMENTS;

    pm_statements_t body = { .flags = statement_flags };
    pm_statements_body_append(parser, &body, statement, true);

    /* If we didn't find a terminator and we didn't find a right parenthesis,
     * then this is a syntax error. */
    if (!terminator_found && !match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->current.type);
    }

    /* Parse each statement within the parentheses. */
    while (true) {
        pm_node_t *node = parse_statement(parser, (uint16_t) (depth + 1));
        pm_statements_body_append(parser, &body, node, true);

        /* If we're recovering from a syntax error, then we need to stop parsing
         * the statements now. */
        if (parser->recovering) {
            /* If this is the level of context where the recovery has happened,
             * then we can mark the parser as done recovering. */
            if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) parser->recovering = false;
            break;
        }

        /* If we couldn't parse an expression at all, then we need to bail out
         * of the loop. */
        if (PM_NODE_TYPE_P(node, PM_ERROR_RECOVERY_NODE)) break;

        /* If we successfully parsed a statement, then we are going to need a
         * terminator to delimit them. */
        if (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON)) {
            while (accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON));
            if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) break;
        } else if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
            break;
        } else if (!match1(parser, PM_TOKEN_EOF)) {
            /* If we're at the end of the file, then we're going to add an error
             * after this for the ) anyway. */
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->current.type);
        }
    }

    context_pop(parser);
    if (opening.type == PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES && match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
        lex_state_set(parser, PM_LEX_STATE_ENDARG);
    }

    expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);
    pm_statements_node_t *statements = pm_statements_node_create(parser, &body);

    /* When we're parsing multi targets, we allow them to be followed by a right
     * parenthesis if they are at the statement level. This is only possible if
     * they are the final statement in a parentheses. We need to explicitly
     * reject that here. */
    {
        pm_node_t *statement = statements->body.nodes[statements->body.size - 1];

        if (PM_NODE_TYPE_P(statement, PM_SPLAT_NODE)) {
            pm_multi_targets_t targets = { 0 };
            pm_multi_targets_append(parser, &targets, statement);
            statement = UP(pm_multi_target_node_create(parser, &targets, NULL, NULL));
            statements->body.nodes[statements->body.size - 1] = statement;
        }

        if (PM_NODE_TYPE_P(statement, PM_MULTI_TARGET_NODE)) {
            const uint8_t *offset = parser->start + PM_NODE_END(statement);
            pm_token_t operator = { .type = PM_TOKEN_EQUAL, .start = offset, .end = offset };
            pm_node_t *value = UP(pm_error_recovery_node_create(parser, PM_NODE_END(statement), 0));

            statement = UP(pm_multi_write_node_create(parser, (pm_multi_target_node_t *) statement, &operator, value));
            statements->body.nodes[statements->body.size - 1] = statement;

            pm_parser_err_node(parser, statement, PM_ERR_WRITE_TARGET_UNEXPECTED);
        }
    }

    pop_block_exits(parser, previous_block_exits);
    pm_void_statements_check(parser, statements, true);
    return UP(pm_parentheses_node_create(parser, &opening, UP(statements), &parser->previous, paren_flags));
}

/**
 * Parse a splat (`*expression`) whose `*` operator has just been lexed and is
 * sitting in parser->previous. The expression is optional, since an anonymous
 * splat is just `*` with no following name.
 */
static pm_node_t *
parse_splat(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->previous;
    pm_node_t *name = NULL;

    if (token_begins_expression_p(parser->current.type)) {
        name = parse_expression(parser, PM_BINDING_POWER_INDEX, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_STAR, (uint16_t) (depth + 1)).node;
    }

    return UP(pm_splat_node_create(parser, &operator, name));
}

static pm_keyword_hash_node_t *
parse_array_keyword_hash(pm_parser_t *parser, pm_node_t *key, uint8_t flags, uint16_t depth) {
    pm_hash_elements_t elements = { 0 };

    pm_static_literals_t hash_keys = { 0 };
    pm_hash_key_static_literals_add(parser, &hash_keys, key);

    pm_token_t operator = { 0 };
    if (parser->previous.type == PM_TOKEN_EQUAL_GREATER) {
        operator = parser->previous;
    }

    pm_node_t *value = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_HASH_VALUE, (uint16_t) (depth + 1));
    pm_node_t *assoc = UP(pm_assoc_node_create(parser, key, NTOK2PTR(operator), value));
    pm_hash_elements_append(parser, &elements, assoc);

    if (accept1(parser, PM_TOKEN_COMMA) && !match1(parser, PM_TOKEN_BRACKET_RIGHT)) {
        parse_assocs(parser, &hash_keys, &elements, (uint16_t) (depth + 1));
    }

    pm_static_literals_free(&hash_keys);
    return pm_keyword_hash_node_create(parser, &elements);
}

static pm_array_node_t *
parse_array(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    pm_array_elements_t elements = { 0 };

    bool parsed_bare_hash = false;
    while (!match2(parser, PM_TOKEN_BRACKET_RIGHT, PM_TOKEN_EOF)) {
        bool accepted_newline = accept1(parser, PM_TOKEN_NEWLINE);

        // Handle the case where we don't have a comma and we have a
        // newline followed by a right bracket.
        if (accepted_newline && match1(parser, PM_TOKEN_BRACKET_RIGHT)) {
            break;
        }

        // Ensure that we have a comma between elements in the array.
        if (elements.nodes.size > 0) {
            if (accept1(parser, PM_TOKEN_COMMA)) {
                // If there was a comma but we also accepts a newline,
                // then this is a syntax error.
                if (accepted_newline) {
                    pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
                }
            } else {
                // If there was no comma, then we need to add a syntax
                // error.
                pm_diagnostic_list_append_slice(
                    &parser->metadata_arena,
                    &parser->error_list,
                    PM_TOKEN_END(parser, &parser->previous),
                    0,
                    PM_ERR_ARRAY_SEPARATOR,
                    pm_token_string(parser->current.type)
                );
                parser->previous.start = parser->previous.end;
                parser->previous.type = 0;
            }
        }

        // If we have a right bracket immediately following a comma,
        // this is allowed since it's a trailing comma. In this case we
        // can break out of the loop.
        if (match1(parser, PM_TOKEN_BRACKET_RIGHT)) break;

        pm_node_t *element;

        if (accept1(parser, PM_TOKEN_USTAR)) {
            pm_token_t operator = parser->previous;
            pm_node_t *expression = NULL;

            if (match3(parser, PM_TOKEN_BRACKET_RIGHT, PM_TOKEN_COMMA, PM_TOKEN_EOF)) {
                pm_parser_scope_forwarding_positionals_check(parser, &operator);
            } else {
                expression = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_ARRAY_EXPRESSION_AFTER_STAR, (uint16_t) (depth + 1));
            }

            element = UP(pm_splat_node_create(parser, &operator, expression));
        } else if (match2(parser, PM_TOKEN_LABEL, PM_TOKEN_USTAR_STAR)) {
            if (parsed_bare_hash) {
                pm_parser_err_current(parser, PM_ERR_EXPRESSION_BARE_HASH);
            }

            pm_hash_elements_t hash_elements = { 0 };
            pm_static_literals_t hash_keys = { 0 };

            if (!match8(parser, PM_TOKEN_EOF, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_TOKEN_KEYWORD_DO_BLOCK, PM_TOKEN_BRACE_RIGHT, PM_TOKEN_BRACKET_RIGHT, PM_TOKEN_KEYWORD_DO, PM_TOKEN_PARENTHESIS_RIGHT)) {
                parse_assocs(parser, &hash_keys, &hash_elements, (uint16_t) (depth + 1));
            }

            pm_static_literals_free(&hash_keys);
            element = UP(pm_keyword_hash_node_create(parser, &hash_elements));
            parsed_bare_hash = true;
        } else {
            element = parse_value_expression(parser, PM_BINDING_POWER_DEFINED, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_LABEL), PM_ERR_ARRAY_EXPRESSION, (uint16_t) (depth + 1));

            if (pm_symbol_node_label_p(parser, element) || accept1(parser, PM_TOKEN_EQUAL_GREATER)) {
                if (parsed_bare_hash) {
                    pm_parser_err_previous(parser, PM_ERR_EXPRESSION_BARE_HASH);
                }

                element = UP(parse_array_keyword_hash(parser, element, flags, depth));
                parsed_bare_hash = true;
            }
        }

        pm_array_elements_append(parser, &elements, element);
        if (pm_error_recovery_node_missing_p(element)) break;
    }

    accept1(parser, PM_TOKEN_NEWLINE);

    if (!accept1(parser, PM_TOKEN_BRACKET_RIGHT)) {
        pm_parser_err_token_type(parser, &parser->current, PM_ERR_ARRAY_TERM, parser->current.type);
        const uint8_t *end = match1(parser, PM_TOKEN_EOF) ? parser->current.end : parser->previous.end;
        parser->previous.start = end;
        parser->previous.end = end;
        parser->previous.type = 0;
    }

    return pm_array_node_create(parser, &opening, &elements, &parser->previous);
}

static pm_hash_node_t *
parse_hash(pm_parser_t *parser, uint16_t depth) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    pm_hash_elements_t elements = { 0 };
    if (!match2(parser, PM_TOKEN_BRACE_RIGHT, PM_TOKEN_EOF)) {
        pm_static_literals_t hash_keys = { 0 };
        parse_assocs(parser, &hash_keys, &elements, (uint16_t) (depth + 1));
        pm_static_literals_free(&hash_keys);

        accept1(parser, PM_TOKEN_NEWLINE);
    }

    expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_HASH_TERM, &opening);
    return pm_hash_node_create(parser, &opening, &elements, &parser->previous);
}

static pm_node_t *
parse_heredoc(pm_parser_t *parser, uint16_t depth, const pm_encoding_t **trailing_encoding) {
    if (PRISM_UNLIKELY(depth >= PRISM_DEPTH_MAXIMUM || pm_parser_stack_exhausted(parser))) {
        return parse_resource_recovery(parser, depth);
    }

    PRISM_ASSERT(parser->lex_modes.current->mode == PM_LEX_HEREDOC);
    pm_heredoc_lex_mode_t lex_mode = parser->lex_modes.current->as.heredoc.base;

    // If every line is blank, trim all of its indentation.
    size_t common_whitespace = SIZE_MAX;
    parser->lex_modes.current->as.heredoc.common_whitespace = &common_whitespace;

    parser_lex(parser);
    pm_token_t opening = parser->previous;

    pm_node_t *node;
    pm_node_t *part;

    if (match2(parser, PM_TOKEN_HEREDOC_END, PM_TOKEN_EOF)) {
        // If we get here, then we have an empty heredoc. We'll create
        // an empty content token and return an empty string node.
        expect1_heredoc_term(parser, lex_mode.ident_start, lex_mode.ident_length);
        pm_token_t content = parse_strings_empty_content(parser->previous.start);

        if (lex_mode.quote == PM_HEREDOC_QUOTE_BACKTICK) {
            node = UP(pm_xstring_node_create_unescaped(parser, &opening, &content, &parser->previous, &PM_STRING_EMPTY));
        } else {
            node = UP(pm_string_node_create_unescaped(parser, &opening, &content, &parser->previous, &PM_STRING_EMPTY));
        }

        PM_NODE_LENGTH_SET_TOKEN(parser, node, &opening);
    } else if ((part = parse_string_part(parser, (uint16_t) (depth + 1))) == NULL) {
        // If we get here, then we tried to find something in the
        // heredoc but couldn't actually parse anything, so we'll just
        // return a missing node.
        //
        // parse_string_part handles its own errors, so there is no need
        // for us to add one here.
        node = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &parser->previous), PM_TOKEN_LENGTH(&parser->previous)));
    } else if (PM_NODE_TYPE_P(part, PM_STRING_NODE) && match2(parser, PM_TOKEN_HEREDOC_END, PM_TOKEN_EOF)) {
        // If we get here, then the part that we parsed was plain string
        // content and we're at the end of the heredoc, so we can return
        // just a string node with the heredoc opening and closing as
        // its opening and closing.
        pm_node_flag_set(part, parse_unescaped_encoding(parser, parser->explicit_encoding));
        pm_string_node_t *cast = (pm_string_node_t *) part;

        cast->opening_loc = TOK2LOC(parser, &opening);
        cast->closing_loc = TOK2LOC(parser, &parser->current);
        cast->base.location = cast->opening_loc;

        if (lex_mode.quote == PM_HEREDOC_QUOTE_BACKTICK) {
            PRISM_ASSERT(sizeof(pm_string_node_t) == sizeof(pm_x_string_node_t));
            cast->base.type = PM_X_STRING_NODE;
            pm_node_flag_unset(part, PM_NODE_FLAG_STATIC_LITERAL);
        }

        if (lex_mode.indent == PM_HEREDOC_INDENT_TILDE && common_whitespace != 0) {
            parse_heredoc_dedent_string(parser->arena, &cast->unescaped, common_whitespace);
        }

        node = UP(cast);
        expect1_heredoc_term(parser, lex_mode.ident_start, lex_mode.ident_length);
    } else {
        // If we get here, then we have multiple parts in the heredoc,
        // so we'll need to create an interpolated string node to hold
        // them all.
        pm_string_parts_t parts = { 0 };
        while (true) {
            if (part != NULL) {
                if (lex_mode.indent == PM_HEREDOC_INDENT_TILDE && common_whitespace) {
                    /* Defer encoding checks while there is indentation to trim. */
                    pm_node_list_open_append(&parser->node_chunks, &parts.list, part);
                } else {
                    pm_string_parts_append(parser, &parts, part);
                }
            }

            if (match2(parser, PM_TOKEN_HEREDOC_END, PM_TOKEN_EOF)) break;
            part = parse_string_part(parser, (uint16_t) (depth + 1));
        }

        // Now that we have all of the parts, create the correct type of
        // interpolated node.
        expect1_heredoc_term(parser, lex_mode.ident_start, lex_mode.ident_length);

        parts.dedent = lex_mode.indent == PM_HEREDOC_INDENT_TILDE && common_whitespace != 0;
        if (lex_mode.quote == PM_HEREDOC_QUOTE_BACKTICK) {
            node = UP(pm_interpolated_xstring_node_create(parser, &opening, &parts.list, &parser->previous, parts.dedent));
        } else {
            node = pm_string_parts_to_string(parser, &opening, &parts, &parser->previous);
            node->location = TOK2LOC(parser, &opening);
        }

        // If this is a heredoc that is indented with a ~, then we need
        // to dedent each line by the common leading whitespace.
        if (parts.dedent) {
            pm_node_list_t *nodes;
            if (lex_mode.quote == PM_HEREDOC_QUOTE_BACKTICK) {
                nodes = &((pm_interpolated_x_string_node_t *) node)->parts;
            } else {
                nodes = &((pm_interpolated_string_node_t *) node)->parts;
            }

            if (!parse_heredoc_dedent(parser, nodes, common_whitespace, &parts.encoding) && PM_NODE_TYPE_P(node, PM_INTERPOLATED_STRING_NODE)) {
                pm_interpolated_string_node_static_flags_clear(node);
            }
        }

        if (trailing_encoding != NULL && PM_NODE_TYPE_P(node, PM_INTERPOLATED_STRING_NODE)) {
            *trailing_encoding = parts.encoding;
        }
    }

    /* If a missing terminator left this heredoc's lex mode on the stack, it
     * still points at our stack-local common_whitespace. Clear the pointer so
     * that subsequent lexing cannot read from this function's dead stack frame.
     */
    pm_lex_mode_t *whitespace_mode = parser->lex_modes.current;
    do {
        if (whitespace_mode->mode == PM_LEX_HEREDOC && whitespace_mode->as.heredoc.common_whitespace == &common_whitespace) {
            whitespace_mode->as.heredoc.common_whitespace = NULL;
        }
        whitespace_mode = whitespace_mode->prev;
    } while (whitespace_mode != NULL);

    /* The body and terminator are out of source order. The caller resumes
     * after the opener, so missing tokens must be anchored there as well. */
    parser->previous = opening;
    return node;
}

static pm_begin_node_t *
parse_begin(pm_parser_t *parser, uint16_t depth) {
    pm_token_t begin_keyword = parser->current;
    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);

    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);
    pm_statements_node_t *begin_statements = NULL;

    if (!match4(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE, PM_TOKEN_KEYWORD_ELSE, PM_TOKEN_KEYWORD_END)) {
        pm_accepts_block_stack_push(parser, true);
        begin_statements = parse_statements(parser, PM_CONTEXT_BEGIN, (uint16_t) (depth + 1));
        pm_accepts_block_stack_pop(parser);
        accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
    }

    pm_begin_node_t *node = pm_begin_node_create(parser, &begin_keyword, begin_statements);
    parse_rescues(parser, opening_newline_index, &begin_keyword, node, PM_CONTEXT_BEGIN, (uint16_t) (depth + 1));
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_BEGIN_TERM, &begin_keyword);

    PM_NODE_LENGTH_SET_TOKEN(parser, node, &parser->previous);
    pm_begin_node_end_keyword_set(parser, node, &parser->previous);
    pop_block_exits(parser, previous_block_exits);
    return node;
}

static pm_defined_node_t *
parse_defined(pm_parser_t *parser, bool block_default, uint8_t flags, uint16_t depth) {
    pm_token_t keyword = parser->current;
    parser_lex(parser);

    pm_token_t lparen = { 0 };
    pm_token_t rparen = { 0 };
    pm_node_t *expression;

    context_push(parser, PM_CONTEXT_DEFINED);
    bool newline = accept1(parser, PM_TOKEN_NEWLINE);

    if (!newline && accept2(parser, PM_TOKEN_PARENTHESIS_LEFT, PM_TOKEN_PARENTHESIS_LEFT_GROUPING)) {
        lparen = parser->previous;
        expression = parse_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_COMMAND_CALL | PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_DEFINED_EXPRESSION, (uint16_t) (depth + 1)).node;

        if (!parser->recovering) {
            accept1(parser, PM_TOKEN_NEWLINE);
            expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);
            rparen = parser->previous;
        }
    } else {
        if (block_default) {
            pm_diagnostic_list_append_slice(
                &parser->metadata_arena,
                &parser->error_list,
                PM_TOKEN_START(parser, &keyword),
                PM_TOKEN_LENGTH(&keyword),
                PM_ERR_UNEXPECTED_PARAMETER_DEFAULT_VALUE,
                PM_STRING_LITERAL("bare defined?")
            );
        }

        expression = parse_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_DEFINED_EXPRESSION, (uint16_t) (depth + 1)).node;
    }

    context_pop(parser);
    return pm_defined_node_create(parser, NTOK2PTR(lparen), expression, NTOK2PTR(rparen), &keyword);
}

static pm_for_node_t *
parse_for(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t for_keyword = parser->current;
    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);

    pm_node_t *index;
    context_push(parser, PM_CONTEXT_FOR_INDEX);

    bool leading_splat = accept1(parser, PM_TOKEN_USTAR);
    if (leading_splat) {
        index = parse_splat(parser, flags, depth);
    } else if (token_begins_expression_p(parser->current.type)) {
        index = parse_expression(parser, PM_BINDING_POWER_INDEX, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_COMMA, (uint16_t) (depth + 1)).node;
    } else {
        pm_parser_err_token(parser, &for_keyword, PM_ERR_FOR_INDEX);
        index = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &for_keyword), PM_TOKEN_LENGTH(&for_keyword)));
    }

    /* A leading splat is an mlhs even when it is the only target. */
    if (leading_splat || match1(parser, PM_TOKEN_COMMA)) {
        index = parse_targets(parser, index, PM_BINDING_POWER_INDEX, (uint16_t) (depth + 1));
    } else {
        index = parse_target(parser, index, false, false);
    }

    context_pop(parser);
    pm_do_loop_stack_push(parser, true);

    expect1(parser, PM_TOKEN_KEYWORD_IN, PM_ERR_FOR_IN);
    pm_token_t in_keyword = parser->previous;

    pm_node_t *collection = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_FOR_COLLECTION, (uint16_t) (depth + 1));
    pm_do_loop_stack_pop(parser);

    pm_token_t do_keyword = { 0 };
    if (accept1(parser, PM_TOKEN_KEYWORD_DO_LOOP)) {
        do_keyword = parser->previous;
    } else {
        if (!accept2(parser, PM_TOKEN_SEMICOLON, PM_TOKEN_NEWLINE)) {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_FOR_DELIMITER, parser->current.type);
        }
    }

    pm_statements_node_t *statements = NULL;
    if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
        statements = parse_statements(parser, PM_CONTEXT_FOR, (uint16_t) (depth + 1));
    }

    parser_warn_indentation_mismatch(parser, opening_newline_index, &for_keyword, false, false);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_FOR_TERM, &for_keyword);

    return pm_for_node_create(parser, index, collection, statements, &for_keyword, &in_keyword, NTOK2PTR(do_keyword), &parser->previous);
}

static pm_lambda_node_t *
parse_lambda(pm_parser_t *parser, uint16_t depth) {
    int previous_lambda_enclosure_nesting = parser->lambda_enclosure_nesting;
    parser->lambda_enclosure_nesting = parser->enclosure_nesting;

    pm_token_t operator = parser->current;
    size_t opening_newline_index = token_newline_index(parser);
    parser_lex(parser);

    pm_parser_scope_push(parser, false);
    pm_block_parameters_node_t *block_parameters;

    switch (parser->current.type) {
        case PM_TOKEN_PARENTHESIS_LEFT: {
            pm_token_t opening = parser->current;
            parser_lex(parser);

            if (match1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
                block_parameters = pm_block_parameters_node_create(parser, NULL, &opening, &((pm_node_list_t) { 0 }));
            } else {
                block_parameters = parse_block_parameters(parser, false, &opening, true, true, (uint16_t) (depth + 1));
            }

            accept1(parser, PM_TOKEN_NEWLINE);
            expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);

            pm_block_parameters_node_closing_set(parser, block_parameters, &parser->previous);
            break;
        }
        case PM_CASE_PARAMETER: {
            block_parameters = parse_block_parameters(parser, false, NULL, true, false, (uint16_t) (depth + 1));
            break;
        }
        default: {
            block_parameters = NULL;
            break;
        }
    }

    pm_token_t opening;
    pm_node_t *body = NULL;

    if (accept1(parser, PM_TOKEN_LAMBDA_BEGIN)) {
        opening = parser->previous;

        if (!match1(parser, PM_TOKEN_BRACE_RIGHT)) {
            body = UP(parse_statements(parser, PM_CONTEXT_LAMBDA_BRACES, (uint16_t) (depth + 1)));
        }

        parser_warn_indentation_mismatch(parser, opening_newline_index, &operator, false, false);

        /* Restore the enclosing lambda's nesting now that the body has been
         * parsed, so that the token following the closing `}` is lexed in the
         * enclosing context. During the body the nesting held this lambda's own
         * level, which every token inside the braces sits above. */
        parser->lambda_enclosure_nesting = previous_lambda_enclosure_nesting;
        expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_LAMBDA_TERM_BRACE, &opening);
    } else {
        /* A `-> { }` body is delimited by `{`/`}`, whose enclosure frame the
         * lexer manages. A `-> do end` body is delimited by keywords, so push
         * the frame here and pop it before `end`. The frame isolates the body
         * from an enclosing `while`/`until`/`for` condition, so a `do` inside
         * it opens a block rather than the loop body. The push must precede
         * consuming the `do`, which lexes the first token of the body. */
        pm_enclosure_frame_push(parser);
        expect1(parser, PM_TOKEN_KEYWORD_DO_LAMBDA, PM_ERR_LAMBDA_OPEN);
        opening = parser->previous;

        /* The lexer cleared the nesting when it produced the `do`. If it was
         * missing entirely, clear it here so that the body is recovered the
         * same way it would have been parsed: no token within it sits at the
         * beginning of a lambda. */
        parser->lambda_enclosure_nesting = -1;

        if (!match3(parser, PM_TOKEN_KEYWORD_END, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE)) {
            body = UP(parse_statements(parser, PM_CONTEXT_LAMBDA_DO_END, (uint16_t) (depth + 1)));
        }

        if (match2(parser, PM_TOKEN_KEYWORD_RESCUE, PM_TOKEN_KEYWORD_ENSURE)) {
            PRISM_ASSERT(body == NULL || PM_NODE_TYPE_P(body, PM_STATEMENTS_NODE));
            body = UP(parse_implicit_begin(parser, opening_newline_index, &operator, opening.start, (pm_statements_node_t *) body, PM_CONTEXT_LAMBDA_DO_END, (uint16_t) (depth + 1)));
        } else {
            parser_warn_indentation_mismatch(parser, opening_newline_index, &operator, false, false);
        }

        pm_enclosure_frame_pop(parser);

        /* As with the brace branch above, restore the nesting before consuming
         * the closing `end`, which lexes the token that follows it. */
        parser->lambda_enclosure_nesting = previous_lambda_enclosure_nesting;
        expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_LAMBDA_TERM_END, &operator);
    }

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, pm_parser_scope_toplevel_p(parser));
    pm_node_t *parameters = parse_blocklike_parameters(parser, UP(block_parameters), &operator, &parser->previous);

    pm_parser_scope_pop(parser);
    return pm_lambda_node_create(parser, &locals, &operator, &opening, &parser->previous, parameters, body);
}

static pm_node_t *
parse_regexp(pm_parser_t *parser, uint16_t depth) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    if (match1(parser, PM_TOKEN_REGEXP_END)) {
        // If we get here, then we have an end immediately after a start. In
        // that case we'll create an empty content token and return an
        // uninterpolated regular expression.
        pm_token_t content = (pm_token_t) {
            .type = PM_TOKEN_STRING_CONTENT,
            .start = parser->previous.end,
            .end = parser->previous.end
        };

        parser_lex(parser);

        pm_regular_expression_node_t *node = pm_regular_expression_node_create(parser, &opening, &content, &parser->previous);
        pm_regexp_offsets_t offsets = { 0 };
        pm_node_flag_set(UP(node), pm_regexp_parse(parser, node, &offsets));
        return UP(node);
    }

    pm_node_list_t parts = { 0 };

    if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
        // In this case we've hit string content so we know the regular
        // expression at least has something in it. We'll need to check if the
        // following token is the end (in which case we can return a plain
        // regular expression) or if it's not then it has interpolation.
        pm_string_t unescaped = parser->current_string;
        pm_regexp_offsets_t offsets = parser->current_regexp_offsets;
        pm_token_t content = parser->current;
        parser_lex(parser);

        // If we hit an end, then we can create a regular expression
        // node without interpolation, which can be represented more
        // succinctly and more easily compiled.
        if (accept1(parser, PM_TOKEN_REGEXP_END)) {
            pm_regular_expression_node_t *node = (pm_regular_expression_node_t *) pm_regular_expression_node_create_unescaped(parser, &opening, &content, &parser->previous, &unescaped);

            /* A regular expression is validated as soon as it is parsed, even
             * when a =~ follows, because the =~ may turn out to apply to an
             * expression that contains it, as in `!/a/ =~ b`. */
            pm_node_flag_set(UP(node), pm_regexp_parse(parser, node, &offsets));
            return UP(node);
        }

        // If we get here, then we have interpolation so we'll need to create
        // a regular expression node with interpolation.
        pm_node_t *part = UP(pm_string_node_create_unescaped(parser, NULL, &parser->previous, NULL, &unescaped));
        if (parser->encoding == PM_ENCODING_US_ASCII_ENTRY) {
            // This is extremely strange, but the first string part of a
            // regular expression will always be tagged as binary if we
            // are in a US-ASCII file, no matter its contents.
            pm_node_flag_set(part, PM_STRING_FLAGS_FORCED_BINARY_ENCODING);
        }

        pm_node_list_open_append(&parser->node_chunks, &parts, part);
    }

    // Now that we're here and we have interpolation, we'll parse all of the
    // parts into the list.
    pm_node_t *part;
    while (!match2(parser, PM_TOKEN_REGEXP_END, PM_TOKEN_EOF)) {
        if ((part = parse_string_part(parser, (uint16_t) (depth + 1))) != NULL) {
            pm_node_list_open_append(&parser->node_chunks, &parts, part);
        }
    }

    pm_token_t closing = parser->current;
    bool terminated = !match1(parser, PM_TOKEN_EOF);

    if (terminated) {
        expect1(parser, PM_TOKEN_REGEXP_END, PM_ERR_REGEXP_TERM);
    } else {
        pm_parser_err_token(parser, &opening, PM_ERR_REGEXP_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    }

    /* A regular expression that is not terminated is still validated, as the
     * content up to the end of the file, so its errors are reported too. */
    pm_interpolated_regular_expression_node_t *interpolated = pm_interpolated_regular_expression_node_create(parser, &opening, &parts, &closing);
    pm_regexp_parse_interpolated(parser, interpolated);

    return UP(interpolated);
}

static pm_reduction_t
parse_alias(pm_parser_t *parser, pm_binding_power_t binding_power, uint16_t depth) {
    bool misplaced = binding_power != PM_BINDING_POWER_STATEMENT;
    if (misplaced) {
        pm_parser_err_current(parser, PM_ERR_STATEMENT_ALIAS);
    }

    pm_token_t keyword = parser->current;
    parser_lex(parser);

    pm_node_t *new_name = parse_alias_argument(parser, true, (uint16_t) (depth + 1));
    pm_node_t *old_name = parse_alias_argument(parser, false, (uint16_t) (depth + 1));
    pm_node_t *node;

    switch (PM_NODE_TYPE(new_name)) {
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
        case PM_GLOBAL_VARIABLE_READ_NODE: {
            if (PM_NODE_TYPE_P(old_name, PM_BACK_REFERENCE_READ_NODE) || PM_NODE_TYPE_P(old_name, PM_NUMBERED_REFERENCE_READ_NODE) || PM_NODE_TYPE_P(old_name, PM_GLOBAL_VARIABLE_READ_NODE)) {
                if (PM_NODE_TYPE_P(old_name, PM_NUMBERED_REFERENCE_READ_NODE)) {
                    pm_parser_err_node(parser, old_name, PM_ERR_ALIAS_ARGUMENT_NUMBERED_REFERENCE);
                }
            } else if (!PM_NODE_TYPE_P(old_name, PM_ERROR_RECOVERY_NODE)) {
                pm_parser_err_node(parser, old_name, PM_ERR_ALIAS_ARGUMENT);
                old_name = UP(pm_error_recovery_node_create_unexpected(parser, old_name));
            }

            node = UP(pm_alias_global_variable_node_create(parser, &keyword, new_name, old_name));
            break;
        }
        case PM_SYMBOL_NODE:
        case PM_INTERPOLATED_SYMBOL_NODE: {
            if (!PM_NODE_TYPE_P(old_name, PM_SYMBOL_NODE) && !PM_NODE_TYPE_P(old_name, PM_INTERPOLATED_SYMBOL_NODE) && !PM_NODE_TYPE_P(old_name, PM_ERROR_RECOVERY_NODE)) {
                pm_parser_err_node(parser, old_name, PM_ERR_ALIAS_ARGUMENT);
                old_name = UP(pm_error_recovery_node_create_unexpected(parser, old_name));
            }
        }
        PRISM_FALLTHROUGH
        default:
            node = UP(pm_alias_method_node_create(parser, &keyword, new_name, old_name));
            break;
    }

    return misplaced ? pm_reduction(UP(pm_error_recovery_node_create_unexpected(parser, node))) : pm_statement_reduction(node);
}

static pm_until_node_t *
parse_until(pm_parser_t *parser, uint16_t depth) {
    pm_token_t keyword = parser->current;
    size_t opening_newline_index = token_newline_index(parser);

    context_push(parser, PM_CONTEXT_LOOP_PREDICATE);
    pm_do_loop_stack_push(parser, true);

    parser_lex(parser);
    pm_node_t *predicate = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CONDITIONAL_UNTIL_PREDICATE, (uint16_t) (depth + 1));

    pm_do_loop_stack_pop(parser);
    context_pop(parser);

    pm_token_t do_keyword = { 0 };
    if (accept1(parser, PM_TOKEN_KEYWORD_DO_LOOP)) {
        do_keyword = parser->previous;
    } else {
        expect2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_ERR_CONDITIONAL_UNTIL_PREDICATE);
    }

    pm_statements_node_t *statements = NULL;
    if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
        pm_accepts_block_stack_push(parser, true);
        statements = parse_statements(parser, PM_CONTEXT_UNTIL, (uint16_t) (depth + 1));
        pm_accepts_block_stack_pop(parser);
        accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
    }

    parser_warn_indentation_mismatch(parser, opening_newline_index, &keyword, false, false);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_UNTIL_TERM, &keyword);

    return pm_until_node_create(parser, &keyword, NTOK2PTR(do_keyword), &parser->previous, predicate, statements, 0);
}

static pm_while_node_t *
parse_while(pm_parser_t *parser, uint16_t depth) {
    pm_token_t keyword = parser->current;
    size_t opening_newline_index = token_newline_index(parser);

    context_push(parser, PM_CONTEXT_LOOP_PREDICATE);
    pm_do_loop_stack_push(parser, true);

    parser_lex(parser);
    pm_node_t *predicate = parse_value_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_DO_BLOCK | PM_PARSE_ACCEPTS_COMMAND_CALL, PM_ERR_CONDITIONAL_WHILE_PREDICATE, (uint16_t) (depth + 1));

    pm_do_loop_stack_pop(parser);
    context_pop(parser);

    pm_token_t do_keyword = { 0 };
    if (accept1(parser, PM_TOKEN_KEYWORD_DO_LOOP)) {
        do_keyword = parser->previous;
    } else {
        expect2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON, PM_ERR_CONDITIONAL_WHILE_PREDICATE);
    }

    pm_statements_node_t *statements = NULL;
    if (!match1(parser, PM_TOKEN_KEYWORD_END)) {
        pm_accepts_block_stack_push(parser, true);
        statements = parse_statements(parser, PM_CONTEXT_WHILE, (uint16_t) (depth + 1));
        pm_accepts_block_stack_pop(parser);
        accept2(parser, PM_TOKEN_NEWLINE, PM_TOKEN_SEMICOLON);
    }

    parser_warn_indentation_mismatch(parser, opening_newline_index, &keyword, false, false);
    expect1_opening(parser, PM_TOKEN_KEYWORD_END, PM_ERR_WHILE_TERM, &keyword);

    return pm_while_node_create(parser, &keyword, NTOK2PTR(do_keyword), &parser->previous, predicate, statements, 0);
}

static pm_node_t *
parse_xstring(pm_parser_t *parser, uint16_t depth) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    // When we get here, we don't know if this string is going to have
    // interpolation or not, even though it is allowed. Still, we want to be
    // able to return a string node without interpolation if we can since
    // it'll be faster.
    if (match1(parser, PM_TOKEN_STRING_END)) {
        // If we get here, then we have an end immediately after a start. In
        // that case we'll create an empty content token and return an
        // uninterpolated string.
        pm_token_t content = (pm_token_t) {
            .type = PM_TOKEN_STRING_CONTENT,
            .start = parser->previous.end,
            .end = parser->previous.end
        };

        parser_lex(parser);
        return UP(pm_xstring_node_create(parser, &opening, &content, &parser->previous));
    }

    pm_node_list_t parts = { 0 };

    if (match1(parser, PM_TOKEN_STRING_CONTENT)) {
        // In this case we've hit string content so we know the string
        // at least has something in it. We'll need to check if the
        // following token is the end (in which case we can return a
        // plain string) or if it's not then it has interpolation.
        pm_string_t unescaped = parser->current_string;
        pm_token_t content = parser->current;
        parser_lex(parser);

        if (match1(parser, PM_TOKEN_STRING_END)) {
            pm_node_t *node = UP(pm_xstring_node_create_unescaped(parser, &opening, &content, &parser->current, &unescaped));
            pm_node_flag_set(node, parse_unescaped_encoding(parser, parser->explicit_encoding));
            parser_lex(parser);
            return node;
        }

        // If we get here, then we have interpolation so we'll need to
        // create a string node with interpolation.
        pm_node_t *part = UP(pm_string_node_create_unescaped(parser, NULL, &parser->previous, NULL, &unescaped));
        pm_node_flag_set(part, parse_unescaped_encoding(parser, parser->explicit_encoding));

        pm_node_list_open_append(&parser->node_chunks, &parts, part);
    }

    pm_node_t *part;
    while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
        if ((part = parse_string_part(parser, (uint16_t) (depth + 1))) != NULL) {
            pm_node_list_open_append(&parser->node_chunks, &parts, part);
        }
    }

    pm_token_t closing = parser->current;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_XSTRING_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_XSTRING_TERM);
    }

    return UP(pm_interpolated_xstring_node_create(parser, &opening, &parts, &closing, false));
}

static pm_reduction_t
parse_multi_target(pm_parser_t *parser, pm_reduction_t first, pm_binding_power_t binding_power, uint16_t depth) {
    if (binding_power == PM_BINDING_POWER_STATEMENT && match1(parser, PM_TOKEN_COMMA) && PM_REDUCTION_KIND(first) != PM_REDUCTION_BLOCK_CALL) {
        /* If we get here, then we have a comma immediately following something
         * that could have been a target in a multiple assignment. */
        return pm_reduction(parse_targets_validate(parser, first.node, PM_BINDING_POWER_INDEX, (uint16_t) (depth + 1)));
    }
    return first;
}

static pm_reduction_t
parse_identifier(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t identifier = parser->current;
    parser_lex(parser);

    bool followed = (
        ((flags & PM_PARSE_ACCEPTS_COMMAND_CALL) && token_begins_argument_p(parser->current.type)) ||
        match2(parser, PM_TOKEN_KEYWORD_DO, PM_TOKEN_BRACE_LEFT)
    );

    /* Resolve numbered parameter names used as calls before registering an
     * implicit parameter or parsing the call's arguments and block. */
    pm_node_t *node;
    if (followed && pm_token_is_numbered_parameter(parser, PM_TOKEN_START(parser, &identifier), PM_TOKEN_LENGTH(&identifier))) {
        node = UP(pm_call_node_variable_call_create(parser, &identifier));
    } else {
        node = parse_variable_call(parser);
    }

    pm_reduction_t result = pm_reduction(node);
    if (PM_NODE_TYPE_P(node, PM_CALL_NODE)) {
        // If parse_variable_call returned with a call node, then we
        // know the identifier is not in the local table. In that case
        // we need to check if there are arguments following the
        // identifier.
        pm_call_node_t *call = (pm_call_node_t *) node;
        pm_arguments_t arguments = { 0 };

        if (parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1))) {
            // Since we found arguments, we need to turn off the
            // variable call bit in the flags.
            pm_node_flag_unset(UP(call), PM_CALL_NODE_FLAGS_VARIABLE_CALL);

            call->opening_loc = arguments.opening_loc;
            call->arguments = pm_arguments_node_create(parser, &arguments);
            call->closing_loc = arguments.closing_loc;
            call->block = arguments.block;

            const pm_location_t *end = pm_arguments_end(&arguments);
            if (end == NULL) {
                PM_NODE_LENGTH_SET_LOCATION(call, &call->message_loc);
            } else {
                PM_NODE_LENGTH_SET_LOCATION(call, end);
            }
            result = pm_call_reduction(node, &arguments);
        }
    } else if (followed) {
        // Otherwise, we know the identifier is in the local table. This can
        // still be a method call if it is followed by arguments or a block, so
        // we need to check for that here.
        pm_arguments_t arguments = { 0 };
        parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1));
        pm_call_node_t *fcall = pm_call_node_fcall_create(parser, &identifier, &arguments);

        if (PM_NODE_TYPE_P(node, PM_IT_LOCAL_VARIABLE_READ_NODE)) {
            // If we're about to convert an 'it' implicit local
            // variable read into a method call, we need to remove
            // it from the list of implicit local variables.
            pm_node_unreference(parser, node);
        } else {
            // Otherwise, we're about to convert a regular local
            // variable read into a method call, in which case we
            // need to indicate that this was not a read for the
            // purposes of warnings.
            PRISM_ASSERT(PM_NODE_TYPE_P(node, PM_LOCAL_VARIABLE_READ_NODE));

            pm_local_variable_read_node_t *cast = (pm_local_variable_read_node_t *) node;
            PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, cast->name) == (int) cast->depth);
            pm_locals_unread(parser, cast->name);
        }

        return pm_call_reduction(UP(fcall), &arguments);
    }

    return parse_multi_target(parser, result, binding_power, depth);
}

static pm_array_node_t *
parse_uninterpolated_symbol_array(pm_parser_t *parser) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    pm_array_elements_t elements = { 0 };

    /* The element being parsed is either a single symbol node in current, or,
     * once it needs more than one part, the open list of parts of an
     * interpolated symbol. */
    pm_node_t *current = NULL;
    pm_node_list_t parts = { 0 };

    while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
        /* A heredoc body can split the whitespace between words into two tokens. */
        while (accept1(parser, PM_TOKEN_WORDS_SEP));
        if (match1(parser, PM_TOKEN_STRING_END)) break;

        // Interpolation is not possible but nested heredocs can still lead to
        // consecutive (disjoint) string tokens when the final newline is escaped.
        while (match1(parser, PM_TOKEN_STRING_CONTENT)) {
            // Record the string node, moving to interpolation if needed.
            if (parts.size > 0) {
                pm_node_t *string = UP(pm_string_node_create_current_string(parser, NULL, &parser->current, NULL));
                parser_lex(parser);
                pm_node_list_open_append(&parser->node_chunks, &parts, string);
            } else if (current == NULL) {
                current = UP(pm_symbol_node_create_current_string(parser, NULL, &parser->current, NULL));
                parser_lex(parser);
            } else {
                pm_symbol_node_t *cast = (pm_symbol_node_t *) current;
                pm_token_t content = { .type = PM_TOKEN_STRING_CONTENT, .start = parser->start + cast->content_loc.start, .end = parser->start + cast->content_loc.start + cast->content_loc.length };
                pm_node_t *first_string = UP(pm_string_node_create_unescaped(parser, NULL, &content, NULL, &cast->unescaped));
                pm_node_t *second_string = UP(pm_string_node_create_current_string(parser, NULL, &parser->current, NULL));
                parser_lex(parser);

                pm_node_list_open_append(&parser->node_chunks, &parts, first_string);
                pm_node_list_open_append(&parser->node_chunks, &parts, second_string);
                current = NULL;
            }
        }

        if (parts.size > 0) {
            pm_array_elements_append(parser, &elements, UP(pm_interpolated_symbol_node_create(parser, NULL, NULL, &parts, NULL)));
            parts = (pm_node_list_t) { 0 };
        } else if (current != NULL) {
            pm_array_elements_append(parser, &elements, current);
            current = NULL;
        } else {
            expect1(parser, PM_TOKEN_STRING_CONTENT, PM_ERR_LIST_I_LOWER_ELEMENT);
        }
    }

    pm_token_t closing = parser->current;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_LIST_I_LOWER_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_LIST_I_LOWER_TERM);
    }

    return pm_array_node_create(parser, &opening, &elements, &closing);
}

/**
 * Validate completed static symbols before adding them to a symbol array.
 * Interpolated symbols are validated at runtime instead.
 */
static void
parse_interpolated_symbol_array_element(pm_parser_t *parser, pm_array_elements_t *elements, pm_node_t *element) {
    if (PM_NODE_TYPE_P(element, PM_SYMBOL_NODE) && !PM_NODE_FLAG_P(element, PM_SYMBOL_FLAGS_FORCED_BINARY_ENCODING | PM_SYMBOL_FLAGS_FORCED_US_ASCII_ENCODING)) {
        const pm_symbol_node_t *symbol = (const pm_symbol_node_t *) element;
        pm_token_t content = {
            .type = PM_TOKEN_STRING_CONTENT,
            .start = parser->start + symbol->content_loc.start,
            .end = parser->start + PM_LOCATION_END(&symbol->content_loc)
        };

        if (PM_NODE_FLAG_P(element, PM_SYMBOL_FLAGS_FORCED_UTF8_ENCODING)) {
            parse_symbol_encoding_validate_utf8(parser, &content, &symbol->unescaped);
        } else {
            parse_symbol_encoding_validate_other(parser, &content, &symbol->unescaped);
        }
    }

    pm_array_elements_append(parser, elements, element);
}

static pm_array_node_t *
parse_interpolated_symbol_array(pm_parser_t *parser, uint16_t depth) {
    parser_lex(parser);
    pm_token_t opening = parser->previous;
    pm_array_elements_t elements = { 0 };

    /* The element being parsed is either a single symbol node in current, or,
     * once it needs more than one part, the open list of parts of an
     * interpolated symbol. */
    pm_node_t *current = NULL;
    pm_string_parts_t parts = { 0 };

    while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
        switch (parser->current.type) {
            case PM_TOKEN_WORDS_SEP: {
                /* Reset the explicit encoding if we hit a separator since each
                 * element can have its own encoding. */
                parser->explicit_encoding = NULL;

                /* If we hit a separator after we've hit content, then we need
                 * to append that content to the list and reset the element. */
                if (parts.list.size > 0) {
                    pm_array_elements_append(parser, &elements, pm_string_parts_to_symbol(parser, NULL, &parts, NULL));
                    parts = (pm_string_parts_t) { 0 };
                } else if (current != NULL) {
                    parse_interpolated_symbol_array_element(parser, &elements, current);
                    current = NULL;
                }

                parser_lex(parser);
                break;
            }
            case PM_TOKEN_STRING_CONTENT:
                /* A single literal part can use a plain symbol node. */
                if (parts.list.size == 0 && current == NULL) {
                    current = UP(pm_symbol_node_create_current_string(parser, NULL, &parser->current, NULL));
                    parser_lex(parser);
                    break;
                }
                PRISM_FALLTHROUGH
            case PM_TOKEN_EMBVAR:
            case PM_TOKEN_EMBEXPR_BEGIN: {
                if (current != NULL) {
                    pm_string_parts_append(parser, &parts, UP(pm_symbol_node_to_string_node(parser, (pm_symbol_node_t *) current)));
                    current = NULL;
                }

                pm_node_t *part = parse_string_part(parser, (uint16_t) (depth + 1));
                pm_string_parts_append(parser, &parts, part);
                break;
            }
            default:
                expect1(parser, PM_TOKEN_STRING_CONTENT, PM_ERR_LIST_I_UPPER_ELEMENT);
                parse_discard_token(parser, depth);
                break;
        }
    }

    /* If we have an element, then we need to append it to the list. */
    if (parts.list.size > 0) {
        pm_array_elements_append(parser, &elements, pm_string_parts_to_symbol(parser, NULL, &parts, NULL));
    } else if (current != NULL) {
        parse_interpolated_symbol_array_element(parser, &elements, current);
    }

    pm_token_t closing = parser->current;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_LIST_I_UPPER_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_LIST_I_UPPER_TERM);
    }

    return pm_array_node_create(parser, &opening, &elements, &closing);
}

static pm_array_node_t *
parse_uninterpolated_string_array(pm_parser_t *parser) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    pm_array_elements_t elements = { 0 };

    /* The element being parsed is either a single string node in current, or,
     * once it needs more than one part, the open list of parts of an
     * interpolated string. */
    pm_node_t *current = NULL;
    pm_node_list_t parts = { 0 };

    while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
        /* A heredoc body can split the whitespace between words into two tokens. */
        while (accept1(parser, PM_TOKEN_WORDS_SEP));
        if (match1(parser, PM_TOKEN_STRING_END)) break;

        // Interpolation is not possible but nested heredocs can still lead to
        // consecutive (disjoint) string tokens when the final newline is escaped.
        while (match1(parser, PM_TOKEN_STRING_CONTENT)) {
            pm_node_t *string = UP(pm_string_node_create_current_string(parser, NULL, &parser->current, NULL));

            // Record the string node, moving to interpolation if needed.
            if (parts.size > 0) {
                pm_node_list_open_append(&parser->node_chunks, &parts, string);
            } else if (current == NULL) {
                current = string;
            } else {
                pm_node_list_open_append(&parser->node_chunks, &parts, current);
                pm_node_list_open_append(&parser->node_chunks, &parts, string);
                current = NULL;
            }
            parser_lex(parser);
        }

        if (parts.size > 0) {
            pm_array_elements_append(parser, &elements, UP(pm_interpolated_string_node_create(parser, NULL, &parts, NULL, false)));
            parts = (pm_node_list_t) { 0 };
        } else if (current != NULL) {
            pm_array_elements_append(parser, &elements, current);
            current = NULL;
        } else {
            expect1(parser, PM_TOKEN_STRING_CONTENT, PM_ERR_LIST_W_LOWER_ELEMENT);
        }
    }

    pm_token_t closing = parser->current;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_LIST_W_LOWER_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_LIST_W_LOWER_TERM);
    }

    return pm_array_node_create(parser, &opening, &elements, &closing);
}

static pm_array_node_t *
parse_interpolated_string_array(pm_parser_t *parser, uint16_t depth) {
    pm_token_t opening = parser->current;
    parser_lex(parser);

    pm_array_elements_t elements = { 0 };

    /* The element being parsed is either a single string node in current, or,
     * once it needs more than one part, the open list of parts of an
     * interpolated string. */
    pm_node_t *current = NULL;
    pm_string_parts_t parts = { 0 };

    while (!match2(parser, PM_TOKEN_STRING_END, PM_TOKEN_EOF)) {
        switch (parser->current.type) {
            case PM_TOKEN_WORDS_SEP: {
                /* Reset the explicit encoding if we hit a separator since each
                 * element can have its own encoding. */
                parser->explicit_encoding = NULL;

                /* If we hit a separator after we've hit content, then we need
                 * to append that content to the list and reset the element. */
                if (parts.list.size > 0) {
                    pm_array_elements_append(parser, &elements, pm_string_parts_to_string(parser, NULL, &parts, NULL));
                    parts = (pm_string_parts_t) { 0 };
                } else if (current != NULL) {
                    pm_array_elements_append(parser, &elements, current);
                    current = NULL;
                }

                parser_lex(parser);
                break;
            }
            case PM_TOKEN_STRING_CONTENT:
                /* A single literal part can use a plain string node. */
                if (parts.list.size == 0 && current == NULL) {
                    current = parse_string_part(parser, (uint16_t) (depth + 1));
                    break;
                }
                PRISM_FALLTHROUGH
            case PM_TOKEN_EMBVAR:
            case PM_TOKEN_EMBEXPR_BEGIN: {
                if (current != NULL) {
                    pm_string_parts_append(parser, &parts, current);
                    current = NULL;
                }

                pm_node_t *part = parse_string_part(parser, (uint16_t) (depth + 1));
                pm_string_parts_append(parser, &parts, part);
                break;
            }
            default:
                expect1(parser, PM_TOKEN_STRING_CONTENT, PM_ERR_LIST_W_UPPER_ELEMENT);
                parse_discard_token(parser, depth);
                break;
        }
    }

    /* If we have an element, then we need to append it to the list. */
    if (parts.list.size > 0) {
        pm_array_elements_append(parser, &elements, pm_string_parts_to_string(parser, NULL, &parts, NULL));
    } else if (current != NULL) {
        pm_array_elements_append(parser, &elements, current);
    }

    pm_token_t closing = parser->current;
    if (match1(parser, PM_TOKEN_EOF)) {
        pm_parser_err_token(parser, &opening, PM_ERR_LIST_W_UPPER_TERM);
        closing = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
    } else {
        expect1(parser, PM_TOKEN_STRING_END, PM_ERR_LIST_W_UPPER_TERM);
    }

    return pm_array_node_create(parser, &opening, &elements, &closing);
}

/* In command do_block the block is stored on the jump's argument. The jump
 * itself can then be the receiver of a call. */
static void
parse_jump_block(pm_parser_t *parser, pm_node_t *argument, uint16_t depth) {
    pm_node_t *block = UP(parse_block(parser, depth));
    pm_node_t **attached;
    pm_arguments_node_t **values;

    switch (PM_NODE_TYPE(argument)) {
        case PM_CALL_NODE: {
            pm_call_node_t *call = (pm_call_node_t *) argument;
            attached = &call->block;
            values = &call->arguments;
            break;
        }
        case PM_SUPER_NODE: {
            pm_super_node_t *super = (pm_super_node_t *) argument;
            attached = &super->block;
            values = &super->arguments;
            break;
        }
        default:
            pm_parser_err_node(parser, block, PM_ERR_ARGUMENT_UNEXPECTED_BLOCK);
            pm_node_unreference(parser, block);
            return;
    }

    if (*attached != NULL || (*values != NULL && PM_NODE_FLAG_P(*values, PM_ARGUMENTS_NODE_FLAGS_CONTAINS_FORWARDING))) {
        pm_parser_err_node(parser, block, PM_ERR_ARGUMENT_BLOCK_MULTI);
        if (*attached != NULL) *values = pm_arguments_node_extend(parser, *values, *attached);
    }
    *attached = block;
    PM_NODE_LENGTH_SET_NODE(argument, block);
}

static pm_reduction_t
parse_jump(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    parser_lex(parser);

    pm_token_t keyword = parser->previous;
    pm_arguments_t arguments = { 0 };
    enum pm_reduction_kind kind = PM_REDUCTION_DEFAULT;

    if (token_begins_expression_p(parser->current.type) || match2(parser, PM_TOKEN_USTAR, PM_TOKEN_USTAR_STAR)) {
        pm_binding_power_t binding_power = pm_binding_powers[parser->current.type].left;

        if (binding_power == PM_BINDING_POWER_UNSET || binding_power >= PM_BINDING_POWER_RANGE) {
            pm_token_t next = parser->current;

            /* Jump arguments start a fresh command context, as in
             * `check 1, case x when 1 then return bar do end end`. */
            pm_accepts_block_stack_push(parser, true);
            uint8_t argument_flags = (flags & PM_PARSE_CALL_ARGUMENT) ? (flags & PM_PARSE_ACCEPTS_DO_BLOCK) : 0;
            enum pm_reduction_kind argument_kind = parse_arguments(parser, &arguments, false, PM_TOKEN_EOF, argument_flags, (uint16_t) (depth + 1));
            if (arguments.list.size > 0) kind = PM_REDUCTION_JUMP;
            if ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) && argument_kind == PM_REDUCTION_COMMAND && accept1(parser, PM_TOKEN_KEYWORD_DO_BLOCK)) {
                pm_node_t *argument = pm_node_list_open_last(&arguments.list);
                parse_jump_block(parser, argument, (uint16_t) (depth + 1));
                arguments.list_loc.length = PM_NODE_END(argument) - arguments.list_loc.start;
                kind = PM_REDUCTION_BLOCK_CALL;

                /* A block command must be the sole argument. Recover the
                 * remaining arguments before parsing a call on the jump. */
                if (accept1(parser, PM_TOKEN_COMMA)) {
                    pm_parser_err_previous(parser, PM_ERR_INVALID_COMMA);
                    parse_arguments(parser, &arguments, false, PM_TOKEN_EOF, 0, (uint16_t) (depth + 1));
                }
            }
            pm_accepts_block_stack_pop(parser);

            /* Like super and yield, a jump can reduce with its sole command
             * argument before an endless method's trailing `do` is read. */
            if (argument_kind == PM_REDUCTION_BRACE_COMMAND && match1(parser, PM_TOKEN_KEYWORD_DO_BLOCK)) {
                kind = PM_REDUCTION_BRACE_COMMAND;
            }

            // Reject `foo && return bar`.
            if (!(flags & PM_PARSE_ACCEPTS_COMMAND_CALL) && arguments.list.size > 0) {
                pm_parser_err_token_type(parser, &next, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, next.type);
            }

            // Reject a trailing comma, e.g. `return a,`. The arguments
            // parser silently accepts a trailing comma only when it is
            // immediately followed by the EOF terminator; in every other
            // case (e.g. `return a,;`) it reports the dangling comma
            // itself. We reject the accepted case here to stay in line
            // with the command call argument parsing above.
            if (parser->previous.type == PM_TOKEN_COMMA && match1(parser, PM_TOKEN_EOF)) {
                pm_parser_err_token_type(parser, &parser->previous, PM_ERR_EXPECT_ARGUMENT, parser->current.type);
            }
        }

        // It's possible that we've parsed a block argument through our
        // call to parse_arguments. If we found one, we should mark it
        // as invalid and destroy it, as we don't have a place for it.
        if (arguments.block != NULL) {
            pm_parser_err_node(parser, arguments.block, PM_ERR_UNEXPECTED_BLOCK_ARGUMENT);
            pm_node_unreference(parser, arguments.block);
            arguments.block = NULL;
        }
    }

    pm_arguments_node_t *values = pm_arguments_node_create(parser, &arguments);
    pm_node_t *node;

    switch (keyword.type) {
        case PM_TOKEN_KEYWORD_BREAK:
            node = UP(pm_break_node_create(parser, &keyword, values));
            if (!parser->partial_script) ensure_valid_jump(parser, node);
            break;
        case PM_TOKEN_KEYWORD_NEXT:
            node = UP(pm_next_node_create(parser, &keyword, values));
            if (!parser->partial_script) ensure_valid_jump(parser, node);
            break;
        case PM_TOKEN_KEYWORD_RETURN:
            node = UP(pm_return_node_create(parser, &keyword, values));
            ensure_valid_return(parser, node);
            break;
        default:
            PRISM_ASSERT(false && "unreachable");
            return pm_reduction(UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &parser->previous), PM_TOKEN_LENGTH(&parser->previous))));
    }

    return (pm_reduction_t) { .node = node, .kind = kind };
}

/* During recovery a unary call can wrap a command, as in `-return x in y`.
 * Preserve its command kind for a surrounding ! when a tighter operator follows. */
static pm_reduction_t
pm_unary_reduction(const pm_parser_t *parser, pm_node_t *node) {
    if (pm_binding_powers[parser->current.type].left > PM_BINDING_POWER_COMPOSITION && pm_command_call_value_p(node)) {
        return (pm_reduction_t) { .node = node, .kind = PM_REDUCTION_COMMAND };
    }
    return pm_reduction(node);
}

static pm_reduction_t
parse_not(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t message = parser->current;
    parser_lex(parser);

    pm_arguments_t arguments = { 0 };
    pm_node_t *receiver = NULL;
    enum pm_reduction_kind kind = PM_REDUCTION_DEFAULT;

    /* The `not` keyword without parentheses is only valid in contexts where it
     * would be parsed as an expression (i.e., at or below the `not` binding
     * power level). In other contexts (e.g., method arguments, array elements,
     * assignment right-hand sides), parentheses are required: `not(x)`. An
     * exception is made for endless def bodies, where `not` is valid as both
     * `arg` and `command` (e.g., `def f = not 1`, `def f = not foo bar`). */
    if (binding_power > PM_BINDING_POWER_NOT && !(flags & PM_PARSE_IN_ENDLESS_DEF) && !match1(parser, PM_TOKEN_PARENTHESIS_LEFT)) {
        if (match1(parser, PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES)) {
            pm_parser_err(parser, PM_TOKEN_END(parser, &parser->previous), 1, PM_ERR_EXPECT_LPAREN_AFTER_NOT_LPAREN);
        } else {
            accept1(parser, PM_TOKEN_NEWLINE);
            pm_parser_err_current(parser, PM_ERR_EXPECT_LPAREN_AFTER_NOT_OTHER);
        }

        return pm_reduction(UP(pm_error_recovery_node_create(parser, PM_TOKEN_END(parser, &parser->previous), 0)));
    }

    bool newline = accept1(parser, PM_TOKEN_NEWLINE);

    if (!newline && accept2(parser, PM_TOKEN_PARENTHESIS_LEFT, PM_TOKEN_PARENTHESIS_LEFT_GROUPING)) {
        pm_token_t lparen = parser->previous;

        if (accept1(parser, PM_TOKEN_PARENTHESIS_RIGHT)) {
            receiver = UP(pm_parentheses_node_create(parser, &lparen, NULL, &parser->previous, 0));
        } else {
            arguments.opening_loc = TOK2LOC(parser, &lparen);
            receiver = parse_expression(parser, PM_BINDING_POWER_COMPOSITION, PM_PARSE_ACCEPTS_COMMAND_CALL | PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_NOT_EXPRESSION, (uint16_t) (depth + 1)).node;

            if (!parser->recovering) {
                accept1(parser, PM_TOKEN_NEWLINE);
                expect1(parser, PM_TOKEN_PARENTHESIS_RIGHT, PM_ERR_EXPECT_RPAREN);
                arguments.closing_loc = TOK2LOC(parser, &parser->previous);
            }
        }
    } else if (flags & PM_PARSE_IN_ENDLESS_DEF) {
        /* Bare not takes an endless_arg or endless_command here. A pattern
         * after the operand applies to the whole method definition. */
        uint8_t operand_flags = flags & (PM_PARSE_IN_ENDLESS_DEF | PM_PARSE_ACCEPTS_COMMAND_CALL | PM_PARSE_ACCEPTS_DO_BLOCK);
        pm_reduction_t operand = parse_expression(parser, PM_BINDING_POWER_DEFINED, operand_flags, PM_ERR_NOT_EXPRESSION, (uint16_t) (depth + 1));
        receiver = parse_endless_rescues(parser, operand.node, flags, depth);
        kind = PM_REDUCTION_KIND(operand);
    } else {
        receiver = parse_expression(parser, PM_BINDING_POWER_NOT, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_NOT_EXPRESSION, (uint16_t) (depth + 1)).node;
        kind = PM_REDUCTION_EXPRESSION;
    }

    pm_node_t *node = UP(pm_call_node_not_create(parser, receiver, &message, &arguments));
    if (kind == PM_REDUCTION_DEFAULT) return pm_unary_reduction(parser, node);
    if (kind == PM_REDUCTION_EXPRESSION) return pm_logical_expression_reduction(parser, node, binding_power);
    return (pm_reduction_t) { .node = node, .kind = kind };
}

static pm_reduction_t
parse_postexe(pm_parser_t *parser, pm_binding_power_t binding_power, uint16_t depth) {
    bool misplaced = binding_power != PM_BINDING_POWER_STATEMENT;
    if (misplaced) {
        pm_parser_err_current(parser, PM_ERR_STATEMENT_POSTEXE_END);
    }

    pm_token_t keyword = parser->current;
    parser_lex(parser);

    if (context_def_p(context_top(parser))) {
        pm_parser_warn_token(parser, &keyword, PM_WARN_END_IN_METHOD);
    }

    expect1(parser, PM_TOKEN_BRACE_LEFT, PM_ERR_END_UPCASE_BRACE);
    pm_token_t opening = parser->previous;
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);
    pm_statements_node_t *statements = parse_statements(parser, PM_CONTEXT_POSTEXE, (uint16_t) (depth + 1));

    expect1_opening(parser, PM_TOKEN_BRACE_RIGHT, PM_ERR_END_UPCASE_TERM, &opening);
    flush_block_exits(parser, previous_block_exits);
    pm_node_t *node = UP(pm_post_execution_node_create(parser, &keyword, &opening, statements, &parser->previous));
    return misplaced ? pm_reduction(UP(pm_error_recovery_node_create_unexpected(parser, node))) : pm_statement_reduction(node);
}

static pm_reduction_t
parse_undef(pm_parser_t *parser, pm_binding_power_t binding_power, uint16_t depth) {
    bool misplaced = binding_power != PM_BINDING_POWER_STATEMENT;
    if (misplaced) {
        pm_parser_err_current(parser, PM_ERR_STATEMENT_UNDEF);
    }

    parser_lex(parser);
    pm_token_t keyword = parser->previous;

    pm_node_list_t names = { 0 };
    pm_node_t *name = parse_undef_argument(parser, (uint16_t) (depth + 1));

    if (!PM_NODE_TYPE_P(name, PM_ERROR_RECOVERY_NODE)) {
        pm_node_list_open_append(&parser->node_chunks, &names, name);

        while (match1(parser, PM_TOKEN_COMMA)) {
            lex_state_set(parser, PM_LEX_STATE_FNAME | PM_LEX_STATE_FITEM);
            parser_lex(parser);

            name = parse_undef_argument(parser, (uint16_t) (depth + 1));
            if (PM_NODE_TYPE_P(name, PM_ERROR_RECOVERY_NODE)) {
                break;
            }

            pm_node_list_open_append(&parser->node_chunks, &names, name);
        }
    }

    pm_node_t *node = UP(pm_undef_node_create(parser, &keyword, &names));
    return misplaced ? pm_reduction(UP(pm_error_recovery_node_create_unexpected(parser, node))) : pm_statement_reduction(node);
}

static pm_reduction_t
parse_yield(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t keyword = parser->current;
    parser_lex(parser);

    pm_arguments_t arguments = { 0 };
    parse_arguments_list(parser, &arguments, PM_ARGUMENTS_YIELD, flags, (uint16_t) (depth + 1));

    /* It's possible that we've parsed a block argument through our call to
     * parse_arguments_list. If we found one, we should mark it as invalid and
     * destroy it, as we don't have a place for it on the yield node. */
    if (arguments.block != NULL) {
        pm_parser_err_node(parser, arguments.block, PM_ERR_UNEXPECTED_BLOCK_ARGUMENT);
        pm_node_unreference(parser, arguments.block);
        arguments.block = NULL;
    }

    pm_yield_node_t *node = pm_yield_node_create(parser, &keyword, &arguments.opening_loc, pm_arguments_node_create(parser, &arguments), &arguments.closing_loc);

    /* A surrounding defined? permits yield even across class and module boundaries. */
    if (
        !parser->parsing_eval && !parser->partial_script &&
        !pm_parser_context_p(parser, PM_CONTEXT_DEFINED) && !context_def_p(context_top(parser))
    ) {
        pm_parser_err_node(parser, UP(node), PM_ERR_INVALID_YIELD);
    }

    return pm_call_reduction(UP(node), &arguments);
}

static pm_node_t *
parse_char(pm_parser_t *parser, uint16_t depth) {
    pm_node_t *node = UP(pm_string_node_create_current_string(
        parser,
        &(pm_token_t) {
            .type = PM_TOKEN_STRING_BEGIN,
            .start = parser->current.start,
            .end = parser->current.start + 1
        },
        &(pm_token_t) {
            .type = PM_TOKEN_STRING_CONTENT,
            .start = parser->current.start + 1,
            .end = parser->current.end
        },
        NULL
    ));

    pm_node_flag_set(node, parse_unescaped_encoding(parser, parser->explicit_encoding));

    /* Skip past the character literal here, since now we have handled
     * parser->explicit_encoding correctly. */
    parser_lex(parser);

    /* Characters can be followed by strings in which case they are
     * automatically concatenated. */
    if (match1(parser, PM_TOKEN_STRING_BEGIN)) {
        return parse_strings(parser, node, NULL, false, (uint16_t) (depth + 1));
    }

    return node;
}

static pm_reduction_t
parse_constant(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t constant = parser->current;
    parser_lex(parser);

    /* If a constant is immediately followed by parentheses, then this is in
     * fact a method call, not a constant read. */
    if (
        match1(parser, PM_TOKEN_PARENTHESIS_LEFT) ||
        ((flags & PM_PARSE_ACCEPTS_COMMAND_CALL) && token_begins_argument_p(parser->current.type)) ||
        match2(parser, PM_TOKEN_KEYWORD_DO, PM_TOKEN_BRACE_LEFT)
    ) {
        pm_arguments_t arguments = { 0 };
        parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1));
        return pm_call_reduction(UP(pm_call_node_fcall_create(parser, &constant, &arguments)), &arguments);
    }

    return parse_multi_target(parser, pm_reduction(UP(pm_constant_read_node_create(parser, &parser->previous))), binding_power, depth);
}

static pm_reduction_t
parse_constant_path_prefix(pm_parser_t *parser, pm_binding_power_t binding_power, uint16_t depth) {
    pm_token_t delimiter = parser->current;
    parser_lex(parser);

    expect1(parser, PM_TOKEN_CONSTANT, PM_ERR_CONSTANT_PATH_COLON_COLON_CONSTANT);
    return parse_multi_target(parser, pm_reduction(UP(pm_constant_path_node_create(parser, NULL, &delimiter, &parser->previous))), binding_power, depth);
}

/* +@, -@, and ~ share the same operand grammar and reduction. */
static pm_reduction_t
parse_unary_call(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth, const char *name, size_t length) {
    if (binding_power > PM_BINDING_POWER_UNARY) {
        pm_parser_err_prefix(parser, PM_ERR_UNARY_DISALLOWED);
    }

    pm_token_t operator = parser->current;
    parser_lex(parser);

    pm_node_t *receiver = parse_expression(parser, pm_binding_powers[operator.type].right, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_UNARY_RECEIVER, (uint16_t) (depth + 1)).node;
    return pm_unary_reduction(parser, UP(pm_call_node_unary_create(parser, &operator, receiver, name, length)));
}

static pm_node_t *
parse_unary_minus_number(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    bool block_default = block_parameter_default_p(parser, binding_power);
    pm_token_t operator = parser->current;
    parser_lex(parser);

    pm_node_t *node = parse_expression(parser, pm_binding_powers[parser->previous.type].right, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_UNARY_RECEIVER, (uint16_t) (depth + 1)).node;

    /* At MAX the caller takes a literal, including its sign. Otherwise
     * -2**3 is parsed as -(2**3), even as the operand of another unary operator. */
    if (binding_power != PM_BINDING_POWER_MAX && accept1(parser, PM_TOKEN_STAR_STAR)) {
        pm_token_t exponent_operator = parser->previous;
        if (block_default) {
            pm_diagnostic_list_append_slice(
                &parser->metadata_arena,
                &parser->error_list,
                PM_TOKEN_START(parser, &exponent_operator),
                PM_TOKEN_LENGTH(&exponent_operator),
                PM_ERR_UNEXPECTED_PARAMETER_DEFAULT_VALUE,
                PM_STRING_LITERAL("exponentiation")
            );
        }

        pm_node_t *exponent = parse_expression(parser, pm_binding_powers[exponent_operator.type].right, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_ARGUMENT, (uint16_t) (depth + 1)).node;
        node = UP(pm_call_node_binary_create(parser, node, &exponent_operator, exponent, 0));
        node = UP(pm_call_node_unary_create(parser, &operator, node, "-@", 2));
    } else {
        switch (PM_NODE_TYPE(node)) {
            case PM_INTEGER_NODE:
            case PM_FLOAT_NODE:
            case PM_RATIONAL_NODE:
            case PM_IMAGINARY_NODE:
                parse_negative_numeric(node);
                break;
            default:
                node = UP(pm_call_node_unary_create(parser, &operator, node, "-@", 2));
                break;
        }
    }

    return node;
}

static pm_node_t *
parse_unary_star(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth)  {
    parser_lex(parser);

    /* * operators at the beginning of expressions are only valid in the context
     * of a multiple assignment. We enforce that here. We'll still lex past it
     * though and create an error recovery node. */
    if (binding_power != PM_BINDING_POWER_STATEMENT) {
        pm_parser_err_prefix(parser, diag_id);
        return UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &parser->previous), PM_TOKEN_LENGTH(&parser->previous)));
    }

    pm_node_t *splat = parse_splat(parser, flags, depth);

    if (match1(parser, PM_TOKEN_COMMA)) {
        return parse_targets_validate(parser, splat, PM_BINDING_POWER_INDEX, (uint16_t) (depth + 1));
    } else {
        pm_node_t *target = parse_target(parser, splat, true, false);
        parse_target_terminator(parser, target, true);
        return target;
    }
}

static pm_reduction_t
parse_super(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    pm_token_t keyword = parser->current;
    parser_lex(parser);

    pm_arguments_t arguments = { 0 };
    parse_arguments_list(parser, &arguments, PM_ARGUMENTS_SUPER, flags, (uint16_t) (depth + 1));

    if (
        arguments.opening_loc.length == 0 &&
        arguments.list.size == 0 &&
        ((arguments.block == NULL) || PM_NODE_TYPE_P(arguments.block, PM_BLOCK_NODE))
    ) {
        return pm_reduction(UP(pm_forwarding_super_node_create(parser, &keyword, &arguments)));
    }

    return pm_call_reduction(UP(pm_super_node_create(parser, &keyword, &arguments)), &arguments);
}

static pm_reduction_t
parse_bang(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    if (binding_power > PM_BINDING_POWER_UNARY) {
        pm_parser_err_prefix(parser, PM_ERR_UNARY_DISALLOWED);
    }

    pm_token_t operator = parser->current;
    parser_lex(parser);

    pm_reduction_t receiver = parse_expression(parser, pm_binding_powers[parser->previous.type].right, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | (binding_power < PM_BINDING_POWER_MATCH ? PM_PARSE_ACCEPTS_COMMAND_CALL : 0)), PM_ERR_UNARY_RECEIVER, (uint16_t) (depth + 1));
    pm_conditional_predicate(parser, receiver.node, PM_CONDITIONAL_PREDICATE_TYPE_NOT);
    pm_node_t *node = UP(pm_call_node_unary_create(parser, &operator, receiver.node, "!", 1));

    switch (PM_REDUCTION_KIND(receiver)) {
        case PM_REDUCTION_COMMAND:
        case PM_REDUCTION_BRACE_COMMAND:
        case PM_REDUCTION_BLOCK_CALL:
        case PM_REDUCTION_JUMP:
            return pm_logical_expression_reduction(parser, node, binding_power);
        default:
            return pm_unary_reduction(parser, node);
    }
}

/**
 * Parse an expression that begins with the previous node that we just lexed.
 */
static PRISM_INLINE pm_reduction_t
parse_expression_prefix(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    switch (parser->current.type) {
        case PM_TOKEN_BRACKET_LEFT_ARRAY:
            return pm_reduction(UP(parse_array(parser, flags, depth)));
        case PM_TOKEN_PARENTHESIS_LEFT_GROUPING:
            return pm_reduction(parse_parentheses(parser, binding_power, depth));
        case PM_TOKEN_PARENTHESIS_LEFT_PARENTHESES:
            return (pm_reduction_t) { .node = parse_parentheses(parser, binding_power, depth), .kind = PM_REDUCTION_PARENTHESIZED_ARGUMENT };
        case PM_TOKEN_BRACE_LEFT_HASH:
            return pm_reduction(UP(parse_hash(parser, depth)));
        case PM_TOKEN_CHARACTER_LITERAL:
            return pm_reduction(parse_char(parser, depth));
        case PM_TOKEN_CONSTANT:
            return parse_constant(parser, binding_power, flags, depth);
        case PM_TOKEN_UCOLON_COLON:
            return parse_constant_path_prefix(parser, binding_power, depth);
        case PM_TOKEN_UDOT_DOT:
        case PM_TOKEN_UDOT_DOT_DOT:
            if (block_parameter_default_p(parser, binding_power)) {
                pm_diagnostic_list_append_slice(
                    &parser->metadata_arena,
                    &parser->error_list,
                    PM_TOKEN_START(parser, &parser->current),
                    PM_TOKEN_LENGTH(&parser->current),
                    PM_ERR_UNEXPECTED_PARAMETER_DEFAULT_VALUE,
                    PM_STRING_LITERAL("beginless range")
                );
            }

            parser_lex(parser);
            return pm_reduction(UP(parse_range(parser, flags, depth)));
        case PM_TOKEN_FLOAT:
            parser_lex(parser);
            return pm_reduction(UP(pm_float_node_create(parser, &parser->previous)));
        case PM_TOKEN_FLOAT_IMAGINARY:
            parser_lex(parser);
            return pm_reduction(UP(pm_float_node_imaginary_create(parser, &parser->previous)));
        case PM_TOKEN_FLOAT_RATIONAL:
            parser_lex(parser);
            return pm_reduction(UP(pm_float_node_rational_create(parser, &parser->previous)));
        case PM_TOKEN_FLOAT_RATIONAL_IMAGINARY:
            parser_lex(parser);
            return pm_reduction(UP(pm_float_node_rational_imaginary_create(parser, &parser->previous)));
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME:
            return parse_identifier(parser, binding_power, flags, depth);
        case PM_TOKEN_HEREDOC_START: {
            const pm_encoding_t *encoding = NULL;
            pm_node_t *node = parse_heredoc(parser, depth, &encoding);
            if (match1(parser, PM_TOKEN_STRING_BEGIN)) {
                return pm_reduction(parse_strings(parser, node, encoding, false, (uint16_t) (depth + 1)));
            }
            return pm_reduction(node);
        }
        case PM_TOKEN_CLASS_VARIABLE:
            parser_lex(parser);
            return parse_multi_target(parser, pm_reduction(UP(pm_class_variable_read_node_create(parser, &parser->previous))), binding_power, depth);
        case PM_TOKEN_NUMBERED_REFERENCE:
            parser_lex(parser);
            return parse_multi_target(parser, pm_reduction(UP(pm_numbered_reference_read_node_create(parser, &parser->previous))), binding_power, depth);
        case PM_TOKEN_GLOBAL_VARIABLE:
            parser_lex(parser);
            return parse_multi_target(parser, pm_reduction(UP(pm_global_variable_read_node_create(parser, &parser->previous))), binding_power, depth);
        case PM_TOKEN_BACK_REFERENCE:
            parser_lex(parser);
            return parse_multi_target(parser, pm_reduction(UP(pm_back_reference_read_node_create(parser, &parser->previous))), binding_power, depth);
        case PM_TOKEN_INSTANCE_VARIABLE:
            parser_lex(parser);
            return parse_multi_target(parser, pm_reduction(UP(pm_instance_variable_read_node_create(parser, &parser->previous))), binding_power, depth);
        case PM_TOKEN_INTEGER: {
            pm_node_flags_t base = parser->integer.base;
            parser_lex(parser);
            return pm_reduction(UP(pm_integer_node_create(parser, base, &parser->previous)));
        }
        case PM_TOKEN_INTEGER_IMAGINARY: {
            pm_node_flags_t base = parser->integer.base;
            parser_lex(parser);
            return pm_reduction(UP(pm_integer_node_imaginary_create(parser, base, &parser->previous)));
        }
        case PM_TOKEN_INTEGER_RATIONAL: {
            pm_node_flags_t base = parser->integer.base;
            parser_lex(parser);
            return pm_reduction(UP(pm_integer_node_rational_create(parser, base, &parser->previous)));
        }
        case PM_TOKEN_INTEGER_RATIONAL_IMAGINARY: {
            pm_node_flags_t base = parser->integer.base;
            parser_lex(parser);
            return pm_reduction(UP(pm_integer_node_rational_imaginary_create(parser, base, &parser->previous)));
        }
        case PM_TOKEN_KEYWORD___ENCODING__:
            parser_lex(parser);
            return pm_reduction(UP(pm_source_encoding_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD___FILE__:
            parser_lex(parser);
            return pm_reduction(UP(pm_source_file_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD___LINE__:
            parser_lex(parser);
            return pm_reduction(UP(pm_source_line_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD_ALIAS:
            return parse_alias(parser, binding_power, depth);
        case PM_TOKEN_KEYWORD_CASE:
            return pm_reduction(parse_case(parser, depth));
        case PM_TOKEN_KEYWORD_BEGIN:
            return pm_reduction(UP(parse_begin(parser, depth)));
        case PM_TOKEN_KEYWORD_BEGIN_UPCASE:
            return pm_reduction(parse_preexe(parser, false, depth));
        case PM_TOKEN_KEYWORD_BREAK:
        case PM_TOKEN_KEYWORD_NEXT:
        case PM_TOKEN_KEYWORD_RETURN:
            return parse_jump(parser, flags, depth);
        case PM_TOKEN_KEYWORD_SUPER:
            return parse_super(parser, flags, depth);
        case PM_TOKEN_KEYWORD_YIELD:
            return parse_yield(parser, flags, depth);
        case PM_TOKEN_KEYWORD_CLASS:
            return pm_reduction(parse_class(parser, flags, depth));
        case PM_TOKEN_KEYWORD_DEF:
            return parse_def(parser, binding_power, flags, depth);
        case PM_TOKEN_KEYWORD_DEFINED:
            return pm_reduction(UP(parse_defined(parser, block_parameter_default_p(parser, binding_power), flags, depth)));
        case PM_TOKEN_KEYWORD_END_UPCASE:
            return parse_postexe(parser, binding_power, depth);
        case PM_TOKEN_KEYWORD_FALSE:
            parser_lex(parser);
            return pm_reduction(UP(pm_false_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD_FOR:
            return pm_reduction(UP(parse_for(parser, flags, depth)));
        case PM_TOKEN_KEYWORD_IF:
            if (parser_end_of_line_p(parser)) {
                pm_parser_warn_token_content(parser, &parser->current, PM_WARN_KEYWORD_EOL);
            }

            size_t opening_newline_index = token_newline_index(parser);
            bool if_after_else = parser->previous.type == PM_TOKEN_KEYWORD_ELSE;
            parser_lex(parser);

            return pm_reduction(parse_conditional(parser, PM_CONTEXT_IF, opening_newline_index, if_after_else, (uint16_t) (depth + 1)));
        case PM_TOKEN_KEYWORD_UNDEF:
            return parse_undef(parser, binding_power, depth);
        case PM_TOKEN_KEYWORD_NOT:
            return parse_not(parser, binding_power, flags, depth);
        case PM_TOKEN_KEYWORD_UNLESS: {
            size_t opening_newline_index = token_newline_index(parser);
            parser_lex(parser);

            return pm_reduction(parse_conditional(parser, PM_CONTEXT_UNLESS, opening_newline_index, false, (uint16_t) (depth + 1)));
        }
        case PM_TOKEN_KEYWORD_MODULE:
            return pm_reduction(parse_module(parser, flags, depth));
        case PM_TOKEN_KEYWORD_NIL:
            parser_lex(parser);
            return pm_reduction(UP(pm_nil_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD_REDO: {
            parser_lex(parser);

            pm_node_t *node = UP(pm_redo_node_create(parser, &parser->previous));
            if (!parser->partial_script) ensure_valid_jump(parser, node);

            return pm_reduction(node);
        }
        case PM_TOKEN_KEYWORD_RETRY: {
            parser_lex(parser);

            pm_node_t *node = UP(pm_retry_node_create(parser, &parser->previous));
            ensure_valid_retry(parser, node);

            return pm_reduction(node);
        }
        case PM_TOKEN_KEYWORD_SELF:
            parser_lex(parser);
            return pm_reduction(UP(pm_self_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD_TRUE:
            parser_lex(parser);
            return pm_reduction(UP(pm_true_node_create(parser, &parser->previous)));
        case PM_TOKEN_KEYWORD_UNTIL:
            return pm_reduction(UP(parse_until(parser, depth)));
        case PM_TOKEN_KEYWORD_WHILE:
            return pm_reduction(UP(parse_while(parser, depth)));
        case PM_TOKEN_PERCENT_LOWER_I:
            return pm_reduction(UP(parse_uninterpolated_symbol_array(parser)));
        case PM_TOKEN_PERCENT_UPPER_I:
            return pm_reduction(UP(parse_interpolated_symbol_array(parser, depth)));
        case PM_TOKEN_PERCENT_LOWER_W:
            return pm_reduction(UP(parse_uninterpolated_string_array(parser)));
        case PM_TOKEN_PERCENT_UPPER_W:
            return pm_reduction(UP(parse_interpolated_string_array(parser, depth)));
        case PM_TOKEN_REGEXP_BEGIN:
            return pm_reduction(parse_regexp(parser, depth));
        case PM_TOKEN_XSTRING_BEGIN:
        case PM_TOKEN_PERCENT_LOWER_X:
            return pm_reduction(parse_xstring(parser, depth));
        case PM_TOKEN_USTAR:
            return pm_reduction(parse_unary_star(parser, binding_power, flags, diag_id, depth));
        case PM_TOKEN_BANG:
            return parse_bang(parser, binding_power, flags, depth);
        case PM_TOKEN_TILDE:
            return parse_unary_call(parser, binding_power, flags, depth, "~", 1);
        case PM_TOKEN_UMINUS:
            return parse_unary_call(parser, binding_power, flags, depth, "-@", 2);
        case PM_TOKEN_UMINUS_NUM:
            return pm_reduction(UP(parse_unary_minus_number(parser, binding_power, flags, depth)));
        case PM_TOKEN_MINUS_GREATER:
            return pm_reduction(UP(parse_lambda(parser, depth)));
        case PM_TOKEN_UPLUS:
            return parse_unary_call(parser, binding_power, flags, depth, "+@", 2);
        case PM_TOKEN_STRING_BEGIN:
            return pm_reduction(parse_strings(parser, NULL, NULL, flags & PM_PARSE_ACCEPTS_LABEL, (uint16_t) (depth + 1)));
        case PM_TOKEN_SYMBOL_BEGIN:
            return pm_reduction(parse_symbol(parser, PM_LEX_STATE_END, (uint16_t) (depth + 1)));
        default: {
            pm_context_t recoverable = context_recoverable(parser, &parser->current);
            bool generic_error = diag_id == PM_ERR_CANNOT_PARSE_EXPRESSION;

            if (!generic_error) pm_parser_err_prefix(parser, diag_id);

            if (recoverable != PM_CONTEXT_NONE) {
                /* At a rescue header delimiter, explain recovery only if it is
                 * the first diagnostic for the missing expression. */
                if (recoverable != PM_CONTEXT_RESCUE_HEADER || (generic_error && !parser->recovering)) {
                    pm_diagnostic_list_append_slice_slice(
                        &parser->metadata_arena,
                        &parser->error_list,
                        PM_TOKEN_START(parser, &parser->current),
                        PM_TOKEN_LENGTH(&parser->current),
                        PM_ERR_UNEXPECTED_TOKEN_CLOSE_CONTEXT,
                        pm_token_string(parser->current.type),
                        pm_context_string(recoverable)
                    );
                }
                parser->recovering = true;
            } else if (generic_error) {
                pm_parser_err_token_type(parser, &parser->current, PM_ERR_UNEXPECTED_TOKEN_IGNORE, parser->current.type);
            }

            return pm_reduction(UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &parser->previous), PM_TOKEN_LENGTH(&parser->previous))));
        }
    }
}

/**
 * A rescue modifier takes a stmt in a statement or command RHS, and an arg in
 * an ordinary assignment RHS.
 */
static pm_reduction_t
parse_rescue_modifier_value(pm_parser_t *parser, uint8_t flags, bool statement, uint16_t depth) {
    if (statement) {
        return parse_expression(parser, PM_BINDING_POWER_STATEMENT, flags | PM_PARSE_NO_STATEMENT_MODIFIERS, PM_ERR_RESCUE_MODIFIER_VALUE, (uint16_t) (depth + 1));
    } else {
        return parse_expression(parser, PM_BINDING_POWER_DEFINED, flags, PM_ERR_RESCUE_MODIFIER_VALUE, (uint16_t) (depth + 1));
    }
}

/* A completed statement in a case clause leaves `in` for the next clause.
 * Inside a rescue handler, defer that decision until the handler returns. */
static void
parse_unexpected_statement_operator(pm_parser_t *parser, uint8_t flags, uint16_t depth) {
    if (match1(parser, PM_TOKEN_KEYWORD_IN) && pm_parser_context_p(parser, PM_CONTEXT_CASE_IN)) {
        pm_context_t context = context_top(parser)->context;
        if (context == PM_CONTEXT_CASE_IN || context == PM_CONTEXT_RESCUE_MODIFIER) return;
    }

    pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_EOL_AFTER_STATEMENT, parser->current.type);
    parser_lex(parser);
    parse_expression(parser, pm_binding_powers[parser->previous.type].right, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
}

/* Recover a stray operator after a rescue handler, as in
 * `a rescue b, c = d and e`. */
static void
parse_rescue_modifier_terminator(pm_parser_t *parser, pm_reduction_t handler, uint8_t flags, uint16_t depth) {
    if (PM_REDUCTION_KIND(handler) == PM_REDUCTION_EXPRESSION) {
        return;
    }

    if (pm_binding_powers[parser->current.type].left > PM_BINDING_POWER_MODIFIER) {
        parse_unexpected_statement_operator(parser, flags, depth);
    }
}

/* A command assignment is a stmt. A nested assignment inherits the outer
 * assignment's permission to take a command on its right-hand side. */
static PRISM_INLINE uint8_t
parse_assignment_command_flag(pm_binding_power_t binding_power, uint8_t flags) {
    if (binding_power == PM_BINDING_POWER_ASSIGNMENT) return flags & PM_PARSE_ACCEPTS_COMMAND_CALL;
    return (binding_power < PM_BINDING_POWER_MODIFIER) ? PM_PARSE_ACCEPTS_COMMAND_CALL : 0;
}

/* Finish an assignment RHS, including its optional rescue modifier. */
static pm_reduction_t
parse_assignment_rescue(pm_parser_t *parser, pm_reduction_t rhs, bool multiple_assignment, uint8_t flags, uint16_t depth) {
    enum pm_reduction_kind rhs_kind = PM_REDUCTION_KIND(rhs);
    bool command_rhs = rhs_kind == PM_REDUCTION_COMMAND || pm_command_before_comma_p(rhs_kind);
    if (pm_binding_powers[parser->current.type].left > PM_BINDING_POWER_MODIFIER && (command_rhs || pm_command_call_value_p(rhs.node))) {
        parse_unexpected_statement_operator(parser, flags, depth);
    }

    pm_reduction_t result = {
        .node = rhs.node,
        .kind = !multiple_assignment && command_rhs ? PM_REDUCTION_COMMAND_ASSIGNMENT : PM_REDUCTION_DEFAULT
    };

    if (!match1(parser, PM_TOKEN_KEYWORD_RESCUE_MODIFIER)) return result;

    /* command_rhs: command_asgn is already complete. A following rescue
     * modifies the enclosing statement, as in x = y = f 1 rescue a rescue b. */
    if (rhs_kind == PM_REDUCTION_COMMAND_ASSIGNMENT) return result;

    /* mlhs '=' command_call_value is also a complete statement. */
    if (multiple_assignment && command_rhs) return result;

    /* arg_rhs takes a rescue arg. A command call or an mlhs with an mrhs_arg
     * takes a rescue stmt, which can itself contain a command or assignment. */
    bool statement = multiple_assignment || command_rhs;
    uint8_t rescue_flags = (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | (statement ? PM_PARSE_ACCEPTS_COMMAND_CALL : 0));

    context_push(parser, PM_CONTEXT_RESCUE_MODIFIER);
    pm_token_t rescue = parser->current;

    parser_lex(parser);
    pm_reduction_t right = parse_rescue_modifier_value(parser, rescue_flags, statement, (uint16_t) (depth + 1));

    context_pop(parser);
    if (statement) parse_rescue_modifier_terminator(parser, right, flags, depth);

    result.node = UP(pm_rescue_modifier_node_create(parser, rhs.node, &rescue, right.node));
    return result;
}

/**
 * Parse a value that is going to be written to some kind of variable or method
 * call. We need to handle this separately because the rescue modifier is
 * permitted on the end of the these expressions, which is a deviation from its
 * normal binding power.
 *
 * Note that this will only be called after an operator write, as in &&=, ||=,
 * or any of the binary operators that can be written to a variable. The
 * returned kind describes the enclosing operator write.
 */
static pm_reduction_t
parse_assignment_value(pm_parser_t *parser, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    uint8_t command_flags = parse_assignment_command_flag(previous_binding_power, flags);
    pm_reduction_t parsed = parse_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | command_flags), diag_id, (uint16_t) (depth + 1));
    pm_node_t *value = parsed.node;
    pm_assert_value_expression(parser, value);

    return parse_assignment_rescue(parser, parsed, false, flags, depth);
}

/**
 * When a local variable write node is the value being written in a different
 * write, the local variable is considered "used".
 */
static void
parse_assignment_value_local(pm_parser_t *parser, const pm_node_t *node) {
    switch (PM_NODE_TYPE(node)) {
        case PM_BEGIN_NODE: {
            const pm_begin_node_t *cast = (const pm_begin_node_t *) node;
            if (cast->statements != NULL) parse_assignment_value_local(parser, (const pm_node_t *) cast->statements);
            break;
        }
        case PM_LOCAL_VARIABLE_WRITE_NODE: {
            const pm_local_variable_write_node_t *cast = (const pm_local_variable_write_node_t *) node;
            PRISM_ASSERT(pm_parser_local_depth_constant_id(parser, cast->name) == (int) cast->depth);
            pm_locals_read(parser, cast->name);
            break;
        }
        case PM_PARENTHESES_NODE: {
            const pm_parentheses_node_t *cast = (const pm_parentheses_node_t *) node;
            if (cast->body != NULL) parse_assignment_value_local(parser, cast->body);
            break;
        }
        case PM_STATEMENTS_NODE: {
            const pm_statements_node_t *cast = (const pm_statements_node_t *) node;
            const pm_node_t *statement;

            PM_NODE_LIST_FOREACH(&cast->body, index, statement) {
                parse_assignment_value_local(parser, statement);
            }
            break;
        }
        default:
            break;
    }
}

/**
 * Parse the value (or values, through an implicit array) that is going to be
 * written to some kind of variable or method call. We need to handle this
 * separately because the rescue modifier is permitted on the end of the these
 * expressions, which is a deviation from its normal binding power.
 *
 * Additionally, if the value is a local variable write node (e.g., a = a = 1),
 * the "a" is marked as being used so the parser should not warn on it.
 *
 * Note that this will only be called after an = operator, as that is the only
 * operator that allows multiple values after it. The returned kind describes
 * the enclosing assignment.
 */
static pm_reduction_t
parse_assignment_values(pm_parser_t *parser, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    bool statement_level = previous_binding_power == PM_BINDING_POWER_STATEMENT;
    bool multiple_assignment = binding_power == PM_BINDING_POWER_MULTI_ASSIGNMENT + 1;

    bool permitted = true;
    if (!statement_level && match1(parser, PM_TOKEN_USTAR)) permitted = false;

    uint8_t command_call_flag = parse_assignment_command_flag(previous_binding_power, flags);
    pm_reduction_t parsed = parse_starred_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | command_call_flag), diag_id, (uint16_t) (depth + 1));
    pm_node_t *value = parsed.node;
    if (!permitted) pm_parser_err_node(parser, value, PM_ERR_UNEXPECTED_MULTI_WRITE);

    parse_assignment_value_local(parser, value);

    /* A nested write leaves the comma for the enclosing argument list or mrhs. */
    if (statement_level && match1(parser, PM_TOKEN_COMMA) && pm_command_before_comma_p(PM_REDUCTION_KIND(parsed))) {
        pm_parser_err_current(parser, PM_ERR_INVALID_COMMA);
    }

    // Block calls (command call + do block, e.g., `foo bar do end`) cannot
    // be followed by a comma to form a multi-value RHS because each element
    // of a multi-value assignment must be an `arg`, not a `block_call`.
    if (statement_level && PM_REDUCTION_KIND(parsed) != PM_REDUCTION_BLOCK_CALL && (PM_NODE_TYPE_P(value, PM_SPLAT_NODE) || match1(parser, PM_TOKEN_COMMA))) {
        pm_array_elements_t elements = { 0 };
        pm_array_elements_append(parser, &elements, value);

        while (accept1(parser, PM_TOKEN_COMMA)) {
            pm_node_t *element = parse_starred_expression(parser, binding_power, false, PM_ERR_ARRAY_ELEMENT, (uint16_t) (depth + 1)).node;

            pm_array_elements_append(parser, &elements, element);
            if (pm_error_recovery_node_missing_p(element)) break;

            parse_assignment_value_local(parser, element);
        }

        parsed = pm_reduction(UP(pm_array_node_create(parser, NULL, &elements, NULL)));
        if (!multiple_assignment) return pm_statement_reduction(parsed.node);
    }

    parsed = parse_assignment_rescue(parser, parsed, multiple_assignment, flags, depth);
    if (multiple_assignment) return pm_statement_reduction(parsed.node);
    return parsed;
}

/**
 * Ensure a call node that is about to become a call operator node does not
 * have arguments or a block attached. If it does, then we'll need to add an
 * error message and destroy the arguments/block. Ideally we would keep the node
 * around so that consumers would still have access to it, but we don't have a
 * great structure for that at the moment.
 */
static void
parse_call_operator_write(pm_parser_t *parser, pm_call_node_t *call_node, const pm_token_t *operator) {
    if (call_node->arguments != NULL) {
        pm_parser_err_token(parser, operator, PM_ERR_OPERATOR_WRITE_ARGUMENTS);
        pm_node_unreference(parser, UP(call_node->arguments));
        call_node->arguments = NULL;
    }

    if (call_node->block != NULL) {
        pm_parser_err_token(parser, operator, PM_ERR_OPERATOR_WRITE_BLOCK);
        pm_node_unreference(parser, UP(call_node->block));
        call_node->block = NULL;
    }
}

/**
 * Introduce the named captures of a regexp receiver into the current scope.
 */
static pm_node_t *
parse_match_write(pm_parser_t *parser, pm_call_node_t *call, const pm_regexp_match_t *match) {
    pm_node_list_t targets = { 0 };
    pm_constant_id_set_t names = { 0 };

    for (size_t index = 0; index < match->size; index++) {
        const pm_regexp_capture_t *capture = &match->captures[index];
        const uint8_t *name = capture->name;
        size_t length = capture->length;

        if (!pm_slice_is_valid_local(parser, name, name + length)) continue;

        const uint8_t *start = parser->start + capture->location.start;
        const uint8_t *end = start + capture->location.length;
        pm_constant_id_t id;

        if (length == capture->location.length && (name == start || pm_memequal(name, start, length))) {
            id = pm_parser_constant_id_raw(parser, start, end);
        } else {
            uint8_t *copy = PM_ARENA_ALLOC_ARRAY(parser->arena, uint8_t, length);
            memcpy(copy, name, length);
            id = pm_parser_constant_id_owned(parser, copy, length);
        }

        if (id == 0 || !pm_constant_id_set_insert(&parser->scratch_arena, &names, id)) continue;

        int depth = pm_parser_local_depth_constant_id(parser, id);
        if (depth == -1) {
            if (pm_local_is_keyword((const char *) name, length)) continue;
            pm_parser_local_add(parser, id, start, end, 0);
        }

        pm_node_t *target = UP(pm_local_variable_target_node_create(parser, &capture->location, id, depth == -1 ? 0 : (uint32_t) depth));
        pm_node_list_open_append(&parser->node_chunks, &targets, target);
    }

    return targets.size == 0 ? UP(call) : UP(pm_match_write_node_create(parser, call, &targets));
}

static pm_if_node_t *
parse_ternary(pm_parser_t *parser, pm_node_t *node, uint8_t flags, uint16_t depth) {
    context_push(parser, PM_CONTEXT_TERNARY);
    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    pm_token_t qmark = parser->current;
    parser_lex(parser);

    pm_node_t *true_expression = parse_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_TERNARY_EXPRESSION_TRUE, (uint16_t) (depth + 1)).node;

    if (parser->recovering) {
        // If parsing the true expression of this ternary resulted in a syntax
        // error that we can recover from, then we're going to put missing nodes
        // and tokens into the remaining places. We want to be sure to do this
        // before the `expect` function call to make sure it doesn't
        // accidentally move past a ':' token that occurs after the syntax
        // error.
        pm_token_t colon = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
        pm_node_t *false_expression = UP(pm_error_recovery_node_create(parser, PM_TOKEN_START(parser, &colon), PM_TOKEN_LENGTH(&colon)));

        context_pop(parser);
        pop_block_exits(parser, previous_block_exits);
        return pm_if_node_ternary_create(parser, node, &qmark, true_expression, &colon, false_expression);
    }

    accept1(parser, PM_TOKEN_NEWLINE);
    expect1(parser, PM_TOKEN_COLON, PM_ERR_TERNARY_COLON);

    pm_token_t colon = parser->previous;
    pm_node_t *false_expression = parse_expression(parser, PM_BINDING_POWER_DEFINED, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_TERNARY_EXPRESSION_FALSE, (uint16_t) (depth + 1)).node;

    context_pop(parser);
    pop_block_exits(parser, previous_block_exits);
    return pm_if_node_ternary_create(parser, node, &qmark, true_expression, &colon, false_expression);
}

static pm_reduction_t
parse_call_shorthand(pm_parser_t *parser, pm_reduction_t receiver, pm_token_t *operator, uint16_t depth) {
    pm_arguments_t arguments = { 0 };

    if (PM_REDUCTION_KIND(receiver) == PM_REDUCTION_BLOCK_CALL) {
        /* Ruby 4.0 added block_call call_op2 paren_args. */
        if (parser->version < PM_OPTIONS_VERSION_CRUBY_4_0) {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_MESSAGE, parser->current.type);
        }

        parser_lex(parser);
        parse_paren_args(parser, &arguments, true, 0, depth);
    } else {
        parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, 0, depth);
    }

    return pm_chained_call_reduction(parser, receiver, UP(pm_call_node_shorthand_create(parser, receiver, operator, &arguments)), &arguments);
}

static pm_reduction_t
parse_constant_path_infix(pm_parser_t *parser, pm_reduction_t receiver, pm_binding_power_t previous_binding_power, uint8_t flags, uint16_t depth) {
    pm_node_t *node = receiver.node;
    pm_token_t delimiter = parser->current;
    parser_lex(parser);

    switch (parser->current.type) {
        case PM_TOKEN_CONSTANT: {
            parser_lex(parser);
            pm_reduction_t result;

            if (
                PM_REDUCTION_KIND(receiver) == PM_REDUCTION_BLOCK_CALL ||
                (parser->current.type == PM_TOKEN_PARENTHESIS_LEFT) ||
                ((flags & PM_PARSE_ACCEPTS_COMMAND_CALL) && token_begins_argument_p(parser->current.type))
            ) {
                /* A block_call takes a method name after ::, even without
                 * arguments. For a primary receiver the arguments decide. */
                pm_token_t message = parser->previous;
                pm_arguments_t arguments = { 0 };

                /* primary_value tCOLON2 tCONSTANT '{' brace_body '}' reduces
                 * to a command as soon as the brace closes. */
                bool brace_command = match1(parser, PM_TOKEN_BRACE_LEFT) && PM_REDUCTION_KIND(receiver) != PM_REDUCTION_BLOCK_CALL;
                parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1));
                if (brace_command) arguments.kind = PM_REDUCTION_BRACE_COMMAND;
                result = pm_chained_call_reduction(parser, receiver, UP(pm_call_node_call_create(parser, receiver, &delimiter, &message, &arguments)), &arguments);
            } else {
                /* Otherwise, this is a constant path. That would look like
                 * Foo::Bar. */
                result = pm_reduction(UP(pm_constant_path_node_create(parser, node, &delimiter, &parser->previous)));
            }

            return parse_multi_target(parser, result, previous_binding_power, depth);
        }
        case PM_CASE_OPERATOR:
        case PM_CASE_KEYWORD:
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME: {
            parser_lex(parser);
            pm_token_t message = parser->previous;

            /* If we have an identifier following a '::' operator, then it is
             * for sure a method call. */
            pm_arguments_t arguments = { 0 };
            parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1));

            pm_call_node_t *call = pm_call_node_call_create(parser, receiver, &delimiter, &message, &arguments);
            return parse_multi_target(parser, pm_chained_call_reduction(parser, receiver, UP(call), &arguments), previous_binding_power, depth);
        }
        case PM_TOKEN_PARENTHESIS_LEFT:
            return parse_call_shorthand(parser, receiver, &delimiter, (uint16_t) (depth + 1));
        default:
            expect1(parser, PM_TOKEN_CONSTANT, PM_ERR_CONSTANT_PATH_COLON_COLON_CONSTANT);
            return pm_reduction(UP(pm_constant_path_node_create(parser, node, &delimiter, &parser->previous)));
    }
}

static pm_node_t *
parse_match(pm_parser_t *parser, pm_reduction_t left, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    /* Note that we _must_ parse the value before adding the local variables in
     * order to properly mirror the behavior of Ruby. For example,
     *
     *     /(?<foo>bar)/ =~ foo
     *
     * In this case, `foo` should be a method call and not a local yet.
     */
    /* The right operand can contain another =~ with captures of its own. */
    const pm_regexp_match_t *match = parser->regexp_match;
    parser->regexp_match = NULL;

    pm_token_t operator = parser->current;
    parser_lex(parser);

    pm_node_t *argument = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
    pm_call_node_t *call = pm_call_node_binary_create(parser, left.node, &operator, argument, 0);
    if (match == NULL) return UP(call);

    const pm_node_t *receiver = left.node;
    if (PM_REDUCTION_KIND(left) == PM_REDUCTION_PARENTHESIZED_ARGUMENT && PM_NODE_TYPE_P(receiver, PM_PARENTHESES_NODE)) {
        const pm_parentheses_node_t *parens = (const pm_parentheses_node_t *) receiver;
        receiver = pm_statements_node_single_expression_unwrap((const pm_statements_node_t *) parens->body);
    }

    return match->receiver == receiver ? parse_match_write(parser, call, match) : UP(call);
}

static pm_reduction_t
parse_equal(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->current;

    switch (PM_NODE_TYPE(node)) {
        case PM_CALL_NODE: {
            // If we have no arguments to the call node and we need this
            // to be a target then this is either a method call or a
            // local variable write. This _must_ happen before the value
            // is parsed because it could be referenced in the value.
            pm_call_node_t *call_node = (pm_call_node_t *) node;
            if (PM_NODE_FLAG_P(call_node, PM_CALL_NODE_FLAGS_VARIABLE_CALL)) {
                pm_parser_local_add_location(parser, &call_node->message_loc, 0);
            }
        }
        PRISM_FALLTHROUGH
        case PM_CASE_WRITABLE: {
            // When we have `it = value`, we need to add `it` as a local
            // variable before parsing the value, in case the value
            // references the variable.
            if (PM_NODE_TYPE_P(node, PM_IT_LOCAL_VARIABLE_READ_NODE)) {
                pm_parser_local_add_location(parser, &node->location, 0);
            }

            parser_lex(parser);
            pm_reduction_t value = parse_assignment_values(parser, previous_binding_power, PM_NODE_TYPE_P(node, PM_MULTI_TARGET_NODE) ? PM_BINDING_POWER_MULTI_ASSIGNMENT + 1 : binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_EQUAL, (uint16_t) (depth + 1));

            if (PM_NODE_TYPE_P(node, PM_MULTI_TARGET_NODE) && previous_binding_power != PM_BINDING_POWER_STATEMENT) {
                pm_parser_err_node(parser, node, PM_ERR_UNEXPECTED_MULTI_WRITE);
            }

            pm_node_t *write = parse_write(parser, node, &operator, value.node);
            /* An invalid call target keeps its original arguments and discards the new RHS. */
            if (PM_REDUCTION_KIND(value) == PM_REDUCTION_STATEMENT && PM_NODE_TYPE_P(write, PM_CALL_NODE) && !PM_NODE_FLAG_P(write, PM_CALL_NODE_FLAGS_IMPLICIT_ARRAY)) {
                return pm_reduction(write);
            }

            value.node = write;
            return value;
        }
        case PM_SPLAT_NODE: {
            pm_multi_targets_t targets = { 0 };
            pm_multi_targets_append(parser, &targets, node);
            pm_multi_target_node_t *multi_target = pm_multi_target_node_create(parser, &targets, NULL, NULL);

            parser_lex(parser);
            pm_reduction_t value = parse_assignment_values(parser, previous_binding_power, PM_BINDING_POWER_MULTI_ASSIGNMENT + 1, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_EQUAL, (uint16_t) (depth + 1));
            value.node = parse_write(parser, UP(multi_target), &operator, value.node);
            return value;
        }
        case PM_SOURCE_ENCODING_NODE:
        case PM_FALSE_NODE:
        case PM_SOURCE_FILE_NODE:
        case PM_SOURCE_LINE_NODE:
        case PM_NIL_NODE:
        case PM_SELF_NODE:
        case PM_TRUE_NODE: {
            // In these special cases, we have specific error messages
            // and we will replace them with local variable writes.
            parser_lex(parser);
            pm_reduction_t value = parse_assignment_values(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_EQUAL, (uint16_t) (depth + 1));
            pm_node_t *write = parse_unwriteable_write(parser, node, &operator, value.node);
            return PM_NODE_FLAG_P(write, PM_WRITE_NODE_FLAGS_IMPLICIT_ARRAY) ? pm_statement_reduction(write) : pm_reduction(write);
        }
        default:
            // In this case we have an = sign, but we don't know what
            // it's for. We need to treat it as an error. We'll mark it
            // as an error and skip past it.
            parser_lex(parser);
            pm_parser_err_token(parser, &operator, PM_ERR_EXPRESSION_NOT_WRITABLE);
            return pm_reduction(node);
    }
}

static pm_reduction_t
parse_and_equal(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->current;

    switch (PM_NODE_TYPE(node)) {
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            pm_parser_err_node_content(parser, node, PM_ERR_WRITE_TARGET_READONLY);
        PRISM_FALLTHROUGH
        case PM_GLOBAL_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_global_variable_and_write_node_create(parser, node, &operator, value.node));
            return value;
        }
        case PM_CLASS_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_class_variable_and_write_node_create(parser, (pm_class_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_CONSTANT_PATH_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_path_and_write_node_create(parser, (pm_constant_path_node_t *) node, &operator, value.node));

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_CONSTANT_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_and_write_node_create(parser, (pm_constant_read_node_t *) node, &operator, value.node));

            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, write, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_INSTANCE_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_instance_variable_and_write_node_create(parser, (pm_instance_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_IT_LOCAL_VARIABLE_READ_NODE: {
            pm_constant_id_t name = pm_parser_local_add_constant(parser, "it", 2);
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_and_write_node_create(parser, node, &operator, value.node, name, 0));

            pm_node_unreference(parser, node);
            return value;
        }
        case PM_LOCAL_VARIABLE_READ_NODE: {
            if (pm_token_is_numbered_parameter(parser, PM_NODE_START(node), PM_NODE_LENGTH(node))) {
                pm_parser_err_node_content(parser, node, PM_ERR_PARAMETER_NUMBERED_RESERVED);
                pm_node_unreference(parser, node);
            }

            pm_local_variable_read_node_t *cast = (pm_local_variable_read_node_t *) node;
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_and_write_node_create(parser, node, &operator, value.node, cast->name, cast->depth));
            return value;
        }
        case PM_CALL_NODE: {
            pm_call_node_t *cast = (pm_call_node_t *) node;

            // If we have a vcall (a method with no arguments and no
            // receiver that could have been a local variable) then we
            // will transform it into a local variable write.
            if (PM_NODE_FLAG_P(cast, PM_CALL_NODE_FLAGS_VARIABLE_CALL)) {
                pm_refute_numbered_parameter_at(parser, cast->message_loc);
                pm_constant_id_t constant_id = pm_parser_local_add_location(parser, &cast->message_loc, 1);
                parser_lex(parser);

                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
                value.node = UP(pm_local_variable_and_write_node_create(parser, UP(cast), &operator, value.node, constant_id, 0));
                return value;
            }

            // Move past the token here so that we have already added
            // the local variable by this point.
            parser_lex(parser);

            // If there is no call operator and the message is "[]" then
            // this is an aref expression, and we can transform it into
            // an aset expression.
            if (pm_call_node_index_target_p(cast)) {
                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
                value.node = UP(pm_index_and_write_node_create(parser, cast, &operator, value.node));
                return value;
            }

            // If this node cannot be writable, then we have an error.
            if (pm_call_node_writable_p(parser, cast)) {
                parse_write_name(parser, &cast->name);
            } else {
                pm_parser_err_node(parser, node, PM_ERR_WRITE_TARGET_UNEXPECTED);
            }

            parse_call_operator_write(parser, cast, &operator);
            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_call_and_write_node_create(parser, cast, &operator, value.node));
            return value;
        }
        case PM_MULTI_WRITE_NODE: {
            parser_lex(parser);

            pm_parser_err_token(parser, &operator, PM_ERR_AMPAMPEQ_MULTI_ASSIGN);
            return pm_statement_reduction(node);
        }
        default:
            parser_lex(parser);

            // In this case we have an &&= sign, but we don't know what it's for.
            // We need to treat it as an error. For now, we'll mark it as an error
            // and just skip right past it.
            pm_parser_err_token(parser, &operator, PM_ERR_EXPECT_EXPRESSION_AFTER_AMPAMPEQ);
            return pm_reduction(node);
    }
}

static pm_reduction_t
parse_or_equal(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->current;

    switch (PM_NODE_TYPE(node)) {
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            pm_parser_err_node_content(parser, node, PM_ERR_WRITE_TARGET_READONLY);
        PRISM_FALLTHROUGH
        case PM_GLOBAL_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_global_variable_or_write_node_create(parser, node, &operator, value.node));
            return value;
        }
        case PM_CLASS_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_class_variable_or_write_node_create(parser, (pm_class_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_CONSTANT_PATH_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_path_or_write_node_create(parser, (pm_constant_path_node_t *) node, &operator, value.node));

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_CONSTANT_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_or_write_node_create(parser, (pm_constant_read_node_t *) node, &operator, value.node));

            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, write, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_INSTANCE_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_instance_variable_or_write_node_create(parser, (pm_instance_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_IT_LOCAL_VARIABLE_READ_NODE: {
            pm_constant_id_t name = pm_parser_local_add_constant(parser, "it", 2);
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_or_write_node_create(parser, node, &operator, value.node, name, 0));

            pm_node_unreference(parser, node);
            return value;
        }
        case PM_LOCAL_VARIABLE_READ_NODE: {
            if (pm_token_is_numbered_parameter(parser, PM_NODE_START(node), PM_NODE_LENGTH(node))) {
                pm_parser_err_node_content(parser, node, PM_ERR_PARAMETER_NUMBERED_RESERVED);
                pm_node_unreference(parser, node);
            }

            pm_local_variable_read_node_t *cast = (pm_local_variable_read_node_t *) node;
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_or_write_node_create(parser, node, &operator, value.node, cast->name, cast->depth));
            return value;
        }
        case PM_CALL_NODE: {
            pm_call_node_t *cast = (pm_call_node_t *) node;

            // If we have a vcall (a method with no arguments and no
            // receiver that could have been a local variable) then we
            // will transform it into a local variable write.
            if (PM_NODE_FLAG_P(cast, PM_CALL_NODE_FLAGS_VARIABLE_CALL)) {
                pm_refute_numbered_parameter_at(parser, cast->message_loc);
                pm_constant_id_t constant_id = pm_parser_local_add_location(parser, &cast->message_loc, 1);
                parser_lex(parser);

                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
                value.node = UP(pm_local_variable_or_write_node_create(parser, UP(cast), &operator, value.node, constant_id, 0));
                return value;
            }

            // Move past the token here so that we have already added
            // the local variable by this point.
            parser_lex(parser);

            // If there is no call operator and the message is "[]" then
            // this is an aref expression, and we can transform it into
            // an aset expression.
            if (pm_call_node_index_target_p(cast)) {
                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
                value.node = UP(pm_index_or_write_node_create(parser, cast, &operator, value.node));
                return value;
            }

            // If this node cannot be writable, then we have an error.
            if (pm_call_node_writable_p(parser, cast)) {
                parse_write_name(parser, &cast->name);
            } else {
                pm_parser_err_node(parser, node, PM_ERR_WRITE_TARGET_UNEXPECTED);
            }

            parse_call_operator_write(parser, cast, &operator);
            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ, (uint16_t) (depth + 1));
            value.node = UP(pm_call_or_write_node_create(parser, cast, &operator, value.node));
            return value;
        }
        case PM_MULTI_WRITE_NODE: {
            parser_lex(parser);
            pm_parser_err_token(parser, &operator, PM_ERR_PIPEPIPEEQ_MULTI_ASSIGN);
            return pm_statement_reduction(node);
        }
        default:
            parser_lex(parser);

            // In this case we have an ||= sign, but we don't know what it's for.
            // We need to treat it as an error. For now, we'll mark it as an error
            // and just skip right past it.
            pm_parser_err_token(parser, &operator, PM_ERR_EXPECT_EXPRESSION_AFTER_PIPEPIPEEQ);
            return pm_reduction(node);
    }
}

static pm_reduction_t
parse_operator_equal(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->current;

    switch (PM_NODE_TYPE(node)) {
        case PM_BACK_REFERENCE_READ_NODE:
        case PM_NUMBERED_REFERENCE_READ_NODE:
            pm_parser_err_node_content(parser, node, PM_ERR_WRITE_TARGET_READONLY);
        PRISM_FALLTHROUGH
        case PM_GLOBAL_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_global_variable_operator_write_node_create(parser, node, &operator, value.node));
            return value;
        }
        case PM_CLASS_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_class_variable_operator_write_node_create(parser, (pm_class_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_CONSTANT_PATH_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_path_operator_write_node_create(parser, (pm_constant_path_node_t *) node, &operator, value.node));

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_CONSTANT_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            pm_node_t *write = UP(pm_constant_operator_write_node_create(parser, (pm_constant_read_node_t *) node, &operator, value.node));

            if (context_def_p(context_top(parser))) {
                pm_parser_err_node(parser, write, PM_ERR_WRITE_TARGET_IN_METHOD);
            }

            value.node = parse_shareable_constant_write(parser, write);
            return value;
        }
        case PM_INSTANCE_VARIABLE_READ_NODE: {
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_instance_variable_operator_write_node_create(parser, (pm_instance_variable_read_node_t *) node, &operator, value.node));
            return value;
        }
        case PM_IT_LOCAL_VARIABLE_READ_NODE: {
            pm_constant_id_t name = pm_parser_local_add_constant(parser, "it", 2);
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_operator_write_node_create(parser, node, &operator, value.node, name, 0));

            pm_node_unreference(parser, node);
            return value;
        }
        case PM_LOCAL_VARIABLE_READ_NODE: {
            if (pm_token_is_numbered_parameter(parser, PM_NODE_START(node), PM_NODE_LENGTH(node))) {
                pm_parser_err_node_content(parser, node, PM_ERR_PARAMETER_NUMBERED_RESERVED);
                pm_node_unreference(parser, node);
            }

            pm_local_variable_read_node_t *cast = (pm_local_variable_read_node_t *) node;
            parser_lex(parser);

            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_local_variable_operator_write_node_create(parser, node, &operator, value.node, cast->name, cast->depth));
            return value;
        }
        case PM_CALL_NODE: {
            pm_call_node_t *cast = (pm_call_node_t *) node;

            /* Register a new local before lexing the first RHS token. */
            if (PM_NODE_FLAG_P(cast, PM_CALL_NODE_FLAGS_VARIABLE_CALL)) {
                pm_refute_numbered_parameter_at(parser, cast->message_loc);
                pm_constant_id_t constant_id = pm_parser_local_add_location(parser, &cast->message_loc, 1);
                parser_lex(parser);

                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
                value.node = UP(pm_local_variable_operator_write_node_create(parser, UP(cast), &operator, value.node, constant_id, 0));
                return value;
            }

            parser_lex(parser);

            // If there is no call operator and the message is "[]" then
            // this is an aref expression, and we can transform it into
            // an aset expression.
            if (pm_call_node_index_target_p(cast)) {
                pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
                value.node = UP(pm_index_operator_write_node_create(parser, cast, &operator, value.node));
                return value;
            }

            // If this node cannot be writable, then we have an error.
            if (pm_call_node_writable_p(parser, cast)) {
                parse_write_name(parser, &cast->name);
            } else {
                pm_parser_err_node(parser, node, PM_ERR_WRITE_TARGET_UNEXPECTED);
            }

            parse_call_operator_write(parser, cast, &operator);
            pm_reduction_t value = parse_assignment_value(parser, previous_binding_power, binding_power, flags, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1));
            value.node = UP(pm_call_operator_write_node_create(parser, cast, &operator, value.node));
            return value;
        }
        case PM_MULTI_WRITE_NODE: {
            parser_lex(parser);
            pm_parser_err_token(parser, &operator, PM_ERR_OPERATOR_MULTI_ASSIGN);
            return pm_statement_reduction(node);
        }
        default:
            parser_lex(parser);

            // In this case we have an operator but we don't know what it's for.
            // We need to treat it as an error. For now, we'll mark it as an error
            // and just skip right past it.
            pm_parser_err_token_type(parser, &operator, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, parser->current.type);
            return pm_reduction(node);
    }
}

static pm_reduction_t
parse_call(pm_parser_t *parser, pm_reduction_t receiver, pm_binding_power_t previous_binding_power, uint8_t flags, uint16_t depth) {
    pm_token_t operator = parser->current;
    parser_lex(parser);

    if (match1(parser, PM_TOKEN_PARENTHESIS_LEFT)) {
        return parse_call_shorthand(parser, receiver, &operator, (uint16_t) (depth + 1));
    }

    pm_token_t message;

    switch (parser->current.type) {
        case PM_CASE_OPERATOR:
        case PM_CASE_KEYWORD:
        case PM_TOKEN_CONSTANT:
        case PM_TOKEN_IDENTIFIER:
        case PM_TOKEN_METHOD_NAME: {
            parser_lex(parser);
            message = parser->previous;
            break;
        }
        default: {
            pm_parser_err_token_type(parser, &parser->current, PM_ERR_EXPECT_MESSAGE, parser->current.type);
            message = (pm_token_t) { .type = 0, .start = parser->previous.end, .end = parser->previous.end };
        }
    }

    pm_arguments_t arguments = { 0 };
    parse_arguments_list(parser, &arguments, PM_ARGUMENTS_METHOD, flags, (uint16_t) (depth + 1));

    pm_call_node_t *call = pm_call_node_call_create(parser, receiver, &operator, &message, &arguments);
    pm_reduction_t result = pm_chained_call_reduction(parser, receiver, UP(call), &arguments);

    if (arguments.list.size == 0 && arguments.opening_loc.length == 0) {
        return parse_multi_target(parser, result, previous_binding_power, depth);
    }

    return result;
}

static pm_node_t *
parse_aref(pm_parser_t *parser, pm_node_t *node, pm_binding_power_t previous_binding_power, uint8_t flags, uint16_t depth) {
    parser_lex(parser);

    pm_arguments_t arguments = { 0 };
    arguments.opening_loc = TOK2LOC(parser, &parser->previous);

    if (!accept1(parser, PM_TOKEN_BRACKET_RIGHT)) {
        parse_arguments(parser, &arguments, false, PM_TOKEN_BRACKET_RIGHT, parse_delimited_arguments_flags(parser, flags, true), (uint16_t) (depth + 1));
        expect1(parser, PM_TOKEN_BRACKET_RIGHT, PM_ERR_EXPECT_RBRACKET);
    }

    arguments.closing_loc = TOK2LOC(parser, &parser->previous);

    // If we have a comma after the closing bracket then this is a multiple
    // assignment and we should parse the targets.
    if (previous_binding_power == PM_BINDING_POWER_STATEMENT && match1(parser, PM_TOKEN_COMMA)) {
        pm_call_node_t *aref = pm_call_node_aref_create(parser, node, &arguments);
        return parse_targets_validate(parser, UP(aref), PM_BINDING_POWER_INDEX, (uint16_t) (depth + 1));
    }

    // If we're at the end of the arguments, we can now check if there is a
    // block node that starts with a {. If there is, then we can parse it and
    // add it to the arguments.
    pm_block_node_t *block = NULL;
    if (accept1(parser, PM_TOKEN_BRACE_LEFT)) {
        block = parse_block(parser, (uint16_t) (depth + 1));
        pm_arguments_validate_block(parser, &arguments, block);
    } else if (pm_accepts_block_stack_p(parser) && accept1(parser, PM_TOKEN_KEYWORD_DO)) {
        block = parse_block(parser, (uint16_t) (depth + 1));
    }

    if (block != NULL) {
        if (arguments.block != NULL) {
            pm_parser_err_node(parser, UP(block), PM_ERR_ARGUMENT_AFTER_BLOCK);
            parse_arguments_append(parser, &arguments, arguments.block);
        }

        arguments.block = UP(block);
    }

    return UP(pm_call_node_aref_create(parser, node, &arguments));
}

static PRISM_INLINE pm_reduction_t
parse_expression_infix(pm_parser_t *parser, pm_reduction_t left, pm_binding_power_t previous_binding_power, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    pm_node_t *node = left.node;
    pm_token_t token = parser->current;

    switch (token.type) {
        case PM_TOKEN_EQUAL:
            return parse_equal(parser, node, previous_binding_power, binding_power, flags, depth);
        case PM_TOKEN_AMPERSAND_AMPERSAND_EQUAL:
            return parse_and_equal(parser, node, previous_binding_power, binding_power, flags, depth);
        case PM_TOKEN_PIPE_PIPE_EQUAL:
            return parse_or_equal(parser, node, previous_binding_power, binding_power, flags, depth);
        case PM_TOKEN_AMPERSAND_EQUAL:
        case PM_TOKEN_CARET_EQUAL:
        case PM_TOKEN_GREATER_GREATER_EQUAL:
        case PM_TOKEN_LESS_LESS_EQUAL:
        case PM_TOKEN_MINUS_EQUAL:
        case PM_TOKEN_PERCENT_EQUAL:
        case PM_TOKEN_PIPE_EQUAL:
        case PM_TOKEN_PLUS_EQUAL:
        case PM_TOKEN_SLASH_EQUAL:
        case PM_TOKEN_STAR_EQUAL:
        case PM_TOKEN_STAR_STAR_EQUAL:
            return parse_operator_equal(parser, node, previous_binding_power, binding_power, flags, depth);
        case PM_TOKEN_AMPERSAND_AMPERSAND: {
            parser_lex(parser);
            pm_node_t *right = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_reduction(UP(pm_and_node_create(parser, node, &token, right)));
        }
        case PM_TOKEN_KEYWORD_AND: {
            parser_lex(parser);
            pm_node_t *right = parse_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_logical_expression_reduction(parser, UP(pm_and_node_create(parser, node, &token, right)), previous_binding_power);
        }
        case PM_TOKEN_KEYWORD_OR: {
            parser_lex(parser);
            pm_node_t *right = parse_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_logical_expression_reduction(parser, UP(pm_or_node_create(parser, node, &token, right)), previous_binding_power);
        }
        case PM_TOKEN_PIPE_PIPE: {
            parser_lex(parser);
            pm_node_t *right = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_reduction(UP(pm_or_node_create(parser, node, &token, right)));
        }
        case PM_TOKEN_EQUAL_TILDE:
            return pm_reduction(parse_match(parser, left, binding_power, flags, depth));
        case PM_TOKEN_UAMPERSAND:
        case PM_TOKEN_USTAR:
        case PM_TOKEN_USTAR_STAR:
            // The only times this will occur are when we are in an error state,
            // but we'll put them in here so that errors can propagate.
        case PM_TOKEN_BANG_EQUAL:
        case PM_TOKEN_BANG_TILDE:
        case PM_TOKEN_EQUAL_EQUAL:
        case PM_TOKEN_EQUAL_EQUAL_EQUAL:
        case PM_TOKEN_LESS_EQUAL_GREATER:
        case PM_TOKEN_CARET:
        case PM_TOKEN_PIPE:
        case PM_TOKEN_AMPERSAND:
        case PM_TOKEN_GREATER_GREATER:
        case PM_TOKEN_LESS_LESS:
        case PM_TOKEN_MINUS:
        case PM_TOKEN_PLUS:
        case PM_TOKEN_PERCENT:
        case PM_TOKEN_SLASH:
        case PM_TOKEN_STAR:
        case PM_TOKEN_STAR_STAR: {
            parser_lex(parser);
            pm_node_t *argument = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_reduction(UP(pm_call_node_binary_create(parser, node, &token, argument, 0)));
        }
        case PM_TOKEN_GREATER:
        case PM_TOKEN_GREATER_EQUAL:
        case PM_TOKEN_LESS:
        case PM_TOKEN_LESS_EQUAL: {
            if (PM_NODE_TYPE_P(node, PM_CALL_NODE) && PM_NODE_FLAG_P(node, PM_CALL_NODE_FLAGS_COMPARISON)) {
                pm_parser_warn_token_content(parser, &parser->current, PM_WARN_COMPARISON_AFTER_COMPARISON);
            }

            parser_lex(parser);
            pm_node_t *argument = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            return pm_reduction(UP(pm_call_node_binary_create(parser, node, &token, argument, PM_CALL_NODE_FLAGS_COMPARISON)));
        }
        case PM_TOKEN_AMPERSAND_DOT:
        case PM_TOKEN_DOT:
            return parse_call(parser, left, previous_binding_power, flags, depth);
        case PM_TOKEN_DOT_DOT:
        case PM_TOKEN_DOT_DOT_DOT: {
            parser_lex(parser);

            pm_node_t *right = NULL;
            if (token_begins_expression_p(parser->current.type)) {
                right = parse_expression(parser, binding_power, flags & PM_PARSE_ACCEPTS_DO_BLOCK, PM_ERR_EXPECT_EXPRESSION_AFTER_OPERATOR, (uint16_t) (depth + 1)).node;
            }

            return pm_reduction(UP(pm_range_node_create(parser, node, &token, right)));
        }
        case PM_TOKEN_KEYWORD_IF_MODIFIER: {
            pm_token_t keyword = parser->current;
            parser_lex(parser);

            pm_node_t *predicate = parse_value_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_CONDITIONAL_IF_PREDICATE, (uint16_t) (depth + 1));
            return pm_statement_reduction(UP(pm_if_node_modifier_create(parser, node, &keyword, predicate)));
        }
        case PM_TOKEN_KEYWORD_UNLESS_MODIFIER: {
            pm_token_t keyword = parser->current;
            parser_lex(parser);

            pm_node_t *predicate = parse_value_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_CONDITIONAL_UNLESS_PREDICATE, (uint16_t) (depth + 1));
            return pm_statement_reduction(UP(pm_unless_node_modifier_create(parser, node, &keyword, predicate)));
        }
        case PM_TOKEN_KEYWORD_UNTIL_MODIFIER: {
            parser_lex(parser);
            pm_statements_node_t *statements = pm_statements_node_single_create(parser, node, true);

            pm_node_t *predicate = parse_value_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_CONDITIONAL_UNTIL_PREDICATE, (uint16_t) (depth + 1));
            parser->current_block_exits->size = 0;
            return pm_statement_reduction(UP(pm_until_node_modifier_create(parser, &token, predicate, statements, PM_NODE_TYPE_P(node, PM_BEGIN_NODE) ? PM_LOOP_FLAGS_BEGIN_MODIFIER : 0)));
        }
        case PM_TOKEN_KEYWORD_WHILE_MODIFIER: {
            parser_lex(parser);
            pm_statements_node_t *statements = pm_statements_node_single_create(parser, node, true);

            pm_node_t *predicate = parse_value_expression(parser, binding_power, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), PM_ERR_CONDITIONAL_WHILE_PREDICATE, (uint16_t) (depth + 1));
            parser->current_block_exits->size = 0;
            return pm_statement_reduction(UP(pm_while_node_modifier_create(parser, &token, predicate, statements, PM_NODE_TYPE_P(node, PM_BEGIN_NODE) ? PM_LOOP_FLAGS_BEGIN_MODIFIER : 0)));
        }
        case PM_TOKEN_QUESTION_MARK:
            return pm_reduction(UP(parse_ternary(parser, node, flags, depth)));
        case PM_TOKEN_COLON_COLON:
            return parse_constant_path_infix(parser, left, previous_binding_power, flags, depth);
        case PM_TOKEN_KEYWORD_RESCUE_MODIFIER: {
            context_push(parser, PM_CONTEXT_RESCUE_MODIFIER);
            parser_lex(parser);
            accept1(parser, PM_TOKEN_NEWLINE);

            pm_reduction_t value = parse_rescue_modifier_value(parser, (uint8_t) ((flags & PM_PARSE_ACCEPTS_DO_BLOCK) | PM_PARSE_ACCEPTS_COMMAND_CALL), previous_binding_power == PM_BINDING_POWER_STATEMENT, (uint16_t) (depth + 1));

            context_pop(parser);
            parse_rescue_modifier_terminator(parser, value, flags, depth);
            return pm_statement_reduction(UP(pm_rescue_modifier_node_create(parser, node, &token, value.node)));
        }
        case PM_TOKEN_BRACKET_LEFT:
            return pm_reduction(parse_aref(parser, node, previous_binding_power, flags, depth));
        case PM_TOKEN_KEYWORD_IN: {
            bool previous_in_keyword_arg = parser->in_keyword_arg;
            parser->in_keyword_arg = true;

            pm_token_t operator = parser->current;
            parser->command_start = false;
            lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
            parser_lex(parser);

            pm_constant_id_set_t captures = { 0 };
            pm_node_t *pattern = parse_pattern(parser, &captures, PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_IN, (uint16_t) (depth + 1));

            parser->in_keyword_arg = previous_in_keyword_arg;

            return (pm_reduction_t) { .node = UP(pm_match_predicate_node_create(parser, node, pattern, &operator)), .kind = PM_REDUCTION_EXPRESSION };
        }
        case PM_TOKEN_EQUAL_GREATER: {
            bool previous_in_keyword_arg = parser->in_keyword_arg;
            parser->in_keyword_arg = true;

            pm_token_t operator = parser->current;
            parser->command_start = false;
            lex_state_set(parser, PM_LEX_STATE_BEG | PM_LEX_STATE_LABEL);
            parser_lex(parser);

            pm_constant_id_set_t captures = { 0 };
            pm_node_t *pattern = parse_pattern(parser, &captures, PM_PARSE_PATTERN_TOP | PM_PARSE_PATTERN_MULTI, PM_ERR_PATTERN_EXPRESSION_AFTER_HROCKET, (uint16_t) (depth + 1));

            parser->in_keyword_arg = previous_in_keyword_arg;

            return (pm_reduction_t) { .node = UP(pm_match_required_node_create(parser, node, pattern, &operator)), .kind = PM_REDUCTION_EXPRESSION };
        }
        default:
            PRISM_ASSERT(false && "unreachable");
            return pm_reduction(NULL);
    }
}

#undef PM_PARSE_PATTERN_SINGLE
#undef PM_PARSE_PATTERN_TOP
#undef PM_PARSE_PATTERN_MULTI

/**
 * Return true if the reduction cannot be followed by the current operator.
 * Check after parsing a prefix and after each infix reduction.
 */
static bool
parse_expression_terminator(const pm_parser_t *parser, enum pm_reduction_kind kind) {
    pm_binding_power_t left = pm_binding_powers[parser->current.type].left;
    switch (kind) {
        case PM_REDUCTION_COMMAND:
        case PM_REDUCTION_BRACE_COMMAND:
            return left > PM_BINDING_POWER_COMPOSITION;
        case PM_REDUCTION_JUMP:
        case PM_REDUCTION_EXPRESSION:
            /* A following match belongs to the enclosing construct. */
            return left == PM_BINDING_POWER_MATCH;
        case PM_REDUCTION_BLOCK_CALL:
            /* A block_call can continue through a call operator. */
            return left > PM_BINDING_POWER_COMPOSITION && left != PM_BINDING_POWER_CALL;
        case PM_REDUCTION_COMMAND_ASSIGNMENT:
        case PM_REDUCTION_STATEMENT:
            return left > PM_BINDING_POWER_MODIFIER;
        case PM_REDUCTION_DEFAULT:
        case PM_REDUCTION_PARENTHESIZED_ARGUMENT:
        case PM_REDUCTION_ERROR_RECOVERY_BLOCK_CALL:
            return false;
    }

    PRISM_ASSERT(false && "unreachable");
    return false;
}

/**
 * Parse an expression at the given point of the parser using the given binding
 * power to parse subsequent chains. If this function finds a syntax error, it
 * will append the error message to the parser's error list.
 *
 * Consumers of this function should always check parser->recovering to
 * determine if they need to perform additional cleanup.
 */
static pm_reduction_t
parse_expression(pm_parser_t *parser, pm_binding_power_t binding_power, uint8_t flags, pm_diagnostic_id_t diag_id, uint16_t depth) {
    if (PRISM_UNLIKELY(depth >= PRISM_DEPTH_MAXIMUM || pm_parser_stack_exhausted(parser))) {
        return pm_reduction(parse_resource_recovery(parser, depth));
    }

    pm_reduction_t left = parse_expression_prefix(parser, binding_power, flags, diag_id, depth);

    if (PM_NODE_TYPE_P(left.node, PM_ERROR_RECOVERY_NODE) || pm_symbol_node_label_p(parser, left.node)) return left;
    if (parse_expression_terminator(parser, PM_REDUCTION_KIND(left))) return left;

    return parse_expression_infixes(parser, left, binding_power, flags, depth);
}

/* Continue an expression from its parsed prefix at the caller's binding power. */
static pm_reduction_t
parse_expression_infixes(pm_parser_t *parser, pm_reduction_t left, pm_binding_power_t binding_power, uint8_t flags, uint16_t depth) {
    // Look and see if the next token can be parsed as an infix operator. If it
    // can, then we'll parse it using parse_expression_infix.
    pm_binding_power_t minimum_binding_power = (flags & PM_PARSE_NO_STATEMENT_MODIFIERS) ? pm_binding_powers[PM_TOKEN_KEYWORD_RESCUE_MODIFIER].right : binding_power;
    pm_binding_powers_t current_binding_powers;
    pm_token_type_t current_token_type;

    while (
        current_token_type = parser->current.type,
        current_binding_powers = pm_binding_powers[current_token_type],
        minimum_binding_power <= current_binding_powers.left &&
        current_binding_powers.binary
     ) {
        left = parse_expression_infix(parser, left, binding_power, current_binding_powers.right, flags, (uint16_t) (depth + 1));
        if (parse_expression_terminator(parser, PM_REDUCTION_KIND(left))) return left;

        // If the operator is nonassoc and we should not be able to parse the
        // upcoming infix operator, break.
        if (current_binding_powers.nonassoc) {
            // If we are about to parse another non-associative operator at the
            // same precedence as the one we just parsed, then we need to add an
            // error. This covers chaining the same operator (`1 == 2 == 3`) as
            // well as different operators that share a precedence, since they
            // are equally non-associative with one another (`1 == 2 != 3`,
            // `1...2..3`).
            pm_binding_powers_t next_binding_powers = pm_binding_powers[parser->current.type];
            if (next_binding_powers.nonassoc && next_binding_powers.left == current_binding_powers.left) {
                pm_diagnostic_list_append_slice_slice(
                    &parser->metadata_arena,
                    &parser->error_list,
                    PM_TOKEN_START(parser, &parser->current),
                    PM_TOKEN_LENGTH(&parser->current),
                    PM_ERR_NON_ASSOCIATIVE_OPERATOR,
                    pm_token_string(parser->current.type),
                    pm_token_string(current_token_type)
                );
                break;
            }

            // If this is an endless range, then we need to reject a couple of
            // additional operators because it violates the normal operator
            // precedence rules. Those patterns are:
            //
            //     1.. & 2
            //     1.. * 2
            //
            if (PM_NODE_TYPE_P(left.node, PM_RANGE_NODE) && ((pm_range_node_t *) left.node)->right == NULL) {
                if (match4(parser, PM_TOKEN_UAMPERSAND, PM_TOKEN_USTAR, PM_TOKEN_DOT, PM_TOKEN_AMPERSAND_DOT)) {
                    pm_diagnostic_list_append_slice_slice(
                        &parser->metadata_arena,
                        &parser->error_list,
                        PM_TOKEN_START(parser, &parser->current),
                        PM_TOKEN_LENGTH(&parser->current),
                        PM_ERR_NON_ASSOCIATIVE_OPERATOR,
                        pm_token_string(parser->current.type),
                        pm_token_string(current_token_type)
                    );
                    break;
                }

                if (PM_BINDING_POWER_TERM <= next_binding_powers.left) {
                    break;
                }
            } else if (current_binding_powers.left <= next_binding_powers.left) {
                break;
            }
        }

        if (flags & PM_PARSE_ACCEPTS_COMMAND_CALL) {
            // A command-style method call is only accepted on method chains.
            // Thus, we check whether the parsed node can continue method chains.
            // The method chain can continue if the parsed node is one of the following five kinds:
            // (1) index access: foo[1]
            // (2) attribute access: foo.bar
            // (3) method call with parenthesis: foo.bar(1)
            // (4) method call with a block: foo.bar do end
            // (5) constant path: foo::Bar
            switch (left.node->type) {
                case PM_CALL_NODE: {
                    pm_call_node_t *cast = (pm_call_node_t *) left.node;
                    if (
                        // (1) foo[1]
                        !(
                            cast->call_operator_loc.length == 0 &&
                            cast->message_loc.length > 0 &&
                            parser->start[cast->message_loc.start] == '[' &&
                            parser->start[cast->message_loc.start + cast->message_loc.length - 1] == ']'
                        ) &&
                        // (2) foo.bar
                        !(
                            cast->call_operator_loc.length > 0 &&
                            cast->arguments == NULL &&
                            cast->block == NULL &&
                            cast->opening_loc.length == 0
                        ) &&
                        // (3) foo.bar(1)
                        !(
                            cast->call_operator_loc.length > 0 &&
                            cast->opening_loc.length > 0
                        ) &&
                        // (4) foo.bar do end
                        !(
                            cast->block != NULL && PM_NODE_TYPE_P(cast->block, PM_BLOCK_NODE)
                        )
                     ) {
                        flags &= (uint8_t) ~PM_PARSE_ACCEPTS_COMMAND_CALL;
                    }
                    break;
                }
                // (5) foo::Bar
                case PM_CONSTANT_PATH_NODE:
                    break;
                default:
                    flags &= (uint8_t) ~PM_PARSE_ACCEPTS_COMMAND_CALL;
                    break;
            }
        }
    }

    if (binding_power == PM_BINDING_POWER_STATEMENT && accept1(parser, PM_TOKEN_BRACE_LEFT_ARGUMENT)) {
        parse_unexpected_command_block(parser, left.node, (uint16_t) (depth + 1));
    }

    return left;
}

/**
 * ruby -p, ruby -n, ruby -a, and ruby -l options will mutate the AST. We
 * perform that mutation here.
 */
static pm_statements_node_t *
wrap_statements(pm_parser_t *parser, pm_statements_node_t *statements) {
    pm_location_t location = statements == NULL ? (pm_location_t) { 0 } : statements->base.location;

    if (PM_PARSER_COMMAND_LINE_OPTION_P(parser)) {
        if (statements == NULL) {
            statements = pm_statements_node_create(parser, &((pm_statements_t) { 0 }));
        }

        pm_arguments_node_t *arguments = pm_arguments_node_single_create(
            parser,
            UP(pm_global_variable_read_node_synthesized_create(parser, pm_parser_constant_id_constant(parser, "$_", 2)))
        );

        pm_statements_node_body_append(parser, statements, UP(pm_call_node_fcall_synthesized_create(
            parser,
            arguments,
            pm_parser_constant_id_constant(parser, "print", 5)
        )));
    }

    if (PM_PARSER_COMMAND_LINE_OPTION_N(parser)) {
        if (PM_PARSER_COMMAND_LINE_OPTION_A(parser)) {
            if (statements == NULL) {
                statements = pm_statements_node_create(parser, &((pm_statements_t) { 0 }));
            }

            pm_arguments_node_t *arguments = pm_arguments_node_single_create(
                parser,
                UP(pm_global_variable_read_node_synthesized_create(parser, pm_parser_constant_id_constant(parser, "$;", 2)))
            );

            pm_global_variable_read_node_t *receiver = pm_global_variable_read_node_synthesized_create(parser, pm_parser_constant_id_constant(parser, "$_", 2));
            pm_call_node_t *call = pm_call_node_call_synthesized_create(parser, UP(receiver), "split", 5, arguments, location);

            pm_global_variable_write_node_t *write = pm_global_variable_write_node_synthesized_create(
                parser,
                pm_parser_constant_id_constant(parser, "$F", 2),
                UP(call)
            );

            pm_statements_node_body_prepend(parser->arena, statements, UP(write));
        }

        pm_arguments_t gets_arguments = { 0 };
        parse_arguments_append(
            parser,
            &gets_arguments,
            UP(pm_global_variable_read_node_synthesized_create(parser, pm_parser_constant_id_constant(parser, "$/", 2)))
        );

        if (PM_PARSER_COMMAND_LINE_OPTION_L(parser)) {
            pm_hash_elements_t elements = { 0 };
            pm_hash_elements_append(parser, &elements, UP(pm_assoc_node_create(
                parser,
                UP(pm_symbol_node_synthesized_create(parser, "chomp", 5)),
                NULL,
                UP(pm_true_node_synthesized_create(parser))
            )));

            pm_keyword_hash_node_t *keywords = pm_keyword_hash_node_create(parser, &elements);

            parse_arguments_append(parser, &gets_arguments, UP(keywords));
            gets_arguments.list_flags |= PM_ARGUMENTS_NODE_FLAGS_CONTAINS_KEYWORDS;
        }

        pm_arguments_node_t *arguments = pm_arguments_node_create(parser, &gets_arguments);

        pm_statements_node_t *wrapped_statements = pm_statements_node_single_create(parser, UP(pm_while_node_synthesized_create(
            parser,
            UP(pm_call_node_fcall_synthesized_create(parser, arguments, pm_parser_constant_id_constant(parser, "gets", 4))),
            statements
        )), true);

        statements = wrapped_statements;
    }

    return statements;
}

/**
 * Parse the top-level program node.
 */
static pm_node_t *
parse_program(pm_parser_t *parser) {
    // If the current scope is NULL, then we want to push a new top level scope.
    // The current scope could exist in the event that we are parsing an eval
    // and the user has passed into scopes that already exist.
    if (parser->current_scope == NULL) {
        pm_parser_scope_push(parser, true);
    }

    pm_scratch_node_list_t current_block_exits = { 0 };
    pm_scratch_node_list_t *previous_block_exits = push_block_exits(parser, &current_block_exits);

    parser_lex(parser);
    pm_statements_node_t *statements = parse_statements(parser, PM_CONTEXT_MAIN, 0);

    if (statements != NULL && !parser->parsing_eval) {
        // If we have statements, then the top-level statement should be
        // explicitly checked as well. We have to do this here because
        // everywhere else we check all but the last statement.
        PRISM_ASSERT(statements->body.size > 0);
        pm_void_statement_check_unwrap(parser, statements->body.nodes[statements->body.size - 1]);
    }

    pm_constant_id_list_t locals;
    pm_locals_order(parser, &locals, true);
    pm_parser_scope_pop(parser);

    // At the top level, see if we need to wrap the statements in a program
    // node with a while loop based on the options.
    if (parser->command_line & (PM_OPTIONS_COMMAND_LINE_P | PM_OPTIONS_COMMAND_LINE_N)) {
        statements = wrap_statements(parser, statements);
    } else {
        flush_block_exits(parser, previous_block_exits);
    }

    // If this is an empty file, then we're still going to parse all of the
    // statements in order to gather up all of the comments and such. Here we'll
    // correct the location information.
    if (statements == NULL) {
        statements = pm_statements_node_create(parser, &((pm_statements_t) { 0 }));
    }

    return UP(pm_program_node_create(parser, &locals, statements));
}

/******************************************************************************/
/* External functions                                                         */
/******************************************************************************/

#ifdef _WIN32
#define pm_parser_warn_shebang_carriage_return(parser, start, length) ((void) 0)
#else
/**
 * Potentially warn the user if the shebang that has been found to include
 * "ruby" has a carriage return at the end, as that can cause problems on some
 * platforms.
 */
static void
pm_parser_warn_shebang_carriage_return(pm_parser_t *parser, const uint8_t *start, size_t length) {
    if (length > 2 && start[length - 2] == '\r' && start[length - 1] == '\n') {
        pm_parser_warn(parser, U32(start - parser->start), U32(length), PM_WARN_SHEBANG_CARRIAGE_RETURN);
    }
}
#endif

/**
 * Process the shebang when initializing the parser. This function assumes that
 * the shebang_callback option has already been checked for nullability.
 */
static void
pm_parser_init_shebang(pm_parser_t *parser, const pm_options_t *options, const pm_string_t *switches) {
    pm_options_t next_options = *options;
    options->shebang_callback(
        &next_options,
        switches->source,
        switches->length,
        options->shebang_callback_data
    );

    size_t encoding_length;
    if ((encoding_length = pm_string_length(&next_options.encoding)) > 0) {
        const uint8_t *encoding_source = pm_string_source(&next_options.encoding);
        parser_encoding_set(parser, encoding_source, encoding_source + encoding_length);
    }

    parser->command_line = next_options.command_line;
    parser->frozen_string_literal = next_options.frozen_string_literal;
}

/**
 * The smallest capacity the constant pool starts with, whatever the source
 * size suggests. An embedder that interns a fixed set of names into the pool
 * at every parse (a symbol table) can raise it to that set's size, so the
 * pool does not grow to hold them and leave each outgrown array in the arena.
 */
#ifndef PM_CONSTANT_POOL_MIN_CAPACITY
#define PM_CONSTANT_POOL_MIN_CAPACITY 4
#endif

/**
 * Return the integer square root of the given value, rounded down. This finds
 * the result one bit at a time from the highest, so it takes at most half as
 * many steps as there are bits in a size_t.
 */
static size_t
pm_size_sqrt(size_t value) {
    size_t result = 0;
    size_t bit = ((size_t) 1) << (sizeof(size_t) * 8 - 2);

    while (bit > value) bit >>= 2;

    while (bit != 0) {
        if (value >= result + bit) {
            value -= result + bit;
            result = (result >> 1) + bit;
        } else {
            result >>= 1;
        }

        bit >>= 2;
    }

    return result;
}

/**
 * Initialize a parser with the given start and end pointers.
 */
void
pm_parser_init(pm_arena_t *arena, pm_parser_t *parser, const uint8_t *source, size_t size, const pm_options_t *options) {
    PRISM_ASSERT(arena != NULL);
    PRISM_ASSERT(source != NULL);

    const size_t maximum_size = MIN((size_t) PTRDIFF_MAX, (size_t) UINT32_MAX);
    if (PRISM_UNLIKELY(size > maximum_size)) pm_overflow();

    *parser = (pm_parser_t) {
        .arena = arena,
        .metadata_arena = { 0 },
        .node_id = 0,
        .lex_state = PM_LEX_STATE_BEG,
        .enclosure_nesting = 0,
        .lambda_enclosure_nesting = -1,
        .brace_nesting = 0,
        .do_loop_stack = { 0 },
        .accepts_block_stack = { 0 },
        .lex_modes = {
            .current = &parser->lex_modes.base,
            .base = { .mode = PM_LEX_DEFAULT },
        },
        .node_chunks = { .arena = &parser->scratch_arena },
        .start = source,
        .end = source + size,
        .source_end = source + size,
        .previous = { .type = PM_TOKEN_EOF, .start = source, .end = source },
        .current = { .type = PM_TOKEN_EOF, .start = source, .end = source },
        .next_start = NULL,
        .heredoc_end = NULL,
        .data_loc = { 0 },
        .comment_list = { 0 },
        .magic_comment_list = { 0 },
        .warning_list = { 0 },
        .error_list = { 0 },
        .current_scope = NULL,
        .locals_size = 1,
        .encoding = PM_ENCODING_UTF_8_ENTRY,
        .encoding_changed_callback = NULL,
        .encoding_comment_start = source,
        .lex_callback = { 0 },
        .filepath = PM_STRING_EMPTY,
        .constant_pool = { 0 },
        .line_offsets = { 0 },
        .integer = { 0 },
        .current_string = PM_STRING_EMPTY,
        .start_line = 1,
        .explicit_encoding = NULL,
        .command_line = 0,
        .parsing_eval = false,
        .partial_script = false,
        .attach_comments = false,
        .command_start = true,
        .recovering = false,
        .continuable = true,
        .encoding_locked = false,
        .encoding_changed = false,
        .in_keyword_arg = false,
        .current_block_exits = NULL,
        .stack_base = 0,
        .stack_budget = SIZE_MAX,
        .semantic_token_seen = false,
        .frozen_string_literal = PM_OPTIONS_FROZEN_STRING_LITERAL_UNSET,
        .warn_mismatched_indentation = true
    };

    /* Including slot zero, 8 frames for sources under 1 KiB and 10 for larger
     * sources avoided growth in 96% of 20,156 stdlib, gem, and CRuby files. */
    parser->context_capacity = size < 1024 ? 8 : 10;
    parser->contexts = PM_ARENA_ALLOC_ARRAY(&parser->scratch_arena, pm_context_frame_t, parser->context_capacity);
    parser->contexts[0] = (pm_context_frame_t) { .context = PM_CONTEXT_NONE };

    /* Pre-size the AST arena based on input size to reduce the number of block
     * allocations (and the kernel page zeroing they trigger). The tree grows
     * linearly with the source. Measured across 16,460 stdlib and gem files,
     * it takes about 4.6 bytes per source byte at the median, from about 3.3
     * at the 25th percentile to about 6 at the 75th, depending on how much of
     * the source is comments and how much is literals. A source past the
     * reserve continues in further blocks. The reserve call is a no-op when
     * the capacity is at or below the default arena block size, so small
     * inputs don't waste an extra allocation. */
    if (size <= SIZE_MAX / 4) pm_arena_reserve(arena, size * 4);

    /* The number of distinct names in a source grows with the square root of
     * its size, not with its size, because longer sources mostly reuse names.
     * Measured across 16,460 stdlib and gem files, a source holds about
     * sqrt(size) names at the median and 1.5 * sqrt(size) at the 90th
     * percentile. Starting the pool at twice that keeps nearly every source
     * below the load at which the pool grows, and each growth leaves the
     * outgrown buckets behind in the metadata arena. Ids are 30 bits wide,
     * which bounds the capacity. */
    size_t constant_estimate = pm_size_sqrt(size) * 2;
    if (constant_estimate > ((size_t) 1 << 30)) constant_estimate = (size_t) 1 << 30;

    uint32_t constant_size = (uint32_t) constant_estimate;
    if (constant_size < PM_CONSTANT_POOL_MIN_CAPACITY) constant_size = PM_CONSTANT_POOL_MIN_CAPACITY;

    /* Estimate the number of newlines from the size of the input. */
    size_t newline_size = size / 22;
    if (newline_size < 4) newline_size = 4;

    /* Pre-size the metadata arena to hold the constant pool and the line
     * offsets at the sizes they start with, so that they share its first
     * block. Half of the input size on top covers what accumulates while
     * parsing, which is mostly comments. */
    if (size <= SIZE_MAX / 2) {
        size_t pool_size = pm_constant_pool_init_size(constant_size);
        size_t offsets_size = newline_size * sizeof(uint32_t);

        if (pool_size <= SIZE_MAX - offsets_size && pool_size + offsets_size <= SIZE_MAX - size / 2) {
            pm_arena_reserve(&parser->metadata_arena, pool_size + offsets_size + size / 2);
        }
    }

    pm_constant_pool_init(&parser->metadata_arena, &parser->constant_pool, constant_size);
    pm_line_offset_list_init(&parser->metadata_arena, &parser->line_offsets, newline_size);

    // If options were provided to this parse, establish them here.
    if (options != NULL) {
        // filepath option
        if (pm_string_length(&options->filepath) > 0) {
            parser->filepath = options->filepath;
        }

        // filepath encoding option
        parser->filepath_encoding = options->filepath_encoding;
        parser->filepath_encoding_ascii_compatible = options->filepath_encoding_ascii_compatible;

        // line option
        parser->start_line = options->line;

        // encoding option
        size_t encoding_length = pm_string_length(&options->encoding);
        if (encoding_length > 0) {
            const uint8_t *encoding_source = pm_string_source(&options->encoding);
            parser_encoding_set(parser, encoding_source, encoding_source + encoding_length);
        }

        // encoding_locked option
        parser->encoding_locked = options->encoding_locked;

        // frozen_string_literal option
        parser->frozen_string_literal = options->frozen_string_literal;

        // command_line option
        parser->command_line = options->command_line;

        // version option
        parser->version = options->version;

        // partial_script
        parser->partial_script = options->partial_script;

        // attach_comments
        parser->attach_comments = options->attach_comments;

        // stack_budget
        parser->stack_budget = options->stack_budget;

        // scopes option
        parser->parsing_eval = options->scopes_count > 0;
        if (parser->parsing_eval) parser->warn_mismatched_indentation = false;

        for (size_t scope_index = 0; scope_index < options->scopes_count; scope_index++) {
            const pm_options_scope_t *scope = pm_options_scope(options, scope_index);
            pm_parser_scope_push(parser, scope_index == 0);

            // Scopes given from the outside are not allowed to have numbered
            // parameters.
            parser->current_scope->parameters = ((pm_scope_parameters_t) scope->forwarding) | PM_SCOPE_PARAMETERS_IMPLICIT_DISALLOWED;

            for (size_t local_index = 0; local_index < scope->locals_count; local_index++) {
                const pm_string_t *local = pm_options_scope_local(scope, local_index);

                const uint8_t *source = pm_string_source(local);
                size_t length = pm_string_length(local);

                uint8_t *allocated = PM_ARENA_ALLOC_ARRAY(&parser->metadata_arena, uint8_t, length);

                // The source can be NULL for hidden locals, so avoid calling memcpy with a
                // NULL pointer (undefined behavior even when the length is 0).
                if (length > 0) memcpy(allocated, source, length);
                pm_parser_local_add_owned(parser, allocated, length);
            }
        }
    }

    // Now that we have established the user-provided options, check if
    // a version was given and parse as the latest version otherwise.
    if (parser->version == PM_OPTIONS_VERSION_UNSET) {
        parser->version = PM_OPTIONS_VERSION_LATEST;
    }

    pm_accepts_block_stack_push(parser, true);

    const uint8_t *shebang = source;
    const uint8_t *newline = next_newline(source, parser->end - source);
    size_t length = (size_t) ((newline ? newline + 1 : parser->end) - source);
    pm_source_line_t line;
    pm_source_line_scan(&line, source, length, true);

    if (line.bom) {
        parser->current.end += 3;

        if (parser->encoding != PM_ENCODING_UTF_8_ENTRY) {
            parser->encoding = PM_ENCODING_UTF_8_ENTRY;
            if (parser->encoding_changed_callback) parser->encoding_changed_callback(parser);
        }
    }

    if (line.shebang != PM_OPTIONS_SHEBANG_NONE) {
        parser->encoding_comment_start = newline ? newline + 1 : NULL;
    }

    if (pm_options_shebang_search_p(options, line.shebang)) {
        while (line.shebang != PM_OPTIONS_SHEBANG_RUBY && newline) {
            shebang = newline + 1;
            pm_line_offset_list_append(&parser->metadata_arena, &parser->line_offsets, U32(shebang - source));
            newline = next_newline(shebang, parser->end - shebang);
            length = (size_t) ((newline ? newline + 1 : parser->end) - shebang);
            pm_source_line_scan(&line, shebang, length, false);
        }

        if (line.shebang == PM_OPTIONS_SHEBANG_RUBY) {
            parser->encoding_comment_start = newline ? newline + 1 : NULL;
            parser->current = (pm_token_t) { .type = PM_TOKEN_EOF, .start = shebang, .end = shebang };
            parser->previous = parser->current;
        } else {
            pm_parser_err(parser, 0, 0, PM_ERR_SCRIPT_NOT_FOUND);
            pm_line_offset_list_clear(&parser->line_offsets);
        }
    }

    if (line.shebang == PM_OPTIONS_SHEBANG_RUBY && (shebang != source || !options || options->main_script)) {
        if (newline) pm_parser_warn_shebang_carriage_return(parser, shebang, length);
        if (line.switches.length && options && options->shebang_callback) {
            pm_parser_init_shebang(parser, options, &line.switches);
        }
    }

    /* Ruby 3.3 requires the comment to be the first non-whitespace on the line. */
    if (parser->version <= PM_OPTIONS_VERSION_CRUBY_3_3 && parser->encoding_comment_start) {
        const uint8_t *cursor = parser->encoding_comment_start;
        if (line.bom) cursor += 3;
        cursor += pm_strspn_inline_whitespace(cursor, parser->end - cursor);
        if (cursor == parser->end || *cursor != '#') parser->encoding_comment_start = NULL;
    }
}

/**
 * Allocate and initialize a parser with the given start and end pointers.
 *
 * The resulting parser must eventually be freed with `pm_parser_free()`. The
 * arena is caller-owned and must outlive the parser — `pm_parser_cleanup()`
 * does not free the arena.
 */
pm_parser_t *
pm_parser_new(pm_arena_t *arena, const uint8_t *source, size_t size, const pm_options_t *options) {
    pm_parser_t *parser = (pm_parser_t *) xmalloc(sizeof(pm_parser_t));
    if (parser == NULL) PRISM_OOM();

    pm_parser_init(arena, parser, source, size, options);
    return parser;
}

/**
 * Free any memory associated with the given parser.
 */
void
pm_parser_cleanup(pm_parser_t *parser) {
    pm_buffer_cleanup(&parser->lex_buffer);
    pm_arena_cleanup(&parser->metadata_arena);
    pm_arena_cleanup(&parser->scratch_arena);
}

/**
 * Free both the memory held by the given parser and the parser itself.
 */
void
pm_parser_free(pm_parser_t *parser) {
    pm_parser_cleanup(parser);
    xfree_sized(parser, sizeof(pm_parser_t));
}

/**
 * Returns true if the given diagnostic ID represents an error that cannot be
 * fixed by appending more input. These are errors where the existing source
 * contains definitively invalid syntax (as opposed to merely incomplete input).
 */
static bool
pm_parse_err_is_fatal(pm_diagnostic_id_t diag_id) {
    switch (diag_id) {
        case PM_ERR_ARRAY_EXPRESSION_AFTER_STAR:
        case PM_ERR_BEGIN_UPCASE_BRACE:
        case PM_ERR_CLASS_VARIABLE_BARE:
        case PM_ERR_END_UPCASE_BRACE:
        case PM_ERR_ESCAPE_INVALID_HEXADECIMAL:
        case PM_ERR_ESCAPE_INVALID_UNICODE_LIST:
        case PM_ERR_ESCAPE_INVALID_UNICODE_SHORT:
        case PM_ERR_EXPRESSION_NOT_WRITABLE:
        case PM_ERR_EXPRESSION_NOT_WRITABLE_SELF:
        case PM_ERR_GLOBAL_VARIABLE_BARE:
        case PM_ERR_HASH_KEY:
        case PM_ERR_HEREDOC_IDENTIFIER:
        case PM_ERR_INSTANCE_VARIABLE_BARE:
        case PM_ERR_INVALID_BLOCK_EXIT:
        case PM_ERR_INVALID_ENCODING_MAGIC_COMMENT:
        case PM_ERR_INVALID_FLOAT_EXPONENT:
        case PM_ERR_INVALID_NUMBER_BINARY:
        case PM_ERR_INVALID_NUMBER_DECIMAL:
        case PM_ERR_INVALID_NUMBER_HEXADECIMAL:
        case PM_ERR_INVALID_NUMBER_OCTAL:
        case PM_ERR_INVALID_NUMBER_UNDERSCORE_TRAILING:
        case PM_ERR_NO_LOCAL_VARIABLE:
        case PM_ERR_PARAMETER_ORDER:
        case PM_ERR_STACK_EXHAUSTED:
        case PM_ERR_STATEMENT_UNDEF:
        case PM_ERR_VOID_EXPRESSION:
            return true;
        default:
            return false;
    }
}

/**
 * Determine whether the source parsed by the given parser could become valid if
 * more input were appended. This is used by tools like IRB to decide whether to
 * prompt for continuation or to display an error.
 *
 * The parser starts with continuable=true. This function scans all errors to
 * detect two categories of non-continuable errors:
 *
 * 1. Fatal errors: errors like invalid number literals or bare global variables
 *    that indicate definitively invalid syntax. These are only considered fatal
 *    if they occur before EOF (at EOF they could be from truncated input, e.g.
 *    `"\x` is an incomplete hex escape).
 *
 * 2. Stray tokens: unexpected_token_ignore and unexpected_token_close_context
 *    errors indicate tokens that don't belong. A stray token is a cascade
 *    effect (and does not prevent continuability) if:
 *
 *    a. A non-stray, non-fatal error appeared earlier in the error list at a
 *       strictly earlier source position (the stray was caused by a preceding
 *       parse failure, e.g. a truncated heredoc), OR
 *    b. The stray token is at EOF, starts after position 0 (there is valid
 *       code before it), and either is a single byte (likely a truncated
 *       token like `\`) or there are non-stray errors elsewhere.
 *
 *    Closing delimiters (`)`, `]`, `}`) at EOF are always genuinely stray —
 *    they are complete tokens and cannot become part of a longer valid
 *    construct by appending more input.
 *
 *    c. The stray token is `=` at the start of a line, which could be the
 *       beginning of `=begin` (an embedded document). The remaining bytes
 *       after `=` may parse as an identifier, so the error is not at EOF,
 *       but the construct is genuinely incomplete.
 */
static void
pm_parse_continuable(pm_parser_t *parser) {
    // If there are no errors then there is nothing to continue.
    if (parser->error_list.size == 0) {
        parser->continuable = false;
        return;
    }

    if (!parser->continuable) return;

    size_t source_length = (size_t) (parser->source_end - parser->start);

    // First pass: check if there are any non-stray, non-fatal errors.
    bool has_non_stray_error = false;
    for (pm_diagnostic_t *error = (pm_diagnostic_t *) parser->error_list.head; error != NULL; error = (pm_diagnostic_t *) error->node.next) {
        if (error->diag_id != PM_ERR_UNEXPECTED_TOKEN_IGNORE && error->diag_id != PM_ERR_UNEXPECTED_TOKEN_CLOSE_CONTEXT && !pm_parse_err_is_fatal(error->diag_id)) {
            has_non_stray_error = true;
            break;
        }
    }

    // Second pass: check each error. We track the minimum source position
    // among non-stray, non-fatal errors seen so far in list order, which
    // lets us detect cascade stray tokens.
    size_t non_stray_min_start = SIZE_MAX;

    for (pm_diagnostic_t *error = (pm_diagnostic_t *) parser->error_list.head; error != NULL; error = (pm_diagnostic_t *) error->node.next) {
        size_t error_start = (size_t) error->location.start;
        size_t error_end = error_start + (size_t) error->location.length;
        bool at_eof = error_end >= source_length;

        // Fatal errors are non-continuable unless they occur at EOF.
        if (pm_parse_err_is_fatal(error->diag_id) && !at_eof) {
            parser->continuable = false;
            return;
        }

        if (error->diag_id == PM_ERR_CLASS_NAME || error->diag_id == PM_ERR_MODULE_NAME) {
            const uint8_t *cursor = parser->start + error_end;

            /* A colon immediately after the name can still become ::. */
            if (parser->end - cursor == 1 && *cursor == ':') cursor++;

            /* A name can continue on the next line, even across line comments. */
            while (cursor < parser->end) {
                cursor += pm_strspn_whitespace(cursor, parser->end - cursor);
                if (cursor == parser->end || *cursor != '#') break;

                const uint8_t *newline = next_newline(cursor, parser->end - cursor);
                cursor = newline == NULL ? parser->end : newline + 1;
            }

            if (cursor < parser->end) {
                parser->continuable = false;
                return;
            }
        }

        // Track non-stray, non-fatal error positions in list order.
        if (error->diag_id != PM_ERR_UNEXPECTED_TOKEN_IGNORE &&
            error->diag_id != PM_ERR_UNEXPECTED_TOKEN_CLOSE_CONTEXT) {
            if (error_start < non_stray_min_start) non_stray_min_start = error_start;
            continue;
        }

        // This is a stray token. Determine if it is a cascade effect
        // of a preceding error or genuinely stray.

        // Rule (a): a non-stray error was seen earlier in the list at a
        // strictly earlier position — this stray is a cascade effect.
        if (non_stray_min_start < error_start) continue;

        // Rule (b): this stray is at EOF with valid code before it.
        // Single-byte stray tokens at EOF (like `\` for line continuation)
        // are likely truncated tokens. Multi-byte stray tokens (like the
        // keyword `end`) need additional evidence that they are cascade
        // effects (i.e. non-stray errors exist elsewhere).
        if (at_eof && error_start > 0) {
            // Exception: closing delimiters at EOF are genuinely stray.
            if (error->location.length == 1) {
                const uint8_t *byte = parser->start + error_start;
                if (*byte == ')' || *byte == ']' || *byte == '}') {
                    parser->continuable = false;
                    return;
                }

                // Single-byte non-delimiter stray at EOF: cascade.
                continue;
            }

            // Multi-byte stray at EOF: cascade only if there are
            // non-stray errors (evidence of a preceding parse failure).
            if (has_non_stray_error) continue;
        }

        // Rule (c): a stray `=` at the start of a line could be the
        // beginning of an embedded document (`=begin`). The remaining
        // bytes after `=` parse as an identifier, so the error is not
        // at EOF, but the construct is genuinely incomplete.
        if (error->location.length == 1) {
            const uint8_t *byte = parser->start + error_start;
            if (*byte == '=' && (error_start == 0 || *(byte - 1) == '\n')) continue;
        }

        // This stray token is genuinely non-continuable.
        parser->continuable = false;
        return;
    }
}

/**
 * Parse the Ruby source associated with the given parser and return the tree.
 */
pm_node_t *
pm_parse(pm_parser_t *parser) {
    parser->stack_base = pm_stack_address();
    pm_node_t *node = parse_program(parser);
    pm_parse_continuable(parser);
    if (parser->attach_comments) pm_comments_attach(parser, node);
    pm_arena_cleanup(&parser->scratch_arena);
    return node;
}

/**
 * Parse a stream of Ruby source and return the tree.
 *
 * Prism is designed around having the entire source in memory at once, but you
 * can stream stdin in to Ruby so we need to support a streaming API.
 */
pm_node_t *
pm_parse_stream(pm_parser_t **parser, pm_arena_t *arena, pm_source_t *source, const pm_options_t *options) {
    bool eof = pm_source_stream_read(source, options);

    pm_parser_t *tmp = pm_parser_new(arena, pm_source_source(source), pm_source_length(source), options);
    pm_node_t *node = pm_parse(tmp);

    /* The stream reader stops at possible markers. Only the lexer knows if
     * the marker is real, even when the preceding source has syntax errors. */
    while (!eof && tmp->data_loc.length == 0) {
        eof = pm_source_stream_read(source, options);

        pm_parser_free(tmp);
        pm_arena_cleanup(arena);

        tmp = pm_parser_new(arena, pm_source_source(source), pm_source_length(source), options);
        node = pm_parse(tmp);
    }

    *parser = tmp;
    return node;
}

#undef PM_CASE_KEYWORD
#undef PM_CASE_OPERATOR
#undef PM_CASE_WRITABLE
#undef PM_STRING_EMPTY

// We optionally support serializing to a binary string. For systems that don't
// want or need this functionality, it can be turned off with the
// PRISM_EXCLUDE_SERIALIZATION define.
#ifndef PRISM_EXCLUDE_SERIALIZATION

static PRISM_INLINE void
pm_serialize_header(pm_buffer_t *buffer, const pm_string_t *filepath_encoding) {
    PM_BUFFER_APPEND_LITERAL(buffer, "PRISM");
    pm_buffer_append_byte(buffer, PRISM_VERSION_MAJOR);
    pm_buffer_append_byte(buffer, PRISM_VERSION_MINOR);
    pm_buffer_append_byte(buffer, PRISM_VERSION_PATCH);
    pm_buffer_append_byte(buffer, PRISM_SERIALIZE_ONLY_SEMANTICS_FIELDS ? 1 : 0);
    pm_buffer_append_byte(buffer, filepath_encoding != NULL ? 1 : 0);
    if (filepath_encoding) pm_serialize_string(filepath_encoding, buffer);
}

/**
 * Serialize the AST represented by the given node to the given buffer.
 */
void
pm_serialize(pm_parser_t *parser, pm_node_t *node, pm_buffer_t *buffer) {
    const pm_string_t *encoding = &parser->filepath_encoding;
    pm_serialize_header(buffer, encoding->length && !pm_encoding_name_equal(parser->encoding, *encoding) ? encoding : NULL);
    pm_serialize_content(parser, node, buffer);
    pm_buffer_append_byte(buffer, '\0');
}

/**
 * Parse and serialize the AST represented by the given source to the given
 * buffer.
 */
void
pm_serialize_parse(pm_buffer_t *buffer, const uint8_t *source, size_t size, const char *data) {
    pm_options_t options = { 0 };
    pm_options_read(&options, data);

    pm_arena_t arena = { 0 };
    pm_parser_t parser;
    pm_parser_init(&arena, &parser, source, size, &options);

    pm_node_t *node = pm_parse(&parser);

    pm_serialize(&parser, node, buffer);

    pm_parser_cleanup(&parser);
    pm_arena_cleanup(&arena);
    pm_options_cleanup(&options);
}

/**
 * Parse and serialize the AST represented by the source that is read out of the
 * given stream into to the given buffer.
 */
void
pm_serialize_parse_stream(pm_buffer_t *buffer, pm_source_t *source, const char *data) {
    pm_arena_t arena = { 0 };
    pm_parser_t *parser;
    pm_options_t options = { 0 };
    pm_options_read(&options, data);

    pm_node_t *node = pm_parse_stream(&parser, &arena, source, &options);
    pm_serialize(parser, node, buffer);

    pm_parser_free(parser);
    pm_arena_cleanup(&arena);
    pm_options_cleanup(&options);
}

/**
 * Parse the given source and format any errors that are encountered into the
 * given buffer using the given format type. If the source parses without any
 * errors, then -1 is returned and the buffer is left empty. Otherwise, the
 * name of the encoding of the source is written to the buffer, followed by a
 * null byte, followed by the formatted errors, and the error level of the
 * error with the highest precedence is returned.
 */
int8_t
pm_serialize_parse_errors_format(pm_buffer_t *buffer, const uint8_t *source, size_t size, const char *data, pm_errors_format_type_t format_type) {
    pm_options_t options = { 0 };
    pm_options_read(&options, data);

    pm_arena_t arena = { 0 };
    pm_parser_t parser;
    pm_parser_init(&arena, &parser, source, size, &options);

    pm_parse(&parser);

    int8_t result = -1;
    if (parser.error_list.size > 0) {
        pm_buffer_append_string(buffer, parser.encoding->name, (size_t) (parser.encoding->name_length + 1));

        result = (int8_t) pm_errors_format(&parser, buffer, format_type);
    }

    pm_parser_cleanup(&parser);
    pm_arena_cleanup(&arena);
    pm_options_cleanup(&options);

    return result;
}

/**
 * Parse and serialize the comments in the given source to the given buffer.
 */
void
pm_serialize_parse_comments(pm_buffer_t *buffer, const uint8_t *source, size_t size, const char *data) {
    pm_options_t options = { 0 };
    pm_options_read(&options, data);

    pm_arena_t arena = { 0 };
    pm_parser_t parser;
    pm_parser_init(&arena, &parser, source, size, &options);

    pm_parse(&parser);
    pm_serialize_header(buffer, NULL);
    pm_serialize_encoding(parser.encoding, buffer);
    pm_buffer_append_varsint(buffer, parser.start_line);
    pm_buffer_append_uint64(buffer, pm_parser_checksum(&parser));
    pm_serialize_line_offset_list(&parser.line_offsets, buffer);
    pm_serialize_comment_list(&parser.comment_list, buffer);

    pm_parser_cleanup(&parser);
    pm_arena_cleanup(&arena);
    pm_options_cleanup(&options);
}

#endif
