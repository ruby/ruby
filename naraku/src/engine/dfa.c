// The lazy DFA of the NFA of a program.
//
// A state of the forward DFA is the threads of the NFA in the order of the
// priority. A transition drops the threads after the first match, as the Pike
// VM does, so the last match that a search goes through is the end of the
// match of the highest priority. The reverse DFA reads back from that end to
// where the match began.

#include <naraku/internal/allocator.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/nfa.h>
#include <naraku/internal/engine/prefilter.h>
#include <naraku/internal/engine/read.h>
#include <naraku/internal/engine/state.h>
#include <naraku/scheme.h>

#include <stdlib.h>
#include <string.h>

// A transition is the row of the next state with the flags in its two low
// bits. A special state (dead, or the search alone) stops the loop over the
// bytes.
#define T_MATCHED 1U
#define T_SPECIAL 2U
#define T_FLAGS 3U
#define UNKNOWN UINT32_MAX

#define DEAD 0

#define CTX_END (UINT32_C(1) << 0)
#define CTX_NEWLINE (UINT32_C(1) << 1)
#define CTX_FINAL (UINT32_C(1) << 2)
#define CTX_WORD (UINT32_C(1) << 3)
#define CTX_PEEK (CTX_WORD << INK_DFA_MAX_LOOKS)
#define CTX_UNBOUNDED_BEFORE_MATCH (UINT32_C(1) << 30)
#define CTX_BEGIN_MATCHING (UINT32_C(1) << 31)

// A search that drops the states too soon too often gives up.
#define BYTES_PER_STATE 10
#define MAX_EARLY_CLEARS 3

#define MIN_STATES 16

// With `give_up_on_overread`, a search gives up once it has read after a match
// into a state with `CTX_UNBOUNDED_BEFORE_MATCH` this many times as far as from
// where it began to the match.
#define OVERREAD_FACTOR 16

// A DFA stops skipping by the prefilter if the skips are short on average:
// the loop over the bytes reads them faster.
#define SKIPS_CHECKED 64
#define MIN_SKIPPED 16

// ============================================================================
//
// The cache
//
// ============================================================================

static size_t states_bytes(size_t cap, size_t row, size_t pool) {
  size_t per_state = sizeof(ink_dfa_state_t) + row * sizeof(uint32_t) + 2 * sizeof(uint32_t);
  if (
    cap > SIZE_MAX / per_state || pool > SIZE_MAX / sizeof(uint32_t) ||
    cap * per_state > SIZE_MAX - pool * sizeof(uint32_t)
  ) {
    return SIZE_MAX;
  }
  return cap * per_state + pool * sizeof(uint32_t);
}

static size_t held_bytes(const ink_dfa_t* d) {
  return states_bytes(d->cap_states, (size_t)1 << d->shift, d->pool_cap);
}

static void free_states(ink_dfa_t* d) {
  NARAKU_XFREE_SIZED(d->states, d->cap_states * sizeof(ink_dfa_state_t));
  NARAKU_XFREE_SIZED(d->trans, d->trans_cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(d->table, d->table_cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(d->pool, d->pool_cap * sizeof(uint32_t));
  d->states = NULL;
  d->trans = NULL;
  d->table = NULL;
  d->pool = NULL;
  d->cap_states = 0;
  d->trans_cap = 0;
  d->table_cap = 0;
  d->pool_cap = 0;
  d->num_states = 0;
  d->pool_len = 0;
  d->start_row = UNKNOWN;
  d->initial_row = UNKNOWN;
}

static size_t initials_per_root(const ink_dfa_t* d) {
  return ((size_t)d->num_classes + 1) << ((d->key_mask & CTX_BEGIN_MATCHING) != 0);
}

static void reset(ink_dfa_t* d) {
  free_states(d);
  if (d->initial_rows != NULL) {
    NARAKU_XFREE_SIZED(d->initial_roots, d->num_initial_roots * sizeof(uint32_t));
    NARAKU_XFREE_SIZED(d->initial_rows, d->num_initial_roots * initials_per_root(d) * sizeof(uint32_t));
  }
  if (d->prog != NULL) {
    NARAKU_XFREE_SIZED(d->class_bits, d->num_classes * sizeof(uint32_t));
  }
  size_t limit = d->limit;
  size_t drops = d->drops;
  memset(d, 0, sizeof(*d));
  d->limit = limit;
  d->drops = drops;
}

void ink_dfa_free(ink_dfa_t* d) {
  reset(d);
}

static size_t scratch_bytes(size_t n) {
  return sizeof(ink_dfa_scratch_t) + (6 * n + 1) * sizeof(uint32_t);
}

void ink_dfa_work_free(ink_dfa_work_t* w) {
  if (w->scratch != NULL) {
    NARAKU_XFREE_SIZED(w->scratch, scratch_bytes(w->scratch->num_nfa_states));
    w->scratch = NULL;
  }
}

static bool within_limit(const ink_dfa_t* d, size_t more) {
  return more <= d->limit && d->bytes <= d->limit - more;
}

static nk_error_t reserve_work(ink_match_state_t* state, size_t n, bool* fits) {
  ink_dfa_work_t* w = &state->dfa_work;
  *fits = true;
  if (w->scratch != NULL && w->scratch->num_nfa_states >= n) {
    return NK_SUCCESS;
  }
  if (
    n > ((SIZE_MAX - sizeof(ink_dfa_scratch_t)) / sizeof(uint32_t) - 1) / 6 ||
    (6 * n + 1) * sizeof(uint32_t) > state->stack_limit
  ) {
    *fits = false;
    return NK_SUCCESS;
  }
  ink_dfa_scratch_t* s = NARAKU_XMALLOC(scratch_bytes(n));
  if (s == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  ink_dfa_work_free(w);
  uint32_t* block = (uint32_t*)(void*)(s + 1);
  s->marks = block;
  s->list = block + n;
  s->next = block + 2 * n;
  s->saved = block + 3 * n;
  s->stack = block + 4 * n;
  s->num_nfa_states = n;
  s->stamp = 0;
  memset(s->marks, 0, n * sizeof(uint32_t));
  w->scratch = s;
  return NK_SUCCESS;
}

static const ink_nfa_t* nfa_of(const ink_dfa_t* d) {
  return d->reverse ? &d->prog->reverse_nfa : &d->prog->nfa;
}

static bool look_index(uint32_t* items, uint32_t* count, uint32_t item) {
  for (uint32_t i = 0; i < *count; i++) {
    if (items[i] == item) {
      return true;
    }
  }
  if (*count == INK_DFA_MAX_LOOKS) {
    return false;
  }
  items[(*count)++] = item;
  return true;
}

static uint32_t find_look(const uint32_t* items, uint32_t count, uint32_t item) {
  uint32_t i = 0;
  while (i < count && items[i] != item) {
    i++;
  }
  return i;
}

static uint32_t bits_of_class(const ink_dfa_t* d, uint32_t c) {
  const ink_program_body_t* prog = d->prog;
  const ink_alphabet_t* a = &prog->alphabet;
  uint32_t bits = 0;
  bool is_char = c != a->end;
  uint32_t code = prog->class_codes[c];
  if (!is_char) {
    bits |= CTX_END;
  } else if (c != a->invalid && code == INK_NEWLINE) {
    bits |= CTX_NEWLINE;
    if (c == a->final_newline && a->final_newline != prog->ascii_classes[INK_NEWLINE]) {
      bits |= CTX_FINAL;
    }
  }
  for (uint32_t k = 0; k < d->num_word_sets; k++) {
    if (is_char && ink_set_has(&prog->sets[d->word_sets[k]], code)) {
      bits |= CTX_WORD << k;
    }
  }
  for (uint32_t k = 0; k < d->num_peek_tables; k++) {
    // Another character begins with a byte from 0x80, whose entry is that of
    // the end.
    const uint8_t* table = ink_str_bytes(prog, d->peek_tables[k]);
    bool ascii = is_char && c != a->invalid && code < 0x80;
    if ((table[ascii ? code : INK_PEEK_SIZE - 1] & 1) != 0) {
      bits |= CTX_PEEK << k;
    }
  }
  return bits;
}

static nk_error_t prepare(ink_dfa_t* d, const ink_program_body_t* prog, bool reverse, bool* usable) {
  *usable = false;
  if (d->prog == prog) {
    *usable = d->usable;
    return NK_SUCCESS;
  }
  if (d->prog != NULL) {
    reset(d);
  }
  size_t n = prog->nfa.num_states > prog->reverse_nfa.num_states ? prog->nfa.num_states : prog->reverse_nfa.num_states;
  uint32_t num_classes = prog->alphabet.num_classes;
  size_t fixed = num_classes * sizeof(uint32_t);
  if (!within_limit(d, fixed)) {
    return NK_SUCCESS;
  }
  d->class_bits = NARAKU_XMALLOC(fixed);
  if (d->class_bits == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  d->bytes = fixed;
  d->prog = prog;
  d->reverse = reverse;
  d->usable = true;
  d->num_classes = num_classes;
  d->shift = 2;
  while ((UINT32_C(1) << d->shift) < num_classes) {
    d->shift++;
  }
  d->num_nfa_states = n;
  d->start_row = UNKNOWN;
  d->initial_row = UNKNOWN;
  // The prefilter skips from the state of the search alone if it rules out
  // more than the boundaries of the characters.
  const ink_prefilter_t* pf = &prog->prefilter;
  d->skips = !reverse && prog->search_next != INK_SEARCH_NEXT_SKIP &&
             (pf->kind != INK_PREFILTER_NONE || (pf->flags & (INK_PREFILTER_HEAD | INK_PREFILTER_LINE_HEAD)) != 0);
  const ink_nfa_t* nfa = nfa_of(d);
  uint32_t uses = 0;
  for (size_t i = 0; i < nfa->num_states; i++) {
    const ink_nfa_state_t* st = &nfa->states[i];
    switch (st->op & INK_NFA_OP_MASK) {
      case INK_NFA_BEGIN_LINE:
        uses |= reverse ? CTX_END : CTX_END | CTX_NEWLINE;
        break;
      case INK_NFA_END_LINE:
        uses |= reverse ? CTX_END | CTX_NEWLINE : 0;
        break;
      case INK_NFA_BEGIN_STRING:
        uses |= reverse ? 0 : CTX_END;
        break;
      case INK_NFA_END_STRING:
        uses |= reverse ? CTX_END : 0;
        break;
      case INK_NFA_END_STRING_LOOSE:
        uses |= reverse ? CTX_END | CTX_FINAL : 0;
        break;
      case INK_NFA_BEGIN_MATCHING:
        uses |= reverse ? 0 : CTX_BEGIN_MATCHING;
        break;
      case INK_NFA_WORD_BOUNDARY:
      case INK_NFA_NOT_WORD_BOUNDARY:
        if (!look_index(d->word_sets, &d->num_word_sets, st->arg)) {
          d->usable = false;
        }
        break;
      case INK_NFA_PEEK:
        if (!look_index(d->peek_tables, &d->num_peek_tables, st->arg)) {
          d->usable = false;
        }
        break;
      default:
        break;
    }
  }
  // The forward DFA reads PEEK from the classes only.
  uint32_t looks = ((CTX_WORD << d->num_word_sets) - CTX_WORD);
  if (reverse) {
    looks |= (CTX_PEEK << d->num_peek_tables) - CTX_PEEK;
  }
  d->key_mask = uses | looks;
  for (uint32_t c = 0; c < num_classes; c++) {
    d->class_bits[c] = bits_of_class(d, c);
  }
  *usable = d->usable;
  return NK_SUCCESS;
}

static size_t hash_of(uint32_t ctx, const uint32_t* list, size_t n) {
  size_t h = ctx;
  for (size_t j = 0; j < n; j++) {
    h = (h ^ list[j]) * 0x9E3779B1u;
  }
  return h ^ (h >> 16);
}

static nk_error_t grow(ink_dfa_t* d, size_t cap, size_t pool_cap, bool* fits) {
  size_t row = (size_t)1 << d->shift;
  size_t held = held_bytes(d);
  size_t bytes = states_bytes(cap, row, pool_cap);
  *fits = bytes != SIZE_MAX && within_limit(d, bytes - held);
  if (!*fits) {
    return NK_SUCCESS;
  }
  if (cap != d->cap_states) {
    ink_dfa_state_t* states =
      NARAKU_XREALLOC_SIZED(d->states, cap * sizeof(ink_dfa_state_t), d->cap_states * sizeof(ink_dfa_state_t));
    if (states == NULL) {
      free_states(d);
      d->bytes -= held;
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    d->states = states;
    d->cap_states = cap;
    uint32_t* trans = NARAKU_XREALLOC_SIZED(d->trans, cap * row * sizeof(uint32_t), d->trans_cap * sizeof(uint32_t));
    if (trans == NULL) {
      free_states(d);
      d->bytes -= held;
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    d->trans = trans;
    d->trans_cap = cap * row;
    size_t table_cap = 2 * cap;
    uint32_t* table = NARAKU_XMALLOC(table_cap * sizeof(uint32_t));
    if (table == NULL) {
      free_states(d);
      d->bytes -= held;
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    NARAKU_XFREE_SIZED(d->table, d->table_cap * sizeof(uint32_t));
    d->table = table;
    d->table_cap = table_cap;
    memset(table, 0, table_cap * sizeof(uint32_t));
    for (size_t i = 1; i < d->num_states; i++) {
      const ink_dfa_state_t* st = &d->states[i];
      size_t mask = table_cap - 1;
      size_t at = hash_of(st->ctx & ~CTX_UNBOUNDED_BEFORE_MATCH, d->pool + st->at, st->len) & mask;
      while (table[at] != 0) {
        at = (at + 1) & mask;
      }
      table[at] = (uint32_t)(i + 1);
    }
  }
  if (pool_cap != d->pool_cap) {
    uint32_t* pool = NARAKU_XREALLOC_SIZED(d->pool, pool_cap * sizeof(uint32_t), d->pool_cap * sizeof(uint32_t));
    if (pool == NULL) {
      free_states(d);
      d->bytes -= held;
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    d->pool = pool;
    d->pool_cap = pool_cap;
  }
  d->bytes += bytes - held;
  return NK_SUCCESS;
}

static void clear(ink_dfa_t* d) {
  d->num_states = 1;
  d->pool_len = 0;
  d->states[DEAD] = (ink_dfa_state_t){.at = 0, .len = 0, .ctx = 0};
  for (size_t c = 0; c < d->num_classes; c++) {
    d->trans[c] = DEAD | T_SPECIAL;
  }
  memset(d->table, 0, d->table_cap * sizeof(uint32_t));
  d->start_row = UNKNOWN;
  d->initial_row = UNKNOWN;
}

static nk_error_t ensure_states(ink_dfa_t* d, bool* fits) {
  *fits = true;
  if (d->cap_states != 0) {
    return NK_SUCCESS;
  }
  nk_error_t err = grow(d, MIN_STATES, MIN_STATES, fits);
  if (err == NK_SUCCESS && *fits) {
    clear(d);
  }
  return err;
}

NARAKU_INLINE bool
find(const ink_dfa_t* d, uint32_t ctx, const uint32_t* list, size_t n, size_t h, size_t* at, uint32_t* out) {
  size_t mask = d->table_cap - 1;
  size_t i = h & mask;
  for (; d->table[i] != 0; i = (i + 1) & mask) {
    const ink_dfa_state_t* st = &d->states[d->table[i] - 1];
    if (
      (st->ctx & ~CTX_UNBOUNDED_BEFORE_MATCH) == ctx && st->len == n &&
      memcmp(d->pool + st->at, list, n * sizeof(uint32_t)) == 0
    ) {
      *out = d->table[i] - 1;
      return true;
    }
  }
  *at = i;
  return false;
}

// `at` is where `find` stopped for `h`.
static nk_error_t
add(ink_dfa_t* d, uint32_t ctx, const uint32_t* list, size_t n, size_t h, size_t at, uint32_t* out, bool* fits) {
  if (d->num_states == d->cap_states || n > d->pool_cap - d->pool_len) {
    size_t cap = d->num_states == d->cap_states ? 2 * d->cap_states : d->cap_states;
    size_t pool_cap = d->pool_cap;
    while (n > pool_cap - d->pool_len) {
      pool_cap = pool_cap * 2 + n;
    }
    nk_error_t err = grow(d, cap, pool_cap, fits);
    if (err != NK_SUCCESS || !*fits) {
      return err;
    }
    size_t mask = d->table_cap - 1;
    at = h & mask;
    while (d->table[at] != 0) {
      at = (at + 1) & mask;
    }
  }
  if (!d->reverse && d->prog->nfa_unbounded_before_match) {
    const ink_nfa_state_t* states = d->prog->nfa.states;
    for (size_t i = 0; i < n && (ctx & CTX_UNBOUNDED_BEFORE_MATCH) == 0; i++) {
      if ((states[list[i]].op & INK_NFA_UNBOUNDED_BEFORE_MATCH) != 0) {
        ctx |= CTX_UNBOUNDED_BEFORE_MATCH;
      }
    }
  }
  uint32_t index = (uint32_t)d->num_states++;
  d->states[index] = (ink_dfa_state_t){.at = (uint32_t)d->pool_len, .len = (uint32_t)n, .ctx = ctx};
  memcpy(d->pool + d->pool_len, list, n * sizeof(uint32_t));
  d->pool_len += n;
  uint32_t* row = d->trans + ((size_t)index << d->shift);
  for (size_t c = 0; c < d->num_classes; c++) {
    row[c] = UNKNOWN;
  }
  d->table[at] = index + 1;
  *out = index;
  return NK_SUCCESS;
}

// `n` is not 0.
NARAKU_INLINE nk_error_t
find_or_add(ink_dfa_t* d, uint32_t ctx, const uint32_t* list, size_t n, uint32_t* out, bool* fits) {
  *fits = true;
  size_t h = hash_of(ctx, list, n);
  size_t at;
  if (find(d, ctx, list, n, h, &at, out)) {
    return NK_SUCCESS;
  }
  return add(d, ctx, list, n, h, at, out, fits);
}

typedef struct {
  const uint8_t* str;
  size_t len;
  nk_scheme_t s;
  bool ascii;
  // Whether the head of a character is found from the bytes near it.
  bool sync;
  ink_match_state_t* state;
  size_t states_left;
  size_t begin_of_matching;
  size_t last_start;
  ink_prefilter_cursor_t cursor;
  size_t range;
  size_t cleared_at;
  size_t early_clears;
  bool completing;
  bool overread;
} search_t;

static nk_error_t begin_search(ink_dfa_t* d, search_t* x, const ink_program_body_t* prog, bool reverse, bool* usable) {
  nk_error_t err = prepare(d, prog, reverse, usable);
  if (err != NK_SUCCESS || !*usable) {
    return err;
  }
  if ((err = ensure_states(d, usable)) != NK_SUCCESS) {
    return err;
  }
  x->cleared_at = 0;
  x->early_clears = 0;
  return NK_SUCCESS;
}

// Drops the states to add `a` and `b`; false in `*fits` if the search gives
// up.
static nk_error_t drop_and_add(
  ink_dfa_t* d,
  search_t* x,
  size_t read,
  uint32_t a_ctx,
  const uint32_t* a,
  size_t a_len,
  uint32_t* a_index,
  uint32_t b_ctx,
  const uint32_t* b,
  size_t b_len,
  uint32_t* b_index,
  bool* fits
) {
  if (
    x->completing || (read - x->cleared_at < BYTES_PER_STATE * d->num_states && ++x->early_clears > MAX_EARLY_CLEARS)
  ) {
    *fits = false;
    return NK_SUCCESS;
  }
  x->cleared_at = read;
  d->drops++;
  clear(d);
  nk_error_t err = NK_SUCCESS;
  *a_index = DEAD;
  *fits = true;
  if (a_len > 0) {
    err = find_or_add(d, a_ctx, a, a_len, a_index, fits);
  }
  if (err == NK_SUCCESS && *fits && b != NULL && b_len > 0) {
    err = find_or_add(d, b_ctx, b, b_len, b_index, fits);
  } else if (b != NULL && b_len == 0) {
    *b_index = DEAD;
  }
  return err;
}

static nk_error_t find_again(
  ink_dfa_t* d,
  search_t* x,
  size_t read,
  uint32_t ctx,
  const uint32_t* list,
  size_t n,
  uint32_t* row,
  bool* fits
) {
  nk_error_t err = ensure_states(d, fits);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  uint32_t index = DEAD;
  if (n > 0 && (err = find_or_add(d, ctx, list, n, &index, fits)) == NK_SUCCESS && !*fits) {
    uint32_t unused;
    err = drop_and_add(d, x, read, ctx, list, n, &index, 0, NULL, 0, &unused, fits);
  }
  *row = index << d->shift;
  return err;
}

// A matching in the interrupt point may drop or move the states.
static nk_error_t interrupt(ink_dfa_t* d, search_t* x, size_t read, uint32_t* row, bool* fits) {
  ink_dfa_state_t st = d->states[*row >> d->shift];
  nk_error_t err = reserve_work(x->state, d->num_nfa_states, fits);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  uint32_t* saved = x->state->dfa_work.scratch->saved;
  memcpy(saved, d->pool + st.at, st.len * sizeof(uint32_t));
  if ((err = ink_interrupt_point(&x->state->interrupt)) != NK_SUCCESS) {
    return err;
  }
  return find_again(d, x, read, st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH, saved, st.len, row, fits);
}

static nk_error_t end_tries(ink_dfa_t* d, search_t* x, size_t read, uint32_t* row, bool* fits, bool stateless) {
  ink_dfa_state_t st = d->states[*row >> d->shift];
  nk_error_t err = reserve_work(x->state, d->num_nfa_states, fits);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  uint32_t loop = nfa_of(d)->search_start;
  uint32_t* list = x->state->dfa_work.scratch->saved;
  size_t n = 0;
  for (size_t i = 0; i < st.len; i++) {
    uint32_t s = d->pool[st.at + i];
    if (s != loop) {
      list[n++] = s;
    }
  }
  if (n == st.len) {
    return NK_SUCCESS;
  }
  uint32_t ctx = st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH;
  if (!stateless) {
    return find_again(d, x, read, ctx, list, n, row, fits);
  }
  uint32_t index = DEAD;
  size_t at;
  *fits = n == 0 || find(d, ctx, list, n, hash_of(ctx, list, n), &at, &index);
  *row = index << d->shift;
  return NK_SUCCESS;
}

// ============================================================================
//
// The transitions
//
// ============================================================================

static uint32_t new_stamp(ink_dfa_scratch_t* w) {
  if (++w->stamp == 0) {
    memset(w->marks, 0, w->num_nfa_states * sizeof(uint32_t));
    w->stamp = 1;
  }
  return w->stamp;
}

static bool holds(const ink_dfa_t* d, const ink_nfa_state_t* st, uint32_t before, uint32_t after) {
  uint32_t op = st->op & INK_NFA_OP_MASK;
  switch (op) {
    case INK_NFA_BEGIN_LINE:
      // A newline that ends the string begins no line.
      return (before & CTX_END) != 0 || ((before & CTX_NEWLINE) != 0 && (after & CTX_END) == 0);
    case INK_NFA_END_LINE:
      return (after & (CTX_END | CTX_NEWLINE)) != 0;
    case INK_NFA_BEGIN_STRING:
      return (before & CTX_END) != 0;
    case INK_NFA_END_STRING:
      return (after & CTX_END) != 0;
    case INK_NFA_END_STRING_LOOSE:
      return (after & (CTX_END | CTX_FINAL)) != 0;
    case INK_NFA_BEGIN_MATCHING:
      return (before & CTX_BEGIN_MATCHING) != 0;
    case INK_NFA_WORD_BOUNDARY:
    case INK_NFA_NOT_WORD_BOUNDARY:
    {
      uint32_t bit = CTX_WORD << find_look(d->word_sets, d->num_word_sets, st->arg);
      bool boundary = ((before ^ after) & bit) != 0;
      return op == INK_NFA_WORD_BOUNDARY ? boundary : !boundary;
    }
    case INK_NFA_PEEK:
      return (after & (CTX_PEEK << find_look(d->peek_tables, d->num_peek_tables, st->arg))) != 0;
    default:
      return false;
  }
}

static int compare_states(const void* a, const void* b) {
  uint32_t x = *(const uint32_t*)a;
  uint32_t y = *(const uint32_t*)b;
  return x < y ? -1 : x > y;
}

static inline void begin_reading(
  search_t* x,
  const uint8_t* str,
  size_t len,
  nk_scheme_t s,
  uint32_t flags,
  ink_match_state_t* state,
  size_t begin_of_matching
) {
  x->str = str;
  x->len = len;
  x->s = s;
  x->ascii = (flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  x->sync = (flags & NK_SCHEME_FLAG_SELF_SYNC) != 0;
  x->state = state;
  x->states_left = INK_INTERRUPT_POINT_DFA_BYTES;
  x->begin_of_matching = begin_of_matching;
  x->last_start = SIZE_MAX;
  x->cursor.low = 0;
  x->cursor.last = 0;
  x->cursor.needle_from = 0;
  x->cursor.needle_at = 0;
  x->cursor.needle_limit = 0;
  x->cursor.interrupt = &state->interrupt;
  x->cursor.scan_left = INK_INTERRUPT_POINT_SCAN_BYTES;
  x->cursor.err = NK_SUCCESS;
  x->range = 0;
  x->completing = false;
  x->overread = false;
}

// If the DFA drops its states, `*cur` is the row of the state again.
static nk_error_t
transition(ink_dfa_t* d, search_t* x, size_t read, uint32_t* cur, uint32_t c, uint32_t* out, bool* fits) {
  nk_error_t err = reserve_work(x->state, d->num_nfa_states, fits);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  ink_dfa_scratch_t* w = x->state->dfa_work.scratch;
  const ink_program_body_t* prog = d->prog;
  const ink_nfa_t* nfa = nfa_of(d);
  const ink_nfa_state_t* states = nfa->states;
  ink_dfa_state_t st = d->states[*cur >> d->shift];
  uint32_t bits = d->class_bits[c];
  uint32_t before = d->reverse ? bits : st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH;
  uint32_t after = d->reverse ? st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH : bits;
  uint32_t stamp = new_stamp(w);
  size_t top = 0;
  size_t n = 0;
  bool matched = false;
  bool interrupted = false;
  for (size_t i = st.len; i > 0; i--) {
    w->stack[top++] = d->pool[st.at + i - 1];
  }
  while (top > 0 && (d->reverse || !matched)) {
    uint32_t s = w->stack[--top];
    bool goes_on = true;
    while (goes_on && w->marks[s] != stamp) {
      w->marks[s] = stamp;
      if (--x->states_left == 0) {
        x->states_left = INK_INTERRUPT_POINT_DFA_BYTES;
        if (!interrupted) {
          memcpy(w->saved, d->pool + st.at, st.len * sizeof(uint32_t));
          interrupted = true;
        }
        if ((err = ink_interrupt_point(&x->state->interrupt)) != NK_SUCCESS) {
          return err;
        }
      }
      const ink_nfa_state_t* ns = &states[s];
      switch (ns->op & INK_NFA_OP_MASK) {
        case INK_NFA_CODE:
        case INK_NFA_SET:
          w->list[n++] = s;
          goes_on = false;
          break;
        case INK_NFA_MATCH:
          matched = true;
          goes_on = false;
          break;
        case INK_NFA_FAIL:
          goes_on = false;
          break;
        case INK_NFA_SPLIT:
          w->stack[top++] = ns->arg;
          s = ns->next;
          break;
        case INK_NFA_SAVE:
          s = ns->next;
          break;
        default:
          goes_on = holds(d, ns, before, after);
          s = ns->next;
          break;
      }
    }
  }
  stamp = new_stamp(w);
  size_t m = 0;
  if (c != prog->alphabet.end) {
    bool valid = c != prog->alphabet.invalid;
    uint32_t code = prog->class_codes[c];
    for (size_t i = 0; i < n; i++) {
      const ink_nfa_state_t* ns = &states[w->list[i]];
      bool reads =
        (ns->op & INK_NFA_OP_MASK) == INK_NFA_CODE ? valid && code == ns->arg : ink_set_has(&prog->sets[ns->arg], code);
      if (reads && w->marks[ns->next] != stamp) {
        w->marks[ns->next] = stamp;
        w->next[m++] = ns->next;
      }
    }
  }
  if (d->reverse && m > 1) {
    qsort(w->next, m, sizeof(uint32_t), compare_states);
  }
  if (
    interrupted &&
    (err = find_again(d, x, read, st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH, w->saved, st.len, cur, fits)) != NK_SUCCESS
  ) {
    return err;
  }
  uint32_t ctx = bits & d->key_mask;
  uint32_t index = DEAD;
  if (*fits && m > 0) {
    err = find_or_add(d, ctx, w->next, m, &index, fits);
    if (err == NK_SUCCESS && !*fits) {
      if (!interrupted) {
        memcpy(w->saved, d->pool + st.at, st.len * sizeof(uint32_t));
      }
      uint32_t again = DEAD;
      err = drop_and_add(
        d,
        x,
        read,
        st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH,
        w->saved,
        st.len,
        &again,
        ctx,
        w->next,
        m,
        &index,
        fits
      );
      *cur = again << d->shift;
    }
  }
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  bool special = index == DEAD || (d->skips && m == 1 && w->next[0] == nfa->search_start);
  *out = index << d->shift | (special ? T_SPECIAL : 0) | (matched ? T_MATCHED : 0);
  d->trans[*cur + c] = *out;
  return NK_SUCCESS;
}

static nk_error_t
initial(ink_dfa_t* d, search_t* x, size_t read, uint32_t ctx, uint32_t root, uint32_t* out, bool* fits) {
  if (d->initial_row != UNKNOWN && d->initial_ctx == ctx && d->initial_root == root) {
    *fits = true;
    *out = d->initial_row;
    return NK_SUCCESS;
  }
  uint32_t index = DEAD;
  nk_error_t err = find_or_add(d, ctx, &root, 1, &index, fits);
  if (err == NK_SUCCESS && !*fits) {
    uint32_t unused;
    err = drop_and_add(d, x, read, ctx, &root, 1, &index, 0, NULL, 0, &unused, fits);
  }
  *out = index << d->shift;
  if (err == NK_SUCCESS && *fits) {
    d->initial_ctx = ctx;
    d->initial_root = root;
    d->initial_row = *out;
  }
  return err;
}

static nk_error_t make_initials(ink_dfa_t* d, const uint32_t* roots, size_t num_roots, bool* fits) {
  bool matching = (d->key_mask & CTX_BEGIN_MATCHING) != 0;
  size_t per_root = initials_per_root(d);
  *fits = num_roots <= SIZE_MAX / sizeof(uint32_t) / (per_root + 1) &&
          within_limit(d, num_roots * (per_root + 1) * sizeof(uint32_t));
  if (!*fits || num_roots == 0) {
    return NK_SUCCESS;
  }
  uint32_t* initial_roots = NARAKU_XMALLOC(num_roots * sizeof(uint32_t));
  uint32_t* rows = NARAKU_XMALLOC(num_roots * per_root * sizeof(uint32_t));
  if (initial_roots == NULL || rows == NULL) {
    NARAKU_XFREE_SIZED(initial_roots, num_roots * sizeof(uint32_t));
    NARAKU_XFREE_SIZED(rows, num_roots * per_root * sizeof(uint32_t));
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  memcpy(initial_roots, roots, num_roots * sizeof(uint32_t));
  for (size_t r = 0; r < num_roots; r++) {
    for (size_t i = 0; i < per_root; i++) {
      size_t context = matching ? i >> 1 : i;
      uint32_t ctx = context < d->num_classes ? d->class_bits[context] & d->key_mask : 0;
      if (matching && (i & 1) != 0) {
        ctx |= CTX_BEGIN_MATCHING;
      }
      size_t at;
      uint32_t index;
      rows[r * per_root + i] =
        find(d, ctx, &roots[r], 1, hash_of(ctx, &roots[r], 1), &at, &index) ? index << d->shift : UNKNOWN;
    }
  }
  d->initial_roots = initial_roots;
  d->num_initial_roots = num_roots;
  d->initial_rows = rows;
  d->bytes += num_roots * (per_root + 1) * sizeof(uint32_t);
  return NK_SUCCESS;
}

static const uint32_t* initials_of(const ink_dfa_t* d, uint32_t root) {
  for (size_t r = 0; r < d->num_initial_roots; r++) {
    if (d->initial_roots[r] == root) {
      return d->initial_rows + r * initials_per_root(d);
    }
  }
  return NULL;
}

static void
initial_read(const ink_dfa_t* d, const uint32_t* initials, uint32_t context, bool matching, uint32_t* out, bool* fits) {
  *out = UNKNOWN;
  if (initials != NULL) {
    size_t i = (d->key_mask & CTX_BEGIN_MATCHING) != 0 ? (size_t)context << 1 | matching : context;
    *out = initials[i];
  }
  *fits = *out != UNKNOWN;
}

// ============================================================================
//
// The searches
//
// ============================================================================

static inline uint32_t class_of_code(const ink_program_body_t* prog, search_t* x, uint32_t code) {
  return ink_class_of_code(prog, code, &x->range);
}

static inline nk_char_t char_at(const search_t* x, size_t pos) {
  switch (x->s) {
    case NK_SCHEME_UTF_8:
      return nk_scheme_utf_8_next_inline(x->str + pos, x->len - pos);
    case NK_SCHEME_SINGLE_BYTE:
      return nk_scheme_next_inline(NK_SCHEME_SINGLE_BYTE, x->str + pos, x->len - pos);
    default:
      return nk_scheme_next(x->s, x->str + pos, x->len - pos);
  }
}

static inline uint32_t class_at(const ink_program_body_t* prog, search_t* x, size_t pos, size_t* clen) {
  uint32_t c;
  if (x->ascii && x->str[pos] < 0x80) {
    *clen = 1;
    c = prog->ascii_classes[x->str[pos]];
  } else {
    nk_char_t ch = char_at(x, pos);
    *clen = ch.len;
    c = ch.status == NK_CHAR_VALID ? class_of_code(prog, x, ch.code) : prog->alphabet.invalid;
  }
  if (pos + *clen == x->len && c == prog->ascii_classes[INK_NEWLINE] && c != prog->alphabet.invalid) {
    c = prog->alphabet.final_newline;
  }
  return c;
}

// The assertions read the character before `pos` from the head of its last
// byte.
static uint32_t class_before(const ink_dfa_t* d, search_t* x, size_t pos) {
  size_t head = nk_scheme_char_head_inline(x->s, x->str, x->len, pos - 1);
  size_t clen;
  return class_at(d->prog, x, head, &clen);
}

static uint32_t bits_before(const ink_dfa_t* d, search_t* x, size_t pos) {
  return d->class_bits[class_before(d, x, pos)];
}

// The head of the last byte of the character may be another character in an
// invalid sequence.
NARAKU_INLINE bool
reads_as_before(const ink_dfa_t* d, search_t* x, size_t pos, size_t clen, uint32_t c, uint32_t bits) {
  if ((x->ascii && x->str[pos] < 0x80) || (x->s == NK_SCHEME_UTF_8 && c != d->prog->alphabet.invalid)) {
    return true;
  }
  size_t head = nk_scheme_char_head_inline(x->s, x->str, x->len, pos + clen - 1);
  return head == pos || ((bits_before(d, x, pos + clen) ^ d->class_bits[c]) & bits) == 0;
}

static void stop_skipping(ink_dfa_t* d) {
  d->skips = false;
  for (size_t i = 0; i < d->num_states; i++) {
    uint32_t* row = d->trans + (i << d->shift);
    for (size_t c = 0; c < d->num_classes; c++) {
      if (row[c] != UNKNOWN && (row[c] & ~T_FLAGS) != DEAD) {
        row[c] &= ~T_SPECIAL;
      }
    }
  }
}

NARAKU_INLINE size_t skip(const ink_program_body_t* prog, search_t* x, size_t pos) {
  return ink_prefilter_next_try(prog, x->s, x->ascii, x->str, x->len, pos, x->begin_of_matching, &x->cursor);
}

static inline size_t next_interrupt_point(const search_t* x, size_t pos) {
  return x->len - pos > INK_INTERRUPT_POINT_DFA_BYTES ? pos + INK_INTERRUPT_POINT_DFA_BYTES : SIZE_MAX;
}

// With `first`, `*end` is the first end of a match that it reads.
NARAKU_INLINE nk_error_t forward_by(
  ink_dfa_t* d,
  search_t* x,
  size_t start,
  uint32_t root,
  bool first,
  size_t* end,
  bool* fits,
  bool stateless,
  bool give_up_on_overread
) {
  const ink_program_body_t* prog = d->prog;
  const uint8_t* str = x->str;
  size_t len = x->len;
  *end = SIZE_MAX;
  // The states that keep the character before need its head found near it.
  uint32_t before_bits = d->key_mask & ~(CTX_END | CTX_BEGIN_MATCHING);
  if (before_bits != 0 && !x->sync) {
    *fits = false;
    return NK_SUCCESS;
  }
  uint32_t ctx = 0;
  uint32_t cur;
  nk_error_t err = NK_SUCCESS;
  const uint32_t* initials = NULL;
  if (stateless) {
    initials = initials_of(d, root);
    uint32_t context = d->num_classes;
    if ((d->key_mask & ~CTX_BEGIN_MATCHING) != 0) {
      context = start == 0 ? prog->alphabet.end : class_before(d, x, start);
    }
    initial_read(d, initials, context, start == x->begin_of_matching, &cur, fits);
  } else {
    if ((d->key_mask & ~CTX_BEGIN_MATCHING) != 0) {
      ctx = (start == 0 ? d->class_bits[prog->alphabet.end] : bits_before(d, x, start)) & d->key_mask;
    }
    if (start == x->begin_of_matching) {
      ctx |= CTX_BEGIN_MATCHING & d->key_mask;
    }
    err = initial(d, x, 0, ctx, root, &cur, fits);
  }
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  const uint32_t* trans = d->trans;
  const uint16_t* ascii_classes = prog->ascii_classes;
  uint32_t end_class = prog->alphabet.end;
  // The last byte may be the newline that ends the string.
  size_t fast_end = x->ascii && len > 0 ? len - 1 : 0;
  size_t pos = start;
  size_t interrupt_at = next_interrupt_point(x, pos);
  size_t last_start = x->last_start;
  size_t stop_at = interrupt_at < last_start ? interrupt_at : last_start;
  size_t give_up_at = SIZE_MAX;
  for (;;) {
    if (pos >= stop_at) {
      if (pos >= interrupt_at) {
        err = stateless ? ink_interrupt_point(&x->state->interrupt) : interrupt(d, x, pos - start, &cur, fits);
        if (err != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
        interrupt_at = next_interrupt_point(x, pos);
      }
      if (pos > last_start) {
        if ((err = end_tries(d, x, pos - start, &cur, fits, stateless)) != NK_SUCCESS || !*fits || cur == DEAD) {
          return err;
        }
        trans = d->trans;
        last_start = SIZE_MAX;
      }
      stop_at = interrupt_at < last_start ? interrupt_at : last_start;
    }
    // A transition not made yet has the bits of the special ones.
    size_t stop = fast_end < stop_at ? fast_end : stop_at;
    if (give_up_on_overread && give_up_at < stop) {
      stop = give_up_at;
    }
    while (pos < stop && str[pos] < 0x80) {
      uint32_t t = trans[cur + ascii_classes[str[pos]]];
      if ((t & T_SPECIAL) != 0) {
        break;
      }
      if ((t & T_MATCHED) != 0) {
        *end = pos;
        if (first) {
          return NK_SUCCESS;
        }
        if (give_up_on_overread) {
          give_up_at = (d->states[t >> d->shift].ctx & CTX_UNBOUNDED_BEFORE_MATCH) != 0
                         ? pos + 1 + OVERREAD_FACTOR * (pos - start + 1)
                         : SIZE_MAX;
          stop = fast_end < stop_at ? fast_end : stop_at;
          if (give_up_at < stop) {
            stop = give_up_at;
          }
        }
      }
      cur = t & ~T_MATCHED;
      pos++;
    }
    if (give_up_on_overread && pos >= give_up_at) {
      x->overread = true;
      *fits = false;
      return NK_SUCCESS;
    }
    size_t clen = 0;
    uint32_t c = pos == len ? end_class : class_at(prog, x, pos, &clen);
    if (before_bits != 0 && pos < len && !reads_as_before(d, x, pos, clen, c, before_bits)) {
      *fits = false;
      return NK_SUCCESS;
    }
    uint32_t t = trans[cur + c];
    if (t == UNKNOWN) {
      if (stateless) {
        *fits = false;
        return NK_SUCCESS;
      }
      if ((err = transition(d, x, pos - start, &cur, c, &t, fits)) != NK_SUCCESS || !*fits) {
        return err;
      }
      trans = d->trans;
    }
    if ((t & T_MATCHED) != 0) {
      *end = pos;
      if (give_up_on_overread) {
        give_up_at = (d->states[t >> d->shift].ctx & CTX_UNBOUNDED_BEFORE_MATCH) != 0
                       ? pos + clen + OVERREAD_FACTOR * (pos - start + 1)
                       : SIZE_MAX;
      }
    }
    cur = t & ~T_FLAGS;
    if (pos == len || (first && *end != SIZE_MAX)) {
      return NK_SUCCESS;
    }
    pos += clen;
    if ((t & T_SPECIAL) != 0) {
      if (cur == DEAD) {
        return NK_SUCCESS;
      }
      uint32_t reached = x->state->interrupt.reached;
      size_t next = skip(prog, x, pos);
      if (next == SIZE_MAX) {
        return x->cursor.err;
      }
      if (x->state->interrupt.reached != reached) {
        if (stateless) {
          initial_read(d, initials_of(d, nfa_of(d)->search_start), c, false, &cur, fits);
        } else {
          uint32_t special_ctx = d->class_bits[c] & d->key_mask;
          err = initial(d, x, pos - start, special_ctx, nfa_of(d)->search_start, &cur, fits);
        }
        if (err != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
      }
      if (!stateless) {
        d->skipped += next - pos;
        if (++d->skip_count == SKIPS_CHECKED) {
          if (d->skipped < (size_t)SKIPS_CHECKED * MIN_SKIPPED) {
            stop_skipping(d);
          }
          d->skip_count = 0;
          d->skipped = 0;
        }
      }
      if (next != pos) {
        pos = next;
        if (stateless) {
          initial_read(d, initials, before_bits == 0 ? d->num_classes : class_before(d, x, pos), false, &cur, fits);
          if (!*fits) {
            return NK_SUCCESS;
          }
        } else {
          ctx = before_bits == 0 ? 0 : bits_before(d, x, pos) & d->key_mask;
          if (d->start_row == UNKNOWN || d->start_ctx != ctx) {
            if ((err = initial(d, x, pos - start, ctx, root, &cur, fits)) != NK_SUCCESS || !*fits) {
              return err;
            }
            trans = d->trans;
            d->start_ctx = ctx;
            d->start_row = cur;
          }
          cur = d->start_row;
        }
      }
    }
  }
}

static nk_error_t forward(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false);
}

static nk_error_t
forward_stateless(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, true, false);
}

static nk_error_t
forward_giving_up_on_overread(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return d->frozen ? forward_by(d, x, start, root, false, end, fits, true, true)
                   : forward_by(d, x, start, root, false, end, fits, false, true);
}

NARAKU_INLINE nk_error_t backward_by(
  ink_dfa_t* d,
  search_t* x,
  size_t start,
  size_t end,
  uint32_t root,
  bool first,
  size_t limit,
  size_t* begin,
  bool* fits,
  bool stateless
) {
  const ink_program_body_t* prog = d->prog;
  const uint8_t* str = x->str;
  size_t len = x->len;
  size_t clen;
  uint32_t cur;
  nk_error_t err = NK_SUCCESS;
  if (stateless) {
    uint32_t context = d->num_classes;
    if (d->key_mask != 0) {
      context = end == len ? prog->alphabet.end : class_at(prog, x, end, &clen);
    }
    initial_read(d, initials_of(d, root), context, false, &cur, fits);
  } else {
    uint32_t ctx = 0;
    if (d->key_mask != 0) {
      ctx = d->class_bits[end == len ? prog->alphabet.end : class_at(prog, x, end, &clen)] & d->key_mask;
    }
    err = initial(d, x, 0, ctx, root, &cur, fits);
  }
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  const uint32_t* trans = d->trans;
  const uint16_t* ascii_classes = prog->ascii_classes;
  size_t pos = end;
  *begin = SIZE_MAX;
  size_t interrupt_at = pos - start > INK_INTERRUPT_POINT_DFA_BYTES ? pos - INK_INTERRUPT_POINT_DFA_BYTES : 0;
  for (;;) {
    if (pos < interrupt_at) {
      err = stateless ? ink_interrupt_point(&x->state->interrupt) : interrupt(d, x, end - pos, &cur, fits);
      if (err != NK_SUCCESS || !*fits) {
        return err;
      }
      trans = d->trans;
      interrupt_at = pos - start > INK_INTERRUPT_POINT_DFA_BYTES ? pos - INK_INTERRUPT_POINT_DFA_BYTES : 0;
    }
    // An ASCII byte is a character of its own (the scheme is
    // self-synchronizing), but the last one may be the newline that ends the
    // string.
    if (x->ascii) {
      size_t stop = start > interrupt_at ? start : interrupt_at;
      while (pos > stop && pos < len && str[pos - 1] < 0x80) {
        uint32_t t = trans[cur + ascii_classes[str[pos - 1]]];
        if ((t & T_SPECIAL) != 0) {
          break;
        }
        if ((t & T_MATCHED) != 0 && pos <= limit) {
          *begin = pos;
          if (first) {
            return NK_SUCCESS;
          }
        }
        cur = t & ~T_MATCHED;
        pos--;
      }
    }
    uint32_t c = prog->alphabet.end;
    size_t head = 0;
    if (pos > 0) {
      head = nk_scheme_char_head_inline(x->s, str, len, pos - 1);
      c = class_at(prog, x, head, &clen);
      // The characters read backward are not those read forward from the
      // start (in an invalid sequence, or across the start).
      if (pos > start && (head + clen != pos || head < start)) {
        *fits = false;
        return NK_SUCCESS;
      }
    }
    uint32_t t = trans[cur + c];
    if (t == UNKNOWN) {
      if (stateless) {
        *fits = false;
        return NK_SUCCESS;
      }
      if ((err = transition(d, x, end - pos, &cur, c, &t, fits)) != NK_SUCCESS || !*fits) {
        return err;
      }
      trans = d->trans;
    }
    if ((t & T_MATCHED) != 0 && pos <= limit) {
      *begin = pos;
    }
    cur = t & ~T_FLAGS;
    if (cur == DEAD || pos == start || (first && *begin != SIZE_MAX)) {
      return NK_SUCCESS;
    }
    pos = head;
  }
}

static nk_error_t backward(
  ink_dfa_t* d,
  search_t* x,
  size_t start,
  size_t end,
  uint32_t root,
  bool first,
  size_t limit,
  size_t* begin,
  bool* fits
) {
  return backward_by(d, x, start, end, root, first, limit, begin, fits, false);
}

static nk_error_t backward_stateless(
  ink_dfa_t* d,
  search_t* x,
  size_t start,
  size_t end,
  uint32_t root,
  bool first,
  size_t limit,
  size_t* begin,
  bool* fits
) {
  return backward_by(d, x, start, end, root, first, limit, begin, fits, true);
}

nk_error_t ink_dfa_search(
  const ink_program_body_t* prog,
  ink_program_cache_t* cache,
  ink_match_state_t* state,
  const ink_prefilter_cursor_t* cursor,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t last_start,
  size_t begin_of_matching,
  bool anchored,
  bool exists,
  bool give_up_on_overread,
  size_t* begin,
  size_t* end,
  ink_dfa_result_t* result
) {
  *result = INK_DFA_GAVE_UP;
  search_t x;
  begin_reading(&x, str, len, prog->enc->scheme, prog->scheme_flags, state, begin_of_matching);
  if (!anchored) {
    x.cursor = *cursor;
  }
  ink_dfa_t* fwd = &cache->dfas[INK_DFA_FORWARD];
  bool usable;
  nk_error_t err = begin_search(fwd, &x, prog, false, &usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  give_up_on_overread = give_up_on_overread && !exists && prog->nfa_unbounded_before_match;
  bool fits;
  // A match at the first position is the leftmost one, and is found without
  // the backward search. Once none is there, the first positions are no
  // longer tried, so that a search does not read the string twice each time.
  if (!anchored && !exists && !state->dfa_work.no_match_at_first) {
    if (give_up_on_overread) {
      err = forward_giving_up_on_overread(fwd, &x, start, prog->nfa.start, end, &fits);
    } else {
      err = fwd->frozen ? forward_stateless(fwd, &x, start, prog->nfa.start, false, end, &fits)
                        : forward(fwd, &x, start, prog->nfa.start, false, end, &fits);
    }
    if (err != NK_SUCCESS || x.overread) {
      return err;
    }
    if (fits && *end != SIZE_MAX) {
      *begin = start;
      *result = INK_DFA_MATCH;
      return NK_SUCCESS;
    }
    state->dfa_work.no_match_at_first = true;
  }
  uint32_t root = anchored ? prog->nfa.start : prog->nfa.search_start;
  if (!anchored && last_start < len) {
    x.last_start = last_start;
  }
  if (give_up_on_overread) {
    err = forward_giving_up_on_overread(fwd, &x, start, root, end, &fits);
  } else {
    err = fwd->frozen ? forward_stateless(fwd, &x, start, root, exists, end, &fits)
                      : forward(fwd, &x, start, root, exists, end, &fits);
  }
  if (err != NK_SUCCESS || !fits) {
    return err;
  }
  if (*end == SIZE_MAX) {
    *result = INK_DFA_NO_MATCH;
    return NK_SUCCESS;
  }
  if (anchored || exists) {
    *begin = start;
    *result = INK_DFA_MATCH;
    return NK_SUCCESS;
  }
  ink_dfa_t* rev = &cache->dfas[INK_DFA_REVERSE];
  if ((err = begin_search(rev, &x, prog, true, &usable)) != NK_SUCCESS || !usable) {
    return err;
  }
  uint32_t rev_root = prog->reverse_nfa.start;
  err = rev->frozen ? backward_stateless(rev, &x, start, *end, rev_root, false, SIZE_MAX, begin, &fits)
                    : backward(rev, &x, start, *end, rev_root, false, SIZE_MAX, begin, &fits);
  if (err != NK_SUCCESS || !fits || *begin == SIZE_MAX) {
    return err;
  }
  *result = INK_DFA_MATCH;
  return NK_SUCCESS;
}

static nk_error_t first_of(
  const ink_program_body_t* prog,
  ink_dfa_t* dfa,
  ink_match_state_t* state,
  const uint8_t* str,
  size_t len,
  bool reverse,
  uint32_t root,
  size_t pos,
  size_t bound,
  size_t limit,
  size_t* found,
  ink_dfa_result_t* result
) {
  *result = INK_DFA_GAVE_UP;
  nk_scheme_t s = prog->enc->scheme;
  nk_scheme_flag_t flags = prog->scheme_flags;
  if (prog->alphabet.num_classes == 0 || (flags & NK_SCHEME_FLAG_SELF_SYNC) == 0) {
    return NK_SUCCESS;
  }
  search_t x;
  begin_reading(&x, str, len, s, flags, state, SIZE_MAX);
  bool usable;
  nk_error_t err = begin_search(dfa, &x, prog, reverse, &usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  bool fits;
  if (reverse) {
    err = dfa->frozen ? backward_stateless(dfa, &x, bound, pos, root, true, limit, found, &fits)
                      : backward(dfa, &x, bound, pos, root, true, limit, found, &fits);
  } else {
    err = dfa->frozen ? forward_stateless(dfa, &x, pos, root, true, found, &fits)
                      : forward(dfa, &x, pos, root, true, found, &fits);
  }
  if (err != NK_SUCCESS || !fits) {
    return err;
  }
  *result = *found == SIZE_MAX ? INK_DFA_NO_MATCH : INK_DFA_MATCH;
  return NK_SUCCESS;
}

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
) {
  return first_of(prog, dfa, state, str, len, reverse, root, pos, bound, SIZE_MAX, found, result);
}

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
) {
  *result = INK_DFA_GAVE_UP;
  const ink_nfa_t* nfa = &prog->reverse_nfa;
  if (nfa->num_states == 0 || nfa->search_start == nfa->start) {
    return NK_SUCCESS;
  }
  return first_of(prog, reverse, state, str, len, true, nfa->search_start, len, bound, limit, found, result);
}

nk_error_t ink_dfa_complete(
  ink_dfa_t* d,
  const ink_program_body_t* prog,
  bool reverse,
  const uint32_t* roots,
  size_t num_roots,
  bool begin_matching,
  bool* fits
) {
  ink_match_state_t state = {.stack_limit = SIZE_MAX};
  search_t x;
  begin_reading(&x, NULL, 0, prog->enc->scheme, prog->scheme_flags, &state, SIZE_MAX);
  x.states_left = SIZE_MAX;
  x.completing = true;
  bool usable;
  nk_error_t err = begin_search(d, &x, prog, reverse, &usable);
  *fits = usable || (d->prog == prog && !d->usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  uint32_t ctx_bits = d->key_mask;
  uint32_t matching = begin_matching ? CTX_BEGIN_MATCHING & ctx_bits : 0;
  for (uint32_t c = 0; c <= d->num_classes && err == NK_SUCCESS && *fits; c++) {
    uint32_t ctx = c < d->num_classes ? d->class_bits[c] & ctx_bits : 0;
    for (size_t r = 0; r < num_roots && err == NK_SUCCESS && *fits; r++) {
      uint32_t row;
      err = initial(d, &x, 0, ctx, roots[r], &row, fits);
      if (err == NK_SUCCESS && *fits && matching != 0) {
        err = initial(d, &x, 0, ctx | matching, roots[r], &row, fits);
      }
    }
  }
  for (size_t i = 1; i < d->num_states && err == NK_SUCCESS && *fits; i++) {
    for (uint32_t c = 0; c < d->num_classes && err == NK_SUCCESS && *fits; c++) {
      uint32_t cur = (uint32_t)i << d->shift;
      uint32_t t;
      if (d->trans[cur + c] == UNKNOWN) {
        err = transition(d, &x, 0, &cur, c, &t, fits);
      }
    }
  }
  if (err == NK_SUCCESS && *fits) {
    err = make_initials(d, roots, num_roots, fits);
  }
  ink_dfa_work_free(&state.dfa_work);
  if (err != NK_SUCCESS || !*fits) {
    size_t held = held_bytes(d);
    free_states(d);
    d->bytes -= held;
  }
  return err;
}
