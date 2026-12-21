/**
 * @file naraku/scheme.h
 * @group scheme
 *
 * The scheme API: conversion between byte sequences and codes. A "code" is the
 * value of `String#ord`: a Unicode code point for Unicode schemes, and the
 * bytes of the character as a big-endian integer for the others. The functions
 * allocate no memory and have no mutable global state, so that prism can build
 * them in.
 */

#ifndef NARAKU_SCHEME_H
#define NARAKU_SCHEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <naraku/common.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Schemes. The values are part of the ABI: new schemes are only appended. In
 * a scheme with `NK_SCHEME_FLAG_UNIMPLEMENTED`, every byte is an invalid
 * character of length 1, and encoding always fails.
 */
typedef enum {
  NK_SCHEME_SINGLE_BYTE = 0,
  NK_SCHEME_US_ASCII = 1,
  NK_SCHEME_UTF_8 = 2,
  NK_SCHEME_WTF_8 = 3,
  NK_SCHEME_CESU_8 = 4,
  NK_SCHEME_UTF_16LE = 5,
  NK_SCHEME_UTF_16BE = 6,
  NK_SCHEME_WTF_16LE = 7,
  NK_SCHEME_WTF_16BE = 8,
  NK_SCHEME_UTF_32LE = 9,
  NK_SCHEME_UTF_32BE = 10,
  NK_SCHEME_SHIFT_JIS = 11,
  NK_SCHEME_EUC_JP = 12,
  NK_SCHEME_EUC_KR = 13,
  NK_SCHEME_EUC_TW = 14,
  NK_SCHEME_BIG5 = 15,
  NK_SCHEME_BIG5_HKSCS = 16,
  NK_SCHEME_BIG5_UAO = 17,
  NK_SCHEME_GBK = 18,
  NK_SCHEME_CP949 = 19,
  NK_SCHEME_GB18030 = 20,
  NK_SCHEME_EMACS_MULE = 21,
} nk_scheme_t;

/** The number of schemes. */
#define NK_SCHEME_COUNT 22

/** Flags of a scheme, read from `nk_scheme_info_t`. */
typedef enum {
  NK_SCHEME_FLAG_ASCII_COMPATIBLE = 1U << 0,
  NK_SCHEME_FLAG_UNICODE_CODES = 1U << 1,
  NK_SCHEME_FLAG_FIXED_WIDTH = 1U << 2,
  /** The head of a character is decided by the bytes near the position. */
  NK_SCHEME_FLAG_SELF_SYNC = 1U << 3,
  /** The head of a character needs the parity from the start. */
  NK_SCHEME_FLAG_BACK_NEEDS_START = 1U << 4,
  /** Finding the head of a character may scan back to the start. */
  NK_SCHEME_FLAG_BACK_LINEAR = 1U << 5,
  /** With the compat charset, `\p{...}` accepts the names of the Japanese scripts. */
  NK_SCHEME_FLAG_COMPAT_JIS_SCRIPT_NAMES = 1U << 6,
  NK_SCHEME_FLAG_UNIMPLEMENTED = 1U << 15,
} nk_scheme_flag_t;

/** Constant information of a scheme. */
typedef struct {
  uint8_t min_len;
  uint8_t max_len;
  /** A first byte below this value is a single-byte character. */
  uint16_t single_byte_below;
  nk_scheme_flag_t flags;
  uint64_t single_byte_chars[4];
} nk_scheme_info_t;

/** Returns whether the byte `b` is a single-byte character by itself. */
static inline bool nk_scheme_info_is_single_byte_char(const nk_scheme_info_t* info, uint8_t b) {
  return (info->single_byte_chars[b / 64] >> (b % 64) & 1) != 0;
}

/** The maximum length of a character in any scheme. */
#define NK_SCHEME_MAX_CHAR_LEN 6

/**
 * Returns the constant information of the scheme `s`.
 * @memberof nk_scheme_info_t
 */
NARAKU_EXPORTED_FUNCTION
const nk_scheme_info_t* nk_scheme_info(nk_scheme_t s);

/**
 * Returns whether the byte `b` can be a byte other than the first byte of a
 * character. A search that goes backward can start at a byte for which this is
 * false without finding the head of its character (Onigmo's
 * `is_allowed_reverse_match`).
 */
NARAKU_EXPORTED_FUNCTION
bool nk_scheme_can_be_non_first_byte(nk_scheme_t s, uint8_t b);

// ============================================================================
//
// Reading one character
//
// ============================================================================

/** @addtogroup scheme.chars @{ */

typedef enum {
  NK_CHAR_VALID = 0,
  NK_CHAR_INVALID = 1,
  /** The bytes end in the middle of a character that is valid so far. */
  NK_CHAR_INCOMPLETE = 2,
} nk_char_status_t;

/** The result of reading one character. */
typedef struct {
  /** `0` unless `status` is `NK_CHAR_VALID`. */
  uint32_t code;
  /** The minimal unit for an invalid or incomplete character. */
  uint8_t len;
  /** A value of `nk_char_status_t`. */
  uint8_t status;
  /** `0` unless `status` is `NK_CHAR_INCOMPLETE`. */
  uint8_t missing;
} nk_char_t;

/**
 * Reads the character at `p`. `n` must be at least 1.
 * @kikyo nonempty: p
 */
NARAKU_EXPORTED_FUNCTION
nk_char_t nk_scheme_next(nk_scheme_t s, const uint8_t* p, size_t n);

/** The automaton of the valid UTF-8 sequences, and the length of a sequence by its first byte. */
#define NK_UTF_8_TRANS_ACCEPT (-1)
#define NK_UTF_8_TRANS_FAILURE (-2)
NARAKU_EXPORTED_DATA const int8_t nk_scheme_utf_8_trans[][256];
NARAKU_EXPORTED_DATA const int8_t nk_scheme_utf_8_width[256];

/** The kinds of the first bytes of Shift_JIS: 2 for double-byte, 1 for single-byte, 0 for invalid. */
NARAKU_EXPORTED_DATA const int8_t nk_scheme_shift_jis_first_bytes[256];

/** The kinds of the second bytes of Shift_JIS: 2 for a valid one, 0 for the others. */
NARAKU_EXPORTED_DATA const int8_t nk_scheme_shift_jis_second_bytes[256];

/**
 * `nk_scheme_next` of `NK_SCHEME_UTF_8`, inline for hot loops.
 * @kikyo skip: C fast path
 */
NARAKU_INLINE nk_char_t nk_scheme_utf_8_next_inline(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  nk_char_t r = {b0, 1, NK_CHAR_VALID, 0};
  if (b0 < 0x80) {
    return r;
  }

  r.code = 0;
  int8_t state = nk_scheme_utf_8_trans[0][b0];
  if (state == NK_UTF_8_TRANS_FAILURE) {
    r.status = NK_CHAR_INVALID;
    return r;
  }
  if (n < 2) {
    r.status = NK_CHAR_INCOMPLETE;
    r.missing = (uint8_t)(nk_scheme_utf_8_width[b0] - 1);
    return r;
  }
  state = nk_scheme_utf_8_trans[state][p[1]];
  if (state == NK_UTF_8_TRANS_ACCEPT) {
    r.code = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(p[1] & 0x3F);
    r.len = 2;
    return r;
  }
  if (state == NK_UTF_8_TRANS_FAILURE) {
    r.status = NK_CHAR_INVALID;
    return r;
  }
  if (n < 3) {
    r.status = NK_CHAR_INCOMPLETE;
    r.missing = (uint8_t)(nk_scheme_utf_8_width[b0] - 2);
    return r;
  }
  state = nk_scheme_utf_8_trans[state][p[2]];
  if (state == NK_UTF_8_TRANS_ACCEPT) {
    r.code = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (uint32_t)(p[2] & 0x3F);
    r.len = 3;
    return r;
  }
  if (state == NK_UTF_8_TRANS_FAILURE) {
    r.status = NK_CHAR_INVALID;
    return r;
  }
  if (n < 4) {
    r.status = NK_CHAR_INCOMPLETE;
    r.missing = 1;
    return r;
  }
  state = nk_scheme_utf_8_trans[state][p[3]];
  if (state != NK_UTF_8_TRANS_ACCEPT) {
    r.status = NK_CHAR_INVALID;
    return r;
  }
  r.code = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) |
           (uint32_t)(p[3] & 0x3F);
  r.len = 4;
  return r;
}

/**
 * `nk_scheme_length` of `NK_SCHEME_UTF_8`, inline for hot loops. The caller
 * should branch on the result: a select lets the compiler turn the branches
 * here into selects that wait for the loads.
 * @kikyo skip: C fast path
 */
NARAKU_INLINE int nk_scheme_utf_8_length_inline(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (NARAKU_PROBABLY(b0 < 0x80)) {
    return 1;
  }
  // A valid length is returned on a branch of its own so that a caller that
  // advances by it does not wait for the loads of the automaton.
  int8_t state = nk_scheme_utf_8_trans[0][b0];
  if (state < 0) {
    return 0;
  }
  if (n == 1) {
    return 1 - nk_scheme_utf_8_width[b0];
  }
  state = nk_scheme_utf_8_trans[state][p[1]];
  if (state < 0) {
    if (NARAKU_LIKELY(state == NK_UTF_8_TRANS_ACCEPT)) {
      return 2;
    }
    return 0;
  }
  if (n == 2) {
    return 2 - nk_scheme_utf_8_width[b0];
  }
  state = nk_scheme_utf_8_trans[state][p[2]];
  if (state < 0) {
    if (NARAKU_LIKELY(state == NK_UTF_8_TRANS_ACCEPT)) {
      return 3;
    }
    return 0;
  }
  if (n == 3) {
    return -1;
  }
  if (NARAKU_LIKELY(nk_scheme_utf_8_trans[state][p[3]] == NK_UTF_8_TRANS_ACCEPT)) {
    return 4;
  }
  return 0;
}

/**
 * `nk_scheme_next`, inline for hot loops.
 * @kikyo skip: C fast path
 */
NARAKU_INLINE nk_char_t nk_scheme_next_inline(nk_scheme_t s, const uint8_t* p, size_t n) {
  if (
    s == NK_SCHEME_SINGLE_BYTE ||
    (p[0] < 0x80 && s != NK_SCHEME_UTF_16LE && s != NK_SCHEME_UTF_16BE && s != NK_SCHEME_UTF_32LE &&
     s != NK_SCHEME_UTF_32BE && s != NK_SCHEME_WTF_16LE && s != NK_SCHEME_WTF_16BE)
  ) {
    nk_char_t r = {p[0], 1, 0, 0};
    return r;
  }
  if (s == NK_SCHEME_UTF_8) {
    return nk_scheme_utf_8_next_inline(p, n);
  }
  if (s == NK_SCHEME_SHIFT_JIS) {
    uint8_t b = p[0];
    if (b >= 0xA1 && b <= 0xDF) {
      nk_char_t r = {b, 1, 0, 0};
      return r;
    }
    if (n >= 2 && ((b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC))) {
      uint8_t t = p[1];
      if (t >= 0x40 && t <= 0xFC && t != 0x7F) {
        nk_char_t r = {((uint32_t)b << 8) | t, 2, 0, 0};
        return r;
      }
    }
  } else if (s == NK_SCHEME_EUC_JP || s == NK_SCHEME_EUC_KR || s == NK_SCHEME_EUC_TW) {
    if (n >= 2 && p[0] >= 0xA1 && p[0] <= 0xFE) {
      if (p[1] >= 0xA1 && p[1] <= 0xFE) {
        nk_char_t r = {((uint32_t)p[0] << 8) | p[1], 2, 0, 0};
        return r;
      }
      nk_char_t r = {0, 1, NK_CHAR_INVALID, 0};
      return r;
    }
  } else if (s == NK_SCHEME_BIG5 || s == NK_SCHEME_BIG5_HKSCS || s == NK_SCHEME_BIG5_UAO) {
    if (n >= 2 && p[0] >= 0xA1 && p[0] <= 0xFE && ((p[1] >= 0x40 && p[1] <= 0x7E) || (p[1] >= 0xA1 && p[1] <= 0xFE))) {
      nk_char_t r = {((uint32_t)p[0] << 8) | p[1], 2, 0, 0};
      return r;
    }
  } else if (s == NK_SCHEME_GBK || s == NK_SCHEME_GB18030) {
    uint8_t b = p[0];
    if (n >= 2 && b >= 0x81 && b <= 0xFE) {
      if (p[1] >= 0x40 && p[1] <= 0xFE && p[1] != 0x7F) {
        nk_char_t r = {((uint32_t)b << 8) | p[1], 2, 0, 0};
        return r;
      }
      if (s == NK_SCHEME_GBK || p[1] < 0x30 || p[1] > 0x39) {
        nk_char_t r = {0, 1, NK_CHAR_INVALID, 0};
        return r;
      }
    } else if (b == 0xFF || (b == 0x80 && s == NK_SCHEME_GB18030)) {
      // 0x80 is a character in GBK.
      nk_char_t r = {0, 1, NK_CHAR_INVALID, 0};
      return r;
    }
  } else if (s == NK_SCHEME_CP949) {
    // `| 0x20` folds 41..5A to 61..7A.
    if (
      n >= 2 && p[0] >= 0x81 && p[0] <= 0xFE &&
      ((p[1] >= 0x81 && p[1] <= 0xFE) || (uint8_t)((p[1] | 0x20) - 0x61) <= 0x19)
    ) {
      nk_char_t r = {((uint32_t)p[0] << 8) | p[1], 2, 0, 0};
      return r;
    }
  } else if (s == NK_SCHEME_EMACS_MULE) {
    uint8_t b = p[0];
    if (b >= 0x81 && b <= 0x8F && n >= 2 && p[1] >= 0xA0) {
      nk_char_t r = {((uint32_t)b << 8) | p[1], 2, 0, 0};
      return r;
    }
    if (b >= 0x90 && b <= 0x99 && n >= 3 && p[1] >= 0xA0 && p[2] >= 0xA0) {
      nk_char_t r = {((uint32_t)b << 16) | ((uint32_t)p[1] << 8) | p[2], 3, 0, 0};
      return r;
    }
  }
  if ((s == NK_SCHEME_UTF_16LE || s == NK_SCHEME_UTF_16BE) && n >= 2) {
    uint32_t u = s == NK_SCHEME_UTF_16LE ? ((uint32_t)p[1] << 8) | p[0] : ((uint32_t)p[0] << 8) | p[1];
    if (u < 0xD800 || u > 0xDFFF) {
      nk_char_t r = {u, 2, 0, 0};
      return r;
    }
    if (u <= 0xDBFF && n >= 4) {
      uint32_t low = s == NK_SCHEME_UTF_16LE ? ((uint32_t)p[3] << 8) | p[2] : ((uint32_t)p[2] << 8) | p[3];
      if (low >= 0xDC00 && low <= 0xDFFF) {
        nk_char_t r = {0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00), 4, 0, 0};
        return r;
      }
    }
  } else if ((s == NK_SCHEME_UTF_32LE || s == NK_SCHEME_UTF_32BE) && n >= 4) {
    uint32_t u = s == NK_SCHEME_UTF_32LE
                   ? ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]
                   : ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
    if (u < 0xD800 || (u > 0xDFFF && u <= 0x10FFFF)) {
      nk_char_t r = {u, 4, 0, 0};
      return r;
    }
  }
  return nk_scheme_next(s, p, n);
}

/**
 * The length of the character at `p` without its code: the length of a valid
 * character, 0 for an invalid one, or minus the number of the missing bytes
 * for an incomplete one. `n` must be at least 1.
 * @kikyo skip: C fast path
 */
NARAKU_EXPORTED_FUNCTION
int nk_scheme_length(nk_scheme_t s, const uint8_t* p, size_t n);

/**
 * `nk_scheme_length` inline for hot loops. `s` should be a constant at the call.
 * @kikyo skip: C fast path
 */
NARAKU_INLINE int nk_scheme_length_inline(nk_scheme_t s, const uint8_t* p, size_t n) {
  if (s == NK_SCHEME_SINGLE_BYTE) {
    return 1;
  }
  if (s == NK_SCHEME_UTF_8) {
    return nk_scheme_utf_8_length_inline(p, n);
  }
  uint8_t b = p[0];
  if (s == NK_SCHEME_SHIFT_JIS) {
    int8_t kind = nk_scheme_shift_jis_first_bytes[b];
    if (NARAKU_PROBABLY(kind == 1)) {
      return 1;
    }
    if (NARAKU_LIKELY(kind == 2)) {
      if (n < 2) {
        return -1;
      }
      if (NARAKU_LIKELY(nk_scheme_shift_jis_second_bytes[p[1]] == 2)) {
        return 2;
      }
      return 0;
    }
    return 0;
  }
  if (
    NARAKU_PROBABLY(
      b < 0x80 && s != NK_SCHEME_UTF_16LE && s != NK_SCHEME_UTF_16BE && s != NK_SCHEME_UTF_32LE &&
      s != NK_SCHEME_UTF_32BE && s != NK_SCHEME_WTF_16LE && s != NK_SCHEME_WTF_16BE
    )
  ) {
    return 1;
  }
  if (s == NK_SCHEME_US_ASCII) {
    return 0;
  }
  if (s == NK_SCHEME_EUC_JP || s == NK_SCHEME_EUC_KR || s == NK_SCHEME_EUC_TW) {
    if (NARAKU_LIKELY(b >= 0xA1 && b <= 0xFE)) {
      if (n < 2) {
        return -1;
      }
      if (NARAKU_LIKELY(p[1] >= 0xA1 && p[1] <= 0xFE)) {
        return 2;
      }
      return 0;
    }
    // Apart from the condition above, or GCC branches over this test on the
    // common characters.
    if (b == 0x8E && s == NK_SCHEME_EUC_JP) {
      if (n < 2) {
        return -1;
      }
      if (NARAKU_LIKELY(p[1] >= 0xA1 && p[1] <= 0xFE)) {
        return 2;
      }
      return 0;
    }
    if (!((b == 0x8E && s == NK_SCHEME_EUC_TW) || (b == 0x8F && s == NK_SCHEME_EUC_JP))) {
      return 0;
    }
  } else if (s == NK_SCHEME_GBK || s == NK_SCHEME_GB18030) {
    if (b >= 0x81 && b <= 0xFE) {
      if (n < 2) {
        return -1;
      }
      uint8_t t = p[1];
      if (NARAKU_LIKELY(t >= 0x40 && t <= 0xFE && t != 0x7F)) {
        return 2;
      }
      if (s == NK_SCHEME_GBK || t < 0x30 || t > 0x39) {
        return 0;
      }
    } else {
      return b == 0x80 && s == NK_SCHEME_GBK ? 1 : 0;
    }
  } else if (s == NK_SCHEME_BIG5 || s == NK_SCHEME_BIG5_HKSCS || s == NK_SCHEME_BIG5_UAO) {
    uint8_t first = s == NK_SCHEME_BIG5 ? 0xA1 : s == NK_SCHEME_BIG5_HKSCS ? 0x87 : 0x81;
    if (b < first || b > 0xFE) {
      return 0;
    }
    if (n < 2) {
      return -1;
    }
    uint8_t t = p[1];
    if (NARAKU_LIKELY((t >= 0x40 && t <= 0x7E) || (t >= 0xA1 && t <= 0xFE))) {
      return 2;
    }
    return 0;
  } else if (s == NK_SCHEME_CP949) {
    if (b < 0x81 || b > 0xFE) {
      return b == 0x80 ? 1 : 0;
    }
    if (n < 2) {
      return -1;
    }
    uint8_t t = p[1];
    if (NARAKU_LIKELY((t >= 0x81 && t <= 0xFE) || (uint8_t)((t | 0x20) - 0x61) <= 0x19)) {
      return 2;
    }
    return 0;
  } else if (s == NK_SCHEME_EMACS_MULE) {
    if (b >= 0x81 && b <= 0x8F) {
      if (n < 2) {
        return -1;
      }
      if (NARAKU_LIKELY(p[1] >= 0xA0)) {
        return 2;
      }
      return 0;
    }
    if (b >= 0x90 && b <= 0x99) {
      if (n < 2) {
        return -2;
      }
      if (p[1] < 0xA0) {
        return 0;
      }
      if (n < 3) {
        return -1;
      }
      if (NARAKU_LIKELY(p[2] >= 0xA0)) {
        return 3;
      }
      return 0;
    }
    if (b < 0x9A || b > 0x9D) {
      return 0;
    }
  } else if (s == NK_SCHEME_UTF_16LE || s == NK_SCHEME_UTF_16BE || s == NK_SCHEME_UTF_32LE || s == NK_SCHEME_UTF_32BE) {
    nk_char_t r = nk_scheme_next_inline(s, p, n);
    if (r.status == NK_CHAR_VALID) {
      return r.len;
    }
    return r.status == NK_CHAR_INVALID ? 0 : -(int)r.missing;
  }
  return nk_scheme_length(s, p, n);
}

/** @} */

// ============================================================================
//
// Operations on a whole byte sequence
//
// ============================================================================

/** @addtogroup scheme.scan @{ */

typedef struct {
  /** All bytes are ASCII characters, in an ASCII-compatible scheme. */
  bool ascii;
  /** Also of an incomplete character; `n` if none. */
  size_t first_invalid;
} nk_scan_t;

/** Scans the whole bytes, as Ruby's coderange scan. */
NARAKU_EXPORTED_FUNCTION
nk_scan_t nk_scheme_scan(nk_scheme_t s, const uint8_t* p, size_t n);

/** Returns the number of characters, counting each invalid unit as one character. */
NARAKU_EXPORTED_FUNCTION
size_t nk_scheme_count(nk_scheme_t s, const uint8_t* p, size_t n);

/**
 * Returns the offset of the `index`-th character (0-origin), or `n` if there
 * are not more than `index` characters.
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_scheme_offset_of(nk_scheme_t s, const uint8_t* p, size_t n, size_t index);

/**
 * Returns the length of the maximal invalid subpart at `p` for `String#scrub`,
 * or `0` if the character at `p` is valid. `n` must be at least 1.
 * @kikyo nonempty: p
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_scheme_invalid_span(nk_scheme_t s, const uint8_t* p, size_t n);

/** @} */

// ============================================================================
//
// Backward scanning
//
// ============================================================================

/** @addtogroup scheme.heads @{ */

/**
 * Returns the start of the sequence that covers the byte at `pos` (`n` when
 * `pos == n`), where a sequence is what its first byte declares even if broken.
 * For broken bytes, it may not agree with the forward scan.
 * @kikyo position: pos, p
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_scheme_char_head(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos);

/**
 * `nk_scheme_char_head`, inline for hot loops. `s` should be a constant at the call.
 * @kikyo skip: C fast path
 */
NARAKU_INLINE size_t nk_scheme_char_head_inline(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos) {
  if (pos >= n) {
    return n;
  }
  if (s == NK_SCHEME_SINGLE_BYTE || s == NK_SCHEME_US_ASCII) {
    return pos;
  }
  uint8_t b = p[pos];
  if ((s == NK_SCHEME_UTF_8 || s == NK_SCHEME_WTF_8) && (b & 0xC0) != 0x80) {
    return pos;
  }
  if ((s == NK_SCHEME_EUC_JP || s == NK_SCHEME_EUC_KR || s == NK_SCHEME_EUC_TW) && (b < 0xA1 || b == 0xFF)) {
    return pos;
  }
  if (
    (s == NK_SCHEME_SHIFT_JIS || s == NK_SCHEME_BIG5 || s == NK_SCHEME_BIG5_HKSCS || s == NK_SCHEME_BIG5_UAO ||
     s == NK_SCHEME_GBK || s == NK_SCHEME_CP949) &&
    b < 0x40
  ) {
    // No second byte of these schemes is below 0x40.
    return pos;
  }
  if (s == NK_SCHEME_GB18030 && b < 0x30) {
    return pos;
  }
  // A byte after a byte that cannot begin a multibyte sequence (nor continue
  // one, in the EUC schemes) is its own head.
  if (pos == 0) {
    return pos;
  }
  uint8_t prev = p[pos - 1];
  if (s == NK_SCHEME_EUC_KR && (prev < 0xA1 || prev == 0xFF)) {
    return pos;
  }
  if (
    (s == NK_SCHEME_EUC_JP || s == NK_SCHEME_EUC_TW) && (prev < 0xA1 || prev == 0xFF) && prev != 0x8E &&
    !(prev == 0x8F && s == NK_SCHEME_EUC_JP)
  ) {
    return pos;
  }
  if ((s == NK_SCHEME_GBK || s == NK_SCHEME_CP949) && (prev < 0x81 || prev == 0xFF)) {
    return pos;
  }
  if (
    (s == NK_SCHEME_BIG5 || s == NK_SCHEME_BIG5_HKSCS || s == NK_SCHEME_BIG5_UAO) &&
    (prev < (s == NK_SCHEME_BIG5         ? 0xA1
             : s == NK_SCHEME_BIG5_HKSCS ? 0x87
                                         : 0x81) ||
     prev == 0xFF)
  ) {
    return pos;
  }
  if (s == NK_SCHEME_SHIFT_JIS && !((prev >= 0x81 && prev <= 0x9F) || (prev >= 0xE0 && prev <= 0xFC))) {
    return pos;
  }
  return nk_scheme_char_head(s, p, n, pos);
}

/**
 * A cache of the heads of characters for `nk_scheme_char_head_cached`, valid
 * only for the same `(s, p, n)`. The caller owns the storage of `bits`.
 * @kikyo opaque
 */
typedef struct {
  uint64_t* bits;
  size_t bits_cap;
  /** The heads before this offset, which is a head, are recorded. */
  size_t filled_to;
} nk_head_cache_t;

/** Initializes `cache` with the storage `bits` of `bits_cap` words. */
NARAKU_EXPORTED_FUNCTION
void nk_head_cache_init(nk_head_cache_t* cache, uint64_t* bits, size_t bits_cap);

/** `nk_scheme_char_head`, using `cache` for schemes with `NK_SCHEME_FLAG_BACK_LINEAR`. */
NARAKU_EXPORTED_FUNCTION
size_t nk_scheme_char_head_cached(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos, nk_head_cache_t* cache);

/** @} */

// ============================================================================
//
// Encoding
//
// ============================================================================

/** @addtogroup scheme.encode @{ */

typedef enum {
  NK_ENCODE_OK = 0,
  /** The code is not a character of the scheme. */
  NK_ENCODE_INVALID_CODE = 1,
  /** The code is out of the range of the scheme. */
  NK_ENCODE_OUT_OF_RANGE = 2,
  /** `cap` is smaller than the length; nothing is written. */
  NK_ENCODE_NO_ROOM = 3,
} nk_encode_status_t;

typedef struct {
  /** `0` on failure. */
  uint8_t written;
  /** A value of `nk_encode_status_t`. */
  uint8_t status;
} nk_encode_t;

/**
 * Encodes `code` into `out_bytes` of `cap` bytes. With `out_bytes` NULL, it
 * only returns the length in `written`.
 * @kikyo nullable: out_bytes
 * @kikyo capacity: cap, NK_SCHEME_MAX_CHAR_LEN
 */
NARAKU_EXPORTED_FUNCTION
nk_encode_t nk_scheme_encode(nk_scheme_t s, uint32_t code, uint8_t* out_bytes, size_t cap);

/** @} */

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_SCHEME_H
