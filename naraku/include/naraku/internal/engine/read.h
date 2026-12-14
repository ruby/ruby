#ifndef NARAKU_INTERNAL_ENGINE_READ_H
#define NARAKU_INTERNAL_ENGINE_READ_H

#include <naraku/internal/engine/engine.h>
#include <naraku/scheme.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INK_NEWLINE 0x0A

// An invalid character is read as the scheme reads it.
static inline uint32_t
ink_read_char(nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos, size_t* clen) {
  if (ascii && str[pos] < 0x80) {
    *clen = 1;
    return str[pos];
  }
  nk_char_t c =
    s == NK_SCHEME_UTF_8 ? nk_scheme_utf_8_next_inline(str + pos, len - pos) : nk_scheme_next(s, str + pos, len - pos);
  *clen = c.len;
  return c.code;
}

static inline uint32_t
ink_read_char_valid(nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos, size_t* clen, bool* valid) {
  if (ascii && str[pos] < 0x80) {
    *clen = 1;
    *valid = true;
    return str[pos];
  }
  nk_char_t c =
    s == NK_SCHEME_UTF_8 ? nk_scheme_utf_8_next_inline(str + pos, len - pos) : nk_scheme_next(s, str + pos, len - pos);
  *clen = c.len;
  *valid = c.status == NK_CHAR_VALID;
  return c.code;
}

static inline size_t ink_char_end(nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos) {
  size_t clen;
  ink_read_char(s, ascii, str, len, pos, &clen);
  return pos + clen;
}

// `pos` must be after 0.
static inline uint32_t
ink_char_before_at(nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos, size_t* head) {
  *head = nk_scheme_char_head_inline(s, str, len, pos - 1);
  size_t clen;
  return ink_read_char(s, ascii, str, len, *head, &clen);
}

static inline uint32_t ink_char_before(nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos) {
  size_t head;
  return ink_char_before_at(s, ascii, str, len, pos, &head);
}

static inline bool ink_set_has(const ink_code_set_t* set, uint32_t c) {
  if (c < 0x80) {
    return (set->ascii[c >> 5] >> (c & 31)) & 1;
  }
  size_t lo = 0;
  size_t hi = set->num_ranges;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (c < set->ranges[2 * mid]) {
      hi = mid;
    } else if (c > set->ranges[2 * mid + 1]) {
      lo = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}

// An end of the string is not a word character.
static inline bool
ink_word_boundary(const ink_code_set_t* word, nk_scheme_t s, bool ascii, const uint8_t* str, size_t len, size_t pos) {
  bool before = pos > 0 && ink_set_has(word, ink_char_before(s, ascii, str, len, pos));
  size_t clen;
  bool after = pos < len && ink_set_has(word, ink_read_char(s, ascii, str, len, pos, &clen));
  return before != after;
}

#endif
