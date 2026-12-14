#ifndef NARAKU_INTERNAL_ENGINE_MEMO_H
#define NARAKU_INTERNAL_ENGINE_MEMO_H

#include <naraku/error.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/state.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INK_MEMO_CHUNK_SHIFT 6

/** From this many visits of a memo table on, a search that gives it up does so at an interrupt point once fewer than
 * 1 in `INK_MEMO_GIVE_UP_RATIO` have hit, and tries a new one after as many visits, twice as many each time. */
#define INK_MEMO_GIVE_UP_VISITS ((size_t)16384)
#define INK_MEMO_GIVE_UP_RATIO ((size_t)64)

typedef enum {
  /** The key is recorded now, or waits. */
  INK_MEMO_NEW,
  INK_MEMO_HIT,
  INK_MEMO_SKIP,
  /** The table cannot hold a chunk, and the matching does not use it any more. */
  INK_MEMO_OFF,
} ink_memo_result_t;

// Inline: a search is short in a scan of many matches.

void ink_memo_free(ink_memo_table_t* memo);

void ink_memo_clear(ink_match_state_t* state);

void ink_memo_stop(ink_match_state_t* state);

void ink_memo_give_up(ink_match_state_t* state);

/**
 * Empties the memo table given up for a new start, under entries never recorded in place of those dropped at the
 * stop, whose heights the groups open across the start hold. Returns false if they do not fit.
 */
bool ink_memo_retry(ink_match_state_t* state);

void ink_memo_free_chunks_below(ink_memo_table_t* memo, size_t pos);

/** Returns an error if the memo table must be used but is over the limit. */
nk_error_t ink_memo_start(ink_match_state_t* state, const ink_program_body_t* prog, size_t len, bool* on);

/** Only for a program without memo locations in lookbehinds, which does not read them again. */
static inline void ink_memo_release_below(ink_memo_table_t* memo, size_t pos) {
  if (memo->lo < memo->hi && memo->lo < pos >> INK_MEMO_CHUNK_SHIFT) {
    ink_memo_free_chunks_below(memo, pos);
  }
}

void ink_memo_free_chunks_from(ink_memo_table_t* memo, size_t pos);

/** The caller's tries of a backward search, this one and those before it, read no position from `pos` on. */
static inline void ink_memo_release_from(ink_memo_table_t* memo, size_t pos) {
  if (memo->lo < memo->hi && memo->hi > (pos + 63) >> INK_MEMO_CHUNK_SHIFT) {
    ink_memo_free_chunks_from(memo, pos);
  }
}

static inline void ink_memo_clear_column(ink_memo_table_t* memo, size_t pos) {
  size_t c = pos >> INK_MEMO_CHUNK_SHIFT;
  if (c < memo->lo || c >= memo->hi || memo->chunks[c] == NULL) {
    return;
  }
  uint64_t* words = memo->chunks[c];
  uint64_t mask = ~(UINT64_C(1) << (pos & 63));
  for (size_t k = 0; k < memo->chunk_words; k++) {
    words[k] &= mask;
  }
}

typedef enum {
  INK_MEMO_FRESH,
  INK_MEMO_AGAIN_AFTER,
  INK_MEMO_AGAIN_BEFORE,
} ink_memo_again_t;

static inline void ink_memo_begin_search(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  size_t len,
  size_t start,
  size_t begin,
  ink_memo_again_t again
) {
  if (
    again != INK_MEMO_FRESH && state->memo.prog == prog && (!prog->reads_begin || state->memo.begin == begin) &&
    (state->memo.open_pos == SIZE_MAX || (again == INK_MEMO_AGAIN_AFTER && start >= state->memo.open_pos))
  ) {
    state->memo.top = 0;
    ink_memo_table_t* memo = state->extra != NULL ? &state->extra->memo : NULL;
    if (memo != NULL && memo->lo < memo->hi) {
      if (start == state->memo.open_pos) {
        ink_memo_clear_column(memo, start);
      }
      if (again == INK_MEMO_AGAIN_AFTER && !prog->memo_backward) {
        ink_memo_release_below(memo, start);
      }
    }
  } else {
    ink_memo_clear(state);
    size_t keys = prog->memo_countdown_keys;
    state->visits_left = keys == 0 || len >= SIZE_MAX / keys ? SIZE_MAX : (len + 1) * keys;
    state->visits = 0;
    state->memo.prog = prog;
    state->memo.begin = begin;
  }
}

/**
 * A matching that stopped at an error leaves keys wrongly recorded as failed
 * anywhere before where it stopped; a match leaves them at its end at most.
 */
static inline void ink_memo_end_search(ink_match_state_t* state, nk_error_t err, bool matched) {
  if (err != NK_SUCCESS) {
    state->memo.prog = NULL;
  } else {
    state->memo.open_pos = matched ? state->regs[1] : SIZE_MAX;
  }
}

static inline uint64_t*
ink_memo_plain_words(const ink_memo_table_t* memo, const ink_program_body_t* prog, uint32_t m, size_t pos) {
  size_t c = pos >> INK_MEMO_CHUNK_SHIFT;
  if (prog->memo_plain_keys[m] == SIZE_MAX || c < memo->lo || c >= memo->hi) {
    return NULL;
  }
  return memo->chunks[c];
}

/** `level` counts from 1, the outermost. */
uint32_t ink_memo_atomics(const ink_program_body_t* prog, uint32_t m, uint32_t level, uint32_t* count);

ink_memo_result_t ink_memo_settle(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  size_t height,
  bool ended,
  const ink_trail_t* trail,
  size_t ttop,
  const size_t* caps,
  nk_error_t* err
);

/** Relies on the heights of the waiting keys not going down from the bottom of the stack. */
ink_memo_result_t
ink_memo_settle_failed(ink_match_state_t* state, const ink_program_body_t* prog, size_t ctop, nk_error_t* err);

void ink_memo_commit(ink_match_state_t* state, size_t height, uint32_t atomic, size_t cut);

/** Sets `*err` if it returns `INK_MEMO_OFF` for an error. */
ink_memo_result_t ink_memo_visit(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  uint32_t m,
  const size_t* counts,
  const size_t* loop_pos,
  const size_t* caps,
  const size_t* starts,
  const size_t* nearest,
  size_t nearest_stride,
  size_t pos,
  size_t height,
  size_t trail,
  uint32_t* value,
  nk_error_t* err
);

void ink_absences_free(ink_absences_t* absences);

nk_error_t ink_absences_begin_search(
  ink_match_state_t* state,
  const ink_program_body_t* prog,
  size_t len,
  size_t start,
  bool again
);

/** Returns false if the end is neither known nor found by the DFAs. */
bool ink_absence_nearest(
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const ink_program_body_t* prog,
  uint32_t k,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t* end,
  nk_error_t* err
);

nk_error_t
ink_absence_keep(ink_match_state_t* state, const ink_program_body_t* prog, uint32_t k, size_t pos, size_t end);

#endif
