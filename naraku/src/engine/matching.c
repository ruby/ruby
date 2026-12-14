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

#define INITIAL_CAP 64

#if defined(__GNUC__) || defined(__clang__)
#define MATCHING_NOINLINE __attribute__((noinline))
#else
#define MATCHING_NOINLINE
#endif

typedef char storage_fits[sizeof(ink_match_state_storage_t) == sizeof(nk_match_state_t) ? 1 : -1];

typedef struct {
  char c;
  ink_match_state_storage_t storage;
} storage_alignment_t;

typedef struct {
  char c;
  nk_match_state_t storage;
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

void nk_match_state_init(
  nk_match_state_t* match_state,
  const nk_program_t* program,
  const nk_match_settings_t* settings
) {
  const nk_match_limits_t* limits =
    settings != NULL && settings->match_limits != NULL ? settings->match_limits : &program->match_limits;
  ink_match_state_t* state = ink_match_state_of(match_state);
  memset(state, 0, sizeof(*state));
  state->program = program;
  state->match_options =
    settings != NULL && settings->match_options != NULL ? settings->match_options : &program->match_options;
  state->stack_limit = limits->max_match_stack_size;
  state->interrupt.settings = settings;
  state->interrupt.timeout_ns = limits->match_timeout_ns;
  state->memo.limit = limits->max_memo_table_size;
}

bool nk_match_state_upgraded(const nk_match_state_t* state) {
  return ink_match_state_of_const(state)->upgraded;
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

void ink_match_state_set_memo_mode(nk_match_state_t* state, ink_memo_mode_t mode) {
  ink_match_state_of(state)->memo.mode = mode;
}

size_t ink_match_state_memo_visits(const nk_match_state_t* state) {
  return ink_match_state_of_const(state)->visits;
}

size_t ink_match_state_absence_reads(const nk_match_state_t* state) {
  const ink_match_state_extra_t* extra = ink_match_state_of_const(state)->extra;
  return extra != NULL ? extra->absences.reads : 0;
}

void ink_match_state_set_engine(nk_match_state_t* state, ink_engine_t engine) {
  ink_match_state_of(state)->engine = engine;
}

uint32_t ink_match_state_engines_used(const nk_match_state_t* state) {
  return ink_match_state_of_const(state)->engines_used;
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
  return NK_SUCCESS;
}

static void free_extra(ink_match_state_extra_t* extra) {
  ink_memo_free(&extra->memo);
  if (extra->absences.tables != NULL) {
    ink_absences_free(&extra->absences);
  }
  if (extra->pike.bytes != 0) {
    ink_pike_buffers_free(&extra->pike);
  }
  for (size_t m = 0; m < 2; m++) {
    free_if_any(extra->grapheme_bits[m], extra->grapheme_bits_cap[m] * sizeof(uint64_t));
  }
  free_if_any(extra->head_bits, extra->head_bits_cap * sizeof(uint64_t));
  free_if_any(extra->back_marks, extra->back_marks_cap * sizeof(size_t));
  free_if_any(extra->back_bits, extra->back_bits_cap * sizeof(uint64_t));
  NARAKU_XFREE_SIZED(extra, sizeof(ink_match_state_extra_t));
}

static MATCHING_NOINLINE void destroy_owned(ink_match_state_t* state) {
  if (state->extra != NULL) {
    free_extra(state->extra);
  }
  free_stack(state, state->choices, INK_IN_FRAME_CHOICES, state->choices_cap * sizeof(ink_choice_t));
  free_stack(state, state->trail, INK_IN_FRAME_TRAIL, state->trail_cap * sizeof(ink_trail_t));
  free_stack(state, state->regs, INK_IN_FRAME_REGS, state->regs_cap * sizeof(size_t));
  if (state->dfa_work.scratch != NULL) {
    ink_dfa_work_free(&state->dfa_work);
  }
}

void nk_match_state_destroy(nk_match_state_t* match_state) {
  ink_match_state_t* state = ink_match_state_of(match_state);
  if (
    state->extra != NULL || state->choices != NULL || state->trail != NULL || state->regs != NULL ||
    state->dfa_work.scratch != NULL
  ) {
    destroy_owned(state);
  }
}

void ink_match_state_begin_stacks(ink_match_state_t* state, ink_vm_stacks_t* stacks) {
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

void ink_match_state_end_stacks(ink_match_state_t* state) {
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
         state->engine == INK_ENGINE_PIKE || state->engine == INK_ENGINE_DFA || state->memo.mode == INK_MEMO_ALWAYS ||
         ink_program_accumulated_ticks(state->program) > options->upgrade_ticks;
}

static nk_error_t upgrade(
  const nk_program_t* prog,
  ink_match_state_t* state,
  nk_encoding_cache_t* cache,
  const ink_program_body_t** out
) {
  bool replaced = false;
  nk_error_t err = ink_program_upgrade(prog, cache, out, &replaced);
  state->upgraded = state->upgraded || replaced;
  return err;
}

static nk_error_t pike_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t begin_of_matching,
  bool anchored,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used |= ENGINE_BIT(INK_ENGINE_PIKE);
  ink_match_state_extra_t* extra;
  nk_error_t err = ink_match_state_extra(state, &extra);
  if (err != NK_SUCCESS) {
    return err;
  }
  return ink_pike_search(
    prog,
    &extra->pike,
    cache,
    &state->interrupt,
    state->stack_limit,
    str,
    len,
    start,
    last_start,
    begin_of_matching,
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
  size_t begin_of_matching,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
  return ink_vm_match_at(prog, state, cache, str, len, pos, begin_of_matching, again, match, matched);
}

static bool by_dfa(const ink_program_body_t* prog, const ink_match_state_t* state, bool anchored) {
  switch (state->engine) {
    case INK_ENGINE_AUTO:
      return anchored ? prog->auto_dfa_match : prog->auto_dfa_search;
    case INK_ENGINE_DFA:
      return prog->alphabet.num_classes > 0;
    default:
      return false;
  }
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
  size_t begin_of_matching,
  bool anchored,
  bool again,
  nk_match_t* match,
  bool* matched,
  bool* done
) {
  size_t begin;
  size_t end;
  ink_dfa_result_t result;
  state->engines_used |= ENGINE_BIT(INK_ENGINE_DFA);
  if (!ink_dfa_reads(prog, anchored, start, begin_of_matching)) {
    *done = false;
    return NK_SUCCESS;
  }
  ink_prefilter_cursor_t cursor;
  if (!anchored) {
    size_t first = SIZE_MAX;
    if (ink_prefilter_begin(prog, len, last_start, &state->interrupt, &cursor)) {
      bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
      first = ink_prefilter_next(prog, prog->enc->scheme, ascii, str, len, start, begin_of_matching, &cursor);
    }
    if (first == SIZE_MAX) {
      *done = true;
      return cursor.err;
    }
    start = first;
  }
  nk_error_t err = ink_dfa_search(
    prog,
    cache,
    state,
    anchored ? NULL : &cursor,
    str,
    len,
    start,
    last_start,
    begin_of_matching,
    anchored,
    match == NULL,
    again && state->engine == INK_ENGINE_AUTO && by_vm(prog, state),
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
  if (prog->nfa_saves) {
    if (!by_vm(prog, state)) {
      return pike_search(prog, state, cache, str, len, begin, begin, begin_of_matching, true, match, matched);
    }
    return vm_match_at(prog, state, cache, str, len, begin, begin_of_matching, false, match, matched);
  }
  match->captures[0] = begin;
  match->captures[1] = end;
  for (size_t i = 2; i < 2 * (prog->num_captures + 1); i++) {
    match->captures[i] = NK_UNSET;
  }
  match->tried_at = begin;
  *matched = true;
  return NK_SUCCESS;
}

static nk_error_t match_from(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t begin_of_matching,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  if (by_pike(prog, state)) {
    return pike_search(prog, state, cache, str, len, pos, pos, begin_of_matching, true, match, matched);
  }
  if (by_dfa(prog, state, true)) {
    bool done;
    nk_error_t err =
      dfa_search(prog, state, cache, str, len, pos, pos, begin_of_matching, true, false, match, matched, &done);
    if (done) {
      return err;
    }
  }
  if (!by_vm(prog, state)) {
    return pike_search(prog, state, cache, str, len, pos, pos, begin_of_matching, true, match, matched);
  }
  return vm_match_at(prog, state, cache, str, len, pos, begin_of_matching, again, match, matched);
}

static nk_error_t literal_search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
) {
  ink_prefilter_cursor_t cursor = {
    .interrupt = &state->interrupt,
    .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES,
    .err = NK_SUCCESS
  };
  size_t known = start;
  size_t at = start;
  for (;;) {
    at = ink_needle_find(prog, &cursor, str, len, at);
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
    match->captures[0] = at;
    match->captures[1] = at + prog->strs[prog->prefilter.str].len;
    match->tried_at = at;
  }
  *matched = true;
  return NK_SUCCESS;
}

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
    match->captures[0] = start;
    match->captures[1] = nk_encoding_grapheme_next_boundary(prog->enc, m, str, len, start, graphemes);
    match->tried_at = start;
  }
  *matched = true;
  return NK_SUCCESS;
}

static bool by_no_engine(const ink_program_body_t* prog, const ink_match_state_t* state) {
  return (prog->literal_search || prog->grapheme_search) && state->engine == INK_ENGINE_AUTO;
}

static nk_error_t search_by_no_engine(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* matched
) {
  if (prog->literal_search) {
    return literal_search(prog, state, str, len, start, last_start, match, matched);
  }
  return grapheme_search(prog, state, str, len, start, match, matched);
}

// Keeps the records of the memo table if `again`; tells only whether a match
// exists if `match` is NULL.
static nk_error_t search(
  const ink_program_body_t* prog,
  ink_match_state_t* state,
  ink_program_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t begin_of_matching,
  bool again,
  nk_match_t* match,
  bool* matched
) {
  if (by_pike(prog, state)) {
    return pike_search(prog, state, cache, str, len, start, last_start, begin_of_matching, false, match, matched);
  }
  if (by_dfa(prog, state, false)) {
    bool done;
    nk_error_t err = dfa_search(
      prog,
      state,
      cache,
      str,
      len,
      start,
      last_start,
      begin_of_matching,
      false,
      again,
      match,
      matched,
      &done
    );
    if (done) {
      return err;
    }
  }
  if (!by_vm(prog, state)) {
    return pike_search(prog, state, cache, str, len, start, last_start, begin_of_matching, false, match, matched);
  }
  state->engines_used |= ENGINE_BIT(INK_ENGINE_BACKTRACK);
  return ink_vm_search(prog, state, cache, str, len, start, last_start, begin_of_matching, again, match, matched);
}

// The boundaries are read forward from a byte that begins a character wherever
// it is, and the marks every `BACK_PIECE` bytes keep each byte read a few times.
#define BACK_PIECE 4096

// The reverse DFA reads the string from its end, so a search with the DFA by
// its choice uses it only after the tries that may have been short.
#define BACK_TRIES_BEFORE_DFA 16

typedef struct {
  const ink_program_body_t* prog;
  ink_match_state_t* state;
  ink_program_cache_t* cache;
  ink_match_state_extra_t* extra;
  const uint8_t* str;
  size_t len;
  size_t last_start;
  nk_scheme_t s;
  bool ascii;
  size_t num_marks;
  size_t lo;
  ink_prefilter_cursor_t cur;
  bool needle_known;
  size_t needle_upto;
  size_t needle_at;
} back_cursor_t;

static nk_error_t back_grow(void** items, size_t* cap, size_t n, size_t size) {
  if (n <= *cap) {
    return NK_SUCCESS;
  }
  size_t new_cap = *cap == 0 ? 16 : *cap;
  while (new_cap < n) {
    if (new_cap > SIZE_MAX / 2 / size) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    new_cap *= 2;
  }
  void* grown = NARAKU_XREALLOC_SIZED(*items, new_cap * size, *cap * size);
  if (grown == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  *items = grown;
  *cap = new_cap;
  return NK_SUCCESS;
}

static nk_error_t back_push_mark(back_cursor_t* c, size_t pos) {
  ink_match_state_extra_t* extra = c->extra;
  void* marks = extra->back_marks;
  nk_error_t err = back_grow(&marks, &extra->back_marks_cap, c->num_marks + 1, sizeof(size_t));
  extra->back_marks = (size_t*)marks;
  if (err == NK_SUCCESS) {
    extra->back_marks[c->num_marks++] = pos;
  }
  return err;
}

static nk_error_t back_count(back_cursor_t* c, size_t from, size_t to) {
  return ink_scan_count(&c->cur, from, to) ? NK_SUCCESS : c->cur.err;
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
  return err == NK_SUCCESS ? back_count(c, sync, pos) : err;
}

static nk_error_t back_fill_piece(back_cursor_t* c, size_t x, size_t* out_pos) {
  ink_match_state_extra_t* extra = c->extra;
  c->lo = extra->back_marks[c->num_marks - 1];
  size_t words = (x - c->lo) / 64 + 1;
  void* bits = extra->back_bits;
  nk_error_t err = back_grow(&bits, &extra->back_bits_cap, words, sizeof(uint64_t));
  extra->back_bits = (uint64_t*)bits;
  if (err != NK_SUCCESS) {
    return err;
  }
  memset(extra->back_bits, 0, words * sizeof(uint64_t));
  extra->back_bits[0] = 1;
  size_t pos = c->lo;
  while (pos < x) {
    size_t next = ink_char_end(c->s, c->ascii, c->str, c->len, pos);
    if (next > x) {
      break;
    }
    pos = next;
    extra->back_bits[(pos - c->lo) / 64] |= UINT64_C(1) << ((pos - c->lo) % 64);
  }
  *out_pos = pos;
  return back_count(c, c->lo, pos);
}

static nk_error_t back_start(back_cursor_t* c, size_t x, size_t* out_pos) {
  c->num_marks = 0;
  nk_error_t err = back_mark_up_to(c, x);
  return err == NK_SUCCESS ? back_fill_piece(c, x, out_pos) : err;
}

static nk_error_t back_jump(back_cursor_t* c, size_t y, size_t* out_pos) {
  if (y >= c->lo) {
    size_t i = y - c->lo + 1;
    do {
      i--;
    } while ((c->extra->back_bits[i / 64] >> (i % 64) & 1) == 0);
    *out_pos = c->lo + i;
    return back_count(c, *out_pos, y);
  }
  while (c->num_marks > 0 && c->extra->back_marks[c->num_marks - 1] > y) {
    c->num_marks--;
  }
  nk_error_t err = c->num_marks == 0 ? back_mark_up_to(c, y) : NK_SUCCESS;
  return err == NK_SUCCESS ? back_fill_piece(c, y, out_pos) : err;
}

// `pos` is a boundary after 0 in the piece.
static nk_error_t back_prev(back_cursor_t* c, size_t pos, size_t* out_pos) {
  if (pos > c->lo) {
    return back_jump(c, pos - 1, out_pos);
  }
  c->num_marks--;
  nk_error_t err = c->num_marks == 0 ? back_mark_up_to(c, pos - 1) : NK_SUCCESS;
  return err == NK_SUCCESS ? back_fill_piece(c, pos - 1, out_pos) : err;
}

static bool back_may_begin(const back_cursor_t* c, size_t pos) {
  const ink_program_body_t* prog = c->prog;
  if (prog->prefilter_table[pos < c->len ? c->str[pos] : INK_PEEK_SIZE - 1] == 0) {
    return false;
  }
  return (prog->prefilter.flags & INK_PREFILTER_LINE_HEAD) == 0 ||
         ink_line_head_at(prog, c->s, c->ascii, c->str, c->len, pos);
}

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
  if (prog->alphabet.num_classes == 0 || kind == INK_PREFILTER_BEGIN_STRING || kind == INK_PREFILTER_BEGIN_MATCHING) {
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
  if ((err = back_jump(c, begin, &at)) != NK_SUCCESS) {
    return err;
  }
  if (at != begin) {
    return back_start(c, *pos, &at);
  }
  *pos = at;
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
  const ink_prefilter_t* pf = &program->prefilter;
  ink_match_state_extra_t* extra;
  nk_error_t err = ink_match_state_extra(state, &extra);
  if (err != NK_SUCCESS) {
    return err;
  }
  nk_scheme_t s = program->enc->scheme;
  back_cursor_t c = {
    .prog = program,
    .state = state,
    .cache = cache,
    .extra = extra,
    .str = str,
    .len = len,
    .last_start = last_start,
    .s = s,
    .ascii = (program->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0,
    .num_marks = 0,
    .cur = {.interrupt = &state->interrupt, .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES, .err = NK_SUCCESS},
    .needle_known = false,
  };
  size_t low = pf->max_to_end != INK_PREFILTER_NO_BOUND && len > pf->max_to_end ? len - pf->max_to_end : 0;
  if (low < last_start) {
    low = last_start;
  }
  size_t x = start < len - pf->min_len ? start : len - pf->min_len;
  if (pf->kind == INK_PREFILTER_BEGIN_STRING) {
    x = 0;
  }
  if (x < low) {
    return NK_SUCCESS;
  }
  size_t pos;
  err = back_start(&c, x, &pos);
  if (err != NK_SUCCESS || (pf->kind == INK_PREFILTER_BEGIN_MATCHING && pos != start)) {
    return err;
  }
  bool needle = back_has_needle(program);
  size_t dfa_after = back_dfa_after(program, state);
  size_t tries = 0;
  while (pos >= low) {
    if (needle) {
      size_t target;
      err = back_needle_target(&c, pos, &target);
      if (err != NK_SUCCESS || target == SIZE_MAX || target < low) {
        return err;
      }
      if (target < pos) {
        err = back_jump(&c, target, &pos);
        if (err != NK_SUCCESS) {
          return err;
        }
        continue;
      }
    }
    if (tries >= dfa_after) {
      dfa_after = SIZE_MAX;
      size_t at = pos;
      bool none = false;
      err = back_by_dfa(&c, &at, &none);
      if (err != NK_SUCCESS || none) {
        return err;
      }
      if (at != pos) {
        pos = at;
        continue;
      }
    }
    if (back_may_begin(&c, pos)) {
      bool again = (state->engines_used & ENGINE_BIT(INK_ENGINE_BACKTRACK)) != 0;
      if (again && pf->max_reach != INK_PREFILTER_NO_BOUND && pos <= SIZE_MAX - 64 - pf->max_reach) {
        ink_memo_release_from(&extra->memo, pos + pf->max_reach);
      }
      err = match_from(program, state, cache, str, len, pos, start, again, match, out_matched);
      tries++;
      if (err != NK_SUCCESS || *out_matched) {
        return err;
      }
    }
    if (pos == 0 || pf->kind == INK_PREFILTER_BEGIN_MATCHING) {
      break;
    }
    err = back_prev(&c, pos, &pos);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

typedef enum {
  SEARCH_FORWARD,
  SEARCH_AGAIN,
  SEARCH_BACKWARD,
  MATCH_AT,
} search_kind_t;

NARAKU_INLINE nk_error_t search_by_body(
  search_kind_t kind,
  const nk_program_t* prog,
  const ink_program_body_t* body,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t begin_of_matching,
  nk_match_t* match,
  bool* matched
) {
  state->engines_used = 0;
  *matched = false;
  if (kind != SEARCH_BACKWARD && start > len) {
    return NK_SUCCESS;
  }
  if ((kind == SEARCH_FORWARD || kind == SEARCH_BACKWARD) && len < body->prefilter.min_len) {
    return NK_SUCCESS;
  }
  if ((kind == SEARCH_FORWARD || kind == SEARCH_AGAIN) && by_no_engine(body, state)) {
    return search_by_no_engine(body, state, str, len, start, last_start, match, matched);
  }

  ink_program_cache_t* cache = prog->cache;
  bool own = false;
  if (cache == NULL && ink_program_body_uses_cache(body)) {
    own = nk_program_stateless(prog);
    nk_error_t err = own ? ink_program_make_cache(prog, &cache) : ink_program_cache_of(prog, &cache);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  nk_error_t err;
  if (kind == MATCH_AT) {
    err = match_from(body, state, cache, str, len, start, begin_of_matching, false, match, matched);
  } else if (kind == SEARCH_BACKWARD) {
    err = search_backward(body, state, cache, str, len, start, last_start, match, matched);
  } else {
    err =
      search(body, state, cache, str, len, start, last_start, begin_of_matching, kind == SEARCH_AGAIN, match, matched);
  }
  if (own) {
    ink_program_cache_free(cache);
  }
  return err;
}

NARAKU_INLINE nk_error_t search_by_program(
  search_kind_t kind,
  nk_match_state_t* match_state,
  nk_encoding_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t begin_of_matching,
  const nk_match_t* previous,
  nk_match_t* match,
  bool* matched
) {
  size_t previous_begin = previous != NULL ? previous->captures[0] : 0;
  ink_match_state_t* state = ink_match_state_of(match_state);
  const nk_program_t* prog = state->program;
  state->interrupt.deadline = 0;
  state->interrupt.ticks = 0;
  state->interrupt.reached = 0;
  *matched = false;
  const ink_program_body_t* body = ink_program_body(prog);
  if (body->fast_compile && upgrades(state, len)) {
    nk_error_t err = upgrade(prog, state, cache, &body);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  for (;;) {
    nk_error_t err =
      search_by_body(kind, prog, body, state, str, len, start, last_start, begin_of_matching, match, matched);
    if (err == INK_ERR_UPGRADE_NEEDED) {
      err = upgrade(prog, state, cache, &body);
      if (err != NK_SUCCESS) {
        return err;
      }
      state->memo_from_start = true;
      continue;
    }
    state->memo_from_start = false;
    if (
      previous == NULL || err != NK_SUCCESS || !*matched || match->captures[0] != previous_begin ||
      match->captures[1] != begin_of_matching
    ) {
      return err;
    }
    *matched = false;
    if (start >= len) {
      return NK_SUCCESS;
    }
    start += nk_scheme_next(prog->enc->scheme, str + start, len - start).len;
  }
}

nk_error_t nk_search(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  nk_match_t* match,
  bool* out_matched
) {
  return search_by_program(
    SEARCH_FORWARD,
    state,
    encoding_cache,
    str,
    len,
    start,
    len,
    start,
    NULL,
    match,
    out_matched
  );
}

nk_error_t nk_search_in_span(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* out_matched
) {
  if (start > last_start) {
    *out_matched = false;
    return NK_SUCCESS;
  }
  return search_by_program(
    SEARCH_FORWARD,
    state,
    encoding_cache,
    str,
    len,
    start,
    last_start,
    start,
    NULL,
    match,
    out_matched
  );
}

nk_error_t nk_search_exists(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  bool* out_matched
) {
  return search_by_program(SEARCH_FORWARD, state, encoding_cache, str, len, start, len, start, NULL, NULL, out_matched);
}

nk_error_t ink_search_again(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t begin_of_matching,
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
    begin_of_matching,
    NULL,
    match,
    out_matched
  );
}

nk_error_t nk_search_next(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  const nk_match_t* previous,
  nk_match_t* match,
  bool* out_matched
) {
  size_t end = previous->captures[1];
  size_t start = end;
  *out_matched = false;
  if (end == previous->tried_at) {
    if (end >= len) {
      return NK_SUCCESS;
    }
    start += nk_scheme_next(ink_match_state_of(state)->program->enc->scheme, str + end, len - end).len;
  }
  return search_by_program(
    SEARCH_AGAIN,
    state,
    encoding_cache,
    str,
    len,
    start,
    len,
    end,
    previous,
    match,
    out_matched
  );
}

nk_error_t ink_match_at(
  nk_match_state_t* match_state,
  nk_encoding_cache_t* cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t begin_of_matching,
  nk_match_t* match,
  bool* matched
) {
  return search_by_program(MATCH_AT, match_state, cache, str, len, pos, pos, begin_of_matching, NULL, match, matched);
}

nk_error_t nk_match_at(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t pos,
  nk_match_t* match,
  bool* out_matched
) {
  return ink_match_at(state, encoding_cache, str, len, pos, pos, match, out_matched);
}

nk_error_t nk_search_backward(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  nk_match_t* match,
  bool* out_matched
) {
  return search_by_program(SEARCH_BACKWARD, state, encoding_cache, str, len, start, 0, start, NULL, match, out_matched);
}

nk_error_t nk_search_backward_in_span(
  nk_match_state_t* state,
  nk_encoding_cache_t* encoding_cache,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  nk_match_t* match,
  bool* out_matched
) {
  if (last_start > start) {
    *out_matched = false;
    return NK_SUCCESS;
  }
  return search_by_program(
    SEARCH_BACKWARD,
    state,
    encoding_cache,
    str,
    len,
    start,
    last_start,
    start,
    NULL,
    match,
    out_matched
  );
}
