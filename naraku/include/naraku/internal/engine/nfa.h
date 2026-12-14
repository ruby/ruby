#ifndef NARAKU_INTERNAL_ENGINE_NFA_H
#define NARAKU_INTERNAL_ENGINE_NFA_H

#include <naraku/error.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/interrupt.h>
#include <naraku/internal/engine/prefilter.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/** An array in the pool, or, for a program without groups to record, the position the thread was tried from. */
typedef size_t ink_pike_cap_t;

typedef struct {
  /** `UINT32_MAX` to set the slots of the path back to `cap`. */
  uint32_t state;
  bool owned;
  ink_pike_cap_t cap;
} ink_pike_frame_t;

typedef struct {
  uint32_t state;
  ink_pike_cap_t cap;
} ink_pike_thread_t;

/** Allocated with its arrays in one block, `bytes` after it. */
typedef struct {
  uint32_t* marks[2];
  ink_pike_thread_t* threads[2];
  ink_pike_frame_t* stack;
  size_t* pool;
  uint32_t* refs;
  uint32_t* free_list;
  size_t* best;
  size_t cap_states;
  size_t cap_slots;
  size_t bytes;
  uint32_t stamp;
} ink_pike_buffers_t;

void ink_pike_buffers_free(ink_pike_buffers_t* buf);

typedef struct {
  const ink_program_body_t* prog;
  size_t states;
  uint32_t count;
  uint64_t* rows;
  uint32_t* slots;
  size_t words;
  size_t num_rows;
  size_t cap_rows;
  size_t limit;
  size_t bytes;
  size_t drops;
  bool frozen;
} ink_pike_classes_t;

void ink_pike_classes_free(ink_pike_classes_t* classes);

nk_error_t ink_pike_complete(ink_pike_classes_t* classes, const ink_program_body_t* prog, bool* fits);

/** `code` must be valid. */
static inline uint32_t ink_class_of_code(const ink_program_body_t* prog, uint32_t code, size_t* range) {
  if (code < 0x80) {
    return prog->ascii_classes[code];
  }
  const uint32_t* ranges = prog->alphabet.ranges;
  size_t n = prog->alphabet.num_ranges;
  const uint32_t* r = &ranges[2 * *range];
  if (r[0] <= code && (*range + 1 == n || code < r[2])) {
    return r[1];
  }
  size_t lo = 0;
  size_t hi = n;
  while (hi - lo > 1) {
    size_t mid = lo + (hi - lo) / 2;
    if (code < ranges[2 * mid]) {
      hi = mid;
    } else {
      lo = mid;
    }
  }
  *range = lo;
  return ranges[2 * lo + 1];
}

/** A NULL `match` only tells in `*matched` whether a match exists. */
nk_error_t ink_pike_search(
  const ink_program_body_t* prog,
  ink_pike_buffers_t** buf,
  ink_program_cache_t* cache,
  ink_interrupt_state_t* interrupt,
  size_t stack_limit,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  nk_match_t* match,
  bool* matched
);

/** `ink_pike_search` that sets only the whole match and `tried_at`. */
nk_error_t ink_pike_find(
  const ink_program_body_t* prog,
  ink_pike_buffers_t** buf,
  ink_program_cache_t* cache,
  ink_interrupt_state_t* interrupt,
  size_t stack_limit,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  nk_match_t* match,
  bool* matched
);

#define INK_DFA_MAX_LOOKS 8

typedef struct {
  uint32_t at;
  uint32_t len;
  uint32_t ctx;
} ink_dfa_state_t;

typedef struct ink_dfa_utf_8 ink_dfa_utf_8_t;

typedef struct {
  const ink_program_body_t* prog;
  bool reverse;
  bool usable;
  /** Whether the DFA reads UTF-8 by the characters and may read it by the bytes later. */
  bool may_read_bytes;
  /** Twice how the DFA reads (by the characters for good, watching for the switch to the bytes, or by the bytes), plus
   * 1 if it skips by the prefilter. */
  uint8_t loops;
  uint32_t num_classes;
  uint32_t shift;
  /** The classes, then the classes of the bytes from 0x80 once the DFA reads UTF-8 by its bytes. */
  uint32_t num_cols;
  uint32_t close_multibytes;
  uint32_t num_partials;
  /** NULL until the DFA reads UTF-8 by its bytes. */
  ink_dfa_utf_8_t* utf_8;
  size_t last_multibyte;
  size_t num_nfa_states;
  ink_dfa_state_t* states;
  size_t num_states;
  size_t cap_states;
  uint32_t* trans;
  size_t trans_cap;
  uint32_t* pool;
  size_t pool_len;
  size_t pool_cap;
  uint32_t* table;
  size_t table_cap;
  uint32_t* class_bits;
  uint32_t word_sets[INK_DFA_MAX_LOOKS];
  uint32_t num_word_sets;
  uint32_t peek_tables[INK_DFA_MAX_LOOKS];
  uint32_t num_peek_tables;
  uint32_t key_mask;
  bool skips;
  uint32_t start_ctx;
  uint32_t start_row;
  uint32_t initial_ctx[2];
  uint32_t initial_root[2];
  uint32_t initial_row[2];
  uint32_t* initial_roots;
  size_t num_initial_roots;
  uint32_t* initial_rows;
  size_t limit;
  size_t bytes;
  size_t drops;
  bool frozen;
  uint32_t all_ctx;
  uint32_t all_row;
} ink_dfa_t;

#define INK_DFA_SHORT_SKIP 16
#define INK_DFA_SHORT_SKIPS_TO_PAUSE 2
#define INK_DFA_MIN_PAUSE 16
#define INK_DFA_MAX_PAUSE 4096

/** The skips by the prefilter shorter than `INK_DFA_SHORT_SKIP` in a row, `shorts` before one of `skipped` bytes. */
static inline size_t ink_dfa_short_skips(size_t shorts, size_t skipped) {
  return skipped < INK_DFA_SHORT_SKIP ? shorts + 1 : 0;
}

/**
 * The bytes that a search reads before it skips by the prefilter again, after
 * `shorts` short skips in a row: the McClellan DFA of Hyperscan pauses its
 * acceleration after a short skip, but for a fixed length.
 */
static inline size_t ink_dfa_pause(size_t shorts) {
  if (shorts < INK_DFA_SHORT_SKIPS_TO_PAUSE) {
    return 0;
  }
  size_t doublings = shorts - INK_DFA_SHORT_SKIPS_TO_PAUSE;
  return doublings < 32 && ((size_t)INK_DFA_MIN_PAUSE << doublings) < INK_DFA_MAX_PAUSE
           ? (size_t)INK_DFA_MIN_PAUSE << doublings
           : INK_DFA_MAX_PAUSE;
}

void ink_dfa_free(ink_dfa_t* dfa);

nk_error_t ink_dfa_complete(
  ink_dfa_t* dfa,
  const ink_program_body_t* prog,
  bool reverse,
  const uint32_t* roots,
  size_t num_roots,
  bool at_end_of_previous_match,
  bool* fits
);

typedef struct {
  uint32_t* marks;
  uint32_t* list;
  uint32_t* next;
  uint32_t* saved;
  uint32_t* stack;
  size_t num_nfa_states;
  uint32_t stamp;
} ink_dfa_scratch_t;

void ink_dfa_scratch_free(ink_dfa_scratch_t** scratch);

#define INK_DFA_FORWARD 0
#define INK_DFA_REVERSE 1
#define INK_DFA_ABSENCE_FORWARD 2
#define INK_DFA_ABSENCE_REVERSE 3
#define INK_DFA_ROLES 4

struct ink_program_cache {
  ink_dfa_t dfas[INK_DFA_ROLES];
  ink_pike_classes_t classes;
};

typedef enum {
  INK_DFA_NO_MATCH,
  INK_DFA_MATCH,
  INK_DFA_GAVE_UP,
} ink_dfa_result_t;

// The tries for where a match begins read up to the square of this many bytes.
#define INK_DFA_MAX_TRIES_REACH 256

// Whether a search by the DFA finds where a match begins: by the reverse DFA, or
// by the tries from where a match of a bounded length may begin, in a scheme
// where the head of a character is found from the bytes near it.
static inline bool ink_dfa_finds_begin(const ink_program_body_t* prog) {
  return (prog->scheme_flags & NK_SCHEME_FLAG_SELF_SYNC) != 0 &&
         (prog->reverse_nfa.num_states > 0 || prog->prefilter.max_reach <= INK_DFA_MAX_TRIES_REACH);
}

// `\G` after where the search begins; reading backward in a scheme where the
// head of a character is not found from the bytes near it.
static inline bool
ink_dfa_reads(const ink_program_body_t* prog, bool anchored, size_t start, size_t end_of_previous_match) {
  return prog->alphabet.num_classes > 0 && !(prog->reads_begin && end_of_previous_match > start) &&
         (anchored || ink_dfa_finds_begin(prog));
}

/**
 * `*begin` is the beginning of the first try that matched, before `\K`; with
 * `exists`, only `*result` tells of the match. With `give_up_on_overread`, it
 * gives up if it reads on too far after a match. With `begin_only`, where a
 * match at the first position to try would be the leftmost one, it gives that
 * position in `*begin` and `SIZE_MAX` in `*end` without reading, for the caller
 * to try.
 */
nk_error_t ink_dfa_search(
  const ink_program_body_t* prog,
  ink_program_cache_t* cache,
  ink_match_state_t* state,
  ink_prefilter_cursor_t* cursor,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  bool exists,
  bool give_up_on_overread,
  bool begin_only,
  size_t* begin,
  size_t* end,
  ink_dfa_result_t* result
);

/** `ink_dfa_search` for a program of `INK_SEARCH_BEFORE_NEEDLE`, from a position that the prefilter let it try. */
nk_error_t ink_dfa_search_before_needle(
  const ink_program_body_t* prog,
  ink_program_cache_t* cache,
  ink_match_state_t* state,
  ink_prefilter_cursor_t* cursor,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  bool exists,
  bool give_up_on_overread,
  bool begin_only,
  size_t* begin,
  size_t* end,
  ink_dfa_result_t* result
);

/** Gives up in a scheme where the head of a character is not found from the bytes near it. */
nk_error_t ink_dfa_first(
  const ink_program_body_t* prog,
  ink_dfa_t* dfa,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  bool reverse,
  uint32_t root,
  size_t pos,
  size_t bound,
  size_t* found,
  ink_dfa_result_t* result
);

/**
 * For a program whose matches end at the end of the string, `*begin` is the
 * first position from `start` up to `last_start` where a match begins, as
 * `ink_dfa_search` gives it.
 */
nk_error_t ink_dfa_from_end(
  const ink_program_body_t* prog,
  ink_program_cache_t* cache,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t* begin,
  ink_dfa_result_t* result
);

/** The caller checks that the position found is a boundary of the characters read forward. */
nk_error_t ink_dfa_last_begin(
  const ink_program_body_t* prog,
  ink_dfa_t* reverse,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t bound,
  size_t limit,
  size_t* found,
  ink_dfa_result_t* result
);

#endif
