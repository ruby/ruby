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

// A transition is the row of the next state with the flags in its low bits,
// three of them in a DFA that skips by the prefilter and two in another. The
// dead state stops the loop over the bytes, and so does the search alone while
// the DFA skips.
#define T_MATCHED 1U
#define T_SPECIAL 2U
#define T_ALONE 4U
#define T_FLAGS 7U
#define UNKNOWN UINT32_MAX

#define DEAD 0

#define CTX_END (UINT32_C(1) << 0)
#define CTX_NEWLINE (UINT32_C(1) << 1)
#define CTX_FINAL (UINT32_C(1) << 2)
#define CTX_WORD (UINT32_C(1) << 3)
#define CTX_PEEK (CTX_WORD << INK_DFA_MAX_LOOKS)
// A state between the bytes of a character of UTF-8, whose list is the state
// before the character and where the bytes read have led.
#define CTX_PARTIAL (UINT32_C(1) << 29)
#define CTX_UNBOUNDED_BEFORE_MATCH (UINT32_C(1) << 30)
#define CTX_END_PREVIOUS_MATCH (UINT32_C(1) << 31)

// A search that drops the states too soon too often gives up.
#define BYTES_PER_STATE 10

// A DFA whose alphabet has at most this many ranges from 0x80 reads UTF-8 by
// the characters.
#define MAX_CHEAP_RANGES 16

// A DFA that reads UTF-8 by its bytes reads by the characters for good once
// its rows would take more than this many bytes.
#define MAX_WIDE_ROWS_BYTES (256 * 1024)

// At an interrupt point, a DFA that reads UTF-8 by its bytes reads by the
// characters for good if more than a half of the characters from 0x80 in the
// `LONG_WINDOW` bytes read last have at least `LONG_CHAR_BYTES` bytes.
#define LONG_WINDOW 256
#define LONG_CHAR_BYTES 3

#define MAX_EARLY_CLEARS 3

#define MIN_STATES 16

// With `give_up_on_overread`, a search gives up once it has read after a match
// into a state with `CTX_UNBOUNDED_BEFORE_MATCH` this many times as far as from
// where it began to the match.
#define OVERREAD_FACTOR 16

// The loop over the bytes reads fewer bytes than this to the end of the string
// faster than the prefilter skips over them.
#define MIN_SKIP_LEN 64

#if defined(__GNUC__) || defined(__clang__)
#define DFA_NOINLINE __attribute__((noinline))
#else
#define DFA_NOINLINE
#endif

#define MIN_BACK_GAP 64

// ============================================================================
//
// The cache
//
// ============================================================================

#define TRIE_ARITY 64

struct ink_dfa_utf_8 {
  uint16_t cols[256];
  uint32_t root[256];
  /** `TRIE_ARITY` entries a node, by the continuation bytes from 0x80. */
  uint32_t* nodes;
  size_t num_nodes;
  uint32_t num_byte_classes;
  size_t bytes;
};

static void free_utf_8(ink_dfa_utf_8_t* u) {
  if (u != NULL) {
    NARAKU_XFREE_SIZED(u->nodes, u->num_nodes * TRIE_ARITY * sizeof(uint32_t));
    NARAKU_XFREE_SIZED(u, sizeof(*u));
  }
}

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
  d->initial_row[0] = UNKNOWN;
  d->initial_row[1] = UNKNOWN;
  d->all_row = UNKNOWN;
}

static size_t initials_per_root(const ink_dfa_t* d) {
  return ((size_t)d->num_classes + 1) << ((d->key_mask & CTX_END_PREVIOUS_MATCH) != 0);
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
  free_utf_8(d->utf_8);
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

void ink_dfa_scratch_free(ink_dfa_scratch_t** scratch) {
  if (*scratch != NULL) {
    NARAKU_XFREE_SIZED(*scratch, scratch_bytes((*scratch)->num_nfa_states));
    *scratch = NULL;
  }
}

static bool within_limit(const ink_dfa_t* d, size_t more) {
  return more <= d->limit && d->bytes <= d->limit - more;
}

static nk_error_t reserve_work(ink_match_state_t* state, size_t n, bool* fits) {
  *fits = true;
  if (state->dfa_scratch != NULL && state->dfa_scratch->num_nfa_states >= n) {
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
  ink_dfa_scratch_free(&state->dfa_scratch);
  uint32_t* block = (uint32_t*)(void*)(s + 1);
  s->marks = block;
  s->list = block + n;
  s->next = block + 2 * n;
  s->saved = block + 3 * n;
  s->stack = block + 4 * n;
  s->num_nfa_states = n;
  s->stamp = 0;
  memset(s->marks, 0, n * sizeof(uint32_t));
  state->dfa_scratch = s;
  state->owns = true;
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

// The flags take the low bits of a transition.
static uint32_t shift_for(const ink_dfa_t* d, uint32_t num_cols) {
  uint32_t shift = d->skips ? 3 : 2;
  while ((UINT32_C(1) << shift) < num_cols) {
    shift++;
  }
  return shift;
}

// The loops of a DFA that reads by the characters for good, that may read
// UTF-8 by its bytes later, and that reads it by its bytes.
#define LOOP_CHARS 0
#define LOOP_WATCH 1
#define LOOP_BYTES 2

static void set_loops(ink_dfa_t* d) {
  int mode = d->utf_8 != NULL ? LOOP_BYTES : d->may_read_bytes ? LOOP_WATCH : LOOP_CHARS;
  d->loops = (uint8_t)(mode << 1 | (d->skips ? 1 : 0));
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
  d->num_cols = num_classes;
  d->may_read_bytes = prog->enc->scheme == NK_SCHEME_UTF_8 && prog->alphabet.num_ranges > MAX_CHEAP_RANGES;
  d->num_nfa_states = n;
  d->start_row = UNKNOWN;
  d->initial_row[0] = UNKNOWN;
  d->initial_row[1] = UNKNOWN;
  d->all_row = UNKNOWN;
  // The prefilter skips from the state of the search alone if it rules out
  // more than the boundaries of the characters. A weak one does not pay for
  // the skips, unless the search reads back from the needles over the bytes
  // before them.
  const ink_prefilter_t* pf = &prog->prefilter;
  d->skips = !reverse && prog->search_next != INK_SEARCH_NEXT_SKIP &&
             (!prog->prefilter_weak || prog->search_method == INK_SEARCH_BEFORE_NEEDLE) &&
             (pf->kind != INK_PREFILTER_NONE || (pf->flags & (INK_PREFILTER_HEAD | INK_PREFILTER_LINE_HEAD)) != 0);
  d->shift = shift_for(d, num_classes);
  set_loops(d);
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
      case INK_NFA_END_PREVIOUS_MATCH:
        uses |= reverse ? 0 : CTX_END_PREVIOUS_MATCH;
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
  d->num_partials = 0;
  d->pool_len = 0;
  d->states[DEAD] = (ink_dfa_state_t){.at = 0, .len = 0, .ctx = 0};
  for (size_t c = 0; c < d->num_cols; c++) {
    d->trans[c] = DEAD | T_SPECIAL;
  }
  memset(d->table, 0, d->table_cap * sizeof(uint32_t));
  d->start_row = UNKNOWN;
  d->initial_row[0] = UNKNOWN;
  d->initial_row[1] = UNKNOWN;
  d->all_row = UNKNOWN;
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

static bool rows_too_wide(const ink_dfa_t* d) {
  return d->utf_8 != NULL && (d->num_states + 1) * (sizeof(uint32_t) << d->shift) > MAX_WIDE_ROWS_BYTES;
}

// `at` is where `find` stopped for `h`.
static nk_error_t
add(ink_dfa_t* d, uint32_t ctx, const uint32_t* list, size_t n, size_t h, size_t at, uint32_t* out, bool* fits) {
  if (rows_too_wide(d)) {
    *fits = false;
    return NK_SUCCESS;
  }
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
  if (!d->reverse && d->prog->nfa_unbounded_before_match && (ctx & CTX_PARTIAL) == 0) {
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
  for (size_t c = 0; c < d->num_cols; c++) {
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

// The reverse DFA that reads back from the needles, and the last read back,
// from `needle` (`SIZE_MAX` for none): a match may begin at `first` and at no
// position from `low` before it, nor before `low` if `died`.
typedef struct {
  ink_dfa_t* dfa;
  size_t needle;
  size_t low;
  size_t first;
  bool died;
} back_t;

typedef struct {
  const uint8_t* str;
  size_t len;
  nk_scheme_t s;
  bool ascii;
  // Whether the head of a character is found from the bytes near it.
  bool sync;
  ink_match_state_t* state;
  size_t states_left;
  size_t end_of_previous_match;
  size_t last_start;
  /** `UNKNOWN` for none; a forward search sets it to `UNKNOWN` where it goes on as the search from it. */
  uint32_t along_root;
  size_t along_last_start;
  /** NULL if the search never skips. */
  ink_prefilter_cursor_t* cursor;
  /** NULL if the search does not read back from the needles. */
  back_t* back;
  size_t range;
  size_t cleared_at;
  size_t early_clears;
  bool completing;
  bool overread;
} search_t;

NARAKU_INLINE nk_error_t
begin_search(ink_dfa_t* d, search_t* x, const ink_program_body_t* prog, bool reverse, bool* usable) {
  x->cleared_at = 0;
  x->early_clears = 0;
  if (d->prog == prog && d->cap_states != 0) {
    *usable = d->usable;
    return NK_SUCCESS;
  }
  nk_error_t err = prepare(d, prog, reverse, usable);
  if (err != NK_SUCCESS || !*usable) {
    return err;
  }
  return ensure_states(d, usable);
}

// Drops the states and the trie of UTF-8, and reads by the characters for good.
static DFA_NOINLINE nk_error_t read_by_chars(ink_dfa_t* d, bool* fits) {
  d->bytes -= d->utf_8->bytes;
  free_utf_8(d->utf_8);
  d->utf_8 = NULL;
  d->may_read_bytes = false;
  set_loops(d);
  size_t held = held_bytes(d);
  free_states(d);
  d->bytes -= held;
  d->num_cols = d->num_classes;
  d->shift = shift_for(d, d->num_cols);
  return ensure_states(d, fits);
}

// Drops the states to add `a` and `b`; false in `*fits` if the search gives
// up. A DFA that reads UTF-8 by its bytes reads by the characters after.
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
  bool wide = rows_too_wide(d);
  if (
    !wide && (x->completing || (read - x->cleared_at < BYTES_PER_STATE * (d->num_states - d->num_partials) &&
                                ++x->early_clears > MAX_EARLY_CLEARS))
  ) {
    *fits = false;
    return NK_SUCCESS;
  }
  if (!wide) {
    x->cleared_at = read;
    d->drops++;
  }
  nk_error_t err = NK_SUCCESS;
  *fits = true;
  if (d->utf_8 != NULL) {
    if ((err = read_by_chars(d, fits)) != NK_SUCCESS || !*fits) {
      return err;
    }
  } else {
    clear(d);
  }
  *a_index = DEAD;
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
  uint32_t* saved = x->state->dfa_scratch->saved;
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
  uint32_t* list = x->state->dfa_scratch->saved;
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
// The bytes of UTF-8
//
// ============================================================================

// An entry of a node of the trie is a node, the class of the character that
// the byte ends, or none for a byte that no valid character has there.
#define TRIE_LEAF (UINT32_C(1) << 31)
#define TRIE_NONE UINT32_MAX

typedef struct {
  const ink_program_body_t* prog;
  size_t range;
  uint32_t* nodes;
  size_t num_nodes;
  size_t cap_nodes;
  size_t max_nodes;
  uint32_t* table;
  size_t table_cap;
  bool too_large;
  nk_error_t err;
} trie_builder_t;

static size_t hash_of_node(const uint32_t* entries) {
  size_t h = 0;
  for (size_t i = 0; i < TRIE_ARITY; i++) {
    h = (h ^ entries[i]) * 0x9E3779B1u;
  }
  return h ^ (h >> 16);
}

static bool trie_failed(const trie_builder_t* b) {
  return b->too_large || b->err != NK_SUCCESS;
}

static bool grow_node_table(trie_builder_t* b) {
  size_t cap = b->table_cap == 0 ? 64 : 2 * b->table_cap;
  uint32_t* table = NARAKU_XMALLOC(cap * sizeof(uint32_t));
  if (table == NULL) {
    b->err = NK_ERR_MEMORY_ALLOCATION_FAILED;
    return false;
  }
  memset(table, 0, cap * sizeof(uint32_t));
  for (size_t n = 0; n < b->num_nodes; n++) {
    size_t at = hash_of_node(b->nodes + n * TRIE_ARITY) & (cap - 1);
    while (table[at] != 0) {
      at = (at + 1) & (cap - 1);
    }
    table[at] = (uint32_t)(n + 1);
  }
  NARAKU_XFREE_SIZED(b->table, b->table_cap * sizeof(uint32_t));
  b->table = table;
  b->table_cap = cap;
  return true;
}

static uint32_t intern_node(trie_builder_t* b, const uint32_t* entries) {
  if (trie_failed(b) || (2 * (b->num_nodes + 1) > b->table_cap && !grow_node_table(b))) {
    return TRIE_NONE;
  }
  size_t mask = b->table_cap - 1;
  size_t at = hash_of_node(entries) & mask;
  for (; b->table[at] != 0; at = (at + 1) & mask) {
    uint32_t n = b->table[at] - 1;
    if (memcmp(b->nodes + (size_t)n * TRIE_ARITY, entries, TRIE_ARITY * sizeof(uint32_t)) == 0) {
      return n;
    }
  }
  if (b->num_nodes == b->max_nodes) {
    b->too_large = true;
    return TRIE_NONE;
  }
  if (b->num_nodes == b->cap_nodes) {
    size_t cap = b->cap_nodes == 0 ? 16 : 2 * b->cap_nodes;
    uint32_t* nodes = NARAKU_XREALLOC_SIZED(
      b->nodes,
      cap * TRIE_ARITY * sizeof(uint32_t),
      b->cap_nodes * TRIE_ARITY * sizeof(uint32_t)
    );
    if (nodes == NULL) {
      b->err = NK_ERR_MEMORY_ALLOCATION_FAILED;
      return TRIE_NONE;
    }
    b->nodes = nodes;
    b->cap_nodes = cap;
  }
  memcpy(b->nodes + b->num_nodes * TRIE_ARITY, entries, TRIE_ARITY * sizeof(uint32_t));
  b->table[at] = (uint32_t)(b->num_nodes + 1);
  return (uint32_t)b->num_nodes++;
}

// `*end` is the first code after the range of `code`.
static uint32_t class_until(trie_builder_t* b, uint32_t code, uint32_t* end) {
  uint32_t c = ink_class_of_code(b->prog, code, &b->range);
  const ink_alphabet_t* a = &b->prog->alphabet;
  *end = b->range + 1 < a->num_ranges ? a->ranges[2 * (b->range + 1)] : UINT32_MAX;
  return c;
}

static uint32_t uniform_node(trie_builder_t* b, uint32_t c, unsigned levels) {
  uint32_t entry = levels == 1 ? TRIE_LEAF | c : uniform_node(b, c, levels - 1);
  if (trie_failed(b)) {
    return TRIE_NONE;
  }
  uint32_t entries[TRIE_ARITY];
  for (size_t i = 0; i < TRIE_ARITY; i++) {
    entries[i] = entry;
  }
  return intern_node(b, entries);
}

// The node of the codes from `base` with `levels` more bytes, the next one
// from `lo` to `hi`.
static uint32_t build_node(trie_builder_t* b, uint32_t base, unsigned levels, unsigned lo, unsigned hi) {
  uint32_t entries[TRIE_ARITY];
  unsigned bits = 6 * (levels - 1);
  for (unsigned i = 0; i < TRIE_ARITY; i++) {
    if (0x80 + i < lo || 0x80 + i > hi) {
      entries[i] = TRIE_NONE;
      continue;
    }
    uint32_t code = base + ((uint32_t)i << bits);
    uint32_t end;
    uint32_t c = class_until(b, code, &end);
    if (levels == 1) {
      entries[i] = TRIE_LEAF | c;
    } else if (end - code >= (UINT32_C(1) << bits)) {
      entries[i] = uniform_node(b, c, levels - 1);
    } else {
      entries[i] = build_node(b, code, levels - 1, 0x80, 0xBF);
    }
    if (trie_failed(b)) {
      return TRIE_NONE;
    }
  }
  return intern_node(b, entries);
}

// Splits the classes `cls` of the bytes from 0x80 by `by`, the value of each
// byte; returns the number of the classes.
static uint32_t split_byte_classes(uint16_t* cls, const uint32_t* by) {
  uint32_t keys[256][2];
  uint16_t ids[256];
  bool used[256] = {false};
  uint16_t next[128];
  uint32_t n = 0;
  for (size_t i = 0; i < 128; i++) {
    size_t at = ((cls[i] * 0x9E3779B1u) ^ by[i]) * 0x85EBCA6Bu >> 8 & 255;
    while (used[at] && (keys[at][0] != cls[i] || keys[at][1] != by[i])) {
      at = (at + 1) & 255;
    }
    if (!used[at]) {
      used[at] = true;
      keys[at][0] = cls[i];
      keys[at][1] = by[i];
      ids[at] = (uint16_t)n++;
    }
    next[i] = ids[at];
  }
  memcpy(cls, next, sizeof(next));
  return n;
}

// The trie of the characters of more than one byte of UTF-8 by the classes,
// and the classes of the bytes that the trie does not tell apart; NULL in
// `*out` if it does not fit.
static DFA_NOINLINE nk_error_t make_utf_8(const ink_dfa_t* d, ink_dfa_utf_8_t** out) {
  *out = NULL;
  const ink_program_body_t* prog = d->prog;
  ink_dfa_utf_8_t* u = NARAKU_XMALLOC(sizeof(*u));
  if (u == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  // The trie takes at most a quarter of the cache.
  trie_builder_t b = {.prog = prog, .max_nodes = d->limit / 4 / (TRIE_ARITY * sizeof(uint32_t))};
  for (unsigned byte = 0; byte < 256 && !trie_failed(&b); byte++) {
    if (byte >= 0xC2 && byte <= 0xDF) {
      u->root[byte] = build_node(&b, (uint32_t)(byte & 0x1F) << 6, 1, 0x80, 0xBF);
    } else if (byte >= 0xE0 && byte <= 0xEF) {
      unsigned lo = byte == 0xE0 ? 0xA0 : 0x80;
      unsigned hi = byte == 0xED ? 0x9F : 0xBF;
      u->root[byte] = build_node(&b, (uint32_t)(byte & 0x0F) << 12, 2, lo, hi);
    } else if (byte >= 0xF0 && byte <= 0xF4) {
      unsigned lo = byte == 0xF0 ? 0x90 : 0x80;
      unsigned hi = byte == 0xF4 ? 0x8F : 0xBF;
      u->root[byte] = build_node(&b, (uint32_t)(byte & 0x07) << 18, 3, lo, hi);
    } else {
      u->root[byte] = TRIE_NONE;
    }
  }
  NARAKU_XFREE_SIZED(b.table, b.table_cap * sizeof(uint32_t));
  if (!trie_failed(&b) && b.num_nodes < b.cap_nodes) {
    uint32_t* nodes = NARAKU_XREALLOC_SIZED(
      b.nodes,
      b.num_nodes * TRIE_ARITY * sizeof(uint32_t),
      b.cap_nodes * TRIE_ARITY * sizeof(uint32_t)
    );
    if (nodes == NULL) {
      b.err = NK_ERR_MEMORY_ALLOCATION_FAILED;
    } else {
      b.nodes = nodes;
      b.cap_nodes = b.num_nodes;
    }
  }
  u->nodes = b.nodes;
  u->num_nodes = b.cap_nodes;
  u->bytes = sizeof(*u) + b.cap_nodes * TRIE_ARITY * sizeof(uint32_t);
  if (trie_failed(&b) || !within_limit(d, u->bytes)) {
    free_utf_8(u);
    return b.err;
  }
  uint16_t cls[128] = {0};
  uint32_t by[128];
  // The continuation bytes are apart from the other bytes that begin no character.
  for (size_t i = 0; i < 128; i++) {
    by[i] = i < 0x40 ? TRIE_LEAF : u->root[0x80 + i];
  }
  uint32_t n = split_byte_classes(cls, by);
  for (size_t node = 0; node < u->num_nodes; node++) {
    for (size_t i = 0; i < 128; i++) {
      by[i] = i < 0x40 ? u->nodes[node * TRIE_ARITY + i] : TRIE_NONE;
    }
    n = split_byte_classes(cls, by);
  }
  for (size_t byte = 0; byte < 256; byte++) {
    u->cols[byte] = byte < 0x80 ? prog->ascii_classes[byte] : (uint16_t)(d->num_classes + cls[byte - 0x80]);
  }
  u->num_byte_classes = n;
  *out = u;
  return NK_SUCCESS;
}

static bool is_partial(const ink_dfa_t* d, uint32_t row) {
  return (d->states[row >> d->shift].ctx & CTX_PARTIAL) != 0;
}

// A DFA reads UTF-8 by its bytes once `MIN_CLOSE_MULTIBYTES` characters of more
// than one byte in a row have come within `MAX_MULTIBYTE_GAP` bytes of each other,
// so that a string of ASCII with a few other characters keeps the narrow rows; a
// character read again where the last one was does not count.
#define MAX_MULTIBYTE_GAP 64
#define MIN_CLOSE_MULTIBYTES 8

static bool multibytes_close(ink_dfa_t* d, size_t pos) {
  if (pos == d->last_multibyte) {
    return false;
  }
  size_t gap = pos > d->last_multibyte ? pos - d->last_multibyte : d->last_multibyte - pos;
  d->close_multibytes = gap <= MAX_MULTIBYTE_GAP ? d->close_multibytes + 1 : 0;
  d->last_multibyte = pos;
  return d->close_multibytes >= MIN_CLOSE_MULTIBYTES;
}

static inline const uint16_t* byte_cols(const ink_dfa_t* d) {
  return d->utf_8 != NULL ? d->utf_8->cols : NULL;
}

// The row of the state before the character that a partial state is in.
static uint32_t partial_parent(const ink_dfa_t* d, uint32_t row) {
  return d->pool[d->states[row >> d->shift].at] << d->shift;
}

// Makes the DFA read UTF-8 by its bytes with the trie `u`, or by the characters
// for good with `u` NULL, with `*row` the same state after.
static DFA_NOINLINE nk_error_t read_utf_8_by(ink_dfa_t* d, search_t* x, ink_dfa_utf_8_t* u, uint32_t* row, bool* fits) {
  d->may_read_bytes = false;
  set_loops(d);
  ink_dfa_state_t st = d->states[*row >> d->shift];
  nk_error_t err = reserve_work(x->state, d->num_nfa_states, fits);
  if (err != NK_SUCCESS || !*fits) {
    free_utf_8(u);
    return err;
  }
  uint32_t* saved = x->state->dfa_scratch->saved;
  memcpy(saved, d->pool + st.at, st.len * sizeof(uint32_t));
  if (u != NULL) {
    size_t held = held_bytes(d);
    free_states(d);
    d->bytes -= held;
    d->utf_8 = u;
    d->bytes += u->bytes;
    d->num_cols = d->num_classes + u->num_byte_classes;
    d->shift = shift_for(d, d->num_cols);
    err = ensure_states(d, fits);
  }
  if (err == NK_SUCCESS && (u == NULL || !*fits)) {
    err = read_by_chars(d, fits);
  }
  set_loops(d);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  uint32_t index = DEAD;
  if (st.len > 0) {
    err = find_or_add(d, st.ctx & ~CTX_UNBOUNDED_BEFORE_MATCH, saved, st.len, &index, fits);
  }
  *row = index << d->shift;
  return err;
}

static bool mostly_long(const uint8_t* p, size_t n) {
  size_t multibytes = 0;
  size_t longs = 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] >= 0xC0) {
      multibytes++;
      longs += nk_scheme_utf_8_width[p[i]] >= LONG_CHAR_BYTES;
    }
  }
  return 2 * longs > multibytes;
}

static DFA_NOINLINE nk_error_t read_utf_8_by_bytes(ink_dfa_t* d, search_t* x, uint32_t* row, bool* fits) {
  *fits = true;
  ink_dfa_utf_8_t* u;
  nk_error_t err = make_utf_8(d, &u);
  if (err != NK_SUCCESS || u == NULL) {
    d->may_read_bytes = false;
    set_loops(d);
    return err;
  }
  return read_utf_8_by(d, x, u, row, fits);
}

// The row of the partial state of `key`, or none in `*made` if it does not fit
// without dropping the states, or in the half of the cache.
static nk_error_t partial(ink_dfa_t* d, const uint32_t* key, size_t n, uint32_t* row, bool* made) {
  size_t h = hash_of(CTX_PARTIAL, key, n);
  size_t at;
  uint32_t index;
  *made = true;
  if (find(d, CTX_PARTIAL, key, n, h, &at, &index)) {
    *row = index << d->shift;
    return NK_SUCCESS;
  }
  size_t per_state = sizeof(ink_dfa_state_t) + ((sizeof(uint32_t) << d->shift)) + (2 + n) * sizeof(uint32_t);
  if ((d->num_partials + 1) * per_state > d->limit / 2) {
    *made = false;
    return NK_SUCCESS;
  }
  nk_error_t err = add(d, CTX_PARTIAL, key, n, h, at, &index, made);
  if (err == NK_SUCCESS && *made) {
    d->num_partials++;
    *row = index << d->shift;
  }
  return err;
}

// Makes the transitions by the bytes of the valid character at `p` from the
// state at `row`, whose transition by the class of the character is `t`;
// false in `*made` if the partial states do not fit.
static DFA_NOINLINE nk_error_t
fill_forward(ink_dfa_t* d, uint32_t row, const uint8_t* p, size_t clen, uint32_t t, bool* made) {
  const ink_dfa_utf_8_t* u = d->utf_8;
  uint32_t key[2] = {row >> d->shift, u->root[p[0]]};
  *made = true;
  for (size_t k = 0;; k++) {
    size_t at = row + u->cols[p[k]];
    if (k + 1 == clen) {
      if (d->trans[at] == UNKNOWN) {
        d->trans[at] = t;
      }
      return NK_SUCCESS;
    }
    if (k > 0) {
      key[1] = u->nodes[(size_t)key[1] * TRIE_ARITY + (p[k] & 0x3F)];
    }
    if (d->trans[at] == UNKNOWN) {
      uint32_t next;
      nk_error_t err = partial(d, key, 2, &next, made);
      if (err != NK_SUCCESS || !*made) {
        return err;
      }
      d->trans[at] = next;
    }
    row = d->trans[at];
  }
}

// `fill_forward` for the reverse DFA, which reads the bytes from the last.
static DFA_NOINLINE nk_error_t
fill_backward(ink_dfa_t* d, uint32_t row, const uint8_t* p, size_t clen, uint32_t t, bool* made) {
  const uint16_t* cols = d->utf_8->cols;
  uint32_t key[4] = {row >> d->shift};
  *made = true;
  for (size_t k = 1;; k++) {
    size_t at = row + cols[p[clen - k]];
    if (k == clen) {
      if (d->trans[at] == UNKNOWN) {
        d->trans[at] = t;
      }
      return NK_SUCCESS;
    }
    key[k] = cols[p[clen - k]];
    if (d->trans[at] == UNKNOWN) {
      uint32_t next;
      nk_error_t err = partial(d, key, k + 1, &next, made);
      if (err != NK_SUCCESS || !*made) {
        return err;
      }
      d->trans[at] = next;
    }
    row = d->trans[at];
  }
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
    case INK_NFA_END_PREVIOUS_MATCH:
      return (before & CTX_END_PREVIOUS_MATCH) != 0;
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
  size_t end_of_previous_match,
  ink_prefilter_cursor_t* cursor
) {
  x->str = str;
  x->len = len;
  x->s = s;
  x->ascii = (flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  x->sync = (flags & NK_SCHEME_FLAG_SELF_SYNC) != 0;
  x->state = state;
  x->states_left = INK_INTERRUPT_POINT_DFA_BYTES;
  x->end_of_previous_match = end_of_previous_match;
  x->last_start = SIZE_MAX;
  x->along_root = UNKNOWN;
  x->cursor = cursor;
  x->back = NULL;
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
  ink_dfa_scratch_t* w = x->state->dfa_scratch;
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
  bool alone = d->skips && m == 1 && w->next[0] == nfa->search_start;
  *out = index << d->shift | (index == DEAD ? T_SPECIAL : 0) | (alone ? T_ALONE : 0) | (matched ? T_MATCHED : 0);
  d->trans[*cur + c] = *out;
  return NK_SUCCESS;
}

static nk_error_t
find_initial(ink_dfa_t* d, search_t* x, size_t read, uint32_t ctx, uint32_t root, uint32_t* out, bool* fits) {
  uint32_t index = DEAD;
  nk_error_t err = find_or_add(d, ctx, &root, 1, &index, fits);
  if (err == NK_SUCCESS && !*fits) {
    uint32_t unused;
    err = drop_and_add(d, x, read, ctx, &root, 1, &index, 0, NULL, 0, &unused, fits);
  }
  *out = index << d->shift;
  if (err == NK_SUCCESS && *fits) {
    d->initial_ctx[1] = d->initial_ctx[0];
    d->initial_root[1] = d->initial_root[0];
    d->initial_row[1] = d->initial_row[0];
    d->initial_ctx[0] = ctx;
    d->initial_root[0] = root;
    d->initial_row[0] = *out;
  }
  return err;
}

// `UNKNOWN` if the row is not one of the last two found.
NARAKU_INLINE uint32_t found_initial(const ink_dfa_t* d, uint32_t ctx, uint32_t root) {
  for (size_t i = 0; i < 2; i++) {
    if (d->initial_row[i] != UNKNOWN && d->initial_ctx[i] == ctx && d->initial_root[i] == root) {
      return d->initial_row[i];
    }
  }
  return UNKNOWN;
}

NARAKU_INLINE nk_error_t
initial(ink_dfa_t* d, search_t* x, size_t read, uint32_t ctx, uint32_t root, uint32_t* out, bool* fits) {
  uint32_t row = found_initial(d, ctx, root);
  if (row != UNKNOWN) {
    *fits = true;
    *out = row;
    return NK_SUCCESS;
  }
  return find_initial(d, x, read, ctx, root, out, fits);
}

// The root of the reverse DFA from every state of the NFA that reads or matches.
NARAKU_INLINE nk_error_t all_initial(ink_dfa_t* d, search_t* x, size_t read, uint32_t ctx, uint32_t* out, bool* fits) {
  if (d->all_row != UNKNOWN && d->all_ctx == ctx) {
    *fits = true;
    *out = d->all_row;
    return NK_SUCCESS;
  }
  nk_error_t err = reserve_work(x->state, d->num_nfa_states, fits);
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  const ink_nfa_t* nfa = nfa_of(d);
  uint32_t* list = x->state->dfa_scratch->list;
  size_t n = 0;
  size_t own = nfa->search_start != nfa->start ? nfa->search_start : nfa->num_states;
  for (uint32_t s = 0; s < own; s++) {
    uint32_t op = nfa->states[s].op & INK_NFA_OP_MASK;
    if (op == INK_NFA_CODE || op == INK_NFA_SET || op == INK_NFA_MATCH) {
      list[n++] = s;
    }
  }
  uint32_t index = DEAD;
  if (n > 0 && (err = find_or_add(d, ctx, list, n, &index, fits)) == NK_SUCCESS && !*fits) {
    uint32_t unused;
    err = drop_and_add(d, x, read, ctx, list, n, &index, 0, NULL, 0, &unused, fits);
  }
  *out = index << d->shift;
  if (err == NK_SUCCESS && *fits) {
    d->all_ctx = ctx;
    d->all_row = *out;
  }
  return err;
}

static nk_error_t make_initials(ink_dfa_t* d, const uint32_t* roots, size_t num_roots, bool* fits) {
  bool matching = (d->key_mask & CTX_END_PREVIOUS_MATCH) != 0;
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
        ctx |= CTX_END_PREVIOUS_MATCH;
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
    size_t i = (d->key_mask & CTX_END_PREVIOUS_MATCH) != 0 ? (size_t)context << 1 | matching : context;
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

static inline bool end_newline_differs(const ink_program_body_t* prog) {
  return prog->alphabet.final_newline != prog->ascii_classes[INK_NEWLINE];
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

NARAKU_INLINE size_t skip(const ink_program_body_t* prog, search_t* x, size_t pos) {
  return ink_prefilter_next_try(prog, x->s, x->ascii, x->str, x->len, pos, x->end_of_previous_match, x->cursor);
}

static nk_error_t read_back_from_needle(const ink_program_body_t* prog, search_t* x, size_t* next);

// By the needle that the prefilter found last, which is the one for `next`
// unless it is before `next`.
NARAKU_INLINE bool may_read_back(const search_t* x, size_t next) {
  size_t needle = x->cursor->needle_at;
  return needle == x->back->needle || needle - next >= MIN_BACK_GAP;
}

static inline size_t next_interrupt_point(const search_t* x, size_t pos) {
  return x->len - pos > INK_INTERRUPT_POINT_DFA_BYTES ? pos + INK_INTERRUPT_POINT_DFA_BYTES : SIZE_MAX;
}

NARAKU_INLINE void
pause_skips(size_t at, size_t shorts, size_t len, uint32_t* breaks, size_t* resume_at, size_t* stop_at) {
  size_t pause = ink_dfa_pause(shorts);
  if (pause != 0) {
    *breaks = T_SPECIAL;
    *resume_at = len - at > pause + MIN_SKIP_LEN ? at + pause : SIZE_MAX;
    *stop_at = *resume_at < *stop_at ? *resume_at : *stop_at;
  }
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
  bool give_up_on_overread,
  bool pausing,
  int mode
) {
  bool bytes = mode == LOOP_BYTES;
  const ink_program_body_t* prog = d->prog;
  const uint8_t* str = x->str;
  size_t len = x->len;
  *end = SIZE_MAX;
  // The states that keep the character before need its head found near it.
  uint32_t before_bits = d->key_mask & ~(CTX_END | CTX_END_PREVIOUS_MATCH);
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
    if ((d->key_mask & ~CTX_END_PREVIOUS_MATCH) != 0) {
      context = start == 0 ? prog->alphabet.end : class_before(d, x, start);
    }
    initial_read(d, initials, context, start == x->end_of_previous_match, &cur, fits);
  } else {
    if ((d->key_mask & ~CTX_END_PREVIOUS_MATCH) != 0) {
      ctx = (start == 0 ? d->class_bits[prog->alphabet.end] : bits_before(d, x, start)) & d->key_mask;
    }
    if (start == x->end_of_previous_match) {
      ctx |= CTX_END_PREVIOUS_MATCH & d->key_mask;
    }
    err = initial(d, x, 0, ctx, root, &cur, fits);
  }
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  const uint32_t* trans = d->trans;
  const uint16_t* ascii_classes = prog->ascii_classes;
  uint32_t end_class = prog->alphabet.end;
  // The slow path reads the last byte where the newline that ends the string has a class of its own.
  size_t fast_end = !x->ascii ? 0 : len > 0 && end_newline_differs(prog) ? len - 1 : len;
  const uint16_t* cols = bytes ? byte_cols(d) : NULL;
  uint32_t along = UNKNOWN;
  if (!stateless && !give_up_on_overread && x->along_root != UNKNOWN) {
    along = found_initial(d, ctx, x->along_root);
  }
  size_t pos = start;
  size_t interrupt_at = next_interrupt_point(x, pos);
  size_t last_start = x->last_start;
  size_t stop_at = interrupt_at < last_start ? interrupt_at : last_start;
  size_t give_up_at = SIZE_MAX;
  uint32_t breaks = pausing || (stateless && d->skips) ? T_SPECIAL | T_ALONE : T_SPECIAL;
  size_t resume_at = SIZE_MAX;
  // `SIZE_MAX` until the search first reaches the state of the search alone,
  // or makes a transition.
  size_t shorts = SIZE_MAX;
  uint32_t flags = pausing || (stateless && d->skips) ? T_FLAGS : T_MATCHED | T_SPECIAL;
  if (along != UNKNOWN) {
    size_t stop = fast_end < stop_at ? fast_end : stop_at;
    stop = x->along_last_start < stop ? x->along_last_start : stop;
    uint32_t t = UNKNOWN;
    if (cols != NULL) {
      while (pos < stop) {
        size_t c = cols[str[pos]];
        t = trans[(size_t)cur + c];
        uint32_t u = trans[(size_t)along + c];
        if (((t | u) & (breaks | T_MATCHED)) != 0) {
          break;
        }
        cur = t;
        along = u;
        pos++;
      }
    } else {
      while (pos < stop && str[pos] < 0x80) {
        size_t c = ascii_classes[str[pos]];
        t = trans[(size_t)cur + c];
        uint32_t u = trans[(size_t)along + c];
        if (((t | u) & (breaks | T_MATCHED)) != 0) {
          break;
        }
        cur = t;
        along = u;
        pos++;
      }
    }
    if (t == (DEAD | T_SPECIAL)) {
      cur = along;
      root = x->along_root;
      x->along_root = UNKNOWN;
      x->last_start = x->along_last_start;
      last_start = x->last_start;
      stop_at = interrupt_at < last_start ? interrupt_at : last_start;
    }
  }
  for (;;) {
    if (pos >= stop_at) {
      if (pos >= interrupt_at) {
        err = stateless ? ink_interrupt_point(&x->state->interrupt) : interrupt(d, x, pos - start, &cur, fits);
        if (err != NK_SUCCESS || !*fits) {
          return err;
        }
        if (
          bytes && d->utf_8 != NULL && pos >= LONG_WINDOW && mostly_long(str + pos - LONG_WINDOW, LONG_WINDOW) &&
          ((err = read_utf_8_by(d, x, NULL, &cur, fits)) != NK_SUCCESS || !*fits)
        ) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
        interrupt_at = next_interrupt_point(x, pos);
      }
      if (pos > last_start) {
        if ((err = end_tries(d, x, pos - start, &cur, fits, stateless)) != NK_SUCCESS || !*fits || cur == DEAD) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
        last_start = SIZE_MAX;
      }
      if (pausing && pos >= resume_at) {
        breaks = T_SPECIAL | T_ALONE;
        resume_at = SIZE_MAX;
      }
      stop_at = interrupt_at < last_start ? interrupt_at : last_start;
      if (pausing) {
        stop_at = resume_at < stop_at ? resume_at : stop_at;
      }
    }
    // A transition not made yet has the bits of the special ones.
    size_t stop = fast_end < stop_at ? fast_end : stop_at;
    if (give_up_on_overread && give_up_at < stop) {
      stop = give_up_at;
    }
    // The transition by the character whose last byte the loop stopped at,
    // and the length of the character.
    uint32_t done = UNKNOWN;
    size_t done_len = 0;
    uint32_t done_class = UNKNOWN;
    if (cols != NULL) {
      uint32_t t = UNKNOWN;
      while (pos < stop) {
        t = trans[(size_t)cur + cols[str[pos]]];
        if ((t & (breaks | T_MATCHED)) != 0) {
          if ((t & breaks) != 0) {
            break;
          }
          size_t head = pos;
          while ((str[head] & 0xC0) == 0x80) {
            head--;
          }
          *end = head;
          if (first) {
            return NK_SUCCESS;
          }
          if (give_up_on_overread) {
            give_up_at = (d->states[t >> d->shift].ctx & CTX_UNBOUNDED_BEFORE_MATCH) != 0
                           ? pos + 1 + OVERREAD_FACTOR * (head - start + 1)
                           : SIZE_MAX;
            stop = fast_end < stop_at ? fast_end : stop_at;
            if (give_up_at < stop) {
              stop = give_up_at;
            }
          }
        }
        cur = t & ~flags;
        pos++;
      }
      // The slow path reads the character that the loop stopped in.
      if (pos > 0 && str[pos - 1] >= 0x80 && is_partial(d, cur)) {
        size_t last = pos;
        cur = partial_parent(d, cur);
        do {
          pos--;
        } while ((str[pos] & 0xC0) == 0x80);
        if (last < stop && t != UNKNOWN) {
          done = t;
          done_len = last + 1 - pos;
        }
      } else if (pos < stop && t != UNKNOWN && str[pos] < 0x80) {
        done = t;
        done_len = 1;
        done_class = ascii_classes[str[pos]];
      }
    } else {
      uint32_t t = UNKNOWN;
      while (pos < stop && str[pos] < 0x80) {
        t = trans[(size_t)cur + ascii_classes[str[pos]]];
        if ((t & (breaks | T_MATCHED)) != 0) {
          if ((t & breaks) != 0) {
            break;
          }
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
        cur = t & ~flags;
        pos++;
      }
      if (pos < stop && t != UNKNOWN && str[pos] < 0x80) {
        done = t;
        done_len = 1;
        done_class = ascii_classes[str[pos]];
      }
    }
    if (give_up_on_overread && pos >= give_up_at) {
      x->overread = true;
      *fits = false;
      return NK_SUCCESS;
    }
    size_t clen = done_len;
    uint32_t c = done_class;
    uint32_t t = done;
    if (done == UNKNOWN) {
      c = pos == len ? end_class : class_at(prog, x, pos, &clen);
      if (before_bits != 0 && pos < len && !reads_as_before(d, x, pos, clen, c, before_bits)) {
        *fits = false;
        return NK_SUCCESS;
      }
      if (
        mode == LOOP_WATCH && clen > 1 && d->may_read_bytes && c != prog->alphabet.invalid && multibytes_close(d, pos)
      ) {
        if ((err = read_utf_8_by_bytes(d, x, &cur, fits)) != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
      }
      t = trans[cur + c];
      if (t == UNKNOWN) {
        if (stateless) {
          *fits = false;
          return NK_SUCCESS;
        }
        if ((err = transition(d, x, pos - start, &cur, c, &t, fits)) != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
        if (pausing && shorts == SIZE_MAX) {
          shorts = x->state->dfa_short_skips;
          breaks = len - start >= MIN_SKIP_LEN ? T_SPECIAL | T_ALONE : T_SPECIAL;
        } else if (pausing && breaks == T_SPECIAL && resume_at != SIZE_MAX) {
          breaks = T_SPECIAL | T_ALONE;
          resume_at = SIZE_MAX;
        }
      }
      if (clen > 1 && cols != NULL && c != prog->alphabet.invalid) {
        bool made;
        if ((err = fill_forward(d, cur, str + pos, clen, t, &made)) != NK_SUCCESS) {
          return err;
        }
        if (
          !made && ((err = read_utf_8_by(d, x, NULL, &cur, fits)) != NK_SUCCESS || !*fits ||
                    (err = transition(d, x, pos - start, &cur, c, &t, fits)) != NK_SUCCESS || !*fits)
        ) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
      }
    }
    if ((t & T_MATCHED) != 0) {
      *end = pos;
      if (give_up_on_overread) {
        give_up_at = (d->states[t >> d->shift].ctx & CTX_UNBOUNDED_BEFORE_MATCH) != 0
                       ? pos + clen + OVERREAD_FACTOR * (pos - start + 1)
                       : SIZE_MAX;
      }
    }
    cur = t & ~flags;
    if (pos == len || (first && *end != SIZE_MAX)) {
      return NK_SUCCESS;
    }
    pos += clen;
    if ((t & breaks) != 0) {
      if (cur == DEAD) {
        return NK_SUCCESS;
      }
      // A search pauses from where it begins only after the short skips have
      // made the longest pause.
      if (pausing && shorts == SIZE_MAX) {
        shorts = x->state->dfa_short_skips;
        if (len - start < MIN_SKIP_LEN) {
          breaks = T_SPECIAL;
          continue;
        }
        if (ink_dfa_pause(shorts) == INK_DFA_MAX_PAUSE) {
          pause_skips(start, shorts, len, &breaks, &resume_at, &stop_at);
          if (pos < resume_at) {
            continue;
          }
          breaks = T_SPECIAL | T_ALONE;
          resume_at = SIZE_MAX;
        }
      }
      uint32_t reached = x->state->interrupt.reached;
      size_t next = skip(prog, x, pos);
      if (
        x->back != NULL && next != SIZE_MAX && may_read_back(x, next) &&
        (err = read_back_from_needle(prog, x, &next)) != NK_SUCCESS
      ) {
        return err;
      }
      if (next == SIZE_MAX) {
        return x->cursor->err;
      }
      if (x->state->interrupt.reached != reached) {
        if (stateless) {
          initial_read(d, initials_of(d, nfa_of(d)->search_start), c, false, &cur, fits);
        } else {
          uint32_t special_ctx = d->class_bits[c != UNKNOWN ? c : class_before(d, x, pos)] & d->key_mask;
          err = initial(d, x, pos - start, special_ctx, nfa_of(d)->search_start, &cur, fits);
        }
        if (err != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
      }
      if (pausing) {
        size_t last = shorts;
        shorts = ink_dfa_short_skips(shorts, next - pos);
        if (shorts != last && (shorts == 0 || shorts >= INK_DFA_SHORT_SKIPS_TO_PAUSE)) {
          x->state->dfa_short_skips = (uint8_t)(shorts < UINT8_MAX ? shorts : UINT8_MAX);
          pause_skips(next, shorts, len, &breaks, &resume_at, &stop_at);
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
            cols = bytes ? byte_cols(d) : NULL;
            d->start_ctx = ctx;
            d->start_row = cur;
          }
          cur = d->start_row;
        }
      }
    } else if (mode == LOOP_CHARS && clen >= 2 && pos < stop && str[pos] >= 0x80 && x->s == NK_SCHEME_UTF_8) {
      if (give_up_on_overread && give_up_at < stop) {
        stop = give_up_at;
      }
      uint32_t row = cur;
      size_t range = x->range;
      while (pos < stop) {
        uint32_t code;
        size_t n;
        uint8_t b0 = str[pos];
        if (pos + 1 < stop && b0 >= 0xC2 && b0 <= 0xDF && (str[pos + 1] & 0xC0) == 0x80) {
          code = (uint32_t)(b0 & 0x1F) << 6 | (uint32_t)(str[pos + 1] & 0x3F);
          n = 2;
        } else if (
          pos + 2 < stop && (b0 & 0xF0) == 0xE0 && (str[pos + 1] & 0xC0) == 0x80 && (str[pos + 2] & 0xC0) == 0x80 &&
          (b0 != 0xE0 || str[pos + 1] >= 0xA0) && (b0 != 0xED || str[pos + 1] <= 0x9F)
        ) {
          code = (uint32_t)(b0 & 0x0F) << 12 | (uint32_t)(str[pos + 1] & 0x3F) << 6 | (uint32_t)(str[pos + 2] & 0x3F);
          n = 3;
        } else if (
          pos + 3 < stop && b0 >= 0xF0 && b0 <= 0xF4 && (str[pos + 1] & 0xC0) == 0x80 &&
          (str[pos + 2] & 0xC0) == 0x80 && (str[pos + 3] & 0xC0) == 0x80 && (b0 != 0xF0 || str[pos + 1] >= 0x90) &&
          (b0 != 0xF4 || str[pos + 1] <= 0x8F)
        ) {
          code = (uint32_t)(b0 & 0x07) << 18 | (uint32_t)(str[pos + 1] & 0x3F) << 12 |
                 (uint32_t)(str[pos + 2] & 0x3F) << 6 | (uint32_t)(str[pos + 3] & 0x3F);
          n = 4;
        } else {
          break;
        }
        uint32_t u = trans[row + ink_class_of_code(prog, code, &range)];
        if ((u & (breaks | T_MATCHED)) != 0) {
          if ((u & breaks) != 0 && (u & ~flags) == DEAD) {
            *end = (u & T_MATCHED) != 0 ? pos : *end;
            x->range = range;
            return NK_SUCCESS;
          }
          if ((u & breaks) != 0) {
            break;
          }
          *end = pos;
          if (first) {
            x->range = range;
            return NK_SUCCESS;
          }
          if (give_up_on_overread) {
            give_up_at = (d->states[u >> d->shift].ctx & CTX_UNBOUNDED_BEFORE_MATCH) != 0
                           ? pos + n + OVERREAD_FACTOR * (pos - start + 1)
                           : SIZE_MAX;
            stop = fast_end < stop_at ? fast_end : stop_at;
            if (give_up_at < stop) {
              stop = give_up_at;
            }
          }
        }
        row = u & ~flags;
        pos += n;
      }
      cur = row;
      x->range = range;
    }
  }
}

NARAKU_INLINE nk_error_t
forward_reading(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, false, LOOP_CHARS);
}

static DFA_NOINLINE nk_error_t
forward_pausing(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, true, LOOP_CHARS);
}

NARAKU_INLINE nk_error_t
forward_reading_watching(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, false, LOOP_WATCH);
}

static DFA_NOINLINE nk_error_t
forward_pausing_watching(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, true, LOOP_WATCH);
}

static DFA_NOINLINE nk_error_t
forward_reading_bytes(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, false, LOOP_BYTES);
}

static DFA_NOINLINE nk_error_t
forward_pausing_bytes(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, false, false, true, LOOP_BYTES);
}

static nk_error_t
forward_giving_up_reading(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, false, LOOP_CHARS);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_pausing(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, true, LOOP_CHARS);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_reading_watching(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, false, LOOP_WATCH);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_pausing_watching(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, true, LOOP_WATCH);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_reading_bytes(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, false, LOOP_BYTES);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_pausing_bytes(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, false, true, true, LOOP_BYTES);
}

typedef nk_error_t forward_loop_t(ink_dfa_t*, search_t*, size_t, uint32_t, bool, size_t*, bool*);

static forward_loop_t* const FORWARD_LOOPS[] = {
  forward_pausing_watching,
  forward_reading_bytes,
  forward_pausing_bytes,
};

#define PAUSING_CHARS (LOOP_CHARS << 1 | 1)

NARAKU_INLINE nk_error_t
forward(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  uint8_t loops = d->loops;
  if (loops == PAUSING_CHARS) {
    return forward_pausing(d, x, start, root, first, end, fits);
  }
  if (loops < PAUSING_CHARS) {
    return forward_reading(d, x, start, root, first, end, fits);
  }
  if (loops == LOOP_WATCH << 1) {
    return forward_reading_watching(d, x, start, root, first, end, fits);
  }
  return FORWARD_LOOPS[loops - (LOOP_WATCH << 1 | 1)](d, x, start, root, first, end, fits);
}

#undef PAUSING_CHARS

static nk_error_t
forward_stateless(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, bool first, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, first, end, fits, true, false, false, LOOP_CHARS);
}

static DFA_NOINLINE nk_error_t
forward_giving_up_stateless(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  return forward_by(d, x, start, root, false, end, fits, true, true, false, LOOP_CHARS);
}

typedef nk_error_t forward_giving_up_loop_t(ink_dfa_t*, search_t*, size_t, uint32_t, size_t*, bool*);

static forward_giving_up_loop_t* const FORWARD_GIVING_UP_LOOPS[] = {
  forward_giving_up_reading,
  forward_giving_up_pausing,
  forward_giving_up_reading_watching,
  forward_giving_up_pausing_watching,
  forward_giving_up_reading_bytes,
  forward_giving_up_pausing_bytes,
};

static nk_error_t
forward_giving_up_on_overread(ink_dfa_t* d, search_t* x, size_t start, uint32_t root, size_t* end, bool* fits) {
  if (d->frozen) {
    return forward_giving_up_stateless(d, x, start, root, end, fits);
  }
  return FORWARD_GIVING_UP_LOOPS[d->loops](d, x, start, root, end, fits);
}

// GCC does not see that `clen` is set wherever it is read, after a character before `pos`.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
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
  bool stateless,
  bool all,
  size_t* low,
  bool* died,
  int mode
) {
  bool bytes = mode == LOOP_BYTES;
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
    err = all ? all_initial(d, x, 0, ctx, &cur, fits) : initial(d, x, 0, ctx, root, &cur, fits);
  }
  if (err != NK_SUCCESS || !*fits) {
    return err;
  }
  const uint32_t* trans = d->trans;
  const uint16_t* ascii_classes = prog->ascii_classes;
  const uint16_t* cols = bytes ? byte_cols(d) : NULL;
  size_t pos = end;
  *begin = SIZE_MAX;
  size_t interrupt_at = pos - start > INK_INTERRUPT_POINT_DFA_BYTES ? pos - INK_INTERRUPT_POINT_DFA_BYTES : 0;
  for (;;) {
    if (pos < interrupt_at) {
      err = stateless ? ink_interrupt_point(&x->state->interrupt) : interrupt(d, x, end - pos, &cur, fits);
      if (err != NK_SUCCESS || !*fits) {
        return err;
      }
      if (
        bytes && d->utf_8 != NULL && len - pos >= LONG_WINDOW && mostly_long(str + pos, LONG_WINDOW) &&
        ((err = read_utf_8_by(d, x, NULL, &cur, fits)) != NK_SUCCESS || !*fits)
      ) {
        return err;
      }
      trans = d->trans;
      cols = bytes ? byte_cols(d) : NULL;
      interrupt_at = pos - start > INK_INTERRUPT_POINT_DFA_BYTES ? pos - INK_INTERRUPT_POINT_DFA_BYTES : 0;
    }
    // An ASCII byte is a character of its own (the scheme is
    // self-synchronizing), but the last one may be the newline that ends the
    // string.
    // The transition by the character whose first byte the loop stopped at,
    // and where the character begins.
    uint32_t done = UNKNOWN;
    size_t done_head = 0;
    if (x->ascii) {
      size_t stop = start > interrupt_at ? start : interrupt_at;
      if (cols != NULL) {
        uint32_t t = UNKNOWN;
        while (pos > stop && pos < len) {
          t = trans[(size_t)cur + cols[str[pos - 1]]];
          if ((t & T_SPECIAL) != 0) {
            break;
          }
          if ((t & T_MATCHED) != 0) {
            size_t after = pos - 1 + (size_t)nk_scheme_utf_8_width[str[pos - 1]];
            if (after <= limit) {
              *begin = after;
              if (first) {
                return NK_SUCCESS;
              }
            }
          }
          cur = t & ~T_MATCHED;
          pos--;
        }
        // The slow path reads the character that the loop stopped in.
        if (pos < len && str[pos] >= 0x80 && is_partial(d, cur)) {
          if (pos > stop && t != UNKNOWN) {
            done = t;
            done_head = pos - 1;
          }
          pos += d->states[cur >> d->shift].len - 1;
          cur = partial_parent(d, cur);
        }
      } else {
        while (pos > stop && pos < len && str[pos - 1] < 0x80) {
          uint32_t t = trans[(size_t)cur + ascii_classes[str[pos - 1]]];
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
    }
    uint32_t c = prog->alphabet.end;
    size_t head = done_head;
    uint32_t t = done;
    if (done == UNKNOWN) {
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
      if (
        mode == LOOP_WATCH && pos > 0 && clen > 1 && d->may_read_bytes && c != prog->alphabet.invalid &&
        head + clen == pos && multibytes_close(d, head)
      ) {
        if ((err = read_utf_8_by_bytes(d, x, &cur, fits)) != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
      }
      t = trans[cur + c];
      if (t == UNKNOWN) {
        if (stateless) {
          *fits = false;
          return NK_SUCCESS;
        }
        if ((err = transition(d, x, end - pos, &cur, c, &t, fits)) != NK_SUCCESS || !*fits) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
      }
      if (cols != NULL && pos > 0 && clen > 1 && c != prog->alphabet.invalid && head + clen == pos) {
        bool made;
        if ((err = fill_backward(d, cur, str + head, clen, t, &made)) != NK_SUCCESS) {
          return err;
        }
        if (
          !made && ((err = read_utf_8_by(d, x, NULL, &cur, fits)) != NK_SUCCESS || !*fits ||
                    (err = transition(d, x, end - pos, &cur, c, &t, fits)) != NK_SUCCESS || !*fits)
        ) {
          return err;
        }
        trans = d->trans;
        cols = bytes ? byte_cols(d) : NULL;
      }
    }
    if ((t & T_MATCHED) != 0 && pos <= limit) {
      *begin = pos;
    }
    cur = t & ~(T_MATCHED | T_SPECIAL);
    if (cur == DEAD || pos == start || (first && *begin != SIZE_MAX)) {
      if (low != NULL) {
        *low = pos;
        *died = cur == DEAD;
      }
      return NK_SUCCESS;
    }
    pos = head;
  }
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

NARAKU_INLINE nk_error_t backward(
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
  return backward_by(d, x, start, end, root, first, limit, begin, fits, false, false, NULL, NULL, LOOP_CHARS);
}

NARAKU_INLINE nk_error_t backward_watching(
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
  return backward_by(d, x, start, end, root, first, limit, begin, fits, false, false, NULL, NULL, LOOP_WATCH);
}

static DFA_NOINLINE nk_error_t backward_bytes(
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
  return backward_by(d, x, start, end, root, first, limit, begin, fits, false, false, NULL, NULL, LOOP_BYTES);
}

NARAKU_INLINE nk_error_t backward_as_it_reads(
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
  if (d->loops < LOOP_WATCH << 1) {
    return backward(d, x, start, end, root, first, limit, begin, fits);
  }
  return d->loops < LOOP_BYTES << 1 ? backward_watching(d, x, start, end, root, first, limit, begin, fits)
                                    : backward_bytes(d, x, start, end, root, first, limit, begin, fits);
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
  return backward_by(d, x, start, end, root, first, limit, begin, fits, true, false, NULL, NULL, LOOP_CHARS);
}

// The needle to read back from for `next`, or `SIZE_MAX` with `*out` set.
static size_t needle_to_read_back(const ink_program_body_t* prog, search_t* x, size_t next, size_t* out) {
  ink_prefilter_cursor_t* cur = x->cursor;
  *out = next;
  uint32_t min = prog->prefilter.min_distance;
  if (min > x->len - next) {
    return SIZE_MAX;
  }
  size_t needle = ink_needle_after(prog, cur, x->str, x->len, next + min);
  if (needle == SIZE_MAX) {
    *out = SIZE_MAX;
    return SIZE_MAX;
  }
  back_t* back = x->back;
  if (needle == back->needle) {
    if (next <= back->first && (back->died || next >= back->low)) {
      *out = back->first > cur->last ? SIZE_MAX : back->first;
    }
    return SIZE_MAX;
  }
  if (needle - next < MIN_BACK_GAP || (back->needle != SIZE_MAX && needle < back->needle)) {
    return SIZE_MAX;
  }
  return needle;
}

static nk_error_t read_back(
  const ink_program_body_t* prog,
  ink_dfa_t* rev,
  search_t* x,
  size_t floor,
  size_t from,
  bool all,
  size_t* first,
  size_t* low,
  bool* died,
  bool* fits
) {
  search_t rx = *x;
  bool usable;
  nk_error_t err = begin_search(rev, &rx, prog, true, &usable);
  *fits = usable;
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  uint32_t root = prog->reverse_nfa.start;
  switch (rev->loops >> 1) {
    case LOOP_BYTES:
      err = backward_by(rev, &rx, floor, from, root, false, SIZE_MAX, first, fits, false, all, low, died, LOOP_BYTES);
      break;
    case LOOP_WATCH:
      err = backward_by(rev, &rx, floor, from, root, false, SIZE_MAX, first, fits, false, all, low, died, LOOP_WATCH);
      break;
    default:
      err = backward_by(rev, &rx, floor, from, root, false, SIZE_MAX, first, fits, false, all, low, died, LOOP_CHARS);
      break;
  }
  x->states_left = rx.states_left;
  return err;
}

// A read back stops at the needle of the one before it, so that they read each
// byte at most once.
static nk_error_t before_needle(const ink_program_body_t* prog, search_t* x, size_t next, size_t needle, size_t* out) {
  *out = next;
  back_t* back = x->back;
  size_t floor = back->needle != SIZE_MAX && back->needle > next ? back->needle : next;
  size_t first;
  size_t low;
  bool died;
  bool fits;
  nk_error_t err = read_back(prog, back->dfa, x, floor, needle, true, &first, &low, &died, &fits);
  if (err != NK_SUCCESS || !fits) {
    x->back = NULL;
    return err;
  }
  back->needle = needle;
  back->first = first == SIZE_MAX ? needle : first;
  back->low = died ? low : floor;
  back->died = died;
  if (died || floor == next) {
    *out = back->first > x->cursor->last ? SIZE_MAX : back->first;
  }
  return NK_SUCCESS;
}

// `*next` is where the prefilter let the search try first.
static DFA_NOINLINE nk_error_t read_back_from_needle(const ink_program_body_t* prog, search_t* x, size_t* next) {
  size_t tried = *next;
  size_t needle = needle_to_read_back(prog, x, tried, next);
  return needle == SIZE_MAX ? NK_SUCCESS : before_needle(prog, x, tried, needle, next);
}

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
) {
  *result = INK_DFA_GAVE_UP;
  ink_dfa_t* rev = &cache->dfas[INK_DFA_REVERSE];
  if (rev->frozen) {
    return NK_SUCCESS;
  }
  search_t x;
  begin_reading(&x, str, len, prog->enc->scheme, prog->scheme_flags, state, SIZE_MAX, NULL);
  size_t first;
  size_t low;
  bool died;
  bool fits;
  nk_error_t err = read_back(prog, rev, &x, start, len, false, &first, &low, &died, &fits);
  if (err == NK_SUCCESS && fits) {
    *begin = first;
    *result = first == SIZE_MAX || first > last_start ? INK_DFA_NO_MATCH : INK_DFA_MATCH;
  }
  return err;
}

// Whether `pos` after `start` begins a character that the characters read
// forward from `start` end at; `*fits` is false where the bytes before it do
// not tell.
static bool begins_char(search_t* x, const ink_program_body_t* prog, size_t start, size_t pos, bool* fits) {
  *fits = true;
  if (pos == start || (x->ascii && x->str[pos - 1] < 0x80)) {
    return true;
  }
  size_t head = nk_scheme_char_head_inline(x->s, x->str, x->len, pos - 1);
  size_t clen;
  (void)class_at(prog, x, head, &clen);
  *fits = head >= start && head + clen >= pos;
  return head + clen == pos;
}

// `*begin` is where the leftmost match, which ends at `end`, begins, found
// without the reverse NFA.
static DFA_NOINLINE nk_error_t begin_by_tries(
  ink_dfa_t* d,
  search_t* x,
  const ink_program_body_t* prog,
  size_t start,
  size_t end,
  size_t* begin,
  ink_dfa_result_t* result
) {
  const ink_prefilter_t* pf = &prog->prefilter;
  size_t from = end - start > pf->max_reach ? end - pf->max_reach : start;
  size_t to = end - start > pf->min_len ? end - pf->min_len : start;
  x->last_start = SIZE_MAX;
  for (size_t pos = from; pos <= to; pos++) {
    bool fits;
    if (!begins_char(x, prog, start, pos, &fits)) {
      if (!fits) {
        return NK_SUCCESS;
      }
      continue;
    }
    size_t found;
    nk_error_t err = d->frozen ? forward_stateless(d, x, pos, prog->nfa.start, true, &found, &fits)
                               : forward(d, x, pos, prog->nfa.start, true, &found, &fits);
    if (err != NK_SUCCESS || !fits) {
      return err;
    }
    if (found != SIZE_MAX) {
      *begin = pos;
      *result = INK_DFA_MATCH;
      return NK_SUCCESS;
    }
  }
  return NK_SUCCESS;
}

NARAKU_INLINE nk_error_t search_by_dfa(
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
  ink_dfa_result_t* result,
  bool reads_back
) {
  *result = INK_DFA_GAVE_UP;
  search_t x;
  begin_reading(&x, str, len, prog->enc->scheme, prog->scheme_flags, state, end_of_previous_match, cursor);
  nk_error_t err = NK_SUCCESS;
  back_t back;
  if (reads_back && !cache->dfas[INK_DFA_REVERSE].frozen) {
    back.dfa = &cache->dfas[INK_DFA_REVERSE];
    back.needle = SIZE_MAX;
    x.back = &back;
    if (may_read_back(&x, start)) {
      err = read_back_from_needle(prog, &x, &start);
      err = err == NK_SUCCESS && start == SIZE_MAX ? cursor->err : err;
      if (err != NK_SUCCESS || start == SIZE_MAX) {
        *result = err == NK_SUCCESS ? INK_DFA_NO_MATCH : INK_DFA_GAVE_UP;
        return err;
      }
    }
  }
  if (begin_only && !exists && (anchored || !state->dfa_no_match_at_first)) {
    *begin = start;
    *end = SIZE_MAX;
    *result = INK_DFA_MATCH;
    return NK_SUCCESS;
  }
  ink_dfa_t* fwd = &cache->dfas[INK_DFA_FORWARD];
  bool usable;
  err = begin_search(fwd, &x, prog, false, &usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  give_up_on_overread = give_up_on_overread && !exists && prog->nfa_unbounded_before_match;
  bool fits;
  uint32_t root = anchored ? prog->nfa.start : prog->nfa.search_start;
  size_t search_last_start = !anchored && last_start < len ? last_start : SIZE_MAX;
  bool searched = false;
  // A match at the first position is the leftmost one, and is found without
  // the backward search. Once none is there, the first positions are no
  // longer tried, so that a search does not read the string twice each time.
  if (!anchored && !exists && !state->dfa_no_match_at_first) {
    if (give_up_on_overread) {
      err = forward_giving_up_on_overread(fwd, &x, start, prog->nfa.start, end, &fits);
    } else if (fwd->frozen) {
      err = forward_stateless(fwd, &x, start, prog->nfa.start, false, end, &fits);
    } else {
      x.along_root = root;
      x.along_last_start = search_last_start;
      err = forward(fwd, &x, start, prog->nfa.start, false, end, &fits);
      searched = x.along_root == UNKNOWN;
      x.along_root = UNKNOWN;
    }
    if (err != NK_SUCCESS || x.overread) {
      return err;
    }
    if (!searched && fits && *end != SIZE_MAX) {
      *begin = start;
      *result = INK_DFA_MATCH;
      return NK_SUCCESS;
    }
    state->dfa_no_match_at_first = true;
  }
  if (!searched) {
    x.last_start = search_last_start;
    if (give_up_on_overread) {
      err = forward_giving_up_on_overread(fwd, &x, start, root, end, &fits);
    } else {
      err = fwd->frozen ? forward_stateless(fwd, &x, start, root, exists, end, &fits)
                        : forward(fwd, &x, start, root, exists, end, &fits);
    }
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
  if (prog->reverse_nfa.num_states == 0) {
    return begin_by_tries(fwd, &x, prog, start, *end, begin, result);
  }
  ink_dfa_t* rev = &cache->dfas[INK_DFA_REVERSE];
  if ((err = begin_search(rev, &x, prog, true, &usable)) != NK_SUCCESS || !usable) {
    return err;
  }
  uint32_t rev_root = prog->reverse_nfa.start;
  err = rev->frozen ? backward_stateless(rev, &x, start, *end, rev_root, false, SIZE_MAX, begin, &fits)
                    : backward_as_it_reads(rev, &x, start, *end, rev_root, false, SIZE_MAX, begin, &fits);
  if (err != NK_SUCCESS || !fits || *begin == SIZE_MAX) {
    return err;
  }
  *result = INK_DFA_MATCH;
  return NK_SUCCESS;
}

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
) {
  return search_by_dfa(
    prog,
    cache,
    state,
    cursor,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    anchored,
    exists,
    give_up_on_overread,
    begin_only,
    begin,
    end,
    result,
    false
  );
}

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
) {
  return search_by_dfa(
    prog,
    cache,
    state,
    cursor,
    str,
    len,
    start,
    last_start,
    end_of_previous_match,
    anchored,
    exists,
    give_up_on_overread,
    begin_only,
    begin,
    end,
    result,
    true
  );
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
  ink_prefilter_cursor_t cursor = {.interrupt = &state->interrupt, .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES};
  search_t x;
  begin_reading(&x, str, len, s, flags, state, SIZE_MAX, &cursor);
  bool usable;
  nk_error_t err = begin_search(dfa, &x, prog, reverse, &usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  bool fits;
  if (reverse) {
    err = dfa->frozen ? backward_stateless(dfa, &x, bound, pos, root, true, limit, found, &fits)
                      : backward_as_it_reads(dfa, &x, bound, pos, root, true, limit, found, &fits);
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
  bool at_end_of_previous_match,
  bool* fits
) {
  ink_match_state_t state = {.stack_limit = SIZE_MAX};
  search_t x;
  begin_reading(&x, NULL, 0, prog->enc->scheme, prog->scheme_flags, &state, SIZE_MAX, NULL);
  x.states_left = SIZE_MAX;
  x.completing = true;
  // A completed DFA reads by the characters.
  if (d->utf_8 != NULL) {
    reset(d);
  }
  bool usable;
  nk_error_t err = begin_search(d, &x, prog, reverse, &usable);
  *fits = usable || (d->prog == prog && !d->usable);
  if (err != NK_SUCCESS || !usable) {
    return err;
  }
  uint32_t ctx_bits = d->key_mask;
  uint32_t matching = at_end_of_previous_match ? CTX_END_PREVIOUS_MATCH & ctx_bits : 0;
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
  ink_dfa_scratch_free(&state.dfa_scratch);
  if (err != NK_SUCCESS || !*fits) {
    size_t held = held_bytes(d);
    free_states(d);
    d->bytes -= held;
  }
  return err;
}
