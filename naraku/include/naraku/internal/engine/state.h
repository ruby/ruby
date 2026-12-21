#ifndef NARAKU_INTERNAL_ENGINE_STATE_H
#define NARAKU_INTERNAL_ENGINE_STATE_H

#include <naraku/encoding.h>
#include <naraku/error.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/interrupt.h>
#include <naraku/internal/engine/nfa.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint32_t pc;
  size_t pos;
  size_t trail;
} ink_choice_t;

typedef enum {
  /** `a` and `b` the range before, `c` where it was entered before. */
  INK_TRAIL_CAPTURE_ENTER,
  /** `a` and `b` the range before, `c` an `ink_trail_set_t`. */
  INK_TRAIL_CAPTURE,
  /** `a` and `b` the position and the height of the trail where the previous iteration began. */
  INK_TRAIL_LOOP,
  /** `a` the number of the iterations before. */
  INK_TRAIL_COUNT,
  /** `a` and `b` the range at the depth of the frame before. */
  INK_TRAIL_LEVEL,
  /** `a` the instruction to return to of the frame of the call before, `b` the frame of the caller. */
  INK_TRAIL_CALL,
  /** `a` the frame returned from. */
  INK_TRAIL_RETURN,
  /** `a` where the run before began, `b` its loop. */
  INK_TRAIL_RUN,
} ink_trail_kind_t;

typedef enum {
  /** Its start where it was entered at the depth of the frame; or by `\K`. */
  INK_TRAIL_SET_FORWARD,
  /** Its end where it was entered at the depth of the frame. */
  INK_TRAIL_SET_BACKWARD,
  /** Not entered at the depth of the frame. */
  INK_TRAIL_SET_REPLAYED,
} ink_trail_set_t;

typedef struct {
  uint32_t kind;
  uint32_t index;
  size_t a;
  size_t b;
  size_t c;
} ink_trail_t;

/** A key whose matching is not known yet. */
typedef struct {
  size_t key;
  size_t pos;
  /** The matching from the key failed when the matching backtracks below this height. */
  size_t height;
  size_t trail;
  size_t vals;
  uint32_t location;
  /** The outermost atomic group the matching from the key went to the end of, or `INK_NO_MEMO`. */
  uint32_t atomic;
} ink_memo_entry_t;

typedef struct {
  size_t key;
  size_t pos;
  size_t vals;
  size_t at;
  size_t count;
  uint32_t nvals;
  uint32_t value;
} ink_memo_slot_t;

typedef struct {
  /** `bytes` counts the chunks, the entries and the tables of the absence operators. */
  uint64_t** chunks;
  size_t chunks_cap;
  size_t lo;
  size_t hi;
  size_t chunk_words;
  size_t bytes;
  ink_memo_entry_t* stack;
  size_t stack_cap;
  /**
   * `slots_cap` is a power of 2, or 0. In `values`, a group set is three values:
   * 4 times the number, plus 1 if its start is where it was entered at the depth
   * of the key, plus 2 if its end is (set reading backward); the start; the end.
   */
  ink_memo_slot_t* slots;
  size_t slots_cap;
  size_t slots_used;
  size_t* values;
  size_t values_cap;
  size_t values_len;
  size_t* scratch;
  size_t scratch_cap;
  size_t scratch_groups;
  size_t stamp;
  size_t replay;
  size_t replay_count;
  /** The visits of the search before the memo table started anew. */
  size_t visits_from;
  size_t hits;
  /** 0 until the memo table is given up, then doubled each time. */
  size_t retry_after;
  /** Kept by the searches again. */
  bool given_up;
} ink_memo_table_t;

typedef struct {
  size_t limit;
  /** Whether it stops with an error at the limit instead of dropping the records. */
  bool keeps;
  bool off;
  /** Whether the search sets the memo table aside for a while when its visits hit too seldom or a record does not fit.
   */
  bool gives_up;
  bool active;
  size_t top;
  const ink_program_body_t* prog;
  size_t begin;
  /** Where keys of the matching that was not over may be recorded (`SIZE_MAX` for no match). */
  size_t open_pos;
} ink_memo_state_t;

#define INK_ABSENCE_UNKNOWN (SIZE_MAX - 1)

typedef struct {
  /** Each a position, `NK_UNSET` for none, or `INK_ABSENCE_UNKNOWN` (also at a position in a character). */
  size_t* ends;
  size_t set_lo;
  size_t set_hi;
  size_t lo;
  size_t hi;
  /** The table then keeps only the ends found by the shortest match. */
  bool gave_up;
} ink_absence_table_t;

typedef struct {
  ink_absence_table_t* tables;
  size_t cap;
  const ink_program_body_t* prog;
  size_t len;
  size_t start;
  /** Counted in `bytes` of the memo table too, whose limit they share. */
  size_t bytes;
  size_t reads;
} ink_absences_t;

#define INK_STATE_CHOICES 32
#define INK_STATE_TRAIL 32
#define INK_STATE_REGS 64

typedef struct {
  ink_choice_t choices[INK_STATE_CHOICES];
  ink_trail_t trail[INK_STATE_TRAIL];
  size_t regs[INK_STATE_REGS];
} ink_vm_stacks_t;

#define INK_IN_FRAME_CHOICES 1
#define INK_IN_FRAME_TRAIL 2
#define INK_IN_FRAME_REGS 4

typedef struct {
  ink_memo_table_t memo;
  ink_absences_t absences;
  uint64_t* grapheme_bits[2];
  size_t grapheme_bits_cap[2];
  nk_grapheme_cache_t graphemes[2];
  /** For a scheme where finding the head of a character may go back to the start. */
  uint64_t* head_bits;
  size_t head_bits_cap;
} ink_match_state_extra_t;

struct ink_match_state {
  const nk_program_t* program;
  const nk_match_options_t* match_options;
  size_t stack_limit;
  ink_interrupt_state_t interrupt;
  /** NULL until a matching first needs it. */
  ink_match_state_extra_t* extra;
  /** NULL until the Pike VM first needs it. */
  ink_pike_buffers_t* pike;
  /** NULL until a DFA first needs it. */
  ink_dfa_scratch_t* dfa_scratch;
  ink_engine_t engine;
  ink_memo_mode_t memo_mode;
  uint8_t engines_used;
  bool memo_from_start;
  /** The short skips of the forward DFA in a row, which the next search of the same string goes on with. */
  uint8_t dfa_short_skips;
  bool dfa_no_match_at_first;
  /** Whether the matchings have allocated anything that `ink_match_state_destroy_owned` frees. */
  bool owns;
  /** Whether the fields below are set, which the virtual machine first does. */
  bool vm_ready;
  uint8_t in_frame;
  /** Each stack is in the frame of the virtual machine (`in_frame`) until it grows; NULL out of it. */
  ink_choice_t* choices;
  size_t choices_cap;
  ink_trail_t* trail;
  size_t trail_cap;
  size_t* regs;
  size_t regs_cap;
  ink_memo_state_t memo;
  size_t visits_left;
  size_t visits;
};

typedef struct {
  ink_match_state_t state;
  nk_encoding_cache_t* encoding_cache;
  const uint8_t* str;
  size_t len;
  /** Its end not after `len`. */
  nk_span_t starts;
  /** Its `begin` is `NK_UNSET` before the first match, and its `end` and `previous_tried_at` are unset until then. */
  nk_span_t previous;
  size_t previous_tried_at;
  bool whole_match_only;
} ink_match_iter_state_t;

typedef union {
  nk_match_iter_t storage;
  ink_match_iter_state_t iter;
} ink_match_iter_storage_t;

void ink_match_state_destroy_owned(ink_match_state_t* state);
nk_error_t ink_match_state_reserve(ink_match_state_t* state, void** items, size_t* cap, size_t new_cap, size_t size);
nk_error_t ink_match_state_grow(ink_match_state_t* state, void** items, size_t* cap, size_t size);

static inline void ink_match_state_end_stacks(ink_match_state_t* state) {
  if ((state->in_frame & INK_IN_FRAME_CHOICES) != 0) {
    state->choices = NULL;
    state->choices_cap = 0;
  }
  if ((state->in_frame & INK_IN_FRAME_TRAIL) != 0) {
    state->trail = NULL;
    state->trail_cap = 0;
  }
  if ((state->in_frame & INK_IN_FRAME_REGS) != 0) {
    state->regs = NULL;
    state->regs_cap = 0;
  }
  state->in_frame = 0;
}

void ink_match_state_begin_vm(ink_match_state_t* state);

/** The stacks begin in `stacks` until `ink_match_state_end_stacks`, which the frame outlives. */
static inline void ink_match_state_begin_stacks(ink_match_state_t* state, ink_vm_stacks_t* stacks) {
  if (!state->vm_ready) {
    ink_match_state_begin_vm(state);
  }
  ink_match_state_end_stacks(state);
  bool fits = sizeof(ink_vm_stacks_t) <= state->stack_limit;
  if (state->choices == NULL) {
    state->choices = stacks->choices;
    state->choices_cap = fits ? INK_STATE_CHOICES : 0;
    state->in_frame |= INK_IN_FRAME_CHOICES;
  }
  if (state->trail == NULL) {
    state->trail = stacks->trail;
    state->trail_cap = fits ? INK_STATE_TRAIL : 0;
    state->in_frame |= INK_IN_FRAME_TRAIL;
  }
  if (state->regs == NULL) {
    state->regs = stacks->regs;
    state->regs_cap = fits ? INK_STATE_REGS : 0;
    state->in_frame |= INK_IN_FRAME_REGS;
  }
}

nk_error_t ink_match_state_make_extra(ink_match_state_t* state);

static inline nk_error_t ink_match_state_extra(ink_match_state_t* state, ink_match_state_extra_t** out) {
  nk_error_t err = state->extra != NULL ? NK_SUCCESS : ink_match_state_make_extra(state);
  *out = state->extra;
  return err;
}

/** Begins the cache of the grapheme clusters with the charset of `m` for a string of `len` bytes. */
nk_error_t
ink_match_state_graphemes(ink_match_state_t* state, nk_charset_mode_t m, size_t len, nk_grapheme_cache_t** out);

/** The most groups of a program whose tries `ink_vm_match_one_pass` runs, which keeps them in its frame. */
#define INK_ONE_PASS_MAX_GROUPS 31

/**
 * Whether a try of `prog` at one position runs by `ink_vm_match_one_pass`
 * instead of `ink_vm_match_at`; never in the matchings that set only the whole match.
 */
static inline bool
ink_vm_one_pass(const ink_program_body_t* prog, const ink_match_state_t* state, const nk_match_t* match) {
  return prog->one_pass && prog->num_captures <= INK_ONE_PASS_MAX_GROUPS && match != NULL &&
         state->memo_mode == INK_MEMO_AUTO;
}

// Under `-fcf-protection`, a function that is only called directly has no
// landing pad for an indirect call.
#if defined(__CET__) && (defined(__GNUC__) || defined(__clang__))
#define INK_VM_DIRECT_CALLS_ONLY __attribute__((nocf_check))
#else
#define INK_VM_DIRECT_CALLS_ONLY
#endif

/**
 * `ink_vm_match_at` where `ink_vm_one_pass` holds, without the stacks; without
 * `match`, whether a try of a program of `one_pass_exists` matches.
 */
INK_VM_DIRECT_CALLS_ONLY nk_error_t ink_vm_match_one_pass(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* matched
);

nk_error_t ink_vm_match_at(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
);

/**
 * `ink_vm_match_at` in the stacks that the caller has begun; `regs_ready` only
 * if the last try in them was of `prog` and found no match without an error.
 */
nk_error_t ink_vm_match_at_in_stacks(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  bool regs_ready,
  nk_match_t* match,
  bool* matched
);

/** A NULL `match` only tells in `*matched` whether a match exists. */
nk_error_t ink_vm_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
);

/** `ink_vm_match_at` that sets only the whole match and `tried_at`. */
nk_error_t ink_vm_find_at(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
);

/** `ink_vm_match_at_in_stacks` that sets only the whole match and `tried_at`. */
nk_error_t ink_vm_find_at_in_stacks(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  bool regs_ready,
  nk_match_t* match,
  bool* matched
);

/** `ink_vm_search` that sets only the whole match and `tried_at`. */
nk_error_t ink_vm_find(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
);

/** Each of these is compiled twice: `_with_groups` sets every group, and `_whole_match` only the whole match. */
nk_error_t ink_forward_with_groups(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);
nk_error_t ink_backward_with_groups(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);
nk_error_t ink_forward_whole_match(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);
nk_error_t ink_backward_whole_match(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);
nk_error_t ink_iter_next_whole_match(ink_match_iter_state_t* iter, nk_match_t* match, bool* out_matched);
/** `nk_match` of a program of `INK_SEARCH_LITERAL`. */
nk_error_t ink_match_literal(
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
/** `nk_match` of a program not of `INK_SEARCH_LITERAL` that sets the groups. */
nk_error_t ink_match_with_groups(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);
/** `nk_match` of a program not of `INK_SEARCH_LITERAL` that sets only the whole match. */
nk_error_t ink_match_whole_match(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
);

#endif
