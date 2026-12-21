#ifndef NARAKU_INTERNAL_ENGINE_PREFILTER_H
#define NARAKU_INTERNAL_ENGINE_PREFILTER_H

#include <naraku/internal/engine/engine.h>
#include <naraku/internal/engine/bytes.h>
#include <naraku/internal/engine/interrupt.h>
#include <naraku/internal/engine/read.h>
#include <naraku/scheme.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// An interrupt point that stops the search leaves its error in `err`, and the scan
// finds nothing (`SIZE_MAX`).
typedef struct {
  size_t low;
  size_t last;
  size_t needle_from;
  size_t needle_at;
  size_t needle_limit;
  ink_interrupt_state_t* interrupt;
  size_t scan_left;
  nk_error_t err;
} ink_prefilter_cursor_t;

static inline size_t ink_scan_end(const ink_prefilter_cursor_t* cur, size_t at, size_t end) {
  return end - at > cur->scan_left ? at + cur->scan_left : end;
}

static inline bool ink_scan_count(ink_prefilter_cursor_t* cur, size_t from, size_t to) {
  if (to - from < cur->scan_left) {
    cur->scan_left -= to - from;
    return true;
  }
  cur->scan_left = INK_INTERRUPT_POINT_SCAN_BYTES;
  cur->err = ink_interrupt_point(cur->interrupt);
  return cur->err == NK_SUCCESS;
}

// By the bytes alone: the position may not be a boundary of the characters.
size_t ink_needle_find(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t from
);

static inline size_t ink_scan_begin_back(const ink_prefilter_cursor_t* cur, size_t end) {
  return end > cur->scan_left ? end - cur->scan_left : 0;
}

static inline size_t ink_needle_find_back(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t upto
) {
  const ink_prefilter_t* pf = &prog->prefilter;
  const ink_str_t* s = &prog->strs[pf->str];
  const uint8_t* s_bytes = ink_str_bytes(prog, pf->str);
  if (pf->kind == INK_PREFILTER_LITERAL) {
    size_t n = s->len;
    if (len < n) {
      return SIZE_MAX;
    }
    size_t end = (upto < len - n ? upto : len - n) + 1;
    size_t k1 = pf->offset;
    size_t k2 = pf->offset2;
    while (end > 0) {
      size_t piece = ink_scan_begin_back(cur, end);
      size_t found = ink_rfind_pair(str, piece, end, k1, s_bytes[k1], k2, s_bytes[k2]);
      size_t next = found == SIZE_MAX ? piece : found;
      if (!ink_scan_count(cur, next, end)) {
        return SIZE_MAX;
      }
      if (found != SIZE_MAX && memcmp(str + found, s_bytes, n) == 0) {
        return found;
      }
      end = next;
    }
    return SIZE_MAX;
  }
  if (pf->kind == INK_PREFILTER_LITERALS) {
    size_t end = (upto < len ? upto : len) + 1;
    while (end > 0) {
      size_t piece = ink_scan_begin_back(cur, end);
      size_t found = ink_teddy_rfind(prog->prefilter_needle.teddy, s_bytes, str, len, piece, end - 1);
      if (!ink_scan_count(cur, found == SIZE_MAX ? piece : found, end)) {
        return SIZE_MAX;
      }
      if (found != SIZE_MAX) {
        return found;
      }
      end = piece;
    }
    return SIZE_MAX;
  }
  size_t n = s->len / 32;
  if (len < n) {
    return SIZE_MAX;
  }
  const uint8_t* sets = s_bytes;
  size_t at = upto < len - n ? upto : len - n;
  size_t counted = at;
  for (;;) {
    if (counted - at >= cur->scan_left) {
      if (!ink_scan_count(cur, at, counted)) {
        return SIZE_MAX;
      }
      counted = at;
    }
    size_t i = 0;
    while (i < n && ((sets[32 * i + (str[at + i] >> 3)] >> (str[at + i] & 7)) & 1) != 0) {
      i++;
    }
    if (i == n) {
      return ink_scan_count(cur, at, counted) ? at : SIZE_MAX;
    }
    size_t shift = at == 0 ? 1 : prog->prefilter_needle.shift[256 + str[at - 1]];
    if (shift > at) {
      break;
    }
    at -= shift;
  }
  (void)ink_scan_count(cur, at, counted);
  return SIZE_MAX;
}

static inline size_t ink_needle_after(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t from
) {
  if (cur->needle_from == SIZE_MAX || from < cur->needle_from || from > cur->needle_at) {
    cur->needle_from = from;
    cur->needle_at = ink_needle_find(prog, cur, str, len, from);
    size_t limit = cur->needle_at == SIZE_MAX ? 0 : cur->needle_at - prog->prefilter.min_distance;
    cur->needle_limit = limit < cur->last ? limit : cur->last;
  }
  return cur->needle_at;
}

#define INK_BOUNDARY_LOOKBACK 64

// The schemes of 16 and 32-bit units, whose heads `nk_scheme_char_head` finds
// from the unit at the position and the one before it.
static inline bool ink_heads_by_units(nk_scheme_t s) {
  switch (s) {
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      return true;
    default:
      return false;
  }
}

static inline size_t
ink_table_skip(const ink_program_body_t* prog, ink_prefilter_cursor_t* cur, const uint8_t* str, size_t len, size_t at) {
  if (at >= len) {
    return at;
  }
  const uint8_t* bytes = prog->prefilter_bytes;
  const uint8_t* table = prog->prefilter_table;
  if (prog->prefilter_num_bytes == 0) {
    return len;
  }
  for (;;) {
    size_t end = ink_scan_end(cur, at, len);
    size_t found;
    switch (prog->prefilter_num_bytes) {
      case 1:
      {
        const uint8_t* p = memchr(str + at, bytes[0], end - at);
        found = p == NULL ? end : (size_t)(p - str);
        break;
      }
      case 2:
        found = ink_find_byte2(str, end, at, bytes[0], bytes[1]);
        break;
      case 3:
        found = ink_find_byte3(str, end, at, bytes[0], bytes[1], bytes[2]);
        break;
      default:
        found = at;
        while (found < end && table[str[found]] == 0) {
          found++;
        }
        break;
    }
    if (!ink_scan_count(cur, at, found)) {
      return SIZE_MAX;
    }
    if (found < end || end == len) {
      return found;
    }
    at = end;
  }
}

// `known` must be a boundary at or before `at`.
static inline size_t ink_boundary_from(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t known,
  size_t at
) {
  if (at >= len) {
    return len;
  }
  if (prog->heads[str[at]]) {
    return at;
  }
  if (ink_heads_by_units(s)) {
    if (at - known > INK_BOUNDARY_LOOKBACK) {
      known = nk_scheme_char_head(s, str, len, at);
    }
  } else {
    size_t lo = at - known > INK_BOUNDARY_LOOKBACK ? at - INK_BOUNDARY_LOOKBACK : known;
    for (size_t i = at; i > lo; i--) {
      if (prog->heads[str[i - 1]]) {
        known = i - 1;
        break;
      }
    }
  }
  size_t from = known;
  while (known < at) {
    known = ink_char_end(s, ascii, str, len, known);
  }
  return ink_scan_count(cur, from, known) ? known : SIZE_MAX;
}

// As `^`, a newline that ends the string begins no line.
static inline bool
ink_line_head_at(const ink_program_body_t* prog, nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t at) {
  if (at == 0) {
    return true;
  }
  if (at == len) {
    return false;
  }
  return prog->newline_byte ? str[at - 1] == '\n' : ink_char_before(s, ascii, str, len, at) == INK_NEWLINE;
}

static inline size_t ink_next_line(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t at
) {
  if (prog->newline_byte) {
    while (at < len) {
      size_t end = ink_scan_end(cur, at, len);
      const uint8_t* found = memchr(str + at, '\n', end - at);
      size_t next = found == NULL ? end : (size_t)(found - str) + 1;
      if (!ink_scan_count(cur, at, next)) {
        return SIZE_MAX;
      }
      if (found != NULL) {
        return next;
      }
      at = end;
    }
    return SIZE_MAX;
  }
  size_t counted = at;
  while (at < len) {
    size_t clen;
    uint32_t c = ink_read_char(s, ascii, str, len, at, &clen);
    at += clen;
    if (c == INK_NEWLINE) {
      return ink_scan_count(cur, counted, at) ? at : SIZE_MAX;
    }
    if (at - counted >= cur->scan_left) {
      if (!ink_scan_count(cur, counted, at)) {
        return SIZE_MAX;
      }
      counted = at;
    }
  }
  (void)ink_scan_count(cur, counted, at);
  return SIZE_MAX;
}

static inline size_t ink_loop_run_start(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t at,
  size_t found
) {
  if ((prog->prefilter.flags & INK_PREFILTER_LOOP_BEFORE_NEEDLE) == 0) {
    return at;
  }
  size_t run = found;
  while (run > at && prog->prefilter_table[str[run - 1]] != 0) {
    run--;
  }
  return ink_scan_count(cur, run, found) ? run : SIZE_MAX;
}

// Without `needle`, also a position before which `INK_SEARCH_NEXT_NEEDLE`
// finds no needle.
NARAKU_INLINE size_t ink_prefilter_next_table_by(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t pos,
  ink_prefilter_cursor_t* cur,
  bool needle
) {
  const uint8_t* table = prog->prefilter_table;
  size_t known = pos;
  size_t at = pos < cur->low ? cur->low : pos;
  for (;;) {
    at = ink_table_skip(prog, cur, str, len, at);
    if (at > cur->last) {
      return SIZE_MAX;
    }
    if (at == len) {
      if (table[INK_PEEK_SIZE - 1] == 0) {
        return SIZE_MAX;
      }
    } else if (!prog->heads[str[at]]) {
      known = ink_boundary_from(prog, cur, s, ascii, str, len, known, at);
      if (known != at) {
        at = known;
        continue;
      }
    }
    if (needle && prog->search_next == INK_SEARCH_NEXT_NEEDLE) {
      uint32_t min = prog->prefilter.min_distance;
      size_t found = min > len - at ? SIZE_MAX : ink_needle_after(prog, cur, str, len, at + min);
      if (found == SIZE_MAX) {
        return SIZE_MAX;
      }
      size_t run = ink_loop_run_start(prog, cur, str, at, found);
      if (run != at) {
        at = run;
        continue;
      }
    }
    return at;
  }
}

NARAKU_INLINE size_t ink_prefilter_next_table(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t pos,
  ink_prefilter_cursor_t* cur
) {
  return ink_prefilter_next_table_by(prog, s, ascii, str, len, pos, cur, true);
}

NARAKU_INLINE size_t ink_prefilter_next(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t begin,
  ink_prefilter_cursor_t* cur
) {
  if (prog->search_next == INK_SEARCH_NEXT_TABLE || prog->search_next == INK_SEARCH_NEXT_NEEDLE) {
    return ink_prefilter_next_table(prog, s, ascii, str, len, pos, cur);
  }
  const ink_prefilter_t* pf = &prog->prefilter;
  size_t limit = SIZE_MAX;
  bool needle = false;
  switch (pf->kind) {
    case INK_PREFILTER_NONE:
      break;
    case INK_PREFILTER_BEGIN_STRING:
      limit = 0;
      break;
    case INK_PREFILTER_END_PREVIOUS_MATCH:
      // A search from after `begin` fails; one from before it is not cut.
      limit = begin;
      break;
    case INK_PREFILTER_LITERAL:
    case INK_PREFILTER_SETS:
    case INK_PREFILTER_LITERALS:
      needle = true;
      break;
  }
  size_t known = pos;
  size_t at = pos < cur->low ? cur->low : pos;
  for (;;) {
    if (at > cur->last || at > limit) {
      return SIZE_MAX;
    }
    if (needle) {
      if (pf->min_distance > len - at) {
        return SIZE_MAX;
      }
      size_t found = ink_needle_after(prog, cur, str, len, at + pf->min_distance);
      if (found == SIZE_MAX) {
        return SIZE_MAX;
      }
      if (pf->max_distance != INK_PREFILTER_NO_BOUND && found - at > pf->max_distance) {
        at = found - pf->max_distance;
        continue;
      }
      size_t run = ink_loop_run_start(prog, cur, str, at, found);
      if (run != at) {
        at = run;
        continue;
      }
    }
    if (prog->prefilter_table[at < len ? str[at] : INK_PEEK_SIZE - 1] == 0) {
      at = ink_table_skip(prog, cur, str, len, at + 1);
      if (at == len && prog->prefilter_table[INK_PEEK_SIZE - 1] == 0) {
        return SIZE_MAX;
      }
      continue;
    }
    size_t boundary = ink_boundary_from(prog, cur, s, ascii, str, len, known, at);
    known = boundary;
    if (boundary != at) {
      at = boundary;
      continue;
    }
    if ((pf->flags & INK_PREFILTER_LINE_HEAD) != 0 && !ink_line_head_at(prog, s, ascii, str, len, at)) {
      at = ink_next_line(prog, cur, s, ascii, str, len, at);
      if (at == SIZE_MAX) {
        return SIZE_MAX;
      }
      known = at;
      continue;
    }
    return at;
  }
}

static inline size_t ink_unit_entry(const uint8_t* p, size_t unit, bool big) {
  uint32_t code = 0;
  for (size_t i = 0; i < unit; i++) {
    code |= (uint32_t)p[i] << (8 * (big ? unit - 1 - i : i));
  }
  return code < 0xFF ? code : 0xFF;
}

static inline size_t
ink_units_skip(const uint8_t* table, const uint8_t* str, size_t len, size_t at, size_t end, size_t unit, bool big) {
  while (at < end && len - at >= unit && table[ink_unit_entry(str + at, unit, big)] == 0) {
    at += unit;
  }
  return at;
}

// `ink_prefilter_next` for `INK_PREFILTER_HEAD_BY_UNITS`, from a boundary.
static inline size_t ink_prefilter_next_by_units(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t begin,
  ink_prefilter_cursor_t* cur
) {
  const uint8_t* table = ink_str_bytes(prog, prog->prefilter.head);
  size_t at = pos;
  for (;;) {
    size_t end = ink_scan_end(cur, at, len);
    size_t found;
    switch (s) {
      case NK_SCHEME_UTF_16LE:
      case NK_SCHEME_WTF_16LE:
        found = ink_units_skip(table, str, len, at, end, 2, false);
        break;
      case NK_SCHEME_UTF_16BE:
      case NK_SCHEME_WTF_16BE:
        found = ink_units_skip(table, str, len, at, end, 2, true);
        break;
      case NK_SCHEME_UTF_32LE:
        found = ink_units_skip(table, str, len, at, end, 4, false);
        break;
      default:
        found = ink_units_skip(table, str, len, at, end, 4, true);
        break;
    }
    if (!ink_scan_count(cur, at, found)) {
      return SIZE_MAX;
    }
    at = found;
    if (found < end || end == len) {
      break;
    }
  }
  if (at == len && table[INK_PEEK_SIZE - 1] == 0) {
    return SIZE_MAX;
  }
  return ink_prefilter_next(prog, s, ascii, str, len, at, begin, cur);
}

// Not for `INK_SEARCH_NEXT_SKIP`. It may return a position that fails, but never
// passes one from which the matching may succeed.
static inline size_t ink_prefilter_next_try(
  const ink_program_body_t* prog,
  nk_scheme_t s,
  bool ascii,
  const uint8_t* str,
  size_t len,
  size_t pos,
  size_t begin,
  ink_prefilter_cursor_t* cur
) {
  uint8_t next = prog->search_next;
  if (
    next == INK_SEARCH_NEXT_PREFILTER || prog->prefilter_table[pos < len ? str[pos] : INK_PEEK_SIZE - 1] == 0 ||
    pos > cur->needle_limit
  ) {
    return next == INK_SEARCH_NEXT_PREFILTER ? ink_prefilter_next(prog, s, ascii, str, len, pos, begin, cur)
                                             : ink_prefilter_next_table(prog, s, ascii, str, len, pos, cur);
  }
  return pos > cur->last ? SIZE_MAX : pos;
}

// The last position where a match may begin in a string of `len` bytes that
// fits one.
static inline size_t ink_prefilter_last(const ink_program_body_t* prog, size_t len, size_t last_start) {
  size_t last = len - prog->prefilter.min_len;
  return last < last_start ? last : last_start;
}

// False if no match fits in the string.
static inline bool ink_prefilter_begin(
  const ink_program_body_t* prog,
  size_t len,
  size_t last_start,
  ink_interrupt_state_t* interrupt,
  ink_prefilter_cursor_t* cur
) {
  const ink_prefilter_t* pf = &prog->prefilter;
  cur->interrupt = interrupt;
  cur->scan_left = INK_INTERRUPT_POINT_SCAN_BYTES;
  cur->err = NK_SUCCESS;
  if (len < pf->min_len) {
    return false;
  }
  cur->last = ink_prefilter_last(prog, len, last_start);
  cur->low = pf->max_to_end != INK_PREFILTER_NO_BOUND && len > pf->max_to_end ? len - pf->max_to_end : 0;
  cur->needle_from = SIZE_MAX;
  cur->needle_at = SIZE_MAX;
  cur->needle_limit = cur->last;
  return true;
}

// Whether a match may begin at no position after `at`, where the prefilter let
// a search try first.
static inline bool
ink_prefilter_only_try(const ink_program_body_t* prog, const ink_prefilter_cursor_t* cur, size_t at, size_t begin) {
  const ink_prefilter_t* pf = &prog->prefilter;
  return at >= cur->last || pf->kind == INK_PREFILTER_BEGIN_STRING ||
         (pf->kind == INK_PREFILTER_END_PREVIOUS_MATCH && at >= begin) || (pf->flags & INK_PREFILTER_ONCE) != 0;
}

#endif
