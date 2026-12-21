/**
 * @file naraku/match_options.h
 * @group limits.options
 */

#ifndef NARAKU_MATCH_OPTIONS_H
#define NARAKU_MATCH_OPTIONS_H

#include <naraku/common.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The strategies of the memo table of a matching. A matching uses it only after
 * it has backtracked enough times.
 */
typedef enum {
  /**
   * `KEEP_ALL` when `Regexp.linear_time?` is true for the pattern, and otherwise `EVICT`, but a search stops using
   * the memo table when its visits hit too seldom or a record does not fit.
   */
  NK_MEMO_TABLE_STRATEGY_AUTO = 0,
  /** Exceeding `max_memo_table_size` is an error. */
  NK_MEMO_TABLE_STRATEGY_KEEP_ALL,
  /** Exceeding `max_memo_table_size` drops the records of the oldest positions. */
  NK_MEMO_TABLE_STRATEGY_EVICT,
  NK_MEMO_TABLE_STRATEGY_NONE,
} nk_memo_table_strategy_t;

/** The default strategy of the memo table. */
#define NK_DEFAULT_MEMO_TABLE_STRATEGY NK_MEMO_TABLE_STRATEGY_AUTO

/** The default `upgrade_len`. */
#define NK_DEFAULT_UPGRADE_LEN ((size_t)4096)

/** The default `upgrade_ticks`. */
#define NK_DEFAULT_UPGRADE_TICKS ((size_t)10000)

/**
 * The options of the matchings that are not limits, given when the pattern is
 * compiled; a matching may be given options of its own instead. 0 for
 * `upgrade_len` or `upgrade_ticks` compiles the full compile from the start,
 * or, for a matching, upgrades the program at its start. A fast compile that
 * needs no full compile, as that of `abc` or `\d+`, never upgrades.
 */
typedef struct {
  nk_memo_table_strategy_t memo_table;
  /** A matching of a string longer than this upgrades the program from its fast compile to its full compile at the
   * start. */
  size_t upgrade_len;
  /** The total tick limit for the fast compile, checked at the start of a matching and at VM interrupt points.
   */
  size_t upgrade_ticks;
} nk_match_options_t;

/**
 * Returns the default options of the matchings.
 * @memberof nk_match_options_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_match_options_t nk_match_options_default(void) {
  return (nk_match_options_t){
    .memo_table = NK_DEFAULT_MEMO_TABLE_STRATEGY,
    .upgrade_len = NK_DEFAULT_UPGRADE_LEN,
    .upgrade_ticks = NK_DEFAULT_UPGRADE_TICKS,
  };
}

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_MATCH_OPTIONS_H
