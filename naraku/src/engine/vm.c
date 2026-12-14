// The virtual machine of the matching: a backtracking machine. The trail logs
// the value before each change of the registers, so that coming back to a
// choice restores them. Each depth of the calls has a frame of registers.

#include <naraku/internal/allocator.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/memo.h>
#include <naraku/internal/engine/prefilter.h>
#include <naraku/internal/engine/read.h>
#include <naraku/internal/engine/state.h>
#include <naraku/scheme.h>

#include <naraku/internal/engine/insns.h>

#include <string.h>

// 1 makes the searches `ink_vm_find_at` and `ink_vm_find`, which set only the whole match.
#ifndef INK_SEARCH_WHOLE_MATCH_ONLY
#define INK_SEARCH_WHOLE_MATCH_ONLY 0
#endif

#if !INK_SEARCH_WHOLE_MATCH_ONLY

#if (defined(__GNUC__) || defined(__clang__)) && !defined(NARAKU_VM_SWITCH)
#define VM_THREADED 1
// The addresses of the labels are an extension of GCC and Clang.
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wgnu-label-as-value"
#endif
#pragma GCC diagnostic ignored "-Wpedantic"
#else
#define VM_THREADED 0
#endif

// ============================================================================
//
// The registers
//
// ============================================================================

enum {
  SHORTEST_BEGAN,
  SHORTEST_FROM,
  // The nearest end of a match of X (`NK_UNSET` for none).
  SHORTEST_NEAREST,
  SHORTEST_HEIGHT,
  SHORTEST_REGS
};

bool ink_reg_layout(const ink_program_body_t* prog, ink_reg_layout_t* layout) {
  size_t groups = prog->num_captures + 1;
  size_t reps = prog->num_repeats;
  if (
    groups == 0 || groups > SIZE_MAX / 32 || reps > SIZE_MAX / 32 || prog->num_atomics > SIZE_MAX / 32 ||
    prog->num_looks > SIZE_MAX / 32 || prog->num_shortest_matches > SIZE_MAX / 32
  ) {
    return false;
  }
  layout->caps = 0;
  layout->marks = 2 * groups;
  layout->virt = layout->marks + groups;
  layout->run = layout->virt + 2 * groups;
  layout->frames = layout->run + 2;
  layout->ret = 0;
  layout->starts = 1;
  layout->counts = layout->starts + groups;
  layout->loop_pos = layout->counts + reps;
  layout->loop_trail = layout->loop_pos + reps;
  layout->atomics = layout->loop_trail + reps;
  layout->looks = layout->atomics + 2 * prog->num_atomics;
  layout->shortest_matches = layout->looks + 3 * prog->num_looks;
  layout->levels = layout->shortest_matches + SHORTEST_REGS * prog->num_shortest_matches;
  layout->frame_size = layout->levels + 2 * groups;
  layout->total = layout->frames + layout->frame_size;
  return layout->total <= SIZE_MAX / sizeof(size_t);
}

#define SMALL_REGS 8

static void init_few_regs(const ink_program_body_t* prog, const ink_reg_layout_t* layout, size_t* frame) {
  for (size_t i = 0; i <= prog->num_captures; i++) {
    frame[layout->starts + i] = NK_UNSET;
  }
  for (size_t i = 0; i < prog->num_repeats; i++) {
    frame[layout->counts + i] = 0;
    frame[layout->loop_pos + i] = NK_UNSET;
    frame[layout->loop_trail + i] = 0;
  }
  if (prog->has_levels) {
    for (size_t i = 0; i < 2 * (prog->num_captures + 1); i++) {
      frame[layout->levels + i] = NK_UNSET;
    }
  }
}

static void init_many_regs(const ink_program_body_t* prog, const ink_reg_layout_t* layout, size_t* frame) {
  size_t groups = prog->num_captures + 1;
  size_t reps = prog->num_repeats;
  size_t* starts = frame + layout->starts;
  for (size_t i = 0; i < groups; i++) {
    starts[i] = NK_UNSET;
  }
  size_t* counts = frame + layout->counts;
  size_t* loop_pos = frame + layout->loop_pos;
  size_t* loop_trail = frame + layout->loop_trail;
  for (size_t i = 0; i < reps; i++) {
    counts[i] = 0;
    loop_pos[i] = NK_UNSET;
    loop_trail[i] = 0;
  }
  if (prog->has_levels) {
    size_t* levels = frame + layout->levels;
    for (size_t i = 0; i < 2 * groups; i++) {
      levels[i] = NK_UNSET;
    }
  }
}

// The beginnings are unset so that the keys of the memo table tell them from
// those entered at a position; the heights are above the bottom choice so that
// no atomic group or lookaround takes it away. The levels are read only by the
// instructions that `has_levels` tells of.
static void init_frame(const ink_program_body_t* prog, const ink_reg_layout_t* layout, size_t* frame) {
  frame[layout->ret] = 0;
  if (prog->num_captures + prog->num_repeats <= SMALL_REGS) {
    init_few_regs(prog, layout, frame);
  } else {
    init_many_regs(prog, layout, frame);
  }
  for (size_t i = 0; i < prog->num_atomics; i++) {
    frame[layout->atomics + 2 * i] = 1;
    frame[layout->atomics + 2 * i + 1] = 0;
  }
  for (size_t i = 0; i < prog->num_looks; i++) {
    frame[layout->looks + 3 * i] = 1;
    frame[layout->looks + 3 * i + 1] = 0;
    frame[layout->looks + 3 * i + 2] = 0;
  }
  for (size_t i = 0; i < prog->num_shortest_matches; i++) {
    size_t* regs = frame + layout->shortest_matches + SHORTEST_REGS * i;
    regs[SHORTEST_BEGAN] = 0;
    regs[SHORTEST_FROM] = 0;
    regs[SHORTEST_NEAREST] = NK_UNSET;
    regs[SHORTEST_HEIGHT] = 1;
  }
}

// ============================================================================
//
// Characters
//
// ============================================================================

static inline size_t fold_code(const nk_encoding_t* enc, const ink_fold_t* fold, uint32_t c, uint32_t* out) {
  if (c < 0x80 && fold->ascii[c] != INK_FOLD_MULTI) {
    out[0] = fold->ascii[c];
    return 1;
  }
  size_t n = nk_encoding_fold(enc, fold->mode, fold->case_fold, c, out);
  if (n == 0) {
    // Not for the case foldings of a program, which the verifier checks.
    out[0] = c;
    n = 1;
  }
  return n;
}

static inline bool codes_equal(const uint32_t* a, const uint32_t* b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (a[i] != b[i]) {
      return false;
    }
  }
  return true;
}

static inline bool codes_reversed(const uint32_t* a, const uint32_t* b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    if (a[i] != b[n - 1 - i]) {
      return false;
    }
  }
  return true;
}

static nk_error_t
grapheme_cache(ink_match_state_t* st, nk_charset_mode_t m, size_t len, bool* ready, nk_grapheme_cache_t** out) {
  if (ready[m]) {
    *out = &st->extra->graphemes[m];
    return NK_SUCCESS;
  }
  nk_error_t err = ink_match_state_graphemes(st, m, len, out);
  ready[m] = err == NK_SUCCESS;
  return err;
}

// ============================================================================
//
// Back references
//
// ============================================================================

// The bytes that a failed comparison of `a` and `b` read: up to the end of the
// block of 64 bytes where they differ.
static size_t ref_compared(const uint8_t* a, const uint8_t* b, size_t m) {
  size_t done = 0;
  while (m - done > 64 && memcmp(a + done, b + done, 64) == 0) {
    done += 64;
  }
  return m - done > 64 ? done + 64 : m;
}

// `*read` is the bytes compared. A group that ends before it begins is read as
// a long string, which is not there.
static inline bool read_ref(const uint8_t* str, size_t len, size_t begin, size_t end, size_t* pos, size_t* read) {
  size_t m = end - begin;
  if (len - *pos < m) {
    *read = 0;
    return false;
  }
  if (memcmp(str + *pos, str + begin, m) != 0) {
    *read = ref_compared(str + *pos, str + begin, m);
    return false;
  }
  *read = m;
  *pos += m;
  return true;
}

// The string read backward begins at a boundary of the characters.
static inline bool read_ref_back(
  nk_scheme_t s,
  bool back_bytes_aligned,
  const uint8_t* str,
  size_t len,
  size_t begin,
  size_t end,
  size_t* pos,
  size_t* read
) {
  size_t m = end - begin;
  if (*pos < m) {
    *read = 0;
    return false;
  }
  if (memcmp(str + *pos - m, str + begin, m) != 0) {
    *read = ref_compared(str + *pos - m, str + begin, m);
    return false;
  }
  *read = m;
  if (m != 0 && !back_bytes_aligned && nk_scheme_char_head_inline(s, str, len, *pos - m) != *pos - m) {
    return false;
  }
  *pos -= m;
  return true;
}

// `want` keeps the codes of the group not yet compared: fewer than those of a
// character read, with those of one more of the group.
static inline bool read_ref_fold(
  const nk_encoding_t* enc,
  const ink_fold_t* fold,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t at,
  size_t end,
  size_t* pos,
  size_t* read
) {
  size_t p = *pos;
  uint32_t want[2 * NK_MAX_FOLD_LEN];
  size_t wn = 0;
  while (wn > 0 || at < end) {
    *read = p - *pos;
    if (p >= len) {
      return false;
    }
    size_t clen;
    uint32_t got[NK_MAX_FOLD_LEN];
    size_t gn = fold_code(enc, fold, ink_read_char(s, ascii, str, len, p, &clen), got);
    while (wn < gn && at < end) {
      size_t glen;
      wn += fold_code(enc, fold, ink_read_char(s, ascii, str, len, at, &glen), want + wn);
      at += glen;
    }
    if (wn < gn || !codes_equal(want, got, gn)) {
      return false;
    }
    wn -= gn;
    memmove(want, want + gn, wn * sizeof(uint32_t));
    p += clen;
  }
  *read = p - *pos;
  *pos = p;
  return true;
}

// `want` is in the reverse order.
static inline bool read_ref_fold_back(
  const nk_encoding_t* enc,
  const ink_fold_t* fold,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t begin,
  size_t at,
  size_t* pos,
  size_t* read
) {
  size_t p = *pos;
  uint32_t want[2 * NK_MAX_FOLD_LEN];
  size_t wn = 0;
  while (wn > 0 || at > begin) {
    *read = *pos - p;
    if (p == 0) {
      return false;
    }
    size_t head;
    uint32_t got[NK_MAX_FOLD_LEN];
    size_t gn = fold_code(enc, fold, ink_char_before_at(s, ascii, str, len, p, &head), got);
    while (wn < gn && at > begin) {
      size_t ghead;
      uint32_t folded[NK_MAX_FOLD_LEN];
      size_t fn = fold_code(enc, fold, ink_char_before_at(s, ascii, str, len, at, &ghead), folded);
      for (size_t i = 0; i < fn; i++) {
        want[wn + i] = folded[fn - 1 - i];
      }
      wn += fn;
      at = ghead;
    }
    if (wn < gn || !codes_reversed(want, got, gn)) {
      return false;
    }
    wn -= gn;
    memmove(want, want + gn, wn * sizeof(uint32_t));
    p = head;
  }
  *read = *pos - p;
  *pos = p;
  return true;
}

// ============================================================================
//
// The machine
//
// ============================================================================

#endif

typedef enum {
  RUN_MATCH,
  RUN_NO_MATCH,
} run_result_t;

#if !INK_SEARCH_WHOLE_MATCH_ONLY

#if defined(__GNUC__) || defined(__clang__)
#define VM_COLD __attribute__((noinline, cold))
#define VM_NOINLINE __attribute__((noinline))
#else
#define VM_COLD
#define VM_NOINLINE
#endif

// `run` keeps the most used of these in locals, and writes them here when it
// calls out.
typedef struct {
  const ink_program_body_t* prog;
  ink_match_state_t* st;
  ink_program_cache_t* cache;
  const ink_reg_layout_t* layout;
  const nk_encoding_t* enc;
  const uint8_t* str;
  size_t len;
  size_t start;
  size_t end_of_previous_match;
  ink_prefilter_cursor_t* cursor;
  size_t* matched_at;
  run_result_t* result;
  nk_scheme_t s;
  bool ascii;
  // Whether bytes of whole characters that end at a boundary of the characters
  // begin at a boundary too (not so in Shift_JIS).
  bool back_bytes_aligned;
  // Finding a head may then go back to the start of the string, so the heads of
  // a run that RUN_BACK gives back are cached from where the run began.
  bool back_linear;
  bool ascii_self_sync;
  nk_head_cache_t heads;
  size_t heads_from;
  const ink_insn_t* insns;
  const ink_insn_t* pc;
  uint32_t bottom;
  uint32_t run_back;
  size_t pos;
  size_t* regs;
  size_t* caps;
  size_t* fp;
  size_t frame;
  size_t depth;
  // The frames below the depth `frames_ready` have been initialized.
  size_t frames_ready;
  // A new value for each check of an empty iteration.
  size_t mark;
  ink_choice_t* choices;
  size_t choices_cap;
  ink_trail_t* trail;
  size_t trail_cap;
  size_t ctop;
  size_t ttop;
  size_t ticks_left;
  nk_error_t err;
  // With `INK_MEMO_AUTO`, the memo table is used when the visits have counted
  // `memo_countdown` down; it is then 0, so that each visit looks it up.
  bool memo_on;
  bool memo_counting;
  size_t memo_countdown;
  uint32_t visit_memo;
  bool grapheme_ready[2];
  nk_grapheme_cache_t* graphemes;
} vm_t;

typedef enum {
  // On from `pc`.
  VM_NEXT,
  VM_FAIL,
  VM_ERROR,
  // On in the instruction that called out.
  VM_STAY,
} vm_step_t;

#define ARG(NAME, OPERAND) ink_insn_slot(pc, INK_ARG_##NAME##_##OPERAND)
#define REGS(name) (m->regs + m->layout->name)
#define FRAME(name) (fp + m->layout->name)

#define INSN_UNITS(NAME, name, n, units, k0, k1, k2, s0, s1, s2) UNITS_##NAME = units,
enum { INK_INSNS(INSN_UNITS) };
#undef INSN_UNITS
// RUN_BACK goes on after the loop of a run, LOOP_SET or
// LOOP_BEFORE_SHORTEST_MATCH, by the units of either.
typedef char run_back_units_check_t[UNITS_LOOP_SET == UNITS_LOOP_BEFORE_SHORTEST_MATCH ? 1 : -1];

#define AFTER(NAME) ((uint32_t)(pc - insns) + UNITS_##NAME)

static inline vm_step_t go_on(vm_t* m, size_t units) {
  m->pc += units;
  return VM_NEXT;
}

static inline vm_step_t jump(vm_t* m, uint32_t target) {
  m->pc = m->insns + target;
  return VM_NEXT;
}

VM_COLD static vm_step_t grow_choices(vm_t* m) {
  ink_match_state_t* st = m->st;
  m->err = ink_match_state_grow(st, (void**)&st->choices, &st->choices_cap, sizeof(ink_choice_t));
  if (m->err != NK_SUCCESS) {
    return VM_ERROR;
  }
  m->choices = st->choices;
  m->choices_cap = st->choices_cap;
  return VM_STAY;
}

VM_COLD static vm_step_t grow_trail(vm_t* m) {
  ink_match_state_t* st = m->st;
  m->err = ink_match_state_grow(st, (void**)&st->trail, &st->trail_cap, sizeof(ink_trail_t));
  if (m->err != NK_SUCCESS) {
    return VM_ERROR;
  }
  m->trail = st->trail;
  m->trail_cap = st->trail_cap;
  return VM_STAY;
}

VM_COLD static void memo_off(vm_t* m) {
  ink_match_state_t* st = m->st;
  m->memo_on = false;
  ink_memo_stop(st);
  if (st->extra->memo.given_up) {
    m->memo_counting = true;
    m->memo_countdown = st->visits_left;
  } else {
    m->memo_countdown = SIZE_MAX;
  }
}

static bool memo_pays_off(const ink_match_state_t* st) {
  const ink_memo_table_t* memo = &st->extra->memo;
  size_t visits = st->visits - memo->visits_from;
  return visits < INK_MEMO_GIVE_UP_VISITS || memo->hits >= visits / INK_MEMO_GIVE_UP_RATIO;
}

VM_COLD static vm_step_t reach_interrupt_point(vm_t* m) {
  ink_match_state_t* st = m->st;
  if (m->prog->fast_compile) {
    ink_program_add_ticks(st->program, INK_INTERRUPT_POINT_TICKS - st->interrupt.ticks);
  }
  st->interrupt.ticks = 0;
  m->ticks_left = INK_INTERRUPT_POINT_TICKS;
  if ((m->err = ink_interrupt_point(&st->interrupt)) != NK_SUCCESS) {
    return VM_ERROR;
  }
  if (m->memo_on && st->memo.gives_up && !memo_pays_off(st)) {
    ink_memo_give_up(st);
    memo_off(m);
  }
  if (
    m->prog->fast_compile && st->program->full_compile_ops != NULL &&
    ink_program_accumulated_ticks(st->program) > st->match_options->upgrade_ticks
  ) {
    m->err = INK_ERR_UPGRADE_NEEDED;
    return VM_ERROR;
  }
  return VM_STAY;
}

static inline bool push_choice(vm_t* m, uint32_t target, size_t at) {
  if (m->ctop == m->choices_cap && grow_choices(m) == VM_ERROR) {
    return false;
  }
  ink_choice_t* c = &m->choices[m->ctop++];
  c->pc = target;
  c->pos = at;
  c->trail = m->ttop;
  return true;
}

static inline bool push_trail(vm_t* m, ink_trail_kind_t kind, uint32_t index, size_t a, size_t b, size_t c) {
  if (m->ttop == m->trail_cap && grow_trail(m) == VM_ERROR) {
    return false;
  }
  ink_trail_t* e = &m->trail[m->ttop++];
  e->kind = (uint32_t)kind;
  e->index = index;
  e->a = a;
  e->b = b;
  e->c = c;
  return true;
}

static inline bool tick(vm_t* m) {
  return --m->ticks_left != 0 || reach_interrupt_point(m) != VM_ERROR;
}

static inline vm_step_t tick_by(vm_t* m, size_t n) {
  while (n >= m->ticks_left) {
    n -= m->ticks_left;
    if (reach_interrupt_point(m) == VM_ERROR) {
      return VM_ERROR;
    }
  }
  m->ticks_left -= n;
  return VM_STAY;
}

// If so, the keys of the location wait for no choice.
static bool memo_failure_only(const ink_program_body_t* prog, uint32_t m) {
  uint32_t atomics;
  ink_memo_atomics(prog, m, 0, &atomics);
  return atomics == 0 && prog->memo_locations[m].look_end == INK_NO_MEMO && prog->memo_location_groups[m] == 0;
}

// Unless the key was reached before, the instruction runs again without a visit.
VM_COLD static vm_step_t memo_visit(vm_t* m) {
  ink_match_state_t* st = m->st;
  const ink_program_body_t* prog = m->prog;
  if (prog->fast_compile) {
    m->err = INK_ERR_UPGRADE_NEEDED;
    return VM_ERROR;
  }
  if (!m->memo_on) {
    if (st->extra != NULL && st->extra->memo.given_up && !ink_memo_retry(st)) {
      m->memo_countdown = SIZE_MAX;
      return VM_NEXT;
    }
    bool on;
    if ((m->err = ink_memo_start(st, prog, m->len, &on)) != NK_SUCCESS) {
      return VM_ERROR;
    }
    m->memo_on = on;
    if (!on) {
      m->memo_countdown = SIZE_MAX;
      return VM_NEXT;
    }
  }
  uint32_t mm = m->visit_memo;
  m->memo_countdown = 1;
  if (mm == INK_NO_MEMO) {
    return VM_NEXT;
  }
  st->visits++;
  size_t pos = m->pos;
  uint64_t* w = ink_memo_plain_words(&st->extra->memo, prog, mm, pos);
  if (w != NULL) {
    size_t k = prog->memo_plain_keys[mm];
    uint64_t b = UINT64_C(1) << (pos & 63);
    if ((w[k] & b) != 0) {
      st->extra->memo.hits++;
      m->memo_countdown = 0;
      return VM_FAIL;
    }
    w[k] |= b;
    return VM_NEXT;
  }
  size_t* fp = m->fp;
  size_t* caps = m->caps;
  uint32_t v;
  switch (ink_memo_visit(
    st,
    prog,
    mm,
    FRAME(counts),
    FRAME(loop_pos),
    caps,
    FRAME(starts),
    FRAME(shortest_matches) + SHORTEST_NEAREST,
    SHORTEST_REGS,
    pos,
    m->ctop,
    m->ttop,
    &v,
    &m->err
  )) {
    case INK_MEMO_HIT:
    {
      st->extra->memo.hits++;
      m->memo_countdown = 0;
      const ink_memo_location_t* loc = &prog->memo_locations[mm];
      uint32_t count;
      uint32_t atomic = ink_memo_atomics(prog, mm, v, &count);
      if (atomic != INK_NO_MEMO) {
        // The keys waiting in the atomic group go to its end too.
        ink_memo_commit(st, FRAME(atomics)[2 * atomic + 1], atomic, FRAME(atomics)[2 * atomic]);
        if (FRAME(atomics)[2 * atomic] < m->ctop) {
          m->ctop = FRAME(atomics)[2 * atomic];
        }
      } else if (v == count + 2 && loc->look_end != INK_NO_MEMO) {
        if (loc->look_captures) {
          for (size_t i = 0; i < st->extra->memo.replay_count; i++) {
            // A group entered at the depth before the key begins where it was
            // entered; the others get their ranges without being entered.
            const size_t* g = st->extra->memo.values + st->extra->memo.replay + 3 * i;
            uint32_t n = (uint32_t)(g[0] >> 2);
            if ((g[0] & 1) != 0) {
              bool backward = (g[0] & 2) != 0;
              size_t how = backward ? INK_TRAIL_SET_BACKWARD : INK_TRAIL_SET_FORWARD;
              if (!push_trail(m, INK_TRAIL_CAPTURE, n, caps[2 * n], caps[2 * n + 1], how)) {
                return VM_ERROR;
              }
              caps[2 * n] = backward ? g[1] : FRAME(starts)[n];
              caps[2 * n + 1] = backward ? FRAME(starts)[n] : g[2];
            } else {
              if (!push_trail(m, INK_TRAIL_CAPTURE, n, caps[2 * n], caps[2 * n + 1], INK_TRAIL_SET_REPLAYED)) {
                return VM_ERROR;
              }
              caps[2 * n] = g[1];
              caps[2 * n + 1] = g[2];
            }
          }
        }
        if (!tick(m)) {
          return VM_ERROR;
        }
        return jump(m, loc->look_end);
      }
      return VM_FAIL;
    }
    case INK_MEMO_OFF:
      if (m->err != NK_SUCCESS) {
        return VM_ERROR;
      }
      memo_off(m);
      return VM_NEXT;
    default:
      return VM_NEXT;
  }
}

// As at `memo_visit`, for a key that waits for no choice, at `end` in a run of
// LOOP_SET.
VM_COLD static vm_step_t loop_set_visit(vm_t* m, uint32_t mm, size_t end) {
  ink_match_state_t* st = m->st;
  const ink_program_body_t* prog = m->prog;
  st->visits++;
  uint64_t* w = ink_memo_plain_words(&st->extra->memo, prog, mm, end);
  ink_memo_result_t visited;
  if (w != NULL) {
    uint64_t b = UINT64_C(1) << (end & 63);
    size_t k = prog->memo_plain_keys[mm];
    visited = (w[k] & b) != 0 ? INK_MEMO_HIT : INK_MEMO_NEW;
    w[k] |= b;
  } else {
    size_t* fp = m->fp;
    uint32_t value;
    visited = ink_memo_visit(
      st,
      prog,
      mm,
      FRAME(counts),
      FRAME(loop_pos),
      m->caps,
      FRAME(starts),
      FRAME(shortest_matches) + SHORTEST_NEAREST,
      SHORTEST_REGS,
      end,
      m->ctop,
      m->ttop,
      &value,
      &m->err
    );
  }
  if (visited == INK_MEMO_HIT) {
    return VM_FAIL;
  }
  if (visited == INK_MEMO_OFF) {
    if (m->err != NK_SUCCESS) {
      return VM_ERROR;
    }
    memo_off(m);
  }
  return VM_STAY;
}

static inline bool memo_settle(vm_t* m, size_t height, bool ended) {
  if (
    m->memo_on && ink_memo_settle(m->st, m->prog, height, ended, m->trail, m->ttop, m->caps, &m->err) == INK_MEMO_OFF
  ) {
    if (m->err != NK_SUCCESS) {
      return false;
    }
    memo_off(m);
  }
  return true;
}

// For a backtrack to the choice at `ctop`.
VM_COLD static vm_step_t memo_settle_failed(vm_t* m) {
  ink_match_state_t* st = m->st;
  if (
    st->memo.top > 0 && st->extra->memo.stack[st->memo.top - 1].height > m->ctop &&
    ink_memo_settle_failed(st, m->prog, m->ctop, &m->err) == INK_MEMO_OFF
  ) {
    if (m->err != NK_SUCCESS) {
      return VM_ERROR;
    }
    memo_off(m);
  }
  return VM_STAY;
}

VM_COLD static void memo_commit_atomic(vm_t* m, uint32_t k, size_t height) {
  size_t* fp = m->fp;
  ink_memo_commit(m->st, FRAME(atomics)[2 * k + 1], k, height);
}

VM_COLD static void memo_release_below_start(vm_t* m) {
  ink_memo_release_below(&m->st->extra->memo, m->start);
}

VM_COLD static vm_step_t set_level(vm_t* m, uint32_t n) {
  size_t* fp = m->fp;
  size_t* caps = m->caps;
  if (!push_trail(m, INK_TRAIL_LEVEL, n, FRAME(levels)[2 * n], FRAME(levels)[2 * n + 1], 0)) {
    return VM_ERROR;
  }
  FRAME(levels)[2 * n] = caps[2 * n];
  FRAME(levels)[2 * n + 1] = caps[2 * n + 1];
  return VM_STAY;
}

// Undoes the change of the frames logged at `ttop`.
VM_COLD static void undo_frame(vm_t* m) {
  const ink_trail_t* e = &m->trail[m->ttop];
  switch ((ink_trail_kind_t)e->kind) {
    case INK_TRAIL_LEVEL:
    {
      size_t* fp = m->fp;
      FRAME(levels)[2 * e->index] = e->a;
      FRAME(levels)[2 * e->index + 1] = e->b;
      break;
    }
    case INK_TRAIL_CALL:
      m->regs[m->frame + m->layout->ret] = e->a;
      m->frame = e->b;
      m->depth--;
      m->fp = m->regs + m->frame;
      break;
    case INK_TRAIL_RETURN:
      m->frame = e->a;
      m->depth++;
      m->fp = m->regs + m->frame;
      break;
    default:
      break;
  }
}

// The end of what STR_FOLD at `pc` reads from `pos`, or SIZE_MAX if it fails.
static inline size_t str_fold_end(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const ink_insn_t* pc,
  const uint8_t* str,
  size_t len,
  size_t pos
) {
  const ink_codes_t* target = &prog->fold_strs[ARG(STR_FOLD, STR)];
  const ink_fold_t* fold = &prog->folds[ARG(STR_FOLD, FOLD)];
  size_t k = 0;
  do {
    if (pos >= len) {
      return SIZE_MAX;
    }
    size_t clen;
    uint32_t folded[NK_MAX_FOLD_LEN];
    size_t n = fold_code(prog->enc, fold, ink_read_char(s, ascii, str, len, pos, &clen), folded);
    if (n > target->len - k || !codes_equal(target->codes + k, folded, n)) {
      return SIZE_MAX;
    }
    k += n;
    pos += clen;
  } while (k < target->len);
  return pos;
}

VM_NOINLINE static vm_step_t str_fold(vm_t* m) {
  size_t end = str_fold_end(m->prog, m->s, m->ascii, m->pc, m->str, m->len, m->pos);
  if (end == SIZE_MAX) {
    return VM_FAIL;
  }
  m->pos = end;
  return go_on(m, 1);
}

VM_NOINLINE static vm_step_t grapheme_cluster(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  if (m->pos >= m->len) {
    return VM_FAIL;
  }
  nk_charset_mode_t gm = (nk_charset_mode_t)ARG(GRAPHEME_CLUSTER, MODE);
  if ((m->err = grapheme_cache(m->st, gm, m->len, m->grapheme_ready, &m->graphemes)) != NK_SUCCESS) {
    return VM_ERROR;
  }
  m->pos = nk_encoding_grapheme_next_boundary(m->enc, gm, m->str, m->len, m->pos, m->graphemes);
  return go_on(m, 1);
}

VM_COLD static vm_step_t str_back(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  const uint8_t* str = m->str;
  size_t pos = m->pos;
  const uint8_t* bytes = ink_str_bytes(m->prog, ARG(STR_BACK, STR));
  size_t n = m->prog->strs[ARG(STR_BACK, STR)].len;
  if (
    pos < n || str[pos - n] != bytes[0] || (n > 1 && memcmp(str + pos - n + 1, bytes + 1, n - 1) != 0) ||
    (!m->back_bytes_aligned && nk_scheme_char_head_inline(m->s, str, m->len, pos - n) != pos - n)
  ) {
    return VM_FAIL;
  }
  m->pos = pos - n;
  return go_on(m, 1);
}

VM_COLD static vm_step_t str_fold_back(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  const ink_codes_t* target = &m->prog->fold_strs[ARG(STR_FOLD_BACK, STR)];
  const ink_fold_t* fold = &m->prog->folds[ARG(STR_FOLD_BACK, FOLD)];
  size_t pos = m->pos;
  size_t k = target->len;
  do {
    if (pos == 0) {
      return VM_FAIL;
    }
    size_t head;
    uint32_t folded[NK_MAX_FOLD_LEN];
    size_t n = fold_code(m->enc, fold, ink_char_before_at(m->s, m->ascii, m->str, m->len, pos, &head), folded);
    if (n > k || !codes_equal(target->codes + k - n, folded, n)) {
      return VM_FAIL;
    }
    k -= n;
    pos = head;
  } while (k > 0);
  m->pos = pos;
  return go_on(m, 1);
}

VM_COLD static vm_step_t grapheme_cluster_back(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  if (m->pos == 0) {
    return VM_FAIL;
  }
  nk_charset_mode_t gm = (nk_charset_mode_t)ARG(GRAPHEME_CLUSTER_BACK, MODE);
  if ((m->err = grapheme_cache(m->st, gm, m->len, m->grapheme_ready, &m->graphemes)) != NK_SUCCESS) {
    return VM_ERROR;
  }
  m->pos = nk_encoding_grapheme_prev_boundary(m->enc, gm, m->str, m->len, m->pos, m->graphemes);
  return go_on(m, 1);
}

VM_COLD static vm_step_t set_back(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  if (m->pos == 0) {
    return VM_FAIL;
  }
  size_t head;
  uint32_t c = ink_char_before_at(m->s, m->ascii, m->str, m->len, m->pos, &head);
  if (!ink_set_has(&m->prog->sets[ARG(SET_BACK, SET)], c)) {
    return VM_FAIL;
  }
  m->pos = head;
  return go_on(m, 1);
}

VM_COLD static vm_step_t any_back(vm_t* m) {
  if (m->pos == 0) {
    return VM_FAIL;
  }
  m->pos = nk_scheme_char_head_inline(m->s, m->str, m->len, m->pos - 1);
  return go_on(m, 1);
}

VM_COLD static vm_step_t any_but_newline_back(vm_t* m) {
  if (m->pos == 0) {
    return VM_FAIL;
  }
  size_t head;
  if (ink_char_before_at(m->s, m->ascii, m->str, m->len, m->pos, &head) == INK_NEWLINE) {
    return VM_FAIL;
  }
  m->pos = head;
  return go_on(m, 1);
}

VM_NOINLINE static vm_step_t grapheme_boundary(vm_t* m, bool is) {
  const ink_insn_t* pc = m->pc;
  nk_charset_mode_t gm = (nk_charset_mode_t)(is ? ARG(GRAPHEME_BOUNDARY, MODE) : ARG(NOT_GRAPHEME_BOUNDARY, MODE));
  if ((m->err = grapheme_cache(m->st, gm, m->len, m->grapheme_ready, &m->graphemes)) != NK_SUCCESS) {
    return VM_ERROR;
  }
  if (nk_encoding_grapheme_is_boundary(m->enc, gm, m->str, m->len, m->pos, m->graphemes) != is) {
    return VM_FAIL;
  }
  return go_on(m, 1);
}

VM_COLD static vm_step_t keep(vm_t* m) {
  size_t* caps = m->caps;
  if (!push_trail(m, INK_TRAIL_CAPTURE, 0, caps[0], caps[1], INK_TRAIL_SET_FORWARD)) {
    return VM_ERROR;
  }
  caps[0] = m->pos;
  return go_on(m, 1);
}

VM_COLD static vm_step_t capture_end_back(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  size_t* caps = m->caps;
  uint32_t n = ARG(CAPTURE_END_BACK, GROUP);
  if (!push_trail(m, INK_TRAIL_CAPTURE, n, caps[2 * n], caps[2 * n + 1], INK_TRAIL_SET_BACKWARD)) {
    return VM_ERROR;
  }
  caps[2 * n] = m->pos;
  caps[2 * n + 1] = FRAME(starts)[n];
  if (m->prog->has_levels && set_level(m, n) == VM_ERROR) {
    return VM_ERROR;
  }
  return go_on(m, 1);
}

// NULL if the calls have not gone as deep as `depth + level`.
static size_t* levels_at(const vm_t* m, uint32_t level) {
  int64_t depth = (int64_t)m->depth + (int32_t)level;
  if (depth < 0 || depth >= (int64_t)m->frames_ready) {
    return NULL;
  }
  return m->regs + m->layout->frames + (size_t)depth * m->layout->frame_size + m->layout->levels;
}

#define BACK_REF_FUNCTION(name, NAME, CAPS, UNITS, READ)                \
  VM_COLD static vm_step_t name(vm_t* m) {                              \
    const ink_insn_t* pc = m->pc;                                       \
    const ink_program_body_t* prog = m->prog;                           \
    const ink_groups_t* groups = &prog->group_lists[ARG(NAME, GROUPS)]; \
    size_t* at_level = (CAPS);                                          \
    for (size_t i = 0; at_level != NULL && i < groups->len; i++) {      \
      size_t* cap = &at_level[2 * groups->nums[i]];                     \
      size_t next_ = m->pos;                                            \
      size_t read_ = 0;                                                 \
      bool found_ = cap[0] != NK_UNSET && (READ);                       \
      if (tick_by(m, read_) == VM_ERROR) {                              \
        return VM_ERROR;                                                \
      }                                                                 \
      if (found_) {                                                     \
        m->pos = next_;                                                 \
        return go_on(m, (UNITS));                                       \
      }                                                                 \
    }                                                                   \
    return VM_FAIL;                                                     \
  }

BACK_REF_FUNCTION(back_ref, BACK_REF, m->caps, 1, read_ref(m->str, m->len, cap[0], cap[1], &next_, &read_))
BACK_REF_FUNCTION(
  back_ref_back,
  BACK_REF_BACK,
  m->caps,
  1,
  read_ref_back(m->s, m->back_bytes_aligned, m->str, m->len, cap[0], cap[1], &next_, &read_)
)
BACK_REF_FUNCTION(
  back_ref_fold,
  BACK_REF_FOLD,
  m->caps,
  1,
  read_ref_fold(
    m->enc,
    &prog->folds[ARG(BACK_REF_FOLD, FOLD)],
    m->s,
    m->ascii,
    m->str,
    m->len,
    cap[0],
    cap[1],
    &next_,
    &read_
  )
)
BACK_REF_FUNCTION(
  back_ref_fold_back,
  BACK_REF_FOLD_BACK,
  m->caps,
  1,
  read_ref_fold_back(
    m->enc,
    &prog->folds[ARG(BACK_REF_FOLD_BACK, FOLD)],
    m->s,
    m->ascii,
    m->str,
    m->len,
    cap[0],
    cap[1],
    &next_,
    &read_
  )
)
BACK_REF_FUNCTION(
  back_ref_level,
  BACK_REF_LEVEL,
  levels_at(m, ARG(BACK_REF_LEVEL, LEVEL)),
  UNITS_BACK_REF_LEVEL,
  read_ref(m->str, m->len, cap[0], cap[1], &next_, &read_)
)
BACK_REF_FUNCTION(
  back_ref_level_back,
  BACK_REF_LEVEL_BACK,
  levels_at(m, ARG(BACK_REF_LEVEL_BACK, LEVEL)),
  UNITS_BACK_REF_LEVEL_BACK,
  read_ref_back(m->s, m->back_bytes_aligned, m->str, m->len, cap[0], cap[1], &next_, &read_)
)
BACK_REF_FUNCTION(
  back_ref_level_fold,
  BACK_REF_LEVEL_FOLD,
  levels_at(m, ARG(BACK_REF_LEVEL_FOLD, LEVEL)),
  UNITS_BACK_REF_LEVEL_FOLD,
  read_ref_fold(
    m->enc,
    &prog->folds[ARG(BACK_REF_LEVEL_FOLD, FOLD)],
    m->s,
    m->ascii,
    m->str,
    m->len,
    cap[0],
    cap[1],
    &next_,
    &read_
  )
)
BACK_REF_FUNCTION(
  back_ref_level_fold_back,
  BACK_REF_LEVEL_FOLD_BACK,
  levels_at(m, ARG(BACK_REF_LEVEL_FOLD_BACK, LEVEL)),
  UNITS_BACK_REF_LEVEL_FOLD_BACK,
  read_ref_fold_back(
    m->enc,
    &prog->folds[ARG(BACK_REF_LEVEL_FOLD_BACK, FOLD)],
    m->s,
    m->ascii,
    m->str,
    m->len,
    cap[0],
    cap[1],
    &next_,
    &read_
  )
)
#undef BACK_REF_FUNCTION

VM_COLD static vm_step_t jump_if_set_level(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* at_level = levels_at(m, ARG(JUMP_IF_SET_LEVEL, LEVEL));
  if (at_level == NULL || at_level[2 * ARG(JUMP_IF_SET_LEVEL, GROUP)] == NK_UNSET) {
    return go_on(m, UNITS_JUMP_IF_SET_LEVEL);
  }
  if (!tick(m)) {
    return VM_ERROR;
  }
  return jump(m, ARG(JUMP_IF_SET_LEVEL, TARGET));
}

// The shortest matches of `.*?X` of the absence operators. Each match of X
// records its end if it is the nearest so far, and fails; X is read only from
// the positions nearer than the nearest end. The registers are not in the
// trail: they are read only until the matching first leaves the shortest
// match, and an absence operator is not in its X.
#define SHORTEST_REGS_OF(NAME) (&FRAME(shortest_matches)[SHORTEST_REGS * ARG(NAME, SHORTEST_MATCH)])
#define SHORTEST_DISTANCE(a, p) ((p) >= (a)[SHORTEST_BEGAN] ? (p) - (a)[SHORTEST_BEGAN] : (a)[SHORTEST_BEGAN] - (p))
#define SHORTEST_NEARER(a, p) \
  ((a)[SHORTEST_NEAREST] == NK_UNSET || SHORTEST_DISTANCE(a, p) < SHORTEST_DISTANCE(a, (a)[SHORTEST_NEAREST]))

VM_COLD static vm_step_t shortest_match_begin(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  size_t pos = m->pos;
  size_t* a = SHORTEST_REGS_OF(SHORTEST_MATCH_BEGIN);
  a[SHORTEST_BEGAN] = pos;
  a[SHORTEST_FROM] = pos;
  a[SHORTEST_HEIGHT] = m->ctop;
  if (m->memo_on) {
    size_t nearest;
    if (
      ink_absence_nearest(
        m->st,
        m->cache,
        m->prog,
        ARG(SHORTEST_MATCH_BEGIN, SHORTEST_MATCH),
        m->str,
        m->len,
        pos,
        &nearest,
        &m->err
      )
    ) {
      a[SHORTEST_NEAREST] = nearest;
      if (!tick(m)) {
        return VM_ERROR;
      }
      return jump(m, ARG(SHORTEST_MATCH_BEGIN, AFTER));
    }
    if (m->err != NK_SUCCESS) {
      return VM_ERROR;
    }
  }
  a[SHORTEST_NEAREST] = NK_UNSET;
  if (!push_choice(m, ARG(SHORTEST_MATCH_BEGIN, AFTER), pos)) {
    return VM_ERROR;
  }
  return go_on(m, 1);
}

VM_COLD static vm_step_t shortest_match_from(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  size_t* a = SHORTEST_REGS_OF(SHORTEST_MATCH_FROM);
  if (!SHORTEST_NEARER(a, m->pos)) {
    return VM_FAIL;
  }
  a[SHORTEST_FROM] = m->pos;
  return go_on(m, 1);
}

VM_COLD static vm_step_t shortest_match_end(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  size_t* a = SHORTEST_REGS_OF(SHORTEST_MATCH_END);
  if (SHORTEST_NEARER(a, m->pos)) {
    a[SHORTEST_NEAREST] = m->pos;
  }
  if (m->pos == a[SHORTEST_FROM] && a[SHORTEST_HEIGHT] < m->ctop) {
    m->ctop = a[SHORTEST_HEIGHT] + 1;
  }
  return VM_FAIL;
}

VM_COLD static vm_step_t before_shortest_match(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  size_t* a = SHORTEST_REGS_OF(BEFORE_SHORTEST_MATCH);
  if (m->memo_on && m->pos == a[SHORTEST_BEGAN]) {
    m->err = ink_absence_keep(m->st, m->prog, ARG(BEFORE_SHORTEST_MATCH, SHORTEST_MATCH), m->pos, a[SHORTEST_NEAREST]);
    if (m->err != NK_SUCCESS) {
      return VM_ERROR;
    }
  }
  if (!SHORTEST_NEARER(a, m->pos)) {
    return VM_FAIL;
  }
  return go_on(m, 1);
}

// While the memo table is used, a memo location reads a character at a time:
// its keys depend on the nearest end.
VM_COLD static vm_step_t loop_before_shortest_match(vm_t* m) {
  const ink_insn_t* insns = m->insns;
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  nk_scheme_t s = m->s;
  bool ascii = m->ascii;
  const uint8_t* str = m->str;
  size_t len = m->len;
  size_t pos = m->pos;
  size_t* a = SHORTEST_REGS_OF(LOOP_BEFORE_SHORTEST_MATCH);
  const uint8_t* table = ink_str_bytes(m->prog, ARG(LOOP_BEFORE_SHORTEST_MATCH, PEEK));
  uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
  if ((ways & 1) != 0 && pos < len) {
    size_t clen;
    bool valid;
    ink_read_char_valid(s, ascii, str, len, pos, &clen, &valid);
    if (SHORTEST_NEARER(a, pos + clen)) {
      if (valid && (!m->memo_on || ARG(LOOP_BEFORE_SHORTEST_MATCH, MEMO) == INK_NO_MEMO)) {
        if (!tick(m)) {
          return VM_ERROR;
        }
        size_t end = pos + clen;
        size_t exits = (ways & 2) != 0;
        size_t first_exit = pos;
        size_t last_exit = pos;
        size_t last_exit_end = end;
        while (end < len) {
          uint8_t next_ways = table[str[end]];
          if ((next_ways & 1) == 0) {
            break;
          }
          size_t next_len;
          bool next_valid;
          ink_read_char_valid(s, ascii, str, len, end, &next_len, &next_valid);
          if (!next_valid || !SHORTEST_NEARER(a, end + next_len)) {
            break;
          }
          if (!m->memo_on) {
            if (m->memo_countdown == 0) {
              break;
            }
            m->memo_countdown--;
          }
          if (!tick(m)) {
            return VM_ERROR;
          }
          if ((next_ways & 2) != 0) {
            first_exit = exits == 0 ? end : first_exit;
            last_exit = end;
            last_exit_end = end + next_len;
            exits++;
          }
          end += next_len;
        }
        if (exits > 2) {
          if (!push_trail(m, INK_TRAIL_RUN, 0, REGS(run)[0], REGS(run)[1], 0)) {
            return VM_ERROR;
          }
          REGS(run)[0] = first_exit;
          REGS(run)[1] = (size_t)(pc - insns);
          if (!push_choice(m, m->run_back, last_exit_end)) {
            return VM_ERROR;
          }
        } else if (exits > 0) {
          if (exits == 2 && !push_choice(m, AFTER(LOOP_BEFORE_SHORTEST_MATCH), first_exit)) {
            return VM_ERROR;
          }
          if (!push_choice(m, AFTER(LOOP_BEFORE_SHORTEST_MATCH), last_exit)) {
            return VM_ERROR;
          }
        }
        m->pos = end;
        return VM_NEXT;
      }
      if (ways == 3 && !push_choice(m, AFTER(LOOP_BEFORE_SHORTEST_MATCH), pos)) {
        return VM_ERROR;
      }
      if (!tick(m)) {
        return VM_ERROR;
      }
      m->pos = pos + clen;
      return VM_NEXT;
    }
  }
  if ((ways & 2) != 0) {
    return go_on(m, UNITS_LOOP_BEFORE_SHORTEST_MATCH);
  }
  return VM_FAIL;
}
#undef SHORTEST_NEARER
#undef SHORTEST_DISTANCE
#undef SHORTEST_REGS_OF

VM_COLD static vm_step_t call(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  ink_match_state_t* st = m->st;
  const ink_reg_layout_t* layout = m->layout;
  if (!tick(m)) {
    return VM_ERROR;
  }
  size_t callee = m->frame + layout->frame_size;
  if (m->depth + 1 == m->frames_ready) {
    while (st->regs_cap - callee < layout->frame_size) {
      if ((m->err = ink_match_state_grow(st, (void**)&st->regs, &st->regs_cap, sizeof(size_t))) != NK_SUCCESS) {
        return VM_ERROR;
      }
    }
    m->regs = st->regs;
    init_frame(m->prog, layout, m->regs + callee);
    m->frames_ready++;
  }
  if (!push_trail(m, INK_TRAIL_CALL, 0, st->regs[callee + layout->ret], m->frame, 0)) {
    return VM_ERROR;
  }
  m->frame = callee;
  m->depth++;
  m->regs = st->regs;
  m->caps = m->regs + layout->caps;
  m->fp = m->regs + m->frame;
  m->regs[m->frame + layout->ret] = (size_t)(pc - m->insns) + 1;
  return jump(m, ARG(CALL, TARGET));
}

VM_COLD static vm_step_t return_from_call(vm_t* m) {
  if (!tick(m)) {
    return VM_ERROR;
  }
  if (m->depth == 0) {
    // Not in the programs of the compiler.
    return VM_FAIL;
  }
  if (!push_trail(m, INK_TRAIL_RETURN, 0, m->frame, 0, 0)) {
    return VM_ERROR;
  }
  m->pc = m->insns + m->regs[m->frame + m->layout->ret];
  m->frame -= m->layout->frame_size;
  m->depth--;
  m->fp = m->regs + m->frame;
  return VM_NEXT;
}

// An optional iteration that ends where it began ends the repetition if the
// captures are those of when an iteration began at the position, one after
// another up to this one. Reading the trail back, `virt` holds the value of
// each group before the changes read, and `diffs` counts the groups whose
// value then is not the value now.
VM_COLD static vm_step_t empty_iteration(vm_t* m, uint32_t k) {
  const ink_repeat_t* rep = &m->prog->repeats[k];
  size_t* fp = m->fp;
  size_t* caps = m->caps;
  const ink_trail_t* trail = m->trail;
  size_t ttop = m->ttop;
  if (++m->mark == 0) {
    for (size_t i = 0; i <= m->prog->num_captures; i++) {
      REGS(marks)[i] = 0;
    }
    m->mark = 1;
  }
  size_t mark = m->mark;
  size_t diffs = 0;
  size_t i = ttop;
  size_t began = FRAME(loop_trail)[k] < ttop ? FRAME(loop_trail)[k] : ttop;
  for (;;) {
    while (i > began) {
      if (!tick(m)) {
        return VM_ERROR;
      }
      const ink_trail_t* e = &trail[--i];
      if ((e->kind != INK_TRAIL_CAPTURE && e->kind != INK_TRAIL_CAPTURE_ENTER) || e->index == 0) {
        continue;
      }
      size_t n = e->index;
      size_t* now = &caps[2 * n];
      bool was = REGS(marks)[n] == mark && (REGS(virt)[2 * n] != now[0] || REGS(virt)[2 * n + 1] != now[1]);
      bool is = e->a != now[0] || e->b != now[1];
      REGS(marks)[n] = mark;
      REGS(virt)[2 * n] = e->a;
      REGS(virt)[2 * n + 1] = e->b;
      diffs = diffs - was + is;
    }
    if (diffs == 0) {
      return jump(m, rep->exit);
    }
    const ink_trail_t* e = began > 0 ? &trail[began - 1] : NULL;
    if (e == NULL || e->kind != INK_TRAIL_LOOP || e->index != k || e->a != m->pos) {
      return VM_STAY;
    }
    began = e->b < i ? e->b : i;
  }
}

VM_COLD static vm_step_t look_begin(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  uint32_t k = ARG(LOOK_BEGIN, LOOK);
  FRAME(looks)[3 * k] = m->ctop;
  FRAME(looks)[3 * k + 1] = m->pos;
  FRAME(looks)[3 * k + 2] = m->st->memo.top;
  return go_on(m, 1);
}

VM_COLD static vm_step_t look_end(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  uint32_t k = ARG(LOOK_END, LOOK);
  if (!memo_settle(m, FRAME(looks)[3 * k + 2], true)) {
    return VM_ERROR;
  }
  if (FRAME(looks)[3 * k] < m->ctop) {
    m->ctop = FRAME(looks)[3 * k];
  }
  m->pos = FRAME(looks)[3 * k + 1];
  return go_on(m, 1);
}

VM_COLD static vm_step_t neg_look_begin(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  uint32_t k = ARG(NEG_LOOK_BEGIN, LOOK);
  FRAME(looks)[3 * k] = m->ctop;
  FRAME(looks)[3 * k + 2] = m->st->memo.top;
  if (!push_choice(m, ARG(NEG_LOOK_BEGIN, AFTER), m->pos)) {
    return VM_ERROR;
  }
  return go_on(m, 1);
}

VM_COLD static vm_step_t neg_look_end(vm_t* m) {
  const ink_insn_t* pc = m->pc;
  size_t* fp = m->fp;
  uint32_t k = ARG(NEG_LOOK_END, LOOK);
  if (!memo_settle(m, FRAME(looks)[3 * k + 2], true)) {
    return VM_ERROR;
  }
  size_t height = FRAME(looks)[3 * k];
  if (height < m->ctop) {
    m->ctop = height;
  }
  return VM_FAIL;
}

// For `INK_SEARCH_NEXT_SKIP`, or SIZE_MAX.
VM_NOINLINE static void next_line(vm_t* m) {
  if ((m->prog->prefilter.flags & INK_PREFILTER_ONCE) != 0) {
    m->pos = SIZE_MAX;
    return;
  }
  m->pos = ink_next_line(m->prog, m->cursor, m->s, m->ascii, m->str, m->len, m->pos);
}

// The characters of a run were read forward from where it began and are valid,
// so the heads found from there agree with the reading, even for a run that
// began in the middle of a character.
VM_COLD static vm_step_t run_back_head_linear(vm_t* m, size_t from) {
  size_t pos = m->pos;
  if (m->heads_from != from || pos - 1 - from >= m->heads.bits_cap * 64) {
    size_t words = (pos - 1 - from) / 64 + 1;
    ink_match_state_extra_t* extra;
    if ((m->err = ink_match_state_extra(m->st, &extra)) != NK_SUCCESS) {
      return VM_ERROR;
    }
    if (extra->head_bits_cap < words) {
      uint64_t* bits =
        NARAKU_XREALLOC_SIZED(extra->head_bits, words * sizeof(uint64_t), extra->head_bits_cap * sizeof(uint64_t));
      if (bits == NULL) {
        m->err = NK_ERR_MEMORY_ALLOCATION_FAILED;
        return VM_ERROR;
      }
      extra->head_bits = bits;
      extra->head_bits_cap = words;
    }
    nk_head_cache_init(&m->heads, extra->head_bits, words);
    m->heads_from = from;
  }
  m->pos = from + nk_scheme_char_head_cached(m->s, m->str + from, m->len - from, pos - 1 - from, &m->heads);
  return VM_STAY;
}

// With `cursor`, also runs from each later position that the prefilter does not
// rule out. Coming back to the bottom choice of a try undoes its changes of the
// registers, so the next try needs no setting up.
//
// GCC hoists the beginnings of the instructions into their shared dispatch,
// whose one indirect jump is then predicted badly.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 7
#define VM_LOOP_ATTRIBUTES __attribute__((optimize("no-code-hoisting", "no-gcse")))
#else
#define VM_LOOP_ATTRIBUTES
#endif
VM_LOOP_ATTRIBUTES INK_VM_DIRECT_CALLS_ONLY nk_error_t ink_vm_run(
  const ink_program_body_t* prog,
  ink_match_state_t* st,
  ink_program_cache_t* cache,
  const ink_reg_layout_t* layout,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t end_of_previous_match,
  ink_prefilter_cursor_t* cursor,
  size_t skipped,
  bool regs_ready,
  size_t* matched_at,
  run_result_t* result
) {
  vm_t machine;
  vm_t* const m = &machine;
  nk_scheme_flag_t scheme_flags = prog->scheme_flags;
  m->prog = prog;
  m->st = st;
  m->cache = cache;
  m->layout = layout;
  m->enc = prog->enc;
  m->str = str;
  m->len = len;
  m->start = start;
  m->end_of_previous_match = end_of_previous_match;
  m->cursor = cursor;
  m->matched_at = matched_at;
  m->result = result;
  m->s = prog->enc->scheme;
  m->ascii = (scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  m->back_bytes_aligned = (scheme_flags & (NK_SCHEME_FLAG_SELF_SYNC | NK_SCHEME_FLAG_FIXED_WIDTH)) != 0;
  m->back_linear = (scheme_flags & NK_SCHEME_FLAG_BACK_LINEAR) != 0;
  m->ascii_self_sync = m->ascii && (scheme_flags & NK_SCHEME_FLAG_SELF_SYNC) != 0;
  m->heads_from = SIZE_MAX;
  m->insns = prog->insns;
  m->bottom = (uint32_t)prog->num_insns + (cursor != NULL ? 0 : 1);
  m->run_back = (uint32_t)prog->num_insns + 2;
  m->regs = st->regs;
  m->caps = m->regs + layout->caps;
  m->frame = layout->frames;
  m->fp = m->regs + m->frame;
  m->depth = 0;
  m->frames_ready = 1;
  m->mark = 0;
  m->choices = st->choices;
  m->choices_cap = st->choices_cap;
  m->trail = st->trail;
  m->trail_cap = st->trail_cap;
  m->err = NK_SUCCESS;
  m->memo_on = false;
  m->memo_counting = false;
  m->memo_countdown = SIZE_MAX;
  m->visit_memo = INK_NO_MEMO;
  m->grapheme_ready[0] = false;
  m->grapheme_ready[1] = false;
  if (prog->memo_all_keys > 0 && !st->memo.off) {
    // A search again goes on with the memo table of the last one.
    if (
      st->memo_mode == INK_MEMO_ALWAYS || (st->memo_mode == INK_MEMO_AUTO && (st->memo.active || st->memo_from_start) &&
                                           (st->extra == NULL || !st->extra->memo.given_up))
    ) {
      bool on;
      nk_error_t err = ink_memo_start(st, prog, len, &on);
      if (err != NK_SUCCESS) {
        return err;
      }
      m->memo_on = on;
      m->memo_countdown = on ? 0 : SIZE_MAX;
    } else if (st->memo_mode == INK_MEMO_AUTO) {
      m->memo_counting = true;
      m->memo_countdown = st->visits_left;
    }
  } else if (
    prog->fast_compile && st->program->full_compile_ops != NULL && st->memo_mode == INK_MEMO_AUTO && !st->memo.off
  ) {
    m->memo_counting = true;
    m->memo_countdown = st->visits_left;
  }

  // The marks are not undone, as `m->mark` begins anew.
  if (prog->num_captures + prog->num_repeats <= SMALL_REGS) {
    if (!regs_ready) {
      for (size_t i = 0; i < 2 * (prog->num_captures + 1); i++) {
        m->caps[i] = NK_UNSET;
      }
    }
    for (size_t i = 0; i <= prog->num_captures; i++) {
      REGS(marks)[i] = 0;
    }
  } else {
    size_t groups = prog->num_captures + 1;
    size_t* caps_regs = m->caps;
    size_t* marks = REGS(marks);
    if (!regs_ready) {
      for (size_t i = 0; i < 2 * groups; i++) {
        caps_regs[i] = NK_UNSET;
      }
    }
    for (size_t i = 0; i < groups; i++) {
      marks[i] = 0;
    }
  }
  if (!regs_ready) {
    REGS(run)[0] = 0;
    REGS(run)[1] = 0;
    // No repetition, atomic group, lookaround or shortest match has a register
    // in a frame whose levels follow its starts.
    if (layout->levels == layout->counts && !prog->has_levels) {
      m->fp[layout->ret] = 0;
      for (size_t i = 0; i <= prog->num_captures; i++) {
        m->fp[layout->starts + i] = NK_UNSET;
      }
    } else {
      init_frame(prog, layout, m->fp);
    }
  }

  const ink_insn_t* insns = m->insns;
  const ink_insn_t* pc = insns;
  size_t pos = start;
  bool ascii = m->ascii;
  size_t* caps = m->caps;
  size_t* fp = m->fp;
  ink_choice_t* choices = m->choices;
  ink_trail_t* trail = m->trail;
  size_t ctop = 0;
  size_t ttop = 0;
  size_t ticks_left = INK_INTERRUPT_POINT_TICKS - st->interrupt.ticks;
  size_t memo_countdown = m->memo_countdown;

#define SPILL()                         \
  do {                                  \
    m->pc = pc;                         \
    m->pos = pos;                       \
    m->ctop = ctop;                     \
    m->ttop = ttop;                     \
    m->ticks_left = ticks_left;         \
    m->memo_countdown = memo_countdown; \
  } while (0)
#define RELOAD()                        \
  do {                                  \
    prog = m->prog;                     \
    str = m->str;                       \
    len = m->len;                       \
    insns = m->insns;                   \
    ascii = m->ascii;                   \
    pc = m->pc;                         \
    pos = m->pos;                       \
    caps = m->caps;                     \
    fp = m->fp;                         \
    choices = m->choices;               \
    trail = m->trail;                   \
    ctop = m->ctop;                     \
    ttop = m->ttop;                     \
    ticks_left = m->ticks_left;         \
    memo_countdown = m->memo_countdown; \
  } while (0)
#define CALL_OUT(step, call)            \
  do {                                  \
    SPILL();                            \
    (step) = (call);                    \
    RELOAD();                           \
    if (UNLIKELY((step) == VM_ERROR)) { \
      goto error;                       \
    }                                   \
  } while (0)
#define CALL_OUT_VOID(call) \
  do {                      \
    SPILL();                \
    call;                   \
    RELOAD();               \
  } while (0)
#define INSN_OUT(call)      \
  do {                      \
    vm_step_t step_;        \
    CALL_OUT(step_, call);  \
    if (step_ == VM_FAIL) { \
      goto fail;            \
    }                       \
    DISPATCH();             \
  } while (0)

#define UNLIKELY(cond) (!NARAKU_LIKELY(!(cond)))
#define PUSH_CHOICE(target, at)             \
  do {                                      \
    if (UNLIKELY(ctop == m->choices_cap)) { \
      vm_step_t step_;                      \
      CALL_OUT(step_, grow_choices(m));     \
    }                                       \
    choices[ctop].pc = (target);            \
    choices[ctop].pos = (at);               \
    choices[ctop].trail = ttop;             \
    ctop++;                                 \
  } while (0)

#define PUSH_TRAIL(k, i, va, vb, vc)      \
  do {                                    \
    if (UNLIKELY(ttop == m->trail_cap)) { \
      vm_step_t step_;                    \
      CALL_OUT(step_, grow_trail(m));     \
    }                                     \
    trail[ttop].kind = (k);               \
    trail[ttop].index = (i);              \
    trail[ttop].a = (va);                 \
    trail[ttop].b = (vb);                 \
    trail[ttop].c = (vc);                 \
    ttop++;                               \
  } while (0)

#define PUSH_EXITS(NAME, exits, first, last, last_end)             \
  do {                                                             \
    if ((exits) > 2) {                                             \
      PUSH_TRAIL(INK_TRAIL_RUN, 0, REGS(run)[0], REGS(run)[1], 0); \
      REGS(run)[0] = (first);                                      \
      REGS(run)[1] = (size_t)(pc - insns);                         \
      PUSH_CHOICE(m->run_back, (last_end));                        \
    } else if ((exits) > 0) {                                      \
      if ((exits) == 2) {                                          \
        PUSH_CHOICE(AFTER(NAME), (first));                         \
      }                                                            \
      PUSH_CHOICE(AFTER(NAME), (last));                            \
    }                                                              \
  } while (0)

#if VM_THREADED
#define INSN_LABEL(NAME, name, n, units, k0, k1, k2, s0, s1, s2) &&L_##NAME,
  static const void* const labels[INK_OP_ALL_COUNT] = {INK_INSNS(INSN_LABEL)};
#undef INSN_LABEL
#define INSN(NAME) L_##NAME:
#define DISPATCH() goto* labels[ink_insn_op(pc)]
#define VM_BEGIN {
#define VM_END }
#else
#define INSN(NAME) case INK_OP_##NAME:
#define DISPATCH() goto dispatch
#define VM_BEGIN \
  dispatch:      \
  switch (ink_insn_op(pc)) {
#define VM_END \
  default:     \
    goto fail; \
    }
#endif
// Every loop of a program goes through a backtrack or a move to a label, which
// tick, and the other instructions take a time bounded by the program or by
// what they read, which ticks too; so every matching reaches its interrupt points.
#define TICK()                                   \
  do {                                           \
    if (UNLIKELY(--ticks_left == 0)) {           \
      vm_step_t step_;                           \
      CALL_OUT(step_, reach_interrupt_point(m)); \
    }                                            \
  } while (0)
// A position that the prefilter passes over takes a tick too.
#define TICKS(n)                       \
  do {                                 \
    size_t n_ = (n);                   \
    if (UNLIKELY(n_ >= ticks_left)) {  \
      vm_step_t step_;                 \
      CALL_OUT(step_, tick_by(m, n_)); \
    } else {                           \
      ticks_left -= n_;                \
    }                                  \
  } while (0)
#define SAVE_COUNTS()                                                    \
  do {                                                                   \
    if (m->memo_counting && !m->memo_on) {                               \
      st->visits_left = memo_countdown;                                  \
    }                                                                    \
    uint32_t ticks = (uint32_t)(INK_INTERRUPT_POINT_TICKS - ticks_left); \
    if (prog->fast_compile) {                                            \
      ink_program_add_ticks(st->program, ticks - st->interrupt.ticks);   \
    }                                                                    \
    st->interrupt.ticks = ticks;                                         \
  } while (0)
#define NEXT()  \
  do {          \
    pc++;       \
    DISPATCH(); \
  } while (0)
#define NEXT_OF(NAME)   \
  do {                  \
    pc += UNITS_##NAME; \
    DISPATCH();         \
  } while (0)
#define MEMO_VISIT(mm)                     \
  do {                                     \
    if (UNLIKELY(memo_countdown-- == 0)) { \
      m->visit_memo = (mm);                \
      goto visit;                          \
    }                                      \
  } while (0)

  TICKS(skipped);
  PUSH_CHOICE(m->bottom, start);
  DISPATCH();
  VM_BEGIN

  INSN(MATCH) {
    if (caps[0] == NK_UNSET) {
      caps[0] = m->start;
    }
    caps[1] = pos;
    *m->matched_at = m->start;
    *m->result = RUN_MATCH;
    SAVE_COUNTS();
    return NK_SUCCESS;
  }

  INSN(FAIL) {
    goto fail;
  }

  INSN(JUMP) {
    TICK();
    pc = insns + ARG(JUMP, TARGET);
    DISPATCH();
  }

  INSN(PUSH) {
    PUSH_CHOICE(ARG(PUSH, TARGET), pos);
    NEXT();
  }

  // Reads the valid characters of the set in a row as a run, but an invalid
  // character alone, and so each character while the memo table is used and its
  // records are not only failures.
  INSN(LOOP_SET) {
    MEMO_VISIT(ARG(LOOP_SET, MEMO));
    const uint8_t* table = ink_str_bytes(prog, ARG(LOOP_SET, PEEK));
    uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
    if ((ways & 1) != 0 && pos < len) {
      const ink_code_set_t* set = &prog->sets[ARG(LOOP_SET, SET)];
      size_t clen;
      bool valid;
      if (ink_set_has(set, ink_read_char_valid(m->s, ascii, str, len, pos, &clen, &valid))) {
        uint32_t mm = UNLIKELY(m->memo_on) ? ARG(LOOP_SET, MEMO) : INK_NO_MEMO;
        if (valid && (mm == INK_NO_MEMO || memo_failure_only(prog, mm))) {
          TICK();
          size_t end = pos + clen;
          size_t exits = (ways & 2) != 0;
          size_t first_exit = pos;
          size_t last_exit = pos;
          size_t last_exit_end = end;
          bool failed = false;
          // The ways at `end` if the run stops at a character out of the set,
          // or -1 to read it again.
          int stop = -1;
          while (end < len) {
            uint8_t next_ways = table[str[end]];
            if ((next_ways & 1) == 0) {
              stop = next_ways;
              break;
            }
            size_t next_len;
            bool next_valid;
            uint32_t c = ink_read_char_valid(m->s, ascii, str, len, end, &next_len, &next_valid);
            if (!next_valid || !ink_set_has(set, c)) {
              stop = next_valid ? next_ways : -1;
              break;
            }
            if (UNLIKELY(m->memo_on)) {
              if (mm != INK_NO_MEMO) {
                vm_step_t step;
                CALL_OUT(step, loop_set_visit(m, mm, end));
                if (step == VM_FAIL) {
                  st->extra->memo.hits++;
                  failed = true;
                  break;
                }
              }
            } else if (memo_countdown == 0) {
              break;
            } else {
              memo_countdown--;
            }
            TICK();
            if ((next_ways & 2) != 0) {
              first_exit = exits == 0 ? end : first_exit;
              last_exit = end;
              last_exit_end = end + next_len;
              exits++;
            }
            end += next_len;
          }
          PUSH_EXITS(LOOP_SET, exits, first_exit, last_exit, last_exit_end);
          pos = end;
          if (failed) {
            goto fail;
          }
          if (end >= len) {
            stop = table[INK_PEEK_SIZE - 1];
          }
          if (stop < 0) {
            DISPATCH();
          }
          MEMO_VISIT(ARG(LOOP_SET, MEMO));
          ways = (uint8_t)stop;
          goto loop_set_exit;
        }
        if (ways == 3) {
          PUSH_CHOICE(AFTER(LOOP_SET), pos);
        }
        TICK();
        pos += clen;
        DISPATCH();
      }
    }
  loop_set_exit:
    if ((ways & 2) != 0) {
      NEXT_OF(LOOP_SET);
    }
    goto fail;
  }

  INSN(SPLIT_PEEK) {
    const uint8_t* table = ink_str_bytes(prog, ARG(SPLIT_PEEK, PEEK));
    uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
    if (ways == 3) {
      PUSH_CHOICE(ARG(SPLIT_PEEK, TARGET), pos);
      NEXT();
    }
    if (ways == 1) {
      NEXT();
    }
    if (ways == 0) {
      goto fail;
    }
    TICK();
    pc = insns + ARG(SPLIT_PEEK, TARGET);
    DISPATCH();
  }

  INSN(LOOP_PEEK) {
    MEMO_VISIT(ARG(LOOP_PEEK, MEMO));
    const uint8_t* table = ink_str_bytes(prog, ARG(LOOP_PEEK, PEEK));
    uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
    if (ways == 3) {
      PUSH_CHOICE(AFTER(LOOP_PEEK), pos);
    } else if (ways == 2) {
      NEXT_OF(LOOP_PEEK);
    } else if (ways == 0) {
      goto fail;
    }
    TICK();
    pc = insns + ARG(LOOP_PEEK, TARGET);
    DISPATCH();
  }

  INSN(MEMO) {
    MEMO_VISIT(ARG(MEMO, MEMO));
    NEXT();
  }

  INSN(STR) {
    // Not empty, as the verifier checks.
    const uint8_t* bytes = ink_str_bytes(prog, ARG(STR, STR));
    size_t n = prog->strs[ARG(STR, STR)].len;
    if (len - pos < n || str[pos] != bytes[0] || (n > 1 && memcmp(str + pos + 1, bytes + 1, n - 1) != 0)) {
      goto fail;
    }
    pos += n;
    NEXT();
  }

  INSN(SET) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    uint32_t c = ink_read_char(m->s, ascii, str, len, pos, &clen);
    if (!ink_set_has(&prog->sets[ARG(SET, SET)], c)) {
      goto fail;
    }
    pos += clen;
    NEXT();
  }

  INSN(ANY) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    ink_read_char(m->s, ascii, str, len, pos, &clen);
    pos += clen;
    NEXT();
  }

  INSN(ANY_BUT_NEWLINE) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    if (ink_read_char(m->s, ascii, str, len, pos, &clen) == INK_NEWLINE) {
      goto fail;
    }
    pos += clen;
    NEXT();
  }

  INSN(STR_FOLD) {
    INSN_OUT(str_fold(m));
  }

  INSN(GRAPHEME_CLUSTER) {
    INSN_OUT(grapheme_cluster(m));
  }

  INSN(STR_BACK) {
    INSN_OUT(str_back(m));
  }

  INSN(STR_FOLD_BACK) {
    INSN_OUT(str_fold_back(m));
  }

  INSN(GRAPHEME_CLUSTER_BACK) {
    INSN_OUT(grapheme_cluster_back(m));
  }

  INSN(SET_BACK) {
    INSN_OUT(set_back(m));
  }

  INSN(ANY_BACK) {
    INSN_OUT(any_back(m));
  }

  INSN(ANY_BUT_NEWLINE_BACK) {
    INSN_OUT(any_but_newline_back(m));
  }

  INSN(BEGIN_LINE) {
    // A newline that ends the string begins no line.
    if (pos != 0 && (pos == len || ink_char_before(m->s, ascii, str, len, pos) != INK_NEWLINE)) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_LINE) {
    size_t clen;
    if (pos != len && ink_read_char(m->s, ascii, str, len, pos, &clen) != INK_NEWLINE) {
      goto fail;
    }
    NEXT();
  }

  INSN(BEGIN_STRING) {
    if (pos != 0) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_STRING) {
    if (pos != len) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_STRING_LOOSE) {
    if (pos != len) {
      size_t clen;
      if (ink_read_char(m->s, ascii, str, len, pos, &clen) != INK_NEWLINE || pos + clen != len) {
        goto fail;
      }
    }
    NEXT();
  }

  INSN(END_PREVIOUS_MATCH) {
    if (pos != m->end_of_previous_match) {
      goto fail;
    }
    NEXT();
  }

  INSN(PEEK) {
    const uint8_t* table = ink_str_bytes(prog, ARG(PEEK, PEEK));
    if ((table[pos < len ? str[pos] : INK_PEEK_SIZE - 1] & 1) == 0) {
      goto fail;
    }
    NEXT();
  }

  INSN(WORD_BOUNDARY) {
    if (!ink_word_boundary(&prog->sets[ARG(WORD_BOUNDARY, WORD)], m->s, ascii, str, len, pos)) {
      goto fail;
    }
    NEXT();
  }

  INSN(NOT_WORD_BOUNDARY) {
    if (ink_word_boundary(&prog->sets[ARG(NOT_WORD_BOUNDARY, WORD)], m->s, ascii, str, len, pos)) {
      goto fail;
    }
    NEXT();
  }

  INSN(GRAPHEME_BOUNDARY) {
    INSN_OUT(grapheme_boundary(m, true));
  }

  INSN(NOT_GRAPHEME_BOUNDARY) {
    INSN_OUT(grapheme_boundary(m, false));
  }

  INSN(CAPTURE_BEGIN) {
    uint32_t n = ARG(CAPTURE_BEGIN, GROUP);
    PUSH_TRAIL(INK_TRAIL_CAPTURE_ENTER, n, caps[2 * n], caps[2 * n + 1], FRAME(starts)[n]);
    caps[2 * n] = NK_UNSET;
    caps[2 * n + 1] = NK_UNSET;
    FRAME(starts)[n] = pos;
    NEXT();
  }

  INSN(CAPTURE_END) {
    uint32_t n = ARG(CAPTURE_END, GROUP);
    PUSH_TRAIL(INK_TRAIL_CAPTURE, n, caps[2 * n], caps[2 * n + 1], INK_TRAIL_SET_FORWARD);
    caps[2 * n] = FRAME(starts)[n];
    caps[2 * n + 1] = pos;
    if (UNLIKELY(prog->has_levels)) {
      vm_step_t step;
      CALL_OUT(step, set_level(m, n));
    }
    NEXT();
  }

  INSN(KEEP) {
    INSN_OUT(keep(m));
  }

  INSN(CAPTURE_END_BACK) {
    INSN_OUT(capture_end_back(m));
  }

  INSN(BACK_REF) {
    INSN_OUT(back_ref(m));
  }

  INSN(BACK_REF_BACK) {
    INSN_OUT(back_ref_back(m));
  }

  INSN(BACK_REF_FOLD) {
    INSN_OUT(back_ref_fold(m));
  }

  INSN(BACK_REF_FOLD_BACK) {
    INSN_OUT(back_ref_fold_back(m));
  }

  INSN(BACK_REF_LEVEL) {
    INSN_OUT(back_ref_level(m));
  }

  INSN(BACK_REF_LEVEL_BACK) {
    INSN_OUT(back_ref_level_back(m));
  }

  INSN(BACK_REF_LEVEL_FOLD) {
    INSN_OUT(back_ref_level_fold(m));
  }

  INSN(BACK_REF_LEVEL_FOLD_BACK) {
    INSN_OUT(back_ref_level_fold_back(m));
  }

  INSN(JUMP_IF_SET_LEVEL) {
    INSN_OUT(jump_if_set_level(m));
  }

  INSN(SHORTEST_MATCH_BEGIN) {
    INSN_OUT(shortest_match_begin(m));
  }

  INSN(SHORTEST_MATCH_FROM) {
    INSN_OUT(shortest_match_from(m));
  }

  INSN(SHORTEST_MATCH_END) {
    INSN_OUT(shortest_match_end(m));
  }

  INSN(BEFORE_SHORTEST_MATCH) {
    INSN_OUT(before_shortest_match(m));
  }

  INSN(LOOP_BEFORE_SHORTEST_MATCH) {
    MEMO_VISIT(ARG(LOOP_BEFORE_SHORTEST_MATCH, MEMO));
    INSN_OUT(loop_before_shortest_match(m));
  }

  INSN(CALL) {
    INSN_OUT(call(m));
  }

  INSN(RETURN) {
    INSN_OUT(return_from_call(m));
  }

  INSN(JUMP_IF_SET) {
    if (caps[2 * ARG(JUMP_IF_SET, GROUP)] == NK_UNSET) {
      NEXT();
    }
    TICK();
    pc = insns + ARG(JUMP_IF_SET, TARGET);
    DISPATCH();
  }

  INSN(REPEAT_INIT) {
    uint32_t k = ARG(REPEAT_INIT, REPEAT);
    PUSH_TRAIL(INK_TRAIL_COUNT, k, FRAME(counts)[k], 0, 0);
    FRAME(counts)[k] = 0;
    if (prog->repeats[k].checks_empty) {
      // So that the check of an empty iteration does not read those of an
      // earlier run of the repetition.
      PUSH_TRAIL(INK_TRAIL_LOOP, k, FRAME(loop_pos)[k], FRAME(loop_trail)[k], 0);
      FRAME(loop_pos)[k] = NK_UNSET;
    }
    NEXT();
  }

  INSN(REPEAT_GREEDY) {
    uint32_t k = ARG(REPEAT_GREEDY, REPEAT);
    const ink_repeat_t* rep = &prog->repeats[k];
    if (FRAME(counts)[k] >= rep->min) {
      if (FRAME(counts)[k] >= rep->max) {
        TICK();
        pc = insns + rep->exit;
        DISPATCH();
      }
      MEMO_VISIT(ARG(REPEAT_GREEDY, MEMO));
      PUSH_CHOICE(rep->exit, pos);
    }
    // LOOP_ENTER, without moving to it.
    if (rep->checks_empty) {
      PUSH_TRAIL(INK_TRAIL_LOOP, k, FRAME(loop_pos)[k], FRAME(loop_trail)[k], 0);
      FRAME(loop_pos)[k] = pos;
      FRAME(loop_trail)[k] = ttop;
    }
    pc += 2;
    DISPATCH();
  }

  INSN(REPEAT_RELUCTANT) {
    uint32_t k = ARG(REPEAT_RELUCTANT, REPEAT);
    const ink_repeat_t* rep = &prog->repeats[k];
    if (FRAME(counts)[k] < rep->min) {
      NEXT();
    }
    if (FRAME(counts)[k] < rep->max) {
      MEMO_VISIT(ARG(REPEAT_RELUCTANT, MEMO));
      PUSH_CHOICE(AFTER(REPEAT_RELUCTANT), pos);
    }
    TICK();
    pc = insns + rep->exit;
    DISPATCH();
  }

  INSN(LOOP_ENTER) {
    uint32_t k = ARG(LOOP_ENTER, REPEAT);
    if (!prog->repeats[k].checks_empty) {
      NEXT();
    }
    PUSH_TRAIL(INK_TRAIL_LOOP, k, FRAME(loop_pos)[k], FRAME(loop_trail)[k], 0);
    FRAME(loop_pos)[k] = pos;
    FRAME(loop_trail)[k] = ttop;
    NEXT();
  }

  INSN(REPEAT_END) {
    TICK();
    uint32_t k = ARG(REPEAT_END, REPEAT);
    const ink_repeat_t* rep = &prog->repeats[k];
    if (rep->checks_empty && FRAME(counts)[k] >= rep->min && pos == FRAME(loop_pos)[k]) {
      vm_step_t step;
      CALL_OUT(step, empty_iteration(m, k));
      if (step == VM_NEXT) {
        DISPATCH();
      }
      rep = &prog->repeats[k];
    }
    if (rep->min != 0 || rep->max != INK_REPEAT_INFINITE) {
      PUSH_TRAIL(INK_TRAIL_COUNT, k, FRAME(counts)[k], 0, 0);
      FRAME(counts)[k]++;
    }
    pc = insns + ARG(REPEAT_END, HEAD);
    DISPATCH();
  }

  INSN(ATOMIC_BEGIN) {
    uint32_t k = ARG(ATOMIC_BEGIN, ATOMIC);
    FRAME(atomics)[2 * k] = ctop;
    FRAME(atomics)[2 * k + 1] = m->st->memo.top;
    NEXT();
  }

  INSN(ATOMIC_END) {
    uint32_t k = ARG(ATOMIC_END, ATOMIC);
    size_t height = FRAME(atomics)[2 * k];
    if (UNLIKELY(m->memo_on)) {
      CALL_OUT_VOID(memo_commit_atomic(m, k, height));
    }
    if (height < ctop) {
      ctop = height;
    }
    NEXT();
  }

  INSN(LOOK_BEGIN) {
    INSN_OUT(look_begin(m));
  }

  INSN(LOOK_END) {
    INSN_OUT(look_end(m));
  }

  INSN(NEG_LOOK_BEGIN) {
    INSN_OUT(neg_look_begin(m));
  }

  INSN(NEG_LOOK_END) {
    INSN_OUT(neg_look_end(m));
  }

  INSN(SEARCH_NEXT) {
    uint8_t next = prog->search_next;
    if (pos >= len) {
      goto search_end;
    }
    if (next == INK_SEARCH_NEXT_SKIP) {
      CALL_OUT_VOID(next_line(m));
      if (pos == SIZE_MAX) {
        goto search_end;
      }
      next = INK_SEARCH_NEXT_PREFILTER;
    } else {
      size_t clen;
      ink_read_char(m->s, ascii, str, len, pos, &clen);
      pos += clen;
    }
    // The next position, unless the table of the prefilter lets it through
    // and the needle found last is still after it.
    if (
      next == INK_SEARCH_NEXT_PREFILTER || prog->prefilter_table[pos < len ? str[pos] : INK_PEEK_SIZE - 1] == 0 ||
      pos > m->cursor->needle_limit
    ) {
      size_t from = pos;
      pos = next == INK_SEARCH_NEXT_PREFILTER
              ? ink_prefilter_next(prog, m->s, ascii, str, len, pos, m->end_of_previous_match, m->cursor)
              : ink_prefilter_next_table(prog, m->s, ascii, str, len, pos, m->cursor);
      if (pos == SIZE_MAX) {
        TICKS(len - from);
        goto search_end;
      }
      TICKS(pos - from);
    }
    m->start = pos;
    if (UNLIKELY(m->memo_on) && !prog->memo_backward) {
      CALL_OUT_VOID(memo_release_below_start(m));
    }
    PUSH_CHOICE(m->bottom, pos);
    pc = insns;
    DISPATCH();
  }

  INSN(NO_MATCH) {
    *m->result = RUN_NO_MATCH;
    SAVE_COUNTS();
    return NK_SUCCESS;
  }

  INSN(RUN_BACK) {
    size_t from = REGS(run)[0];
    const ink_insn_t* loop = insns + REGS(run)[1];
    ink_insn_slot_t peek =
      ink_insn_op(loop) == INK_OP_LOOP_SET ? INK_ARG_LOOP_SET_PEEK : INK_ARG_LOOP_BEFORE_SHORTEST_MATCH_PEEK;
    const uint8_t* table = ink_str_bytes(prog, ink_insn_slot(loop, peek));
    while (pos > from) {
      TICK();
      if (UNLIKELY(m->back_linear)) {
        vm_step_t step;
        CALL_OUT(step, run_back_head_linear(m, from));
      } else if (m->ascii_self_sync && str[pos - 1] < 0x80) {
        pos--;
      } else {
        pos = from + nk_scheme_char_head_inline(m->s, str + from, len - from, pos - 1 - from);
      }
      if ((table[str[pos]] & 2) != 0) {
        if (pos > from) {
          PUSH_CHOICE(m->run_back, pos);
        }
        pc = loop + UNITS_LOOP_SET;
        DISPATCH();
      }
    }
    goto fail;
  }

  VM_END

search_end:
  if (m->cursor != NULL && m->cursor->err != NK_SUCCESS) {
    m->err = m->cursor->err;
    goto error;
  }
  *m->result = RUN_NO_MATCH;
  SAVE_COUNTS();
  return NK_SUCCESS;

visit:
  INSN_OUT(memo_visit(m));

fail:
  TICK();
  ctop--;
  if (UNLIKELY(m->memo_on)) {
    vm_step_t step;
    CALL_OUT(step, memo_settle_failed(m));
  }
  {
    const ink_choice_t* c = &choices[ctop];
    while (ttop > c->trail) {
      const ink_trail_t* e = &trail[--ttop];
      switch ((ink_trail_kind_t)e->kind) {
        case INK_TRAIL_CAPTURE_ENTER:
          FRAME(starts)[e->index] = e->c;
          caps[2 * e->index] = e->a;
          caps[2 * e->index + 1] = e->b;
          break;
        case INK_TRAIL_CAPTURE:
          caps[2 * e->index] = e->a;
          caps[2 * e->index + 1] = e->b;
          break;
        case INK_TRAIL_LOOP:
          FRAME(loop_pos)[e->index] = e->a;
          FRAME(loop_trail)[e->index] = e->b;
          break;
        case INK_TRAIL_COUNT:
          FRAME(counts)[e->index] = e->a;
          break;
        case INK_TRAIL_RUN:
          REGS(run)[0] = e->a;
          REGS(run)[1] = e->b;
          break;
        case INK_TRAIL_LEVEL:
        case INK_TRAIL_CALL:
        case INK_TRAIL_RETURN:
          CALL_OUT_VOID(undo_frame(m));
          c = &choices[ctop];
          break;
      }
    }
    pos = c->pos;
    pc = insns + c->pc;
  }
  DISPATCH();

error:
  SAVE_COUNTS();
  return m->err;

#undef SPILL
#undef RELOAD
#undef CALL_OUT
#undef CALL_OUT_VOID
#undef INSN_OUT
#undef UNLIKELY
#undef PUSH_CHOICE
#undef PUSH_TRAIL
#undef PUSH_EXITS
#undef INSN
#undef DISPATCH
#undef VM_BEGIN
#undef VM_END
#undef NEXT
#undef NEXT_OF
#undef TICK
#undef TICKS
#undef SAVE_COUNTS
#undef MEMO_VISIT
}

VM_COLD static nk_error_t one_pass_interrupt_point(const ink_program_body_t* prog, ink_match_state_t* st) {
  if (prog->fast_compile) {
    ink_program_add_ticks(st->program, INK_INTERRUPT_POINT_TICKS - st->interrupt.ticks);
  }
  st->interrupt.ticks = 0;
  nk_error_t err = ink_interrupt_point(&st->interrupt);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (
    prog->fast_compile && st->program->full_compile_ops != NULL &&
    ink_program_accumulated_ticks(st->program) > st->match_options->upgrade_ticks
  ) {
    return INK_ERR_UPGRADE_NEEDED;
  }
  return NK_SUCCESS;
}

// It ticks where `ink_vm_run` would, so that both reach the same interrupt points.
VM_LOOP_ATTRIBUTES INK_VM_DIRECT_CALLS_ONLY nk_error_t ink_vm_match_one_pass(
  const ink_program_body_t* prog,
  ink_match_state_t* st,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t end_of_previous_match,
  nk_match_t* match,
  bool* matched
) {
  nk_scheme_t s = prog->enc->scheme;
  bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  nk_span_t groups[INK_ONE_PASS_MAX_GROUPS + 1];
  for (size_t i = 1; i <= prog->num_captures; i++) {
    groups[i] = (nk_span_t){NK_UNSET, NK_UNSET};
  }
  const ink_insn_t* insns = prog->insns;
  const ink_insn_t* pc = insns;
  size_t pos = start;
  size_t ticks_left = INK_INTERRUPT_POINT_TICKS - st->interrupt.ticks;
  nk_error_t err = NK_SUCCESS;

#define UNLIKELY(cond) (!NARAKU_LIKELY(!(cond)))
#if VM_THREADED
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-designator"
#pragma clang diagnostic ignored "-Winitializer-overrides"
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#endif
  static const void* const labels[INK_OP_ALL_COUNT] = {
    [0 ... INK_OP_ALL_COUNT - 1] = &&fail,
    [INK_OP_MATCH] = &&L_MATCH,
    [INK_OP_JUMP] = &&L_JUMP,
    [INK_OP_LOOP_SET] = &&L_LOOP_SET,
    [INK_OP_SPLIT_PEEK] = &&L_SPLIT_PEEK,
    [INK_OP_MEMO] = &&L_MEMO,
    [INK_OP_STR] = &&L_STR,
    [INK_OP_SET] = &&L_SET,
    [INK_OP_ANY] = &&L_ANY,
    [INK_OP_ANY_BUT_NEWLINE] = &&L_ANY_BUT_NEWLINE,
    [INK_OP_STR_FOLD] = &&L_STR_FOLD,
    [INK_OP_BEGIN_LINE] = &&L_BEGIN_LINE,
    [INK_OP_END_LINE] = &&L_END_LINE,
    [INK_OP_BEGIN_STRING] = &&L_BEGIN_STRING,
    [INK_OP_END_STRING] = &&L_END_STRING,
    [INK_OP_END_STRING_LOOSE] = &&L_END_STRING_LOOSE,
    [INK_OP_END_PREVIOUS_MATCH] = &&L_END_PREVIOUS_MATCH,
    [INK_OP_PEEK] = &&L_PEEK,
    [INK_OP_WORD_BOUNDARY] = &&L_WORD_BOUNDARY,
    [INK_OP_NOT_WORD_BOUNDARY] = &&L_NOT_WORD_BOUNDARY,
    [INK_OP_CAPTURE_BEGIN] = &&L_CAPTURE_BEGIN,
    [INK_OP_CAPTURE_END] = &&L_CAPTURE_END,
  };
#if defined(__clang__)
#pragma clang diagnostic pop
#else
#pragma GCC diagnostic pop
#endif
#define INSN(NAME) L_##NAME:
#define DISPATCH() goto* labels[ink_insn_op(pc)]
#define VM_BEGIN {
#define VM_END }
#else
#define INSN(NAME) case INK_OP_##NAME:
#define DISPATCH() goto dispatch
#define VM_BEGIN \
  dispatch:      \
  switch (ink_insn_op(pc)) {
#define VM_END \
  default:     \
    goto fail; \
    }
#endif
#define TICK()                                                                  \
  do {                                                                          \
    if (UNLIKELY(--ticks_left == 0)) {                                          \
      ticks_left = INK_INTERRUPT_POINT_TICKS;                                   \
      if (UNLIKELY((err = one_pass_interrupt_point(prog, st)) != NK_SUCCESS)) { \
        goto end;                                                               \
      }                                                                         \
    }                                                                           \
  } while (0)
#define NEXT()  \
  do {          \
    pc++;       \
    DISPATCH(); \
  } while (0)
#define NEXT_OF(NAME)   \
  do {                  \
    pc += UNITS_##NAME; \
    DISPATCH();         \
  } while (0)

  DISPATCH();
  VM_BEGIN

  INSN(MATCH) {
    if (match != NULL) {
      groups[0] = (nk_span_t){start, pos};
      memcpy(match->captures, groups, (prog->num_captures + 1) * sizeof(nk_span_t));
      match->tried_at = start;
    }
    *matched = true;
    goto end;
  }

  INSN(JUMP) {
    TICK();
    pc = insns + ARG(JUMP, TARGET);
    DISPATCH();
  }

  // Greedy: where the run of the set stops at a character after which the loop
  // cannot go on, it goes back to its last exit, which only a match follows.
  INSN(LOOP_SET) {
    const uint8_t* table = ink_str_bytes(prog, ARG(LOOP_SET, PEEK));
    const ink_code_set_t* set = &prog->sets[ARG(LOOP_SET, SET)];
    // Without the match, the program is `one_pass_exists`, where an exit ends the try.
    if (UNLIKELY(match == NULL) && (table[pos < len ? str[pos] : INK_PEEK_SIZE - 1] & 2) != 0) {
      NEXT_OF(LOOP_SET);
    }
    size_t last_exit = SIZE_MAX;
    for (;;) {
      uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
      if ((ways & 1) != 0 && pos < len) {
        size_t clen;
        if (ink_set_has(set, ink_read_char(s, ascii, str, len, pos, &clen))) {
          if ((ways & 2) != 0) {
            last_exit = pos;
          }
          TICK();
          pos += clen;
          continue;
        }
      }
      if ((ways & 2) != 0) {
        NEXT_OF(LOOP_SET);
      }
      if (last_exit == SIZE_MAX) {
        goto fail;
      }
      TICK();
      pos = last_exit;
      NEXT_OF(LOOP_SET);
    }
  }

  INSN(SPLIT_PEEK) {
    const uint8_t* table = ink_str_bytes(prog, ARG(SPLIT_PEEK, PEEK));
    uint8_t ways = table[pos < len ? str[pos] : INK_PEEK_SIZE - 1];
    if ((ways & 1) != 0) {
      NEXT();
    }
    if (ways == 0) {
      goto fail;
    }
    TICK();
    pc = insns + ARG(SPLIT_PEEK, TARGET);
    DISPATCH();
  }

  INSN(MEMO) {
    NEXT();
  }

  INSN(STR) {
    const uint8_t* bytes = ink_str_bytes(prog, ARG(STR, STR));
    size_t n = prog->strs[ARG(STR, STR)].len;
    if (len - pos < n || str[pos] != bytes[0] || (n > 1 && memcmp(str + pos + 1, bytes + 1, n - 1) != 0)) {
      goto fail;
    }
    pos += n;
    NEXT();
  }

  INSN(SET) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    uint32_t c = ink_read_char(s, ascii, str, len, pos, &clen);
    if (!ink_set_has(&prog->sets[ARG(SET, SET)], c)) {
      goto fail;
    }
    pos += clen;
    NEXT();
  }

  INSN(ANY) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    ink_read_char(s, ascii, str, len, pos, &clen);
    pos += clen;
    NEXT();
  }

  INSN(ANY_BUT_NEWLINE) {
    if (pos >= len) {
      goto fail;
    }
    size_t clen;
    if (ink_read_char(s, ascii, str, len, pos, &clen) == INK_NEWLINE) {
      goto fail;
    }
    pos += clen;
    NEXT();
  }

  INSN(STR_FOLD) {
    pos = str_fold_end(prog, s, ascii, pc, str, len, pos);
    if (pos == SIZE_MAX) {
      goto fail;
    }
    NEXT();
  }

  INSN(BEGIN_LINE) {
    if (pos != 0 && (pos == len || ink_char_before(s, ascii, str, len, pos) != INK_NEWLINE)) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_LINE) {
    size_t clen;
    if (pos != len && ink_read_char(s, ascii, str, len, pos, &clen) != INK_NEWLINE) {
      goto fail;
    }
    NEXT();
  }

  INSN(BEGIN_STRING) {
    if (pos != 0) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_STRING) {
    if (pos != len) {
      goto fail;
    }
    NEXT();
  }

  INSN(END_STRING_LOOSE) {
    if (pos != len) {
      size_t clen;
      if (ink_read_char(s, ascii, str, len, pos, &clen) != INK_NEWLINE || pos + clen != len) {
        goto fail;
      }
    }
    NEXT();
  }

  INSN(END_PREVIOUS_MATCH) {
    if (pos != end_of_previous_match) {
      goto fail;
    }
    NEXT();
  }

  INSN(PEEK) {
    const uint8_t* table = ink_str_bytes(prog, ARG(PEEK, PEEK));
    if ((table[pos < len ? str[pos] : INK_PEEK_SIZE - 1] & 1) == 0) {
      goto fail;
    }
    NEXT();
  }

  INSN(WORD_BOUNDARY) {
    if (!ink_word_boundary(&prog->sets[ARG(WORD_BOUNDARY, WORD)], s, ascii, str, len, pos)) {
      goto fail;
    }
    NEXT();
  }

  INSN(NOT_WORD_BOUNDARY) {
    if (ink_word_boundary(&prog->sets[ARG(NOT_WORD_BOUNDARY, WORD)], s, ascii, str, len, pos)) {
      goto fail;
    }
    NEXT();
  }

  // A try that begins a group ends it before the match, as no jump leaves the
  // code of a group.
  INSN(CAPTURE_BEGIN) {
    groups[ARG(CAPTURE_BEGIN, GROUP)].begin = pos;
    NEXT();
  }

  INSN(CAPTURE_END) {
    groups[ARG(CAPTURE_END, GROUP)].end = pos;
    NEXT();
  }

  VM_END

fail:
  // The bottom choice.
  TICK();
end:
  {
    uint32_t ticks = (uint32_t)(INK_INTERRUPT_POINT_TICKS - ticks_left);
    if (prog->fast_compile) {
      ink_program_add_ticks(st->program, ticks - st->interrupt.ticks);
    }
    st->interrupt.ticks = ticks;
  }
  return err;

#undef UNLIKELY
#undef INSN
#undef DISPATCH
#undef VM_BEGIN
#undef VM_END
#undef TICK
#undef NEXT
#undef NEXT_OF
}
#undef ARG
#undef REGS
#undef FRAME
#undef AFTER

#else

INK_VM_DIRECT_CALLS_ONLY nk_error_t ink_vm_run(
  const ink_program_body_t* prog,
  ink_match_state_t* st,
  ink_program_cache_t* cache,
  const ink_reg_layout_t* layout,
  const uint8_t* str,
  size_t len,
  size_t start,
  size_t end_of_previous_match,
  ink_prefilter_cursor_t* cursor,
  size_t skipped,
  bool regs_ready,
  size_t* matched_at,
  run_result_t* result
);

#endif

// ============================================================================
//
// Searching
//
// ============================================================================

static bool uses_absences(const ink_program_body_t* prog) {
  return prog->num_shortest_matches > 0 && prog->memo_all_keys > 0;
}

static void begin_memo(const ink_program_body_t* prog, ink_match_state_t* state) {
  switch (state->match_options->memo_table) {
    case NK_MEMO_TABLE_STRATEGY_KEEP_ALL:
      state->memo.keeps = true;
      state->memo.off = false;
      state->memo.gives_up = false;
      break;
    case NK_MEMO_TABLE_STRATEGY_EVICT:
      state->memo.keeps = false;
      state->memo.off = false;
      state->memo.gives_up = false;
      break;
    case NK_MEMO_TABLE_STRATEGY_NONE:
      state->memo.keeps = false;
      state->memo.off = true;
      state->memo.gives_up = false;
      break;
    case NK_MEMO_TABLE_STRATEGY_AUTO:
    default:
      state->memo.keeps = prog->memo_linear;
      state->memo.off = false;
      state->memo.gives_up = !prog->memo_linear && state->memo_mode == INK_MEMO_AUTO;
      break;
  }
}

// Whether a matching by the program reads or counts in the memo table.
static bool uses_memo(const ink_program_body_t* prog) {
  return prog->memo_all_keys > 0 || prog->fast_compile;
}

NARAKU_INLINE nk_error_t prepare(const ink_program_body_t* prog, ink_match_state_t* state) {
  if (uses_memo(prog)) {
    begin_memo(prog, state);
  }
  if (state->regs_cap < prog->layout.total) {
    return ink_match_state_reserve(state, (void**)&state->regs, &state->regs_cap, prog->layout.total, sizeof(size_t));
  }
  return NK_SUCCESS;
}

static void fill_match(const ink_program_body_t* prog, const ink_match_state_t* state, size_t at, nk_match_t* match) {
  if (match == NULL) {
    return;
  }
  match->captures[0] = (nk_span_t){state->regs[0], state->regs[1]};
#if INK_SEARCH_WHOLE_MATCH_ONLY
  (void)prog;
#else
  if (prog->num_captures > 0) {
    memcpy(match->captures + 1, state->regs + 2, prog->num_captures * sizeof(nk_span_t));
  }
#endif
  match->tried_at = at;
}

static nk_error_t match_at(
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
) {
  nk_error_t err = regs_ready ? NK_SUCCESS : prepare(prog, state);
  if (err != NK_SUCCESS) {
    return err;
  }
  bool memo = uses_memo(prog);
  if (memo) {
    ink_memo_begin_search(state, prog, len, pos, end_of_previous_match, again ? INK_MEMO_AGAIN_BEFORE : INK_MEMO_FRESH);
  }
  if (uses_absences(prog)) {
    err = ink_absences_begin_search(state, prog, len, pos, again);
  }
  run_result_t result;
  size_t at;
  if (err == NK_SUCCESS) {
    err = ink_vm_run(
      prog,
      state,
      cache,
      &prog->layout,
      str,
      len,
      pos,
      end_of_previous_match,
      NULL,
      0,
      regs_ready,
      &at,
      &result
    );
  }
  if (err == NK_SUCCESS && result == RUN_MATCH) {
    fill_match(prog, state, at, match);
    *matched = true;
  }
  if (memo) {
    ink_memo_end_search(state, err, *matched);
  }
  return err;
}

static nk_error_t search(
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
  nk_error_t err = prepare(prog, state);
  if (err != NK_SUCCESS) {
    return err;
  }
  bool memo = uses_memo(prog);
  if (memo) {
    ink_memo_begin_search(
      state,
      prog,
      len,
      start,
      end_of_previous_match,
      again ? INK_MEMO_AGAIN_AFTER : INK_MEMO_FRESH
    );
  }
  nk_scheme_t s = prog->enc->scheme;
  bool ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  ink_prefilter_cursor_t cursor;
  size_t first = SIZE_MAX;
  if (ink_prefilter_begin(prog, len, last_start, &state->interrupt, &cursor)) {
    first = (prog->prefilter.flags & INK_PREFILTER_HEAD_BY_UNITS) != 0
              ? ink_prefilter_next_by_units(prog, s, ascii, str, len, start, end_of_previous_match, &cursor)
              : ink_prefilter_next(prog, s, ascii, str, len, start, end_of_previous_match, &cursor);
  }
  run_result_t result = RUN_NO_MATCH;
  size_t at;
  if (first != SIZE_MAX) {
    if (uses_absences(prog)) {
      err = ink_absences_begin_search(state, prog, len, first, again);
    }
    if (err == NK_SUCCESS) {
      err = ink_vm_run(
        prog,
        state,
        cache,
        &prog->layout,
        str,
        len,
        first,
        end_of_previous_match,
        &cursor,
        first - start,
        false,
        &at,
        &result
      );
    }
  } else {
    err = cursor.err;
    if (prog->fast_compile) {
      ink_program_add_ticks(state->program, len - start);
    }
  }
  if (err == NK_SUCCESS && result == RUN_MATCH) {
    fill_match(prog, state, at, match);
    *matched = true;
  }
  if (memo) {
    ink_memo_end_search(state, err, *matched);
  }
  return err;
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
nk_error_t ink_vm_find_at(
#else
nk_error_t ink_vm_match_at(
#endif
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
  ink_vm_stacks_t stacks;
  ink_match_state_begin_stacks(state, &stacks);
  nk_error_t err = match_at(prog, state, cache, str, len, pos, end_of_previous_match, again, false, match, matched);
  ink_match_state_end_stacks(state);
  return err;
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
nk_error_t ink_vm_find_at_in_stacks(
#else
nk_error_t ink_vm_match_at_in_stacks(
#endif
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
) {
  return match_at(prog, state, cache, str, len, pos, end_of_previous_match, again, regs_ready, match, matched);
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
nk_error_t ink_vm_find(
#else
nk_error_t ink_vm_search(
#endif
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
  ink_vm_stacks_t stacks;
  ink_match_state_begin_stacks(state, &stacks);
  nk_error_t err =
    search(prog, state, cache, str, len, start, last_start, end_of_previous_match, again, match, matched);
  ink_match_state_end_stacks(state);
  return err;
}
