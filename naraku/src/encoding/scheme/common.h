#ifndef NARAKU_SCHEME_COMMON_H
#define NARAKU_SCHEME_COMMON_H

#include <naraku/scheme.h>

#define UTF_8_TRANS_ACCEPT NK_UTF_8_TRANS_ACCEPT
#define UTF_8_TRANS_FAILURE NK_UTF_8_TRANS_FAILURE

extern const nk_scheme_info_t ink_scheme_info_table[NK_SCHEME_COUNT];

static inline bool is_euc_trail(uint8_t b) {
  return b >= 0xA1 && b <= 0xFE;
}

// The double-byte schemes of the Chinese and Korean encodings, as Onigmo's,
// but the first bytes of Big5-HKSCS and Big5-UAO are as their standards
// (Onigmo: A1..FE).
static inline bool dbcs_single(nk_scheme_t s, uint8_t b) {
  return b < 0x80 || (b == 0x80 && (s == NK_SCHEME_GBK || s == NK_SCHEME_CP949));
}

static inline bool dbcs_first(nk_scheme_t s, uint8_t b) {
  switch (s) {
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
      return b >= 0xA1 && b <= 0xFE;
    case NK_SCHEME_BIG5_HKSCS:
      return b >= 0x87 && b <= 0xFE;
    default:
      return b >= 0x81 && b <= 0xFE;
  }
}

static inline bool dbcs_second(nk_scheme_t s, uint8_t b) {
  switch (s) {
    case NK_SCHEME_EUC_KR:
      return b >= 0xA1 && b <= 0xFE;
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
      return (b >= 0x40 && b <= 0x7E) || (b >= 0xA1 && b <= 0xFE);
    case NK_SCHEME_CP949:
      return (b >= 0x41 && b <= 0x5A) || (b >= 0x61 && b <= 0x7A) || (b >= 0x81 && b <= 0xFE);
    default:
      return (b >= 0x40 && b <= 0x7E) || (b >= 0x80 && b <= 0xFE);
  }
}

// Emacs-Mule, as emacs_mule_char in src/coding.c of Emacs 30.2, which takes
// more private character sets than Onigmo.
static inline bool is_emacs_mule_trail(uint8_t b) {
  return b >= 0xA0;
}

// The length that the leading code `b` declares, and the range of its second
// byte.
static inline size_t emacs_mule_declared(uint8_t b, uint8_t* lo, uint8_t* hi) {
  *lo = 0xA0;
  *hi = 0xFF;
  if (b >= 0x81 && b <= 0x8F) {
    return 2;
  }
  if (b >= 0x90 && b <= 0x99) {
    return 3;
  }
  if (b == 0x9A || b == 0x9B) {
    *hi = 0xEF;
    return 3;
  }
  if (b == 0x9C || b == 0x9D) {
    *lo = 0xF0;
    *hi = 0xFE;
    return 4;
  }
  return 1;
}

static inline bool is_gb18030_digit(uint8_t b) {
  return b >= 0x30 && b <= 0x39;
}

// EUC-TW: a byte of the planes after SS2.
static inline bool is_euc_tw_plane(uint8_t b) {
  return b >= 0xA1 && b <= 0xB0;
}

static inline uint32_t unit16(const uint8_t* p, bool big) {
  return big ? ((uint32_t)p[0] << 8) | p[1] : ((uint32_t)p[1] << 8) | p[0];
}

#define IS_HIGH_SURROGATE(u) ((u) >= 0xD800 && (u) <= 0xDBFF)
#define IS_LOW_SURROGATE(u) ((u) >= 0xDC00 && (u) <= 0xDFFF)

static inline bool is_cont(uint8_t b) {
  return (b & 0xC0) == 0x80;
}

#endif  // NARAKU_SCHEME_COMMON_H
