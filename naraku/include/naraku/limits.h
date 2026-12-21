/**
 * @file naraku/limits.h
 * @group limits.bounds
 */

#ifndef NARAKU_LIMITS_H
#define NARAKU_LIMITS_H

#include <naraku/common.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NK_DEFAULT_MAX_INTERVAL_BOUND 100000u
#define NK_DEFAULT_MAX_PARSE_DEPTH 1000u
#define NK_DEFAULT_MAX_PARSE_ARENA_SIZE ((size_t)1 << 30)
#define NK_DEFAULT_MAX_PARSE_STACK_SIZE SIZE_MAX
#define NK_DEFAULT_MAX_NFA_SIZE ((size_t)1 << 20)
#define NK_DEFAULT_MAX_DFA_CACHE_SIZE ((size_t)2 << 20)
#define NK_DEFAULT_MAX_PIKE_CACHE_SIZE ((size_t)2 << 20)
#define NK_DEFAULT_MAX_MATCH_STACK_SIZE ((size_t)64 << 20)
#define NK_DEFAULT_MAX_MEMO_TABLE_SIZE ((size_t)64 << 20)
#define NK_DEFAULT_MATCH_TIMEOUT_NS 0u

/**
 * The limits of parsing and compiling a pattern, and of the caches of its
 * programs. A pattern may lower a limit by its switch at its head.
 */
typedef struct {
  uint32_t max_interval_bound;
  /** Of groups and character classes; `(?i)` nests the rest of its group. */
  uint32_t max_parse_depth;
  /** In bytes. */
  size_t max_parse_arena_size;
  /** In bytes from the stack base of the options; `SIZE_MAX` does not check it. */
  size_t max_parse_stack_size;
  /** In bytes; a pattern whose NFA would be larger backtracks, or fails to compile with `(**no_backtrack)`. */
  size_t max_nfa_size;
  /** In bytes for each DFA; exceeding it drops the states without an error. */
  size_t max_dfa_cache_size;
  /** In bytes for the table of the character classes of the Pike VM; exceeding it drops the rows without an error. */
  size_t max_pike_cache_size;
} nk_pattern_limits_t;

/**
 * Returns the default limits of reading a pattern.
 * @memberof nk_pattern_limits_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_pattern_limits_t nk_pattern_limits_default(void) {
  return (nk_pattern_limits_t){
    .max_interval_bound = NK_DEFAULT_MAX_INTERVAL_BOUND,
    .max_parse_depth = NK_DEFAULT_MAX_PARSE_DEPTH,
    .max_parse_arena_size = NK_DEFAULT_MAX_PARSE_ARENA_SIZE,
    .max_parse_stack_size = NK_DEFAULT_MAX_PARSE_STACK_SIZE,
    .max_nfa_size = NK_DEFAULT_MAX_NFA_SIZE,
    .max_dfa_cache_size = NK_DEFAULT_MAX_DFA_CACHE_SIZE,
    .max_pike_cache_size = NK_DEFAULT_MAX_PIKE_CACHE_SIZE,
  };
}

/**
 * The limits of a matching. A matching that can go on within a limit does so
 * instead of an error. A pattern may lower a limit by its switch at its head.
 */
typedef struct {
  /** In bytes; `SIZE_MAX` does not check it. */
  size_t max_match_stack_size;
  /** In bytes, with the tables of the absence operators; `SIZE_MAX` does not check it. */
  size_t max_memo_table_size;
  /** 0 for no timeout; the switch `(*timeout=...)` is in seconds. */
  uint64_t match_timeout_ns;
} nk_match_limits_t;

/**
 * Returns the default limits of a matching.
 * @memberof nk_match_limits_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_match_limits_t nk_match_limits_default(void) {
  return (nk_match_limits_t){
    .max_match_stack_size = NK_DEFAULT_MAX_MATCH_STACK_SIZE,
    .max_memo_table_size = NK_DEFAULT_MAX_MEMO_TABLE_SIZE,
    .match_timeout_ns = NK_DEFAULT_MATCH_TIMEOUT_NS,
  };
}

/**
 * A monotonic clock in nanoseconds, for the timeout. Naraku reads no clock of
 * its own. A matching without a timeout does not call it.
 * @group match
 */
typedef uint64_t (*nk_clock_t)(void* user_data);

/**
 * An interrupt check, called from time to time during a matching: true stops
 * it with `NK_ERR_MATCH_INTERRUPTED`.
 * @group match
 */
typedef bool (*nk_interrupt_check_t)(void* user_data);

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_LIMITS_H
