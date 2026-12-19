#include "common.h"

#include <naraku/internal/scheme.h>

#define ASCII NK_SCHEME_FLAG_ASCII_COMPATIBLE
#define UNICODE NK_SCHEME_FLAG_UNICODE_CODES
#define FIXED NK_SCHEME_FLAG_FIXED_WIDTH
#define SYNC NK_SCHEME_FLAG_SELF_SYNC
#define START NK_SCHEME_FLAG_BACK_NEEDS_START
#define LINEAR NK_SCHEME_FLAG_BACK_LINEAR
#define JIS_NAMES NK_SCHEME_FLAG_COMPAT_JIS_SCRIPT_NAMES
#define UNIMPL NK_SCHEME_FLAG_UNIMPLEMENTED

#define ALL_BYTES {UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX}
#define NO_BYTES {0, 0, 0, 0}
#define ASCII_BYTES {UINT64_MAX, UINT64_MAX, 0, 0}
// 0x80 is a single-byte character in GBK and CP949, as Onigmo's.
#define ASCII_AND_0X80_BYTES {UINT64_MAX, UINT64_MAX, 1, 0}
// 0x00..0x7F, and 0xA1..0xDF.
#define SHIFT_JIS_SINGLE_BYTES {UINT64_MAX, UINT64_MAX, UINT64_C(0xFFFFFFFE00000000), UINT64_C(0x00000000FFFFFFFF)}

const nk_scheme_info_t ink_scheme_info_table[NK_SCHEME_COUNT] = {
  [NK_SCHEME_SINGLE_BYTE] = {1, 1, 0x100, ASCII | FIXED | SYNC, ALL_BYTES},
  [NK_SCHEME_US_ASCII] = {1, 1, 0x80, ASCII | FIXED | SYNC, ASCII_BYTES},
  [NK_SCHEME_UTF_8] = {1, 4, 0x80, ASCII | UNICODE | SYNC, ASCII_BYTES},
  [NK_SCHEME_WTF_8] = {1, 4, 0x80, ASCII | UNICODE | SYNC, ASCII_BYTES},
  [NK_SCHEME_CESU_8] = {1, 6, 0x80, ASCII | UNICODE | SYNC, ASCII_BYTES},
  [NK_SCHEME_UTF_16LE] = {2, 4, 0, UNICODE | START, NO_BYTES},
  [NK_SCHEME_UTF_16BE] = {2, 4, 0, UNICODE | START, NO_BYTES},
  [NK_SCHEME_WTF_16LE] = {2, 4, 0, UNICODE | START, NO_BYTES},
  [NK_SCHEME_WTF_16BE] = {2, 4, 0, UNICODE | START, NO_BYTES},
  [NK_SCHEME_UTF_32LE] = {4, 4, 0, UNICODE | FIXED | START, NO_BYTES},
  [NK_SCHEME_UTF_32BE] = {4, 4, 0, UNICODE | FIXED | START, NO_BYTES},
  [NK_SCHEME_SHIFT_JIS] = {1, 2, 0x80, ASCII | LINEAR | JIS_NAMES, SHIFT_JIS_SINGLE_BYTES},
  [NK_SCHEME_EUC_JP] = {1, 3, 0x80, ASCII | LINEAR | JIS_NAMES, ASCII_BYTES},
  [NK_SCHEME_EUC_KR] = {1, 2, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_EUC_TW] = {1, 4, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_BIG5] = {1, 2, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_BIG5_HKSCS] = {1, 2, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_BIG5_UAO] = {1, 2, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_GBK] = {1, 2, 0x80, ASCII | LINEAR, ASCII_AND_0X80_BYTES},
  [NK_SCHEME_CP949] = {1, 2, 0x80, ASCII | LINEAR, ASCII_AND_0X80_BYTES},
  [NK_SCHEME_GB18030] = {1, 4, 0x80, ASCII | LINEAR, ASCII_BYTES},
  [NK_SCHEME_EMACS_MULE] = {1, 4, 0x80, ASCII | SYNC, ASCII_BYTES},
};

#undef ASCII
#undef UNICODE
#undef FIXED
#undef SYNC
#undef START
#undef LINEAR
#undef JIS_NAMES
#undef UNIMPL

const nk_scheme_info_t* nk_scheme_info(nk_scheme_t s) {
  return &ink_scheme_info_table[s];
}

bool nk_scheme_can_be_non_first_byte(nk_scheme_t s, uint8_t b) {
  switch (s) {
    case NK_SCHEME_UTF_8:
      return (b & 0xC0) == 0x80;
    case NK_SCHEME_SHIFT_JIS:
      return nk_scheme_shift_jis_second_bytes[b] == 2;
    case NK_SCHEME_WTF_8:
      return (b & 0xC0) == 0x80;
    case NK_SCHEME_CESU_8:
      // 0xED begins the low surrogate of a supplementary character.
      return (b & 0xC0) == 0x80 || b == 0xED;
    case NK_SCHEME_EUC_JP:
    case NK_SCHEME_EUC_TW:
      return is_euc_trail(b);
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
    case NK_SCHEME_GBK:
    case NK_SCHEME_CP949:
      return dbcs_second(s, b);
    case NK_SCHEME_GB18030:
      return dbcs_second(s, b) || is_gb18030_digit(b);
    case NK_SCHEME_EMACS_MULE:
      return is_emacs_mule_trail(b);
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
      return true;
    default:
      return false;
  }
}

void ink_scheme_heads(nk_scheme_t s, bool* heads) {
  for (unsigned b = 0; b < 256; b++) {
    heads[b] = !nk_scheme_can_be_non_first_byte(s, (uint8_t)b);
  }
}
