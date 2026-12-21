// The Pike VM: the threads of the NFA in the order of their priorities. A list
// has at most one thread at each state, the first that reached it, as the paths
// of the others from it have lower priorities. The threads share their slots by
// reference counts.

#include <naraku/internal/allocator.h>
#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/nfa.h>
#include <naraku/internal/engine/prefilter.h>
#include <naraku/internal/engine/read.h>
#include <naraku/scheme.h>

#include <string.h>

// 1 makes the search `ink_pike_find`, which sets only the whole match.
#ifndef INK_SEARCH_WHOLE_MATCH_ONLY
#define INK_SEARCH_WHOLE_MATCH_ONLY 0
#endif

#if !INK_SEARCH_WHOLE_MATCH_ONLY

void ink_pike_buffers_free(ink_pike_buffers_t* buf) {
  if (buf != NULL) {
    NARAKU_XFREE_SIZED(buf, sizeof(ink_pike_buffers_t) + buf->bytes);
  }
}

#endif

static void free_table(ink_pike_classes_t* classes) {
  if (classes->bytes != 0) {
    NARAKU_XFREE_SIZED(classes->rows, classes->bytes);
  }
  classes->rows = NULL;
  classes->slots = NULL;
  classes->num_rows = 0;
  classes->cap_rows = 0;
  classes->bytes = 0;
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

void ink_pike_classes_free(ink_pike_classes_t* classes) {
  free_table(classes);
  classes->prog = NULL;
}

#endif

static bool take(size_t* offset, size_t count, size_t size, size_t align, size_t* at) {
  size_t begin = (*offset + align - 1) / align * align;
  if (begin < *offset || (size != 0 && count > (SIZE_MAX - begin) / size)) {
    return false;
  }
  *at = begin;
  *offset = begin + count * size;
  return true;
}

// More than a search refers to at once.
static size_t pool_arrays(size_t states) {
  return 2 * states + 2;
}

static nk_error_t reserve(ink_pike_buffers_t** bufs, size_t states, size_t slots, size_t limit) {
  ink_pike_buffers_t* buf = *bufs;
  if (buf != NULL && states <= buf->cap_states && slots <= buf->cap_slots && buf->bytes <= limit) {
    return NK_SUCCESS;
  }
  size_t size = sizeof(ink_pike_buffers_t);
  size_t marks_at[2], threads_at[2], stack_at, pool_at, refs_at, free_at, best_at;
  bool fits = states < (SIZE_MAX - 2) / 2 && states < UINT32_MAX;
  size_t arrays = fits ? pool_arrays(states) : 0;
  fits = fits && (slots == 0 || arrays <= SIZE_MAX / slots);
  for (int l = 0; l < 2 && fits; l++) {
    fits = take(&size, states, sizeof(uint32_t), 8, &marks_at[l]) &&
           take(&size, states, sizeof(ink_pike_thread_t), 8, &threads_at[l]);
  }
  fits = fits && take(&size, states + 1, sizeof(ink_pike_frame_t), 8, &stack_at) &&
         take(&size, arrays * slots, sizeof(size_t), 8, &pool_at) &&
         take(&size, arrays, sizeof(uint32_t), 8, &refs_at) && take(&size, arrays, sizeof(uint32_t), 8, &free_at) &&
         take(&size, slots, sizeof(size_t), 8, &best_at);
  if (!fits || size - sizeof(ink_pike_buffers_t) > limit) {
    return NK_ERR_MATCH_STACK_LIMIT_EXCEEDED;
  }
  uint8_t* block = NARAKU_XMALLOC(size);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  ink_pike_buffers_free(buf);
  buf = (ink_pike_buffers_t*)(void*)block;
  for (int l = 0; l < 2; l++) {
    buf->marks[l] = (uint32_t*)(void*)(block + marks_at[l]);
    buf->threads[l] = (ink_pike_thread_t*)(void*)(block + threads_at[l]);
    memset(buf->marks[l], 0, states * sizeof(uint32_t));
  }
  buf->stack = (ink_pike_frame_t*)(void*)(block + stack_at);
  buf->pool = (size_t*)(void*)(block + pool_at);
  buf->refs = (uint32_t*)(void*)(block + refs_at);
  buf->free_list = (uint32_t*)(void*)(block + free_at);
  buf->best = (size_t*)(void*)(block + best_at);
  buf->cap_states = states;
  buf->cap_slots = slots;
  buf->bytes = size - sizeof(ink_pike_buffers_t);
  buf->stamp = 0;
  *bufs = buf;
  return NK_SUCCESS;
}

static nk_error_t prepare_classes(ink_pike_classes_t* classes, const ink_program_body_t* prog) {
  size_t states = prog->nfa.num_states;
  uint32_t count = prog->alphabet.num_classes;
  if (classes->prog != prog) {
    free_table(classes);
    classes->prog = prog;
  }
  if (classes->rows != NULL || count == 0) {
    return NK_SUCCESS;
  }
  size_t words = states / 64 + 1;
  size_t slots = count * sizeof(uint32_t);
  if (words > SIZE_MAX / sizeof(uint64_t) || slots > classes->limit) {
    return NK_SUCCESS;
  }
  size_t row = words * sizeof(uint64_t);
  size_t cap = (classes->limit - slots) / row;
  if (cap == 0) {
    return NK_SUCCESS;
  }
  if (cap > count) {
    cap = count;
  }
  size_t bytes = cap * row + slots;
  uint8_t* block = NARAKU_XMALLOC(bytes);
  if (block == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  classes->states = states;
  classes->count = count;
  classes->rows = (uint64_t*)(void*)block;
  classes->slots = (uint32_t*)(void*)(block + cap * row);
  classes->words = words;
  classes->num_rows = 0;
  classes->cap_rows = cap;
  classes->bytes = bytes;
  memset(classes->slots, 0, slots);
  return NK_SUCCESS;
}

// An array of the pool has the slots of the groups, then the position the
// thread was tried from.
typedef struct {
  const ink_program_body_t* prog;
  const ink_nfa_state_t* states;
  ink_pike_buffers_t* buf;
  ink_pike_classes_t* classes;
  const uint8_t* str;
  size_t len;
  size_t end_of_previous_match;
  nk_scheme_t s;
  bool ascii;
  bool cow;
  size_t num_slots;
  size_t fresh;
  size_t num_arrays;
  size_t num_free;
  size_t ticks_left;
  uint32_t stamp[2];
  size_t count[2];
  ink_prefilter_cursor_t cursor;
  size_t range;
} pike_t;

// An invalid character reads as the code 0, by a set only.
static const uint64_t* make_row(pike_t* p, uint32_t c) {
  ink_pike_classes_t* b = p->classes;
  const ink_program_body_t* prog = p->prog;
  if (b->num_rows == b->cap_rows) {
    memset(b->slots, 0, b->count * sizeof(uint32_t));
    b->num_rows = 0;
    b->drops++;
  }
  size_t r = b->num_rows++;
  uint64_t* row = b->rows + r * b->words;
  bool valid = c != prog->alphabet.invalid;
  uint32_t code = prog->class_codes[c];
  memset(row, 0, b->words * sizeof(uint64_t));
  p->ticks_left = b->states >= p->ticks_left ? 0 : p->ticks_left - b->states;
  for (size_t s = 0; s < b->states; s++) {
    const ink_nfa_state_t* st = &p->states[s];
    uint32_t op = st->op & INK_NFA_OP_MASK;
    bool reads =
      op == INK_NFA_CODE ? valid && code == st->arg : op == INK_NFA_SET && ink_set_has(&prog->sets[st->arg], code);
    row[s / 64] |= (uint64_t)reads << (s % 64);
  }
  b->slots[c] = (uint32_t)r + 1;
  return row;
}

static inline const uint64_t* class_row(pike_t* p, uint32_t c) {
  ink_pike_classes_t* b = p->classes;
  uint32_t slot = b->slots[c];
  if (slot == 0) {
    return make_row(p, c);
  }
  return b->rows + (size_t)(slot - 1) * b->words;
}

static inline const uint64_t* row_at(pike_t* p, size_t pos, size_t* clen) {
  const ink_program_body_t* prog = p->prog;
  uint32_t c;
  if (p->ascii && p->str[pos] < 0x80) {
    *clen = 1;
    c = prog->ascii_classes[p->str[pos]];
  } else {
    nk_char_t ch = p->s == NK_SCHEME_UTF_8 ? nk_scheme_utf_8_next_inline(p->str + pos, p->len - pos)
                                           : nk_scheme_next(p->s, p->str + pos, p->len - pos);
    *clen = ch.len;
    c = ch.status == NK_CHAR_VALID ? ink_class_of_code(prog, ch.code, &p->range) : prog->alphabet.invalid;
  }
  return class_row(p, c);
}

static void clear_list(pike_t* p, int l) {
  ink_pike_buffers_t* b = p->buf;
  if (++b->stamp == 0) {
    memset(b->marks[0], 0, b->cap_states * sizeof(uint32_t));
    memset(b->marks[1], 0, b->cap_states * sizeof(uint32_t));
    p->stamp[1 - l] = 0;
    b->stamp = 1;
  }
  p->stamp[l] = b->stamp;
  p->count[l] = 0;
}

// `SIZE_MAX` if none is left, which the bound of the pool rules out.
static inline ink_pike_cap_t new_array(pike_t* p) {
  ink_pike_buffers_t* b = p->buf;
  ink_pike_cap_t a;
  if (p->num_free > 0) {
    a = b->free_list[--p->num_free];
  } else if (p->fresh < p->num_arrays) {
    a = p->fresh++;
  } else {
    return SIZE_MAX;
  }
  b->refs[a] = 1;
  return a;
}

static inline void retain(pike_t* p, ink_pike_cap_t cap) {
  if (p->cow) {
    p->buf->refs[cap]++;
  }
}

static inline void release(pike_t* p, ink_pike_cap_t cap) {
  if (p->cow && --p->buf->refs[cap] == 0) {
    p->buf->free_list[p->num_free++] = (uint32_t)cap;
  }
}

static bool holds(const pike_t* p, const ink_nfa_state_t* st, size_t pos) {
  const uint8_t* str = p->str;
  size_t len = p->len;
  size_t clen;
  switch ((ink_nfa_op_t)(st->op & INK_NFA_OP_MASK)) {
    case INK_NFA_BEGIN_LINE:
      // A newline that ends the string begins no line.
      return pos == 0 || (pos != len && ink_char_before(p->s, p->ascii, str, len, pos) == INK_NEWLINE);
    case INK_NFA_END_LINE:
      return pos == len || ink_read_char(p->s, p->ascii, str, len, pos, &clen) == INK_NEWLINE;
    case INK_NFA_BEGIN_STRING:
      return pos == 0;
    case INK_NFA_END_STRING:
      return pos == len;
    case INK_NFA_END_STRING_LOOSE:
      return pos == len || (ink_read_char(p->s, p->ascii, str, len, pos, &clen) == INK_NEWLINE && pos + clen == len);
    case INK_NFA_END_PREVIOUS_MATCH:
      return pos == p->end_of_previous_match;
    case INK_NFA_WORD_BOUNDARY:
      return ink_word_boundary(&p->prog->sets[st->arg], p->s, p->ascii, str, len, pos);
    case INK_NFA_NOT_WORD_BOUNDARY:
      return !ink_word_boundary(&p->prog->sets[st->arg], p->s, p->ascii, str, len, pos);
    case INK_NFA_PEEK:
      return (ink_str_bytes(p->prog, st->arg)[pos < len ? str[pos] : INK_PEEK_SIZE - 1] & 1) != 0;
    default:
      return false;
  }
}

// The caller gives its reference to `cap` if `owned`.
static nk_error_t add(pike_t* p, int l, uint32_t at, size_t pos, ink_pike_cap_t cap, bool owned) {
  ink_pike_buffers_t* b = p->buf;
  uint32_t* marks = b->marks[l];
  uint32_t stamp = p->stamp[l];
  ink_pike_thread_t* threads = b->threads[l];
  size_t count = p->count[l];
  size_t num_slots = p->num_slots;
  size_t top = 0;
  size_t alts = 0;
  nk_error_t err = NK_SUCCESS;
  uint32_t s = at;
  bool more = true;
  while (more && err == NK_SUCCESS) {
    bool goes_on = true;
    while (goes_on && marks[s] != stamp) {
      marks[s] = stamp;
      p->ticks_left = p->ticks_left == 0 ? 0 : p->ticks_left - 1;
      const ink_nfa_state_t* st = &p->states[s];
      switch ((ink_nfa_op_t)(st->op & INK_NFA_OP_MASK)) {
        case INK_NFA_CODE:
        case INK_NFA_SET:
        case INK_NFA_MATCH:
          threads[count++] = (ink_pike_thread_t){.state = s, .cap = cap};
          retain(p, cap);
          goes_on = false;
          break;
        case INK_NFA_FAIL:
          goes_on = false;
          break;
        case INK_NFA_SPLIT:
          b->stack[top++] = (ink_pike_frame_t){.state = st->arg, .owned = false, .cap = 0};
          alts++;
          s = st->next;
          break;
        case INK_NFA_SAVE:
          if (p->cow && b->pool[cap * num_slots + st->arg] != pos) {
            if (alts > 0 || !owned || b->refs[cap] != 1) {
              ink_pike_cap_t copy = new_array(p);
              if (copy == SIZE_MAX) {
                err = NK_ERR_MATCH_STACK_LIMIT_EXCEEDED;
                goes_on = false;
                break;
              }
              memcpy(b->pool + copy * num_slots, b->pool + cap * num_slots, num_slots * sizeof(size_t));
              p->ticks_left = num_slots >= p->ticks_left ? 0 : p->ticks_left - num_slots;
              if (alts > 0) {
                b->stack[top++] = (ink_pike_frame_t){.state = UINT32_MAX, .owned = owned, .cap = cap};
              } else if (owned) {
                release(p, cap);
              }
              cap = copy;
              owned = true;
            }
            b->pool[cap * num_slots + st->arg] = pos;
          }
          s = st->next;
          break;
        default:
          goes_on = holds(p, st, pos);
          s = st->next;
          break;
      }
    }
    more = false;
    while (top > 0 && !more) {
      ink_pike_frame_t f = b->stack[--top];
      if (f.state == UINT32_MAX) {
        if (owned) {
          release(p, cap);
        }
        cap = f.cap;
        owned = f.owned;
      } else {
        alts--;
        s = f.state;
        more = true;
      }
    }
  }
  if (owned) {
    release(p, cap);
  }
  p->count[l] = count;
  return err;
}

static inline uint32_t read_valid(const pike_t* p, size_t pos, size_t* clen, bool* valid) {
  if (p->ascii && p->str[pos] < 0x80) {
    *clen = 1;
    *valid = true;
    return p->str[pos];
  }
  nk_char_t c = p->s == NK_SCHEME_UTF_8 ? nk_scheme_utf_8_next_inline(p->str + pos, p->len - pos)
                                        : nk_scheme_next(p->s, p->str + pos, p->len - pos);
  *clen = c.len;
  *valid = c.status == NK_CHAR_VALID;
  return c.code;
}

// The positions are those that the virtual machine tries.
static size_t next_try(pike_t* p, size_t pos) {
  const ink_program_body_t* prog = p->prog;
  if (prog->search_next == INK_SEARCH_NEXT_SKIP) {
    return ink_prefilter_next(prog, p->s, p->ascii, p->str, p->len, pos, p->end_of_previous_match, &p->cursor);
  }
  return ink_prefilter_next_try(prog, p->s, p->ascii, p->str, p->len, pos, p->end_of_previous_match, &p->cursor);
}

// A pattern that begins with `.*` rules out the positions before the next
// line.
static size_t try_after(pike_t* p, size_t pos) {
  const ink_program_body_t* prog = p->prog;
  if (prog->search_next != INK_SEARCH_NEXT_SKIP) {
    return pos;
  }
  if ((prog->prefilter.flags & INK_PREFILTER_ONCE) != 0) {
    return SIZE_MAX;
  }
  size_t line = ink_next_line(prog, &p->cursor, p->s, p->ascii, p->str, p->len, pos);
  return line == SIZE_MAX ? SIZE_MAX : next_try(p, line);
}

static nk_error_t try_from(pike_t* p, int l, size_t pos) {
  ink_pike_cap_t cap = pos;
  if (p->cow) {
    cap = new_array(p);
    if (cap == SIZE_MAX) {
      return NK_ERR_MATCH_STACK_LIMIT_EXCEEDED;
    }
    size_t* slots = p->buf->pool + cap * p->num_slots;
    for (size_t i = 0; i < p->num_slots; i++) {
      slots[i] = NK_UNSET;
    }
    slots[0] = pos;
    slots[p->num_slots - 1] = pos;
    p->ticks_left = p->num_slots >= p->ticks_left ? 0 : p->ticks_left - p->num_slots;
  }
  return add(p, l, p->prog->nfa.start, pos, cap, true);
}

#if INK_SEARCH_WHOLE_MATCH_ONLY
nk_error_t ink_pike_find(
#else
nk_error_t ink_pike_search(
#endif
  const ink_program_body_t* prog,
  ink_pike_buffers_t** bufs,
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
) {
  *matched = false;
  const ink_nfa_t* nfa = &prog->nfa;
  size_t num_groups = 2 * (prog->num_captures + 1);
  // Without groups to record, a thread keeps where it was tried from in
  // place of its slots.
#if INK_SEARCH_WHOLE_MATCH_ONLY
  bool cow = prog->nfa_keeps;
#else
  bool cow = prog->nfa_saves;
#endif
  size_t num_slots = cow ? num_groups + 1 : 0;
  nk_error_t err = reserve(bufs, nfa->num_states, num_slots, stack_limit);
  if (err != NK_SUCCESS) {
    return err;
  }
  ink_pike_buffers_t* buf = *bufs;
  nk_scheme_t s = prog->enc->scheme;
  pike_t p = {
    .prog = prog,
    .states = nfa->states,
    .buf = buf,
    .classes = &cache->classes,
    .str = str,
    .len = len,
    .end_of_previous_match = end_of_previous_match,
    .s = s,
    .ascii = (prog->scheme_flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0,
    .cow = cow,
    .num_slots = num_slots,
    .fresh = 0,
    .num_arrays = cow ? pool_arrays(nfa->num_states) : 0,
    .num_free = 0,
    .ticks_left = INK_INTERRUPT_POINT_PIKE_TICKS - interrupt->ticks,
    .stamp = {0, 0},
    .count = {0, 0},
    .cursor = {.interrupt = interrupt, .scan_left = INK_INTERRUPT_POINT_SCAN_BYTES, .err = NK_SUCCESS},
    .range = 0,
  };
  // The next try, `SIZE_MAX` for none; one before `pos` is yet to be found.
  size_t want = start;
  if (!anchored) {
    if (!ink_prefilter_begin(prog, len, last_start, interrupt, &p.cursor)) {
      return NK_SUCCESS;
    }
    want = ink_prefilter_next(prog, s, p.ascii, str, len, start, end_of_previous_match, &p.cursor);
    if (want == SIZE_MAX) {
      return p.cursor.err;
    }
  }
  ink_pike_classes_t* classes = &cache->classes;
  bool by_classes;
  if (classes->frozen) {
    by_classes = classes->prog == prog && classes->rows != NULL && classes->num_rows == classes->count;
  } else {
    if ((err = prepare_classes(classes, prog)) != NK_SUCCESS) {
      return err;
    }
    by_classes = classes->rows != NULL;
  }
  // The search reports the match only when it ends without an error.
  bool found = false;
  ink_pike_cap_t best_cap = 0;
  size_t best_end = 0;
  int cur = 0;
  clear_list(&p, cur);
  size_t pos = want;
  for (;;) {
    if (p.ticks_left == 0) {
      if ((err = ink_interrupt_point(interrupt)) != NK_SUCCESS) {
        return err;
      }
      p.ticks_left = INK_INTERRUPT_POINT_PIKE_TICKS;
    }
    if (!found) {
      if (want < pos) {
        want = next_try(&p, pos);
      }
      if (want == pos) {
        if ((err = try_from(&p, cur, pos)) != NK_SUCCESS) {
          return err;
        }
        want = anchored ? SIZE_MAX : try_after(&p, pos);
      }
      if (p.cursor.err != NK_SUCCESS) {
        return p.cursor.err;
      }
    }
    if (p.count[cur] == 0) {
      if (found || pos >= len || want == SIZE_MAX) {
        break;
      }
      pos = want == pos ? ink_char_end(s, p.ascii, str, len, pos) : want;
      clear_list(&p, cur);
      continue;
    }
    size_t clen = 0;
    bool valid = false;
    uint32_t code = 0;
    const uint64_t* row = NULL;
    if (pos < len) {
      if (by_classes) {
        row = row_at(&p, pos, &clen);
      } else {
        code = read_valid(&p, pos, &clen, &valid);
      }
    }
    int next = 1 - cur;
    clear_list(&p, next);
    const ink_pike_thread_t* threads = buf->threads[cur];
    size_t count = p.count[cur];
    for (size_t i = 0; i < count; i++) {
      ink_pike_thread_t t = threads[i];
      const ink_nfa_state_t* st = &p.states[t.state];
      if ((st->op & INK_NFA_OP_MASK) == INK_NFA_MATCH) {
        if (cow) {
          memcpy(buf->best, buf->pool + t.cap * num_slots, num_slots * sizeof(size_t));
          p.ticks_left = num_slots >= p.ticks_left ? 0 : p.ticks_left - num_slots;
        }
        best_cap = t.cap;
        best_end = pos;
        found = true;
        for (size_t j = i; j < count; j++) {
          release(&p, threads[j].cap);
        }
        break;
      }
      if (pos < len) {
        bool reads;
        if (row != NULL) {
          reads = ((row[t.state / 64] >> (t.state % 64)) & 1) != 0;
        } else {
          reads = (st->op & INK_NFA_OP_MASK) == INK_NFA_CODE ? valid && code == st->arg
                                                             : ink_set_has(&prog->sets[st->arg], code);
        }
        if (reads) {
          if ((err = add(&p, next, st->next, pos + clen, t.cap, true)) != NK_SUCCESS) {
            return err;
          }
          continue;
        }
      }
      release(&p, t.cap);
    }
    if (pos >= len) {
      break;
    }
    cur = next;
    pos += clen;
  }
  if (found && match != NULL) {
#if INK_SEARCH_WHOLE_MATCH_ONLY
    match->captures[0].begin = cow ? buf->best[0] : best_cap;
    match->tried_at = cow ? buf->best[num_groups] : best_cap;
#else
    if (cow) {
      memcpy(match->captures, buf->best, num_groups / 2 * sizeof(nk_span_t));
      match->tried_at = buf->best[num_groups];
    } else {
      // The groups that the NFA does not record are not set.
      match->captures[0].begin = best_cap;
      for (size_t i = 1; i < num_groups / 2; i++) {
        match->captures[i] = (nk_span_t){NK_UNSET, NK_UNSET};
      }
      match->tried_at = best_cap;
    }
#endif
    match->captures[0].end = best_end;
  }
  interrupt->ticks = (uint32_t)(INK_INTERRUPT_POINT_PIKE_TICKS - p.ticks_left);
  *matched = found;
  return NK_SUCCESS;
}

#if !INK_SEARCH_WHOLE_MATCH_ONLY

nk_error_t ink_pike_complete(ink_pike_classes_t* classes, const ink_program_body_t* prog, bool* fits) {
  *fits = true;
  if (prog->nfa.num_states == 0 || prog->alphabet.num_classes == 0) {
    return NK_SUCCESS;
  }
  nk_error_t err = prepare_classes(classes, prog);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (classes->rows == NULL || classes->cap_rows < classes->count) {
    *fits = false;
    return NK_SUCCESS;
  }
  pike_t p = {.prog = prog, .states = prog->nfa.states, .classes = classes};
  for (uint32_t c = 0; c < classes->count; c++) {
    if (classes->slots[c] == 0) {
      make_row(&p, c);
    }
  }
  return NK_SUCCESS;
}

#endif
