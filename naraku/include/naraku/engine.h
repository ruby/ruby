/**
 * @file naraku/engine.h
 * @group compile
 */

#ifndef NARAKU_ENGINE_H
#define NARAKU_ENGINE_H

#include <naraku/common.h>
#include <naraku/encoding.h>
#include <naraku/error.h>
#include <naraku/limits.h>
#include <naraku/match_options.h>
#include <naraku/syntax.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A regular expression parsed and checked, with its options and its encoding.
 * It keeps its source and its parse result, from which `nk_program_new` makes
 * the programs of the encodings until `nk_pattern_release_parse_result`.
 * @kikyo free: nk_pattern_free
 */
typedef struct nk_pattern nk_pattern_t;

/**
 * The options of a pattern. `no_backtrack` and `must_be_memoizable` act as
 * `(**no_backtrack)` and `(**must_be_memoizable)` at the head of the pattern;
 * `fixed_encoding` and `no_encoding` are those of `Regexp::FIXEDENCODING` and
 * `Regexp::NOENCODING`, whose encoding the caller gives as ASCII-8BIT.
 */
typedef struct {
  nk_parser_options_t parser_options;
  nk_match_limits_t match_limits;
  nk_match_options_t match_options;
  bool no_backtrack;
  bool must_be_memoizable;
  bool fixed_encoding;
  bool no_encoding;
} nk_pattern_options_t;

/**
 * Returns the default options of a pattern.
 * @memberof nk_pattern_options_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_pattern_options_t nk_pattern_options_default(void) {
  return (nk_pattern_options_t){
    .parser_options = nk_parser_options_default(),
    .match_limits = nk_match_limits_default(),
    .match_options = nk_match_options_default(),
    .no_backtrack = false,
    .must_be_memoizable = false,
    .fixed_encoding = false,
    .no_encoding = false,
  };
}

/**
 * A pattern compiled for an encoding.
 * @kikyo free: nk_program_free
 * @kikyo size: nk_program_size
 */
typedef struct nk_program nk_program_t;

/**
 * The head of every program, which `nk_program_release_fast_compile` reads and
 * whose fields the caller does not touch.
 * @kikyo opaque
 */
typedef struct {
  bool fast_compile_body_held;
} nk_program_head_t;

/**
 * The settings of a matching, where NULL is as a zeroed one.
 * @group match
 */
typedef struct {
  /** NULL for those of the program. */
  const nk_match_limits_t* match_limits;
  /** NULL for those of the program. */
  const nk_match_options_t* match_options;
  /** NULL for no timeout. */
  nk_clock_t clock;
  void* clock_data;
  /** NULL for none. */
  nk_interrupt_check_t interrupt_check;
  void* interrupt_data;
} nk_match_settings_t;

/**
 * The position of a group that is not set.
 * @group match
 */
#define NK_UNSET SIZE_MAX

/**
 * Two positions between the bytes, `begin` not after `end`. A match or a group
 * is the bytes between them, as `str[begin...end]` of Ruby.
 * @group match
 */
typedef struct {
  size_t begin;
  size_t end;
} nk_span_t;

/**
 * A match, in bytes.
 * @group match
 */
typedef struct {
  /** Given by the caller: the whole match, and then each group; NK_UNSET in both for a group not set. */
  nk_span_t* captures;
  /** Where the matching began, before the match if `\K` moved its beginning. */
  size_t tried_at;
} nk_match_t;

/**
 * A series of matches in one string, as `String#scan` takes them.
 * @kikyo init: nk_match_iter_init
 * @kikyo destroy: nk_match_iter_destroy
 * @group match
 */
typedef struct {
#if defined(__GNUC__) || defined(__clang__)
  unsigned char opaque[280] __attribute__((aligned(8)));
#else
  uint64_t opaque[35];
#endif
} nk_match_iter_t;

/** A name of groups, in the bytes of the pattern, and the numbers of its groups in ascending order. */
typedef struct {
  const uint8_t* name;
  size_t name_len;
  const uint32_t* group_nums;
  size_t num_groups;
} nk_group_name_t;

/**
 * Parses the `source_len` bytes of `source` in `enc`, checks it, and fixes its
 * encoding or not. It builds what it needs into `encoding_cache`, which may be
 * NULL, as `nk_match` does. On an error of parsing or of the checks, which
 * every encoding of a program has, there is no pattern; `*out_error` (if not
 * NULL) is the error with its place, or `NK_SUCCESS` for none, such as on an
 * error of the memory. The errors of compiling a program, which the encoding
 * may change, are those of `nk_program_new`.
 *
 * With `out_single_walk_program` not NULL, a pattern that the single-walk
 * compile takes is compiled by it into `*out_single_walk_program` for `enc`,
 * or for UTF-8 or ASCII-8BIT if an escape promoted the pattern to it; for
 * another pattern, `*out_single_walk_program` is NULL on success.
 * @kikyo owned: out_pattern, out_single_walk_program
 * @kikyo nullable: encoding_cache
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_pattern_new(
  const uint8_t* source,
  size_t source_len,
  const nk_encoding_t* enc,
  nk_pattern_options_t options,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_pattern_t** out_pattern,
  nk_program_t** out_single_walk_program
);

/** Frees the pattern; its programs live on. */
NARAKU_EXPORTED_FUNCTION
void nk_pattern_free(nk_pattern_t* pattern);

/**
 * Frees the parse result that the pattern keeps, after which `nk_program_new`
 * parses the source again, and does nothing if it is freed. The caller ensures
 * that no other call with the pattern, such as `nk_program_new`, is running.
 */
NARAKU_EXPORTED_FUNCTION
void nk_pattern_release_parse_result(nk_pattern_t* pattern);

/**
 * Returns the encoding of the pattern: US-ASCII if it is not fixed, and UTF-8
 * or ASCII-8BIT for a pattern that a Unicode escape or an escape of a byte
 * promoted to it, as Ruby shows them.
 */
NARAKU_EXPORTED_FUNCTION
const nk_encoding_t* nk_pattern_encoding(const nk_pattern_t* pattern);

/** Returns whether the encoding of the pattern is fixed, by the options or by what the pattern writes. */
NARAKU_EXPORTED_FUNCTION
bool nk_pattern_fixed_encoding(const nk_pattern_t* pattern);

/**
 * Returns whether `nk_program_new` may return an error of the pattern, one that
 * the encoding of a program may change, but not an error of the limits.
 */
NARAKU_EXPORTED_FUNCTION
bool nk_pattern_may_have_program_errors(const nk_pattern_t* pattern);

/**
 * Sets `*out_enc` to the encoding in which the pattern matches a string in
 * `str_enc`, or returns `NK_ERR_INCOMPATIBLE_ENCODING`. `ascii_only` tells
 * whether every byte of the string is below 0x80; it is read only for a pattern
 * of a fixed encoding.
 * @kikyo borrowed: out_enc, static
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_pattern_matching_encoding(
  const nk_pattern_t* pattern,
  const nk_encoding_t* str_enc,
  bool ascii_only,
  const nk_encoding_t** out_enc
);

/** Returns the number of the capture groups, which a match has after the whole match. */
NARAKU_EXPORTED_FUNCTION
size_t nk_pattern_num_captures(const nk_pattern_t* pattern);

/**
 * Returns the names of the groups in the order of their first groups, and
 * their number in `*out_len`; none without a named group. They live as long as
 * the pattern.
 */
NARAKU_EXPORTED_FUNCTION
const nk_group_name_t* nk_pattern_group_names(const nk_pattern_t* pattern, size_t* out_len);

/**
 * Returns the number of the group that the `name_len` bytes of `name` refer to,
 * or 0 if no group has the name: of the groups of the name, the one of the
 * largest number that `match` sets, or the largest one if `match` is NULL or
 * sets none.
 */
NARAKU_EXPORTED_FUNCTION
uint32_t
nk_pattern_group_number(const nk_pattern_t* pattern, const uint8_t* name, size_t name_len, const nk_match_t* match);

/**
 * Returns the warnings of the pattern, in its encoding (`nk_pattern_encoding`),
 * and their number in `*out_len`. They live as long as the pattern.
 */
NARAKU_EXPORTED_FUNCTION
const nk_parser_warning_t* nk_pattern_warnings(const nk_pattern_t* pattern, size_t* out_len);

/** Returns the execution settings specified at the head of the pattern. They live as long as the pattern. */
NARAKU_EXPORTED_FUNCTION
const nk_execution_settings_t* nk_pattern_execution_settings(const nk_pattern_t* pattern);

/**
 * Makes a program of the pattern for the strings in `enc`, from the parse
 * result that the pattern keeps, or from its source parsed again after
 * `nk_pattern_release_parse_result`, with the same program and the same error.
 * `*out_error` (if not NULL) is the error with its place, one that the encoding
 * may change, or `NK_SUCCESS` for none. It builds what it needs into
 * `encoding_cache`, which may be NULL, as `nk_match` does.
 * @kikyo owned: out_program
 * @kikyo nullable: encoding_cache
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_program_new(
  const nk_pattern_t* pattern,
  const nk_encoding_t* enc,
  nk_encoding_cache_t* encoding_cache,
  nk_parser_error_t* out_error,
  nk_program_t** out_program
);

/** Frees the program. */
NARAKU_EXPORTED_FUNCTION
void nk_program_free(nk_program_t* program);

/**
 * `nk_program_release_fast_compile` where the program holds the body of the
 * fast compile.
 * @kikyo skip: called by nk_program_release_fast_compile
 */
NARAKU_EXPORTED_FUNCTION
void nk_program_release_fast_compile_body(nk_program_t* program);

/**
 * Frees the body of the fast compile that an upgrade has replaced, and does
 * nothing if there is none. The caller ensures that no matching begun before the
 * upgrade is still running.
 */
static inline void nk_program_release_fast_compile(nk_program_t* program) {
  const nk_program_head_t* head = (const nk_program_head_t*)(const void*)program;
#if defined(__GNUC__) || defined(__clang__)
  bool held = __atomic_load_n(&head->fast_compile_body_held, __ATOMIC_RELAXED);
#else
  bool held = *(const volatile bool*)&head->fast_compile_body_held;
#endif
  if (held) {
    nk_program_release_fast_compile_body(program);
  }
}

/**
 * Upgrades a fast compile that needs its full compile and frees its body, makes
 * every cache that the matchings of the program may use, and returns whether
 * the program is stateless: not, from the first try on, if the caches would
 * exceed their limits. The caller ensures that no other matching is running
 * with the program.
 */
NARAKU_EXPORTED_FUNCTION
bool nk_program_complete(nk_program_t* program);

/**
 * Returns whether the matchings write nothing to the program, so that several
 * threads may match with it at once: from the start for a program that needs
 * no cache and no upgrade, as the fast compile of `abc` or `\d+`.
 */
NARAKU_EXPORTED_FUNCTION
bool nk_program_stateless(const nk_program_t* program);

/** Returns the number of the capture groups, which a match has after the whole match. */
NARAKU_EXPORTED_FUNCTION
size_t nk_program_num_captures(const nk_program_t* program);

/**
 * Returns whether a matching uses the memo table at every branch, or the program
 * does not backtrack, as `Regexp.linear_time?`. A counted repetition still takes
 * time with its bounds.
 */
NARAKU_EXPORTED_FUNCTION
bool nk_program_linear_time(const nk_program_t* program);

/** Returns the bytes that the program takes. */
NARAKU_EXPORTED_FUNCTION
size_t nk_program_size(const nk_program_t* program);

/**
 * Returns the limits of the matchings of the program, those of the pattern
 * options lowered by the execution settings. They live as long as the program.
 */
NARAKU_EXPORTED_FUNCTION
const nk_match_limits_t* nk_program_match_limits(const nk_program_t* program);

/**
 * Returns the options of the matchings of the program, those of the pattern
 * options unless the execution settings write them. They live as long as the program.
 */
NARAKU_EXPORTED_FUNCTION
const nk_match_options_t* nk_program_match_options(const nk_program_t* program);

/**
 * Tries the boundaries of the characters from `starts.begin`, which is one of
 * them (the result is undefined otherwise), to `starts.end` in turn, but none
 * after `len`, and sets `*match` to the first match, with `\G` at
 * `starts.begin`; the matches read the string beyond `starts` as they need.
 * With `whole_match_only`, it sets only `tried_at` and the whole match, the
 * first of `captures`, which may hold only that one; with `match` NULL, it only
 * tells in `*out_matched` whether a match exists. On an error, such as a
 * timeout, `*out_matched` is false. It builds what it needs into
 * `encoding_cache`, or if that is NULL, into a cache of its own that it frees.
 * @group match
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_match(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
);

/**
 * Matches as `nk_match` does, but tries the boundaries of the characters from the
 * last one not after `starts.end` down to `starts.begin`, as `String#rindex`
 * does, with `\G` at `starts.end`.
 * @group match
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_match_backward(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
);

/**
 * Initializes `iter` for the matches in `str` that `nk_match_iter_next` takes in
 * turn, with the arguments of `nk_match`. Keep the program, the settings with
 * what they point to, the callback data and the string unchanged and alive
 * until `nk_match_iter_destroy`, and do not move `iter` until then.
 * @kikyo retain: program, settings, encoding_cache, str
 * @kikyo nullable: encoding_cache
 * @group match
 */
NARAKU_EXPORTED_FUNCTION
void nk_match_iter_init(
  nk_match_iter_t* iter,
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only
);

/**
 * Sets `*match` to the next match as `nk_match` does: first from `starts.begin`,
 * then from the end of the previous match, or from the character after it if
 * the previous one read nothing, with `\G` at that end and without a match the
 * same as the previous one; none is tried from after `starts.end`.
 * @group match
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_match_iter_next(nk_match_iter_t* iter, nk_match_t* match, bool* out_matched);

/**
 * Frees what the matchings have allocated in `iter`, but not `iter`.
 * @kikyo skip: called by the MatchIter finalizer
 * @group match
 */
NARAKU_EXPORTED_FUNCTION
void nk_match_iter_destroy(nk_match_iter_t* iter);

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_ENGINE_H
