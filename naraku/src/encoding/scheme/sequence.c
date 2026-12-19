#include "common.h"

#include <string.h>

// Returns the length of the ASCII prefix of `p[0..n)`, reading a word at a
// time.
static inline size_t ascii_prefix(const uint8_t* p, size_t n) {
  size_t i = 0;
  while (n - i >= 8) {
    uint64_t w;
    memcpy(&w, p + i, 8);
    if ((w & UINT64_C(0x8080808080808080)) != 0) {
      break;
    }
    i += 8;
  }
  while (i < n && p[i] < 0x80) {
    i++;
  }
  return i;
}

nk_scan_t nk_scheme_scan(nk_scheme_t s, const uint8_t* p, size_t n) {
  bool ascii_compatible = (ink_scheme_info_table[s].flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  bool seven_bit = true;
  size_t i = 0;
  while (i < n) {
    if (ascii_compatible && p[i] < 0x80) {
      i += ascii_prefix(p + i, n - i);
      continue;
    }

    seven_bit = false;
    nk_char_t r = nk_scheme_next(s, p + i, n - i);
    if (r.status != NK_CHAR_VALID) {
      return (nk_scan_t){.kind = NK_RANGE_BROKEN, .first_invalid = i};
    }
    i += r.len;
  }

  return (nk_scan_t){.kind = seven_bit && ascii_compatible ? NK_RANGE_7BIT : NK_RANGE_VALID, .first_invalid = n};
}

size_t nk_scheme_count(nk_scheme_t s, const uint8_t* p, size_t n) {
  const nk_scheme_info_t* info = &ink_scheme_info_table[s];
  if ((info->flags & NK_SCHEME_FLAG_FIXED_WIDTH) != 0 && info->min_len == 1) {
    return n;
  }

  bool ascii_compatible = (info->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  size_t count = 0;
  size_t i = 0;
  while (i < n) {
    if (ascii_compatible && p[i] < 0x80) {
      size_t k = ascii_prefix(p + i, n - i);
      i += k;
      count += k;
      continue;
    }
    i += nk_scheme_next(s, p + i, n - i).len;
    count++;
  }
  return count;
}

size_t nk_scheme_offset_of(nk_scheme_t s, const uint8_t* p, size_t n, size_t index) {
  const nk_scheme_info_t* info = &ink_scheme_info_table[s];
  if ((info->flags & NK_SCHEME_FLAG_FIXED_WIDTH) != 0 && info->min_len == 1) {
    return index < n ? index : n;
  }

  bool ascii_compatible = (info->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0;
  size_t i = 0;
  while (i < n && index > 0) {
    if (ascii_compatible && p[i] < 0x80) {
      size_t k = ascii_prefix(p + i, (n - i < index ? n - i : index));
      i += k;
      index -= k;
      continue;
    }
    i += nk_scheme_next(s, p + i, n - i).len;
    index--;
  }
  return i;
}

size_t nk_scheme_invalid_span(nk_scheme_t s, const uint8_t* p, size_t n) {
  nk_char_t c = nk_scheme_next(s, p, n);
  if (c.status == NK_CHAR_VALID) {
    return 0;
  }

  if (s != NK_SCHEME_UTF_8) {
    // For an invalid character, the longest prefix that is still a valid
    // prefix of a character.
    if (c.status == NK_CHAR_INCOMPLETE) {
      return n;
    }
    size_t span = c.len;
    size_t max = ink_scheme_info_table[s].max_len < n ? ink_scheme_info_table[s].max_len : n;
    for (size_t k = span + 1; k < max; k++) {
      if (nk_scheme_next(s, p, k).status != NK_CHAR_INCOMPLETE) {
        break;
      }
      span = k;
    }
    return span;
  }

  int8_t state = nk_scheme_utf_8_trans[0][p[0]];
  if (state == UTF_8_TRANS_FAILURE) {
    return 1;
  }

  size_t i = 1;
  while (i < n) {
    state = nk_scheme_utf_8_trans[state][p[i]];
    if (state == UTF_8_TRANS_FAILURE) {
      return i;
    }
    i++;
  }
  return i;
}
