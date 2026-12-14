// The match state, and how its matchings run: by the virtual machine, by
// the Pike VM, or by the DFA.

#include <naraku/internal/allocator.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/memo.h>
#include <naraku/internal/engine/nfa.h>
#include <naraku/internal/engine/prefilter.h>
#include <naraku/internal/engine/state.h>

#include <naraku/internal/engine/insns.h>

#include <stddef.h>
#include <string.h>

// 1 makes the matchings that set only the whole match.
#ifndef INK_SEARCH_WHOLE_MATCH_ONLY
#define INK_SEARCH_WHOLE_MATCH_ONLY 0
#endif

#define INITIAL_CAP 64

nk_error_t ink_literal_search(
  const ink_program_body_t* prog,
  ink_interrupt_state_t* interrupt,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
);
nk_error_t ink_literal_search_backward(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
);

#if defined(__GNUC__) || defined(__clang__)
#define MATCHING_NOINLINE __attribute__((noinline))
#else
#define MATCHING_NOINLINE
#endif

static inline const nk_match_limits_t* limits_of(const nk_program_t* program, const nk_match_settings_t* settings) {
  return settings != NULL && settings->match_limits != NULL ? settings->match_limits : &program->match_limits;
}

NARAKU_INLINE void
init_state(ink_match_state_t* state, const nk_program_t* program, const nk_match_settings_t* settings) {
  const nk_match_limits_t* limits = limits_of(program, settings);
  state->program = program;
  state->match_options =
    settings != NULL && settings->match_options != NULL ? settings->match_options : &program->match_options;
  state->stack_limit = limits->max_match_stack_size;
  state->interrupt.settings = settings;
  state->interrupt.timeout_ns = limits->match_timeout_ns;
  state->interrupt.deadline = 0;
  state->interrupt.ticks = 0;
  state->interrupt.reached = 0;
  state->extra = NULL;
  state->pike = NULL;
  state->dfa_scratch = NULL;
  state->engine = INK_ENGINE_AUTO;
  state->memo_mode = INK_MEMO_AUTO;
  state->engines_used = 0;
  state->memo_from_start = false;
  state->dfa_short_skips = 0;
  state->dfa_no_match_at_first = false;
  state->owns = false;
  state->vm_ready = false;
  state->in_frame = 0;
}

NARAKU_INLINE void destroy_state(ink_match_state_t* state) {
  if (state->owns) {
    ink_match_state_destroy_owned(state);
  }
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

typedef char storage_fits[sizeof(ink_match_iter_state_t) == sizeof(nk_match_iter_t) ? 1 : -1];

typedef char span_fits[sizeof(nk_span_t) == 2 * sizeof(size_t) ? 1 : -1];

typedef struct {
  char c;
  ink_match_iter_state_t storage;
} storage_alignment_t;

typedef struct {
  char c;
  nk_match_iter_t storage;
} public_alignment_t;

typedef char storage_aligned[offsetof(storage_alignment_t, storage) == offsetof(public_alignment_t, storage) ? 1 : -1];

static uint8_t in_frame_bit(const ink_match_state_t* state, void* const* items) {
  if (items == (void* const*)(const void*)&state->choices) {
    return INK_IN_FRAME_CHOICES;
  }
  if (items == (void* const*)(const void*)&state->trail) {
    return INK_IN_FRAME_TRAIL;
  }
  return items == (void* const*)(const void*)&state->regs ? INK_IN_FRAME_REGS : 0;
}

static void free_stack(const ink_match_state_t* state, void* items, uint8_t bit, size_t bytes) {
  if (items != NULL && (state->in_frame & bit) == 0) {
    NARAKU_XFREE_SIZED(items, bytes);
  }
}

void ink_match_state_init(ink_match_state_t* state, const nk_program_t* program, const nk_match_settings_t* settings) {
  init_state(state, program, settings);
}

void ink_match_state_begin_vm(ink_match_state_t* state) {
  state->choices = NULL;
  state->choices_cap = 0;
  state->trail = NULL;
  state->trail_cap = 0;
  state->regs = NULL;
  state->regs_cap = 0;
  state->in_frame = 0;
  memset(&state->memo, 0, sizeof(state->memo));
  state->memo.limit = limits_of(state->program, state->interrupt.settings)->max_memo_table_size;
  state->visits_left = 0;
  state->visits = 0;
  state->vm_ready = true;
}

static size_t stack_bytes(const ink_match_state_t* state) {
  size_t memo_stack_cap = state->extra != NULL ? state->extra->memo.stack_cap : 0;
  return state->choices_cap * sizeof(ink_choice_t) + state->trail_cap * sizeof(ink_trail_t) +
         state->regs_cap * sizeof(size_t) + memo_stack_cap * sizeof(ink_memo_entry_t);
}

nk_error_t ink_interrupt_point(ink_interrupt_state_t* interrupt) {
  interrupt->reached++;
  const nk_match_settings_t* settings = interrupt->settings;
  if (settings == NULL) {
    return NK_SUCCESS;
  }
  if (settings->interrupt_check != NULL && settings->interrupt_check(settings->interrupt_data)) {
    return NK_ERR_MATCH_INTERRUPTED;
  }
  if (settings->clock == NULL || interrupt->timeout_ns == 0) {
    return NK_SUCCESS;
  }
  uint64_t now = settings->clock(settings->clock_data);
  if (interrupt->deadline == 0) {
    interrupt->deadline = now > UINT64_MAX - interrupt->timeout_ns ? UINT64_MAX : now + interrupt->timeout_ns;
    return NK_SUCCESS;
  }
  return now > interrupt->deadline ? NK_ERR_MATCH_TIMEOUT : NK_SUCCESS;
}

void ink_match_state_set_memo_mode(ink_match_state_t* state, ink_memo_mode_t mode) {
  state->memo_mode = mode;
}

size_t ink_match_state_memo_visits(const ink_match_state_t* state) {
  return state->vm_ready ? state->visits : 0;
}

size_t ink_match_state_absence_reads(const ink_match_state_t* state) {
  return state->extra != NULL ? state->extra->absences.reads : 0;
}

void ink_match_state_set_engine(ink_match_state_t* state, ink_engine_t engine) {
  state->engine = engine;
}

uint32_t ink_match_state_engines_used(const ink_match_state_t* state) {
  return state->engines_used;
}

static void free_if_any(void* items, size_t bytes) {
  if (items != NULL) {
    NARAKU_XFREE_SIZED(items, bytes);
  }
}

nk_error_t ink_match_state_make_extra(ink_match_state_t* state) {
  ink_match_state_extra_t* extra = NARAKU_XMALLOC(sizeof(ink_match_state_extra_t));
  if (extra == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  memset(extra, 0, sizeof(ink_match_state_extra_t));
  state->extra = extra;
  state->owns = true;
  return NK_SUCCESS;
}

static void free_extra(ink_match_state_extra_t* extra) {
  ink_memo_free(&extra->memo);
  if (extra->absences.tables != NULL) {
    ink_absences_free(&extra->absences);
  }
  for (size_t m = 0; m < 2; m++) {
    free_if_any(extra->grapheme_bits[m], extra->grapheme_bits_cap[m] * sizeof(uint64_t));
  }
  free_if_any(extra->head_bits, extra->head_bits_cap * sizeof(uint64_t));
  NARAKU_XFREE_SIZED(extra, sizeof(ink_match_state_extra_t));
}

MATCHING_NOINLINE void ink_match_state_destroy_owned(ink_match_state_t* state) {
  if (state->extra != NULL) {
    free_extra(state->extra);
  }
  if (state->vm_ready) {
    free_stack(state, state->choices, INK_IN_FRAME_CHOICES, state->choices_cap * sizeof(ink_choice_t));
    free_stack(state, state->trail, INK_IN_FRAME_TRAIL, state->trail_cap * sizeof(ink_trail_t));
    free_stack(state, state->regs, INK_IN_FRAME_REGS, state->regs_cap * sizeof(size_t));
  }
  ink_pike_buffers_free(state->pike);
  ink_dfa_scratch_free(&state->dfa_scratch);
}

void ink_match_state_destroy(ink_match_state_t* state) {
  destroy_state(state);
}

nk_error_t ink_match_state_reserve(ink_match_state_t* state, void** items, size_t* cap, size_t new_cap, size_t size) {
  if (new_cap > SIZE_MAX / size) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  size_t others = stack_bytes(state) - *cap * size;
  if (new_cap * size > state->stack_limit || others > state->stack_limit - new_cap * size) {
    return NK_ERR_MATCH_STACK_LIMIT_EXCEEDED;
  }
  void* grown;
  uint8_t bit = in_frame_bit(state, items);
  if ((state->in_frame & bit) != 0) {
    grown = NARAKU_XMALLOC(new_cap * size);
    if (grown != NULL && *cap > 0) {
      memcpy(grown, *items, *cap * size);
    }
    if (grown != NULL) {
      state->in_frame &= (uint8_t)~bit;
    }
  } else {
    grown = NARAKU_XREALLOC_SIZED(*items, new_cap * size, *cap * size);
  }
  if (grown == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  *items = grown;
  *cap = new_cap;
  state->owns = true;
  return NK_SUCCESS;
}

nk_error_t
ink_match_state_graphemes(ink_match_state_t* state, nk_charset_mode_t m, size_t len, nk_grapheme_cache_t** out) {
  ink_match_state_extra_t* extra;
  nk_error_t err = ink_match_state_extra(state, &extra);
  if (err != NK_SUCCESS) {
    return err;
  }
  size_t words = len / 64 + 1;
  if (extra->grapheme_bits_cap[m] < words) {
    if (words > SIZE_MAX / sizeof(uint64_t)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    uint64_t* bits = NARAKU_XREALLOC_SIZED(
      extra->grapheme_bits[m],
      words * sizeof(uint64_t),
      extra->grapheme_bits_cap[m] * sizeof(uint64_t)
    );
    if (bits == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    extra->grapheme_bits[m] = bits;
    extra->grapheme_bits_cap[m] = words;
  }
  nk_grapheme_cache_init(&extra->graphemes[m], extra->grapheme_bits[m], extra->grapheme_bits_cap[m]);
  *out = &extra->graphemes[m];
  return NK_SUCCESS;
}

nk_error_t ink_match_state_grow(ink_match_state_t* state, void** items, size_t* cap, size_t size) {
  size_t new_cap = *cap < INITIAL_CAP ? INITIAL_CAP : *cap * 2;
  if (new_cap < *cap) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  return ink_match_state_reserve(state, items, cap, new_cap, size);
}

#endif

#define ENGINE_BIT(engine) (UINT32_C(1) << (engine))

static bool by_pike(const ink_program_body_t* prog, const ink_match_state_t* state) {
  return state->engine == INK_ENGINE_PIKE && prog->nfa.num_states > 0;
}

static bool by_vm(const ink_program_body_t* prog, const ink_match_state_t* state) {
  return !prog->no_backtrack || state->engine == INK_ENGINE_BACKTRACK;
}

// A fast compile runs only on a short string, by the virtual machine,
// without the memo table, until the matchings have taken too many ticks; 0
// for either option upgrades it at the start.
static bool upgrades(const ink_match_state_t* state, size_t len) {
  const nk_match_options_t* options = state->match_options;
  return options->upgrade_len == 0 || options->upgrade_ticks == 0 || len > options->upgrade_len ||
         state->engine == INK_ENGINE_PIKE || state->engine == INK_ENGINE_DFA || state->memo_mode == INK_MEMO_ALWAYS ||
         ink_program_accumulated_ticks(state->program) > options->upgrade_ticks;
}

static nk_error_t pike_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used |= ENGINE_BIT(INK_ENGINE_PIKE);
  state->owns = true;
#if INK_SEARCH_WHOLE_MATCH_ONLY
  return ink_pike_find(
#else
  return ink_pike_search(
#endif
    prog,
    &state->pike,
    cache,
    &state->interrupt,
    state->stack_limit,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    anchored,
    match,
    matched
  );
}

static nk_error_t vm_match_at(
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
) {
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
#if INK_SEARCH_WHOLE_MATCH_ONLY
  return ink_vm_find_at(prog, state, cache, str, len, pos, end_of_previous_match, again, match, matched);
#else
  if (ink_vm_one_pass(prog, state, match)) {
    return ink_vm_match_one_pass(prog, state, str, len, pos, end_of_previous_match, match, matched);
  }
  return ink_vm_match_at(prog, state, cache, str, len, pos, end_of_previous_match, again, match, matched);
#endif
}

NARAKU_INLINE nk_error_t vm_search(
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
) {
#if INK_SEARCH_WHOLE_MATCH_ONLY
  return ink_vm_find(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
#else
  return ink_vm_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
#endif
}

static bool by_dfa(const ink_program_body_t* prog, const ink_match_state_t* state, bool anchored) {
  switch (state->engine) {
    case INK_ENGINE_AUTO:
#if INK_SEARCH_WHOLE_MATCH_ONLY
      // `auto_dfa_match` without the groups, which the DFA does not find.
      return anchored ? prog->alphabet.num_classes > 0 && !prog->nfa_keeps : prog->auto_dfa_search;
#else
      return anchored ? prog->auto_dfa_match : prog->auto_dfa_search;
#endif
    case INK_ENGINE_DFA:
      return prog->alphabet.num_classes > 0;
    default:
      return false;
  }
}

// `ink_dfa_reads` where `by_dfa` holds, by which the automatic engine reads
// backward in a search.
static inline bool dfa_reads(
  const ink_program_body_t* prog,
  const ink_match_state_t* state,
  bool anchored,
  size_t start,
  size_t end_of_previous_match
) {
  if (anchored || state->engine == INK_ENGINE_AUTO) {
    return !(prog->reads_begin && end_of_previous_match > start);
  }
  return ink_dfa_reads(prog, anchored, start, end_of_previous_match);
}

static inline bool first_at_start(
  const ink_program_body_t* prog,
  const ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t start
) {
  return prog->search_next == INK_SEARCH_NEXT_TABLE && start < len && start >= cur->low && start <= cur->last &&
         prog->prefilter_table[str[start]] != 0;
}

static MATCHING_NOINLINE nk_error_t dfa_search_on(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  ink_prefilter_cursor_t* cursor,
  bool before_needle,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched,
  bool* done
) {
  size_t begin;
  size_t end;
  ink_dfa_result_t result;
  nk_error_t err = (before_needle ? ink_dfa_search_before_needle : ink_dfa_search)(
    prog,
    cache,
    state,
    cursor,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    false,
    match == NULL,
    again && state->engine == INK_ENGINE_AUTO,
    false,
    &begin,
    &end,
    &result
  );
  *done = err != NK_SUCCESS || result != INK_DFA_GAVE_UP;
  if (err != NK_SUCCESS || result != INK_DFA_MATCH) {
    return err;
  }
  if (match == NULL) {
    *matched = true;
    return NK_SUCCESS;
  }
  return vm_match_at(prog, state, cache, str, len, begin, end_of_previous_match, false, match, matched);
}

static inline bool
vm_after_dfa(const ink_program_body_t* prog, const ink_match_state_t* state, const nk_match_t* match) {
#if INK_SEARCH_WHOLE_MATCH_ONLY
  if (match == NULL) {
    return prog->one_pass_exists && prog->num_captures <= INK_ONE_PASS_MAX_GROUPS &&
           state->memo_mode == INK_MEMO_AUTO && by_vm(prog, state);
  }
  return prog->nfa_keeps && by_vm(prog, state);
#else
  return match != NULL && prog->nfa_saves && by_vm(prog, state);
#endif
}

// Whether the first try of a one-pass program is where the table of the
// prefilter lets it, which may be before where the needle lets it.
static inline bool first_by_table(const ink_program_body_t* prog, const ink_match_state_t* state) {
  return prog->one_pass && !state->dfa_no_match_at_first && prog->search_next == INK_SEARCH_NEXT_NEEDLE;
}

// `*done` is false if the DFA gave up. With `again`, it gives up where it would
// read too far after a match, for the virtual machine to keep its memo table.
NARAKU_INLINE nk_error_t dfa_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool anchored,
  bool again,
  nk_match_t* match,
  bool* matched,
  bool* done,
  bool vm_after
) {
  size_t begin;
  size_t end;
  ink_dfa_result_t result;
  state->engines_used |= ENGINE_BIT(INK_ENGINE_DFA);
  if (!dfa_reads(prog, state, anchored, start, end_of_previous_match)) {
    *done = false;
    return NK_SUCCESS;
  }
  ink_prefilter_cursor_t cursor;
  if (!anchored) {
    size_t first = SIZE_MAX;
    if (ink_prefilter_begin(prog, len, last_start, &state->interrupt, &cursor)) {
      bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
      if (first_at_start(prog, &cursor, str, len, start)) {
        first = start;
      } else if (vm_after && first_by_table(prog, state)) {
        first = ink_prefilter_next_table_by(prog, prog->enc->scheme, ascii, str, len, start, &cursor, false);
      } else {
        first = ink_prefilter_next(prog, prog->enc->scheme, ascii, str, len, start, end_of_previous_match, &cursor);
      }
    }
    if (first == SIZE_MAX) {
      *done = true;
      return cursor.err;
    }
    start = first;
    anchored = match != NULL && ink_prefilter_only_try(prog, &cursor, first, end_of_previous_match);
  }
  bool before_needle = !anchored && prog->search_method == INK_SEARCH_BEFORE_NEEDLE;
  nk_error_t err = NK_SUCCESS;
  bool vm_first = vm_after && (anchored || ((prog->one_pass || again) && !state->dfa_no_match_at_first));
  if (vm_first) {
    begin = start;
    end = SIZE_MAX;
    result = INK_DFA_MATCH;
  } else {
    err = (before_needle ? ink_dfa_search_before_needle : ink_dfa_search)(
      prog,
      cache,
      state,
      anchored ? NULL : &cursor,
      str,
      len,
      start,
      last_start,
      end_of_previous_match,
      anchored,
      match == NULL,
      again && state->engine == INK_ENGINE_AUTO && by_vm(prog, state),
      vm_after && match != NULL && before_needle,
      &begin,
      &end,
      &result
    );
  }
  *done = err != NK_SUCCESS || result != INK_DFA_GAVE_UP;
  if (err != NK_SUCCESS || result != INK_DFA_MATCH) {
    return err;
  }
  if (match == NULL && !vm_first) {
    *matched = true;
    return NK_SUCCESS;
  }
  if (vm_after) {
#if INK_SEARCH_WHOLE_MATCH_ONLY
    if (match == NULL) {
      state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
      err = ink_vm_match_one_pass(prog, state, str, len, begin, end_of_previous_match, NULL, matched);
    } else
#endif
    {
      err = vm_match_at(prog, state, cache, str, len, begin, end_of_previous_match, false, match, matched);
    }
    if (err != NK_SUCCESS || *matched || end != SIZE_MAX || anchored) {
      return err;
    }
    state->dfa_no_match_at_first = true;
    return dfa_search_on(
      prog,
      state,
      cache,
      &cursor,
      before_needle,
      str,
      len,
      start,
      last_start,
      end_of_previous_match,
      again,
      match,
      matched,
      done
    );
  }
#if INK_SEARCH_WHOLE_MATCH_ONLY
  // The DFA does not find the beginning that `\K` sets.
  if (prog->nfa_keeps) {
#else
  if (prog->nfa_saves) {
#endif
    if (!by_vm(prog, state)) {
      return pike_search(prog, state, cache, str, len, begin, begin, end_of_previous_match, true, match, matched);
    }
    return vm_match_at(prog, state, cache, str, len, begin, end_of_previous_match, false, match, matched);
  }
  match->captures[0] = (nk_span_t){begin, end};
#if !INK_SEARCH_WHOLE_MATCH_ONLY
  for (size_t i = 1; i <= prog->num_captures; i++) {
    match->captures[i] = (nk_span_t){NK_UNSET, NK_UNSET};
  }
#endif
  match->tried_at = begin;
  *matched = true;
  return NK_SUCCESS;
}

typedef struct {
  nk_error_t err;
  /** False if the DFA gave up. */
  bool done;
} dfa_searched_t;

static MATCHING_NOINLINE dfa_searched_t dfa_search_for_groups(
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
) {
  bool done;
  nk_error_t err = dfa_search(
    prog,
    state,
    cache,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    false,
    again,
    match,
    matched,
    &done,
    true
  );
  return (dfa_searched_t){err, done};
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
NARAKU_INLINE
#else
static MATCHING_NOINLINE
#endif
dfa_searched_t dfa_search_alone(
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
) {
  bool done;
  nk_error_t err = dfa_search(
    prog,
    state,
    cache,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    false,
    again,
    match,
    matched,
    &done,
    false
  );
  return (dfa_searched_t){err, done};
}

typedef struct {
  ink_vm_stacks_t stacks;
  bool begun;
  bool regs_ready;
} vm_tries_t;

static inline bool one_pass(const ink_program_body_t* prog, const ink_match_state_t* state, const nk_match_t* match) {
#if INK_SEARCH_WHOLE_MATCH_ONLY
  (void)prog;
  (void)state;
  (void)match;
  return false;
#else
  return ink_vm_one_pass(prog, state, match);
#endif
}

NARAKU_INLINE nk_error_t vm_try_at(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  vm_tries_t* tries,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
  if (!tries->begun) {
    ink_match_state_begin_stacks(state, &tries->stacks);
    tries->begun = true;
    tries->regs_ready = false;
  }
#if INK_SEARCH_WHOLE_MATCH_ONLY
  nk_error_t err = ink_vm_find_at_in_stacks(
#else
  nk_error_t err = ink_vm_match_at_in_stacks(
#endif
    prog,
    state,
    cache,
    str,
    len,
    pos,
    end_of_previous_match,
    again,
    tries->regs_ready,
    match,
    matched
  );
  tries->regs_ready = err == NK_SUCCESS && !*matched;
  return err;
}

// `tries` is NULL for a single try.
NARAKU_INLINE nk_error_t match_from(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  vm_tries_t* tries,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  if (by_pike(prog, state)) {
    return pike_search(prog, state, cache, str, len, pos, pos, end_of_previous_match, true, match, matched);
  }
  if (by_dfa(prog, state, true)) {
    if (tries != NULL && tries->begun) {
      // The DFA may run the virtual machine in stacks of its own.
      ink_match_state_end_stacks(state);
      tries->begun = false;
    }
    bool done;
    nk_error_t err = dfa_search(
      prog,
      state,
      cache,
      str,
      len,
      pos,
      pos,
      end_of_previous_match,
      true,
      false,
      match,
      matched,
      &done,
      false
    );
    if (done) {
      return err;
    }
  }
  if (!by_vm(prog, state)) {
    return pike_search(prog, state, cache, str, len, pos, pos, end_of_previous_match, true, match, matched);
  }
  if (tries != NULL && !one_pass(prog, state, match)) {
    return vm_try_at(prog, state, cache, tries, str, len, pos, end_of_previous_match, again, match, matched);
  }
  return vm_match_at(prog, state, cache, str, len, pos, end_of_previous_match, again, match, matched);
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

static inline bool in_ascii_set(const ink_code_set_t* set, uint8_t b) {
  return b < 0x80 && ((set->ascii[b >> 5] >> (b & 31)) & 1) != 0;
}

static inline size_t literal_end(const ink_program_body_t* prog, const uint8_t* str, size_t len, size_t at) {
  if (prog->prefilter.kind == INK_PREFILTER_LITERAL) {
    return at + prog->strs[prog->prefilter.str].len;
  }
  size_t end = at + 1;
  if (prog->literal_run) {
    const ink_code_set_t* set = &prog->sets[ink_insn_slot(&prog->insns[1], INK_ARG_LOOP_SET_SET)];
    while (end < len && in_ascii_set(set, str[end])) {
      end++;
    }
  }
  return end;
}

static inline size_t
table_next(const ink_program_body_t* prog, ink_prefilter_cursor_t* cur, const uint8_t* str, size_t len, size_t at) {
  at = ink_table_skip(prog, cur, str, len, at);
  return at >= len ? SIZE_MAX : at;
}

// `at` is the head of a character.
static inline bool literal_at(const ink_program_body_t* prog, const uint8_t* str, size_t len, size_t at) {
  if (prog->prefilter.kind == INK_PREFILTER_LITERAL) {
    const ink_str_t* s = &prog->strs[prog->prefilter.str];
    return len - at >= s->len && memcmp(str + at, ink_str_bytes(prog, prog->prefilter.str), s->len) == 0;
  }
  return in_ascii_set(&prog->sets[ink_insn_slot(&prog->insns[0], INK_ARG_SET_SET)], str[at]);
}

MATCHING_NOINLINE nk_error_t ink_literal_search(
  const ink_program_body_t* prog,
  ink_interrupt_state_t* interrupt,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
) {
  ink_prefilter_cursor_t cursor = {
    .interrupt = interrupt,
    .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES,
    .err = NK_SUCCESS
  };
  size_t known = start;
  size_t at = start;
  for (;;) {
    at = prog->prefilter.kind == INK_PREFILTER_NONE ? table_next(prog, &cursor, str, len, at)
                                                    : ink_needle_find(prog, &cursor, str, len, at);
    if (at == SIZE_MAX || prog->heads[str[at]]) {
      break;
    }
    nk_scheme_t s = prog->enc->scheme;
    bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
    known = ink_boundary_from(prog, &cursor, s, ascii, str, len, known, at);
    if (known == at || known == SIZE_MAX) {
      at = known;
      break;
    }
    at = known;
  }
  if (at == SIZE_MAX || at > last_start) {
    return cursor.err;
  }
  if (match != NULL) {
    match->captures[0] = (nk_span_t){at, literal_end(prog, str, len, at)};
    match->tried_at = at;
  }
  *matched = true;
  return NK_SUCCESS;
}

#endif

static nk_error_t grapheme_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  nk_match_t* match,
  bool* matched
) {
  if (start >= len) {
    return NK_SUCCESS;
  }
  if (match != NULL) {
    nk_charset_mode_t m = (nk_charset_mode_t)ink_insn_slot(&prog->insns[0], INK_ARG_GRAPHEME_CLUSTER_MODE);
    nk_grapheme_cache_t* graphemes;
    nk_error_t err = ink_match_state_graphemes(state, m, len, &graphemes);
    if (err != NK_SUCCESS) {
      return err;
    }
    match->captures[0] =
      (nk_span_t){start, nk_encoding_grapheme_next_boundary(prog->enc, m, str, len, start, graphemes)};
    match->tried_at = start;
  }
  *matched = true;
  return NK_SUCCESS;
}

// `*done` is false if the DFA gave up at `*pos`, a position tried, after no
// match from the positions before it.
static nk_error_t line_tries(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t* pos,
  size_t last_start,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched,
  bool* done
) {
  ink_prefilter_cursor_t cursor;
  *done = true;
  *matched = false;
  if (!ink_prefilter_begin(prog, len, last_start, &state->interrupt, &cursor)) {
    return NK_SUCCESS;
  }
  bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  while (*pos <= cursor.last) {
    nk_error_t err = dfa_search(
      prog,
      state,
      cache,
      str,
      len,
      *pos,
      *pos,
      end_of_previous_match,
      true,
      again,
      match,
      matched,
      done,
      false
    );
    if (err != NK_SUCCESS || !*done || *matched) {
      return err;
    }
    *pos = ink_next_line(prog, &cursor, prog->enc->scheme, ascii, str, len, *pos);
    if (*pos == SIZE_MAX) {
      return cursor.err;
    }
  }
  return NK_SUCCESS;
}

// Keeps the records of the memo table if `again`; tells only whether a match
// exists if `match` is NULL.
NARAKU_INLINE nk_error_t search(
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
) {
  if (by_pike(prog, state)) {
    return pike_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, false, match, matched);
  }
  if (by_dfa(prog, state, false)) {
    dfa_searched_t r;
    if (vm_after_dfa(prog, state, match)) {
      r = dfa_search_for_groups(
        prog,
        state,
        cache,
        str,
        len,
        start,
        last_start,
        end_of_previous_match,
        again,
        match,
        matched
      );
    } else {
      r =
        dfa_search_alone(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
    }
    if (r.done) {
      return r.err;
    }
  }
  if (!by_vm(prog, state)) {
    return pike_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, false, match, matched);
  }
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
  return vm_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
}

static MATCHING_NOINLINE nk_error_t search_by_lines(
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
) {
  if (by_pike(prog, state) || !by_dfa(prog, state, false)) {
    return search(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
  }
  bool done;
  nk_error_t err =
    line_tries(prog, state, cache, str, len, &start, last_start, end_of_previous_match, again, match, matched, &done);
  if (done) {
    return err;
  }
  if (!by_vm(prog, state)) {
    return pike_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, false, match, matched);
  }
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
  return vm_search(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
}

// The engines search a rest of the string shorter than this faster than the DFA
// reads it back from its end.
#define MIN_FROM_END_LEN 32

// A search by the DFA from the end of the string, or by the engines if it gives
// up.
static MATCHING_NOINLINE nk_error_t search_from_end(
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
) {
  size_t begin;
  ink_dfa_result_t result = INK_DFA_GAVE_UP;
  nk_error_t err = NK_SUCCESS;
  if (dfa_reads(prog, state, false, start, end_of_previous_match)) {
    state->engines_used |= ENGINE_BIT(INK_ENGINE_DFA);
    if (len < prog->prefilter.min_len) {
      return NK_SUCCESS;
    }
    size_t last = ink_prefilter_last(prog, len, last_start);
    err = ink_dfa_from_end(prog, cache, state, str, len, start, last, &begin, &result);
  }
  if (err != NK_SUCCESS || result == INK_DFA_NO_MATCH) {
    return err;
  }
  if (result == INK_DFA_GAVE_UP) {
    return ((prog->prefilter.flags & INK_PREFILTER_NEXT_LINE) != 0 ? search_by_lines : search)(
      prog,
      state,
      cache,
      str,
      len,
      start,
      last_start,
      end_of_previous_match,
      again,
      match,
      matched
    );
  }
  if (match == NULL) {
    *matched = true;
    return NK_SUCCESS;
  }
#if INK_SEARCH_WHOLE_MATCH_ONLY
  // The DFA does not find the beginning that `\K` sets.
  if (prog->nfa_keeps) {
#else
  if (prog->nfa_saves) {
#endif
    if (!by_vm(prog, state)) {
      return pike_search(prog, state, cache, str, len, begin, begin, end_of_previous_match, true, match, matched);
    }
    return vm_match_at(prog, state, cache, str, len, begin, end_of_previous_match, false, match, matched);
  }
  match->captures[0] = (nk_span_t){begin, len};
#if !INK_SEARCH_WHOLE_MATCH_ONLY
  for (size_t i = 1; i <= prog->num_captures; i++) {
    match->captures[i] = (nk_span_t){NK_UNSET, NK_UNSET};
  }
#endif
  match->tried_at = begin;
  *matched = true;
  return NK_SUCCESS;
}

// A head found among the few bytes before a position gives its boundary at
// once. Otherwise the boundaries are read forward from a byte that begins a
// character wherever it is, and the marks every `BACK_PIECE` bytes keep each
// byte read a few times.
#define BACK_PIECE 4096

#define BACK_FRAME_MARKS 8
#define BACK_FRAME_WORDS 16

// The reverse DFA reads the string from its end, so a search with the DFA by
// its choice uses it only after the tries that may have been short.
#define BACK_TRIES_BEFORE_DFA 16

typedef struct {
  const ink_program_body_t* prog;
  ink_match_state_t* state;
  ink_program_cache_t* cache;
  const uint8_t* str;
  size_t len;
  size_t last_start;
  nk_scheme_t s;
  bool ascii;
  // The bytes before a position where its head is looked for, 0 in a scheme
  // with no byte that is always a head.
  size_t near;
  size_t* marks;
  size_t marks_cap;
  size_t num_marks;
  // The marks are of the boundaries up to here.
  size_t marked_to;
  // The boundaries from the last mark to `hi`, if `piece`.
  uint64_t* bits;
  size_t bits_cap;
  bool piece;
  size_t lo;
  size_t hi;
  ink_prefilter_cursor_t cur;
  bool needle_known;
  size_t needle_upto;
  size_t needle_at;
  size_t frame_marks[BACK_FRAME_MARKS];
  uint64_t frame_bits[BACK_FRAME_WORDS];
} back_cursor_t;

nk_error_t ink_back_piece_head(back_cursor_t* c, size_t y, size_t* out_pos);
nk_error_t ink_back_candidate(back_cursor_t* c, size_t from, size_t low, size_t* out);

static void back_begin(
  back_cursor_t* c,
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t last_start
) {
  nk_scheme_t s = prog->enc->scheme;
  bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  c->prog = prog;
  c->state = state;
  c->cache = cache;
  c->str = str;
  c->len = len;
  c->last_start = last_start;
  c->s = s;
  c->ascii = ascii;
  c->near = ascii ? nk_scheme_info(s)->max_len : 0;
  c->marks = c->frame_marks;
  c->marks_cap = BACK_FRAME_MARKS;
  c->num_marks = 0;
  c->marked_to = 0;
  c->bits = c->frame_bits;
  c->bits_cap = BACK_FRAME_WORDS;
  c->piece = false;
  c->cur = (ink_prefilter_cursor_t){
    .interrupt = &state->interrupt,
    .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES,
    .err = NK_SUCCESS
  };
  c->needle_known = false;
}

static void back_end(back_cursor_t* c) {
  if (c->marks != c->frame_marks) {
    NARAKU_XFREE_SIZED(c->marks, c->marks_cap * sizeof(size_t));
  }
  if (c->bits != c->frame_bits) {
    NARAKU_XFREE_SIZED(c->bits, c->bits_cap * sizeof(uint64_t));
  }
}

static nk_error_t back_count(back_cursor_t* c, size_t from, size_t to) {
  return ink_scan_count(&c->cur, from, to) ? NK_SUCCESS : c->cur.err;
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

// `*items` is `frame` until it grows.
static nk_error_t back_grow(void** items, size_t* cap, const void* frame, size_t n, size_t size) {
  if (n <= *cap) {
    return NK_SUCCESS;
  }
  size_t new_cap = *cap;
  while (new_cap < n) {
    if (new_cap > SIZE_MAX / 2 / size) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    new_cap *= 2;
  }
  void* grown;
  if (*items == frame) {
    grown = NARAKU_XMALLOC(new_cap * size);
    if (grown != NULL) {
      memcpy(grown, *items, *cap * size);
    }
  } else {
    grown = NARAKU_XREALLOC_SIZED(*items, new_cap * size, *cap * size);
  }
  if (grown == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  *items = grown;
  *cap = new_cap;
  return NK_SUCCESS;
}

static nk_error_t back_push_mark(back_cursor_t* c, size_t pos) {
  void* marks = c->marks;
  nk_error_t err = back_grow(&marks, &c->marks_cap, c->frame_marks, c->num_marks + 1, sizeof(size_t));
  c->marks = (size_t*)marks;
  if (err == NK_SUCCESS) {
    c->marks[c->num_marks++] = pos;
  }
  return err;
}

static nk_error_t back_mark_up_to(back_cursor_t* c, size_t x) {
  size_t sync = x;
  while (sync > 0 && !(sync < c->len && c->prog->heads[c->str[sync]])) {
    sync--;
  }
  nk_error_t err = back_count(c, sync, x);
  if (err == NK_SUCCESS) {
    err = back_push_mark(c, sync);
  }
  size_t pos = sync;
  size_t last = sync;
  while (err == NK_SUCCESS && pos < x) {
    size_t next = ink_char_end(c->s, c->ascii, c->str, c->len, pos);
    if (next > x) {
      break;
    }
    pos = next;
    if (pos - last >= BACK_PIECE) {
      err = back_push_mark(c, pos);
      last = pos;
    }
  }
  c->marked_to = x;
  return err == NK_SUCCESS ? back_count(c, sync, pos) : err;
}

static nk_error_t back_fill_piece(back_cursor_t* c, size_t x, size_t* out_pos) {
  c->lo = c->marks[c->num_marks - 1];
  size_t words = (x - c->lo) / 64 + 1;
  void* bits = c->bits;
  nk_error_t err = back_grow(&bits, &c->bits_cap, c->frame_bits, words, sizeof(uint64_t));
  c->bits = (uint64_t*)bits;
  if (err != NK_SUCCESS) {
    return err;
  }
  memset(c->bits, 0, words * sizeof(uint64_t));
  c->bits[0] = 1;
  size_t pos = c->lo;
  while (pos < x) {
    size_t next = ink_char_end(c->s, c->ascii, c->str, c->len, pos);
    if (next > x) {
      break;
    }
    pos = next;
    c->bits[(pos - c->lo) / 64] |= UINT64_C(1) << ((pos - c->lo) % 64);
  }
  c->piece = true;
  c->hi = x;
  *out_pos = pos;
  return back_count(c, c->lo, pos);
}

MATCHING_NOINLINE nk_error_t ink_back_piece_head(back_cursor_t* c, size_t y, size_t* out_pos) {
  if (c->piece && y >= c->lo && y <= c->hi) {
    size_t i = y - c->lo + 1;
    do {
      i--;
    } while ((c->bits[i / 64] >> (i % 64) & 1) == 0);
    *out_pos = c->lo + i;
    return back_count(c, *out_pos, y);
  }
  c->piece = false;
  if (y > c->marked_to) {
    c->num_marks = 0;
  }
  while (c->num_marks > 0 && c->marks[c->num_marks - 1] > y) {
    c->num_marks--;
  }
  nk_error_t err = c->num_marks == 0 ? back_mark_up_to(c, y) : NK_SUCCESS;
  return err == NK_SUCCESS ? back_fill_piece(c, y, out_pos) : err;
}

#endif

// The last boundary at or before `y`, read forward from a head or the start
// among the `near` bytes before it; SIZE_MAX if there is none.
static inline size_t back_near_head(const back_cursor_t* c, size_t y) {
  const bool* heads = c->prog->heads;
  const uint8_t* str = c->str;
  if (heads[str[y]]) {
    return y;
  }
  size_t lo = y > c->near ? y - c->near : 0;
  for (size_t h = y; h > lo;) {
    h--;
    if (h == 0 || heads[str[h]]) {
      size_t pos = h;
      for (;;) {
        size_t next = ink_char_end(c->s, c->ascii, str, c->len, pos);
        if (next > y) {
          return pos;
        }
        pos = next;
      }
    }
  }
  return SIZE_MAX;
}

// The last boundary at or before `y`.
static nk_error_t back_head(back_cursor_t* c, size_t y, size_t* out_pos) {
  if (y >= c->len) {
    *out_pos = c->len;
    return NK_SUCCESS;
  }
  if (c->near > 0) {
    size_t head = back_near_head(c, y);
    if (head != SIZE_MAX) {
      *out_pos = head;
      return back_count(c, head, y);
    }
  }
  return ink_back_piece_head(c, y, out_pos);
}

// `pos` is a boundary after 0.
static inline nk_error_t back_prev(back_cursor_t* c, size_t pos, size_t* out_pos) {
  size_t y = pos - 1;
  if (c->near > 0) {
    size_t head = back_near_head(c, y);
    if (head != SIZE_MAX) {
      *out_pos = head;
      return back_count(c, head, pos);
    }
  }
  return ink_back_piece_head(c, y, out_pos);
}

static bool back_may_begin(const back_cursor_t* c, size_t pos) {
  const ink_program_body_t* prog = c->prog;
  if (prog->prefilter_table[pos < c->len ? c->str[pos] : INK_PEEK_SIZE - 1] == 0) {
    return false;
  }
  return (prog->prefilter.flags & INK_PREFILTER_LINE_HEAD) == 0 ||
         ink_line_head_at(prog, c->s, c->ascii, c->str, c->len, pos);
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

// The last boundary at or before `from` and not before `low` where the table of
// the prefilter lets a match begin, or SIZE_MAX if there is none.
MATCHING_NOINLINE nk_error_t ink_back_candidate(back_cursor_t* c, size_t from, size_t low, size_t* out) {
  const ink_program_body_t* prog = c->prog;
  const uint8_t* table = prog->prefilter_table;
  const uint8_t* str = c->str;
  bool line_head = (prog->prefilter.flags & INK_PREFILTER_LINE_HEAD) != 0;
  *out = SIZE_MAX;
  size_t y = from;
  if (y >= c->len) {
    if (table[INK_PEEK_SIZE - 1] != 0 && (!line_head || ink_line_head_at(prog, c->s, c->ascii, str, c->len, c->len))) {
      *out = c->len;
      return NK_SUCCESS;
    }
    if (c->len <= low) {
      return NK_SUCCESS;
    }
    y = c->len - 1;
  }
  for (;;) {
    size_t floor = ink_scan_begin_back(&c->cur, y);
    if (floor < low) {
      floor = low;
    }
    size_t z = y;
    while (z > floor && table[str[z]] == 0) {
      z--;
    }
    nk_error_t err = back_count(c, z, y);
    if (err != NK_SUCCESS) {
      return err;
    }
    uint8_t entry = table[str[z]];
    if (entry == 0) {
      if (z == low) {
        return NK_SUCCESS;
      }
      y = z;
      continue;
    }
    size_t head = z;
    if (entry != 1 && (err = back_head(c, z, &head)) != NK_SUCCESS) {
      return err;
    }
    if (head == z) {
      if (!line_head || ink_line_head_at(prog, c->s, c->ascii, str, c->len, z)) {
        *out = z;
        return NK_SUCCESS;
      }
      if (z == low) {
        return NK_SUCCESS;
      }
      y = z - 1;
    } else {
      if (head < low) {
        return NK_SUCCESS;
      }
      y = head;
    }
  }
}

#endif

static bool back_has_needle(const ink_program_body_t* prog) {
  ink_prefilter_kind_t kind = prog->prefilter.kind;
  return kind == INK_PREFILTER_LITERAL || kind == INK_PREFILTER_SETS || kind == INK_PREFILTER_LITERALS;
}

static nk_error_t back_needle_target(back_cursor_t* c, size_t pos, size_t* target) {
  const ink_prefilter_t* pf = &c->prog->prefilter;
  size_t upto =
    pf->max_distance == INK_PREFILTER_NO_BOUND || pos > SIZE_MAX - pf->max_distance ? SIZE_MAX : pos + pf->max_distance;
  size_t found = c->needle_at;
  if (!c->needle_known || upto > c->needle_upto || (found != SIZE_MAX && upto < found)) {
    found = ink_needle_find_back(c->prog, &c->cur, c->str, c->len, upto);
    if (c->cur.err != NK_SUCCESS) {
      return c->cur.err;
    }
    c->needle_known = true;
    c->needle_upto = upto;
    c->needle_at = found;
  }
  if (found == SIZE_MAX || found < pf->min_distance) {
    *target = SIZE_MAX;
  } else {
    *target = found - pf->min_distance < pos ? found - pf->min_distance : pos;
  }
  return NK_SUCCESS;
}

static size_t back_dfa_after(const ink_program_body_t* prog, const ink_match_state_t* state) {
  ink_prefilter_kind_t kind = prog->prefilter.kind;
  if (
    prog->alphabet.num_classes == 0 || kind == INK_PREFILTER_BEGIN_STRING || kind == INK_PREFILTER_END_PREVIOUS_MATCH
  ) {
    return SIZE_MAX;
  }
  switch (state->engine) {
    case INK_ENGINE_AUTO:
      return BACK_TRIES_BEFORE_DFA;
    case INK_ENGINE_DFA:
      return 0;
    default:
      return SIZE_MAX;
  }
}

static nk_error_t back_by_dfa(back_cursor_t* c, size_t* pos, bool* none) {
  ink_match_state_t* st = c->state;
  st->engines_used |= ENGINE_BIT(INK_ENGINE_DFA);
  size_t begin;
  ink_dfa_result_t result;
  nk_error_t err = ink_dfa_last_begin(
    c->prog,
    &c->cache->dfas[INK_DFA_REVERSE],
    st,
    c->str,
    c->len,
    c->last_start,
    *pos,
    &begin,
    &result
  );
  if (err != NK_SUCCESS || result == INK_DFA_GAVE_UP) {
    return err;
  }
  if (result == INK_DFA_NO_MATCH) {
    *none = true;
    return NK_SUCCESS;
  }
  if (begin == *pos) {
    return NK_SUCCESS;
  }
  size_t at;
  if ((err = back_head(c, begin, &at)) != NK_SUCCESS) {
    return err;
  }
  if (at != begin) {
    // The marks are read again from before `*pos`.
    c->num_marks = 0;
    c->piece = false;
    return NK_SUCCESS;
  }
  *pos = at;
  return NK_SUCCESS;
}

// The last position to try from, `*x`, and the first, `*low`; false if none.
static bool
back_range(const ink_program_body_t* prog, size_t len, size_t start, size_t last_start, size_t* x, size_t* low) {
  const ink_prefilter_t* pf = &prog->prefilter;
  *low = pf->max_to_end != INK_PREFILTER_NO_BOUND && len > pf->max_to_end ? len - pf->max_to_end : 0;
  if (*low < last_start) {
    *low = last_start;
  }
  *x = start < len - pf->min_len ? start : len - pf->min_len;
  if (pf->kind == INK_PREFILTER_BEGIN_STRING) {
    *x = 0;
  }
  return *x >= *low;
}

// A position that the prefilter passes over takes a tick of a fast compile, as
// in a forward search.
static inline void back_pass(const ink_program_body_t* prog, ink_match_state_t* state, size_t top, size_t pos) {
  if (prog->fast_compile && top > pos) {
    ink_program_add_ticks(state->program, top - pos);
  }
}

static nk_error_t back_tries(
  back_cursor_t* c,
  vm_tries_t* tries,
  size_t start,
  size_t x,
  size_t low,
  nk_match_t* match,
  bool* out_matched
) {
  const ink_program_body_t* program = c->prog;
  ink_match_state_t* state = c->state;
  const ink_prefilter_t* pf = &program->prefilter;
  size_t pos;
  nk_error_t err = back_head(c, x, &pos);
  if (err != NK_SUCCESS || (pf->kind == INK_PREFILTER_END_PREVIOUS_MATCH && pos != start)) {
    return err;
  }
  bool needle = back_has_needle(program);
  bool once = pf->kind == INK_PREFILTER_END_PREVIOUS_MATCH;
  bool by_table = !needle && !once;
  size_t from = pos;
  size_t top = pos;
  size_t dfa_after = back_dfa_after(program, state);
  size_t tries_made = 0;
  while (pos >= low) {
    if (needle) {
      size_t target;
      err = back_needle_target(c, pos, &target);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (target == SIZE_MAX || target < low) {
        break;
      }
      if (target < pos) {
        err = back_head(c, target, &pos);
        if (err != NK_SUCCESS) {
          return err;
        }
        continue;
      }
    } else if (by_table) {
      err = ink_back_candidate(c, from, low, &pos);
      if (err != NK_SUCCESS) {
        return err;
      }
      if (pos == SIZE_MAX) {
        break;
      }
    }
    if (tries_made >= dfa_after) {
      dfa_after = SIZE_MAX;
      size_t at = pos;
      bool none = false;
      err = back_by_dfa(c, &at, &none);
      if (err != NK_SUCCESS || none) {
        return err;
      }
      if (at != pos) {
        pos = at;
        from = at;
        continue;
      }
    }
    if (by_table || back_may_begin(c, pos)) {
      bool again = (state->engines_used & ENGINE_BIT(INK_ENGINE_BACKTRACK)) != 0;
      if (
        again && state->extra != NULL && pf->max_reach != INK_PREFILTER_NO_BOUND && pos <= SIZE_MAX - 64 - pf->max_reach
      ) {
        ink_memo_release_from(&state->extra->memo, pos + pf->max_reach);
      }
      back_pass(program, state, top, pos);
      err = match_from(program, state, c->cache, tries, c->str, c->len, pos, start, again, match, out_matched);
      tries_made++;
      if (err != NK_SUCCESS || *out_matched) {
        return err;
      }
      top = pos > low ? pos - 1 : low;
    }
    if (pos == 0 || once) {
      break;
    }
    if (by_table) {
      if (pos == low) {
        break;
      }
      from = pos - 1;
      continue;
    }
    err = back_prev(c, pos, &pos);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  back_pass(program, state, top, low);
  return NK_SUCCESS;
}

static nk_error_t search_backward(
  const ink_program_body_t* program,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* out_matched
) {
  size_t x;
  size_t low;
  if (!back_range(program, len, start, last_start, &x, &low)) {
    return NK_SUCCESS;
  }
  back_cursor_t c;
  back_begin(&c, program, state, cache, str, len, last_start);
  vm_tries_t tries;
  tries.begun = false;
  nk_error_t err = back_tries(&c, &tries, start, x, low, match, out_matched);
  if (tries.begun) {
    ink_match_state_end_stacks(state);
  }
  back_end(&c);
  return err;
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

MATCHING_NOINLINE nk_error_t ink_literal_search_backward(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
) {
  size_t upto;
  size_t low;
  if (!back_range(prog, len, start, last_start, &upto, &low)) {
    return NK_SUCCESS;
  }
  back_cursor_t c;
  back_begin(&c, prog, state, NULL, str, len, last_start);
  nk_error_t err = NK_SUCCESS;
  if (prog->prefilter.kind == INK_PREFILTER_NONE) {
    size_t at;
    err = ink_back_candidate(&c, upto, low, &at);
    if (err == NK_SUCCESS && at != SIZE_MAX && at >= low) {
      if (match != NULL) {
        match->captures[0] = (nk_span_t){at, literal_end(prog, str, len, at)};
        match->tried_at = at;
      }
      *matched = true;
    }
    back_end(&c);
    return err;
  }
  for (;;) {
    size_t at = ink_needle_find_back(prog, &c.cur, str, len, upto);
    err = c.cur.err;
    if (err != NK_SUCCESS || at == SIZE_MAX || at < low) {
      break;
    }
    size_t head;
    err = back_head(&c, at, &head);
    if (err != NK_SUCCESS) {
      break;
    }
    if (head == at) {
      if (match != NULL) {
        match->captures[0] = (nk_span_t){at, literal_end(prog, str, len, at)};
        match->tried_at = at;
      }
      *matched = true;
      break;
    }
    upto = head;
  }
  back_end(&c);
  return err;
}

#endif

typedef enum {
  SEARCH_FORWARD,
  SEARCH_AGAIN,
  SEARCH_BACKWARD,
  MATCH_AT,
} search_kind_t;

typedef struct {
  ink_program_cache_t* cache;
  nk_error_t err;
  bool own;
} program_cache_t;

static MATCHING_NOINLINE program_cache_t cache_made_for(const nk_program_t* prog) {
  program_cache_t c = {NULL, NK_SUCCESS, nk_program_stateless(prog)};
  c.err = c.own ? ink_program_make_cache(prog, &c.cache) : ink_program_cache_of(prog, &c.cache);
  return c;
}

NARAKU_INLINE program_cache_t cache_for(const nk_program_t* prog, const ink_program_body_t* body) {
  if (prog->cache != NULL || !ink_program_body_uses_cache(body)) {
    return (program_cache_t){prog->cache, NK_SUCCESS, false};
  }
  return cache_made_for(prog);
}

typedef struct {
  const ink_program_body_t* body;
  nk_error_t err;
} upgraded_t;

static MATCHING_NOINLINE upgraded_t upgrade(const nk_program_t* prog, nk_encoding_cache_t* cache) {
  upgraded_t u;
  u.err = ink_program_upgrade(prog, cache, &u.body);
  return u;
}

static MATCHING_NOINLINE nk_error_t search_by_method(
  const nk_program_t* prog,
  const ink_program_body_t* body,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  ink_search_method_t method = (ink_search_method_t)body->search_method;
  if (method == INK_SEARCH_GRAPHEME && state->engine == INK_ENGINE_AUTO) {
    return grapheme_search(body, state, str, len, start, match, matched);
  }
  program_cache_t c = cache_for(prog, body);
  if (c.err != NK_SUCCESS) {
    return c.err;
  }
  ink_program_cache_t* cache = c.cache;
  nk_error_t err;
  if (method == INK_SEARCH_FROM_END && len - start < MIN_FROM_END_LEN) {
    method = (body->prefilter.flags & INK_PREFILTER_NEXT_LINE) != 0 ? INK_SEARCH_LINE_TRIES : INK_SEARCH_BY_ENGINES;
  }
  if (method == INK_SEARCH_FROM_END && !by_pike(body, state) && by_dfa(body, state, false)) {
    err =
      search_from_end(body, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
  } else if (method == INK_SEARCH_LINE_TRIES) {
    err =
      search_by_lines(body, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
  } else {
    err = search(body, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
  }
  if (c.own) {
    ink_program_cache_free(cache);
  }
  return err;
}

NARAKU_INLINE nk_error_t search_by_body(
  search_kind_t kind,
  const nk_program_t* prog,
  const ink_program_body_t* body,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used = 0;
  if (kind != SEARCH_BACKWARD && start > len) {
    return NK_SUCCESS;
  }
  if (kind != SEARCH_AGAIN && len < body->prefilter.min_len) {
    return NK_SUCCESS;
  }
  if ((kind == SEARCH_FORWARD || kind == SEARCH_AGAIN) && body->search_method > INK_SEARCH_BEFORE_NEEDLE) {
    if (body->search_method == INK_SEARCH_LITERAL && state->engine == INK_ENGINE_AUTO) {
      return ink_literal_search(body, &state->interrupt, str, len, start, last_start, match, matched);
    }
    return search_by_method(
      prog,
      body,
      state,
      str,
      len,
      start,
      last_start,
      end_of_previous_match,
      kind == SEARCH_AGAIN,
      match,
      matched
    );
  }
  if (kind == SEARCH_BACKWARD && body->search_method == INK_SEARCH_LITERAL && state->engine == INK_ENGINE_AUTO) {
    return ink_literal_search_backward(body, state, str, len, start, last_start, match, matched);
  }
  program_cache_t c = cache_for(prog, body);
  if (c.err != NK_SUCCESS) {
    return c.err;
  }
  ink_program_cache_t* cache = c.cache;
  nk_error_t err;
  if (kind == MATCH_AT) {
    err = match_from(body, state, cache, NULL, str, len, start, end_of_previous_match, false, match, matched);
  } else if (kind == SEARCH_BACKWARD) {
    err = search_backward(body, state, cache, str, len, start, last_start, match, matched);
  } else {
    err = search(
      body,
      state,
      cache,
      str,
      len,
      start,
      last_start,
      end_of_previous_match,
      kind == SEARCH_AGAIN,
      match,
      matched
    );
  }
  if (c.own) {
    ink_program_cache_free(cache);
  }
  return err;
}

NARAKU_INLINE nk_error_t search_by_program(
  search_kind_t kind,
  ink_match_state_t* state,
  nk_encoding_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t end_of_previous_match,
  size_t previous_begin,
  nk_match_t* match,
  bool* matched
) {
  const nk_program_t* prog = state->program;
  state->interrupt.deadline = 0;
  state->interrupt.ticks = 0;
  state->interrupt.reached = 0;
  *matched = false;
  const ink_program_body_t* body = ink_program_body(prog);
  if (
    (kind == SEARCH_FORWARD || kind == SEARCH_AGAIN) && body->search_method == INK_SEARCH_LITERAL &&
    state->engine == INK_ENGINE_AUTO && !body->fast_compile && start <= len &&
    (kind == SEARCH_AGAIN || len >= body->prefilter.min_len)
  ) {
    state->engines_used = 0;
    return ink_literal_search(body, &state->interrupt, str, len, start, last_start, match, matched);
  }
  if (
    kind == SEARCH_BACKWARD && body->search_method == INK_SEARCH_LITERAL && state->engine == INK_ENGINE_AUTO &&
    !body->fast_compile && len >= body->prefilter.min_len
  ) {
    state->engines_used = 0;
    return ink_literal_search_backward(body, state, str, len, start, last_start, match, matched);
  }
  if (body->fast_compile && upgrades(state, len)) {
    upgraded_t u = upgrade(prog, cache);
    if (u.err != NK_SUCCESS) {
      return u.err;
    }
    body = u.body;
  }
  for (;;) {
    nk_error_t err =
      search_by_body(kind, prog, body, state, str, len, start, last_start, end_of_previous_match, match, matched);
    if (err == INK_ERR_UPGRADE_NEEDED) {
      upgraded_t u = upgrade(prog, cache);
      if (u.err != NK_SUCCESS) {
        return u.err;
      }
      body = u.body;
      state->memo_from_start = true;
      *matched = false;
      continue;
    }
    state->memo_from_start = false;
    if (
      previous_begin == NK_UNSET || err != NK_SUCCESS || !*matched || match->captures[0].begin != previous_begin ||
      match->captures[0].end != end_of_previous_match
    ) {
      return err;
    }
    *matched = false;
    if (start >= len) {
      return NK_SUCCESS;
    }
    start += nk_scheme_next(prog->enc->scheme, str + start, len - start).len;
    if (start > last_start) {
      return NK_SUCCESS;
    }
  }
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
#define ENTRY(name) ink_##name##_whole_match
#else
#define ENTRY(name) ink_##name##_with_groups
#endif

NARAKU_INLINE nk_error_t forward_from(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  *out_matched = false;
  if (starts.begin > starts.end || starts.begin > len) {
    return NK_SUCCESS;
  }
  size_t last_start = starts.end < len ? starts.end : len;
  return search_by_program(
    starts.begin == last_start ? MATCH_AT : SEARCH_FORWARD,
    state,
    encoding_cache,
    str,
    len,
    starts.begin,
    last_start,
    starts.begin,
    NK_UNSET,
    match,
    out_matched
  );
}

nk_error_t ENTRY(forward)(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  return forward_from(state, encoding_cache, str, len, starts, match, out_matched);
}

nk_error_t ENTRY(backward)(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  *out_matched = false;
  if (starts.begin > starts.end) {
    return NK_SUCCESS;
  }
  return search_by_program(
    SEARCH_BACKWARD,
    state,
    encoding_cache,
    str,
    len,
    starts.end,
    starts.begin,
    starts.end,
    NK_UNSET,
    match,
    out_matched
  );
}

NARAKU_INLINE nk_error_t
iter_found(ink_match_iter_state_t* iter, nk_error_t err, const nk_match_t* match, const bool* out_matched) {
  if (err == NK_SUCCESS && *out_matched) {
    iter->previous = match->captures[0];
    iter->previous_tried_at = match->tried_at;
  }
  return err;
}

NARAKU_INLINE nk_error_t iter_again(ink_match_iter_state_t* iter, nk_match_t* match, bool* out_matched) {
  *out_matched = false;
  size_t end = iter->previous.end;
  size_t start = end;
  if (end == iter->previous_tried_at) {
    if (end >= iter->len) {
      return NK_SUCCESS;
    }
    start += nk_scheme_next(iter->state.program->enc->scheme, iter->str + end, iter->len - end).len;
  }
  if (start > iter->starts.end) {
    return NK_SUCCESS;
  }
  nk_error_t err = search_by_program(
    SEARCH_AGAIN,
    &iter->state,
    iter->encoding_cache,
    iter->str,
    iter->len,
    start,
    iter->starts.end,
    end,
    iter->previous.begin,
    match,
    out_matched
  );
  return iter_found(iter, err, match, out_matched);
}

static MATCHING_NOINLINE nk_error_t iter_match_at(ink_match_iter_state_t* iter, nk_match_t* match, bool* out_matched) {
  size_t start = iter->starts.begin;
  nk_error_t err = search_by_program(
    MATCH_AT,
    &iter->state,
    iter->encoding_cache,
    iter->str,
    iter->len,
    start,
    start,
    start,
    NK_UNSET,
    match,
    out_matched
  );
  return iter_found(iter, err, match, out_matched);
}

NARAKU_INLINE nk_error_t iter_next(ink_match_iter_state_t* iter, nk_match_t* match, bool* out_matched) {
  if (iter->previous.begin != NK_UNSET) {
    return iter_again(iter, match, out_matched);
  }
  size_t start = iter->starts.begin;
  if (start >= iter->starts.end) {
    if (start == iter->starts.end) {
      return iter_match_at(iter, match, out_matched);
    }
    *out_matched = false;
    return NK_SUCCESS;
  }
  nk_error_t err = search_by_program(
    SEARCH_FORWARD,
    &iter->state,
    iter->encoding_cache,
    iter->str,
    iter->len,
    start,
    iter->starts.end,
    start,
    NK_UNSET,
    match,
    out_matched
  );
  return iter_found(iter, err, match, out_matched);
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
nk_error_t ink_iter_next_whole_match(ink_match_iter_state_t* iter, nk_match_t* match, bool* out_matched) {
  return iter_next(iter, match, out_matched);
}

NARAKU_INLINE nk_error_t match_whole(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  ink_match_state_t state;
  init_state(&state, program, settings);
  nk_error_t err = forward_from(&state, encoding_cache, str, len, starts, match, out_matched);
  destroy_state(&state);
  return err;
}

nk_error_t ink_match_whole_match(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  return match_whole(program, settings, encoding_cache, str, len, starts, match, out_matched);
}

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
) {
  const ink_program_body_t* body = ink_program_body(program);
  if (body->search_method == INK_SEARCH_LITERAL) {
    return ink_match_literal(program, settings, encoding_cache, str, len, starts, whole_match_only, match, out_matched);
  }
  if (len < body->prefilter.min_len && !body->fast_compile) {
    *out_matched = false;
    return NK_SUCCESS;
  }
  if (!whole_match_only && match != NULL) {
    return ink_match_with_groups(program, settings, encoding_cache, str, len, starts, match, out_matched);
  }
  return match_whole(program, settings, encoding_cache, str, len, starts, match, out_matched);
}
#endif

#if !INK_SEARCH_WHOLE_MATCH_ONLY

nk_error_t ink_match_by_state(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
) {
  if (whole_match_only || match == NULL) {
    return ink_forward_whole_match(state, encoding_cache, str, len, starts, match, out_matched);
  }
  return ink_forward_with_groups(state, encoding_cache, str, len, starts, match, out_matched);
}

nk_error_t ink_match_backward_by_state(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only,
  nk_match_t* match,
  bool* out_matched
) {
  if (whole_match_only || match == NULL) {
    return ink_backward_whole_match(state, encoding_cache, str, len, starts, match, out_matched);
  }
  return ink_backward_with_groups(state, encoding_cache, str, len, starts, match, out_matched);
}

nk_error_t ink_match_with_groups(
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  nk_match_t* match,
  bool* out_matched
) {
  const ink_program_body_t* body = ink_program_body(program);
  ink_match_state_t state;
  init_state(&state, program, settings);
  nk_error_t err;
  if (
    starts.begin == starts.end && starts.begin <= len && ink_vm_one_pass(body, &state, match) && !body->fast_compile &&
    !body->no_backtrack
  ) {
    *out_matched = false;
    err = ink_vm_match_one_pass(body, &state, str, len, starts.begin, starts.begin, match, out_matched);
  } else {
    err = forward_from(&state, encoding_cache, str, len, starts, match, out_matched);
  }
  destroy_state(&state);
  return err;
}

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
) {
  const ink_program_body_t* body = ink_program_body(program);
  if (starts.begin == starts.end && starts.begin < len && body->heads[str[starts.begin]]) {
    *out_matched = literal_at(body, str, len, starts.begin);
    if (*out_matched && match != NULL) {
      match->captures[0] = (nk_span_t){starts.begin, literal_end(body, str, len, starts.begin)};
      match->tried_at = starts.begin;
    }
    return NK_SUCCESS;
  }
  if (starts.begin < starts.end && starts.begin < len && len >= body->prefilter.min_len) {
    const nk_match_limits_t* limits =
      settings != NULL && settings->match_limits != NULL ? settings->match_limits : &program->match_limits;
    ink_interrupt_state_t interrupt = {.settings = settings, .timeout_ns = limits->match_timeout_ns};
    *out_matched = false;
    return ink_literal_search(
      body,
      &interrupt,
      str,
      len,
      starts.begin,
      starts.end < len ? starts.end : len,
      match,
      out_matched
    );
  }
  if (whole_match_only || match == NULL) {
    return ink_match_whole_match(program, settings, encoding_cache, str, len, starts, match, out_matched);
  }
  return ink_match_with_groups(program, settings, encoding_cache, str, len, starts, match, out_matched);
}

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
) {
  ink_match_state_t state;
  init_state(&state, program, settings);
  nk_error_t err;
  if (whole_match_only || match == NULL) {
    err = ink_backward_whole_match(&state, encoding_cache, str, len, starts, match, out_matched);
  } else {
    err = ink_backward_with_groups(&state, encoding_cache, str, len, starts, match, out_matched);
  }
  destroy_state(&state);
  return err;
}

static ink_match_iter_state_t* iter_of(nk_match_iter_t* iter) {
  return &((ink_match_iter_storage_t*)(void*)iter)->iter;
}

void nk_match_iter_init(
  nk_match_iter_t* match_iter,
  const nk_program_t* program,
  const nk_match_settings_t* settings,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  nk_span_t starts,
  bool whole_match_only
) {
  ink_match_iter_state_t* iter = iter_of(match_iter);
  init_state(&iter->state, program, settings);
  iter->encoding_cache = encoding_cache;
  iter->str = str;
  iter->len = len;
  iter->starts = (nk_span_t){starts.begin, starts.end < len ? starts.end : len};
  iter->previous.begin = NK_UNSET;
  iter->whole_match_only = whole_match_only;
}

nk_error_t nk_match_iter_next(nk_match_iter_t* match_iter, nk_match_t* match, bool* out_matched) {
  ink_match_iter_state_t* iter = iter_of(match_iter);
  if (iter->whole_match_only) {
    return ink_iter_next_whole_match(iter, match, out_matched);
  }
  return iter_next(iter, match, out_matched);
}

void nk_match_iter_destroy(nk_match_iter_t* iter) {
  destroy_state(&iter_of(iter)->state);
}

ink_match_state_t* ink_match_iter_state(nk_match_iter_t* iter) {
  return &iter_of(iter)->state;
}

nk_error_t ink_search_again(
  ink_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* out_matched
) {
  return search_by_program(
    SEARCH_AGAIN,
    state,
    encoding_cache,
    str,
    len,
    start,
    len,
    end_of_previous_match,
    NK_UNSET,
    match,
    out_matched
  );
}

nk_error_t ink_match_at(
  ink_match_state_t* state,
  nk_encoding_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* matched
) {
  return search_by_program(MATCH_AT, state, cache, str, len, pos, pos, end_of_previous_match, NK_UNSET, match, matched);
}

#endif
