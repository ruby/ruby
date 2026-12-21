#include "common.h"

// clang-format off
const int8_t nk_scheme_utf_8_width[256] = {
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

#define A UTF_8_TRANS_ACCEPT
#define F UTF_8_TRANS_FAILURE

const int8_t nk_scheme_utf_8_trans[][256] = {
  {/* S0   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 1 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 2 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 3 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 4 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 5 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 6 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 7 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 8 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 9 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* a */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* b */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* c */ F, F, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* d */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* e */ 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 3, 3,
   /* f */ 5, 6, 6, 6, 7, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S1   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* 9 */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* a */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* b */ A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S2   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 9 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* a */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* b */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S3   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* 9 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* a */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* b */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S4   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* 9 */ 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
   /* a */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* b */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S5   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 9 */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* a */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* b */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S6   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* 9 */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* a */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* b */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
  {/* S7   0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f */
   /* 0 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 1 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 2 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 3 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 4 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 5 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 6 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 7 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* 8 */ 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3,
   /* 9 */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* a */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* b */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* c */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* d */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* e */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F,
   /* f */ F, F, F, F, F, F, F, F, F, F, F, F, F, F, F, F
  },
};
#undef A
#undef F

const int8_t nk_scheme_shift_jis_first_bytes[256] = {
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
  1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0,
};

const int8_t nk_scheme_shift_jis_second_bytes[256] = {
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
  2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 0, 0, 0
};
// clang-format on

static inline nk_char_t char_valid(uint32_t code, size_t len) {
  return (nk_char_t){.code = code, .len = (uint8_t)len, .status = NK_CHAR_VALID, .missing = 0};
}

static inline nk_char_t char_invalid(void) {
  return (nk_char_t){.code = 0, .len = 1, .status = NK_CHAR_INVALID, .missing = 0};
}

static inline nk_char_t char_incomplete(size_t missing) {
  return (nk_char_t){.code = 0, .len = 1, .status = NK_CHAR_INCOMPLETE, .missing = (uint8_t)missing};
}

static nk_char_t utf_8_next(const uint8_t* p, size_t n) {
  return nk_scheme_utf_8_next_inline(p, n);
}

static nk_char_t shift_jis_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  switch (nk_scheme_shift_jis_first_bytes[b0]) {
    case 1:
      return char_valid(b0, 1);
    case 2:
      if (n == 1) {
        return char_incomplete(1);
      }
      if (nk_scheme_shift_jis_second_bytes[p[1]] == 2) {
        return char_valid(((uint32_t)b0 << 8) | p[1], 2);
      }
      return char_invalid();
    default:
      return char_invalid();
  }
}

// As Onigmo's EUC-JP.
static nk_char_t euc_jp_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (b0 < 0x80) {
    return char_valid(b0, 1);
  }
  size_t len;
  if (b0 == 0x8E || is_euc_trail(b0)) {
    len = 2;
  } else if (b0 == 0x8F) {
    len = 3;
  } else {
    return char_invalid();
  }
  uint32_t code = b0;
  for (size_t i = 1; i < len; i++) {
    if (i == n) {
      return char_incomplete(len - i);
    }
    if (!is_euc_trail(p[i])) {
      return char_invalid();
    }
    code = (code << 8) | p[i];
  }
  return char_valid(code, len);
}

static nk_char_t dbcs_next(nk_scheme_t s, const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (dbcs_single(s, b0)) {
    return char_valid(b0, 1);
  }
  if (!dbcs_first(s, b0)) {
    return char_invalid();
  }
  if (n == 1) {
    return char_incomplete(1);
  }
  if (!dbcs_second(s, p[1])) {
    return char_invalid();
  }
  return char_valid(((uint32_t)b0 << 8) | p[1], 2);
}

// As Onigmo's GB18030.
static nk_char_t gb18030_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (b0 < 0x80) {
    return char_valid(b0, 1);
  }
  if (b0 < 0x81 || b0 > 0xFE) {
    return char_invalid();
  }
  if (n == 1) {
    return char_incomplete(1);
  }
  if (dbcs_second(NK_SCHEME_GB18030, p[1])) {
    return char_valid(((uint32_t)b0 << 8) | p[1], 2);
  }
  if (!is_gb18030_digit(p[1])) {
    return char_invalid();
  }
  if (n == 2) {
    return char_incomplete(2);
  }
  if (p[2] < 0x81 || p[2] > 0xFE) {
    return char_invalid();
  }
  if (n == 3) {
    return char_incomplete(1);
  }
  if (!is_gb18030_digit(p[3])) {
    return char_invalid();
  }
  return char_valid(((uint32_t)b0 << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3], 4);
}

// As Onigmo's EUC-TW.
static nk_char_t euc_tw_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (b0 < 0x80) {
    return char_valid(b0, 1);
  }
  size_t len;
  if (is_euc_trail(b0)) {
    len = 2;
  } else if (b0 == 0x8E) {
    len = 4;
  } else {
    return char_invalid();
  }
  uint32_t code = b0;
  for (size_t i = 1; i < len; i++) {
    if (i == n) {
      return char_incomplete(len - i);
    }
    if (!(len == 4 && i == 1 ? is_euc_tw_plane(p[i]) : is_euc_trail(p[i]))) {
      return char_invalid();
    }
    code = (code << 8) | p[i];
  }
  return char_valid(code, len);
}

static nk_char_t emacs_mule_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (b0 < 0x80) {
    return char_valid(b0, 1);
  }
  uint8_t lo;
  uint8_t hi;
  size_t len = emacs_mule_declared(b0, &lo, &hi);
  if (len == 1) {
    return char_invalid();
  }
  uint32_t code = b0;
  for (size_t i = 1; i < len; i++) {
    if (i == n) {
      return char_incomplete(len - i);
    }
    if (i == 1 ? p[i] < lo || p[i] > hi : !is_emacs_mule_trail(p[i])) {
      return char_invalid();
    }
    code = (code << 8) | p[i];
  }
  return char_valid(code, len);
}

static inline uint32_t unit32(const uint8_t* p, bool big) {
  return big ? ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]
             : ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0];
}

static inline nk_char_t char_invalid_unit(size_t unit, size_t n) {
  return (nk_char_t){.code = 0, .len = (uint8_t)(unit < n ? unit : n), .status = NK_CHAR_INVALID, .missing = 0};
}

static inline nk_char_t char_incomplete_unit(size_t missing, size_t unit, size_t n) {
  return (
    nk_char_t
  ){.code = 0, .len = (uint8_t)(unit < n ? unit : n), .status = NK_CHAR_INCOMPLETE, .missing = (uint8_t)missing};
}

static nk_char_t utf_16_next(const uint8_t* p, size_t n, bool big) {
  if (NARAKU_LIKELY(n >= 2)) {
    uint32_t u = unit16(p, big);
    if (NARAKU_LIKELY(u < 0xD800 || u > 0xDFFF)) {
      return char_valid(u, 2);
    }
  }
  if (n < 2) {
    return char_incomplete_unit(2 - n, 2, n);
  }
  uint32_t u = unit16(p, big);
  if (IS_LOW_SURROGATE(u)) {
    return char_invalid_unit(2, n);
  }
  if (n < 4) {
    // Incomplete only while the next unit may be a low surrogate.
    if (n == 3 && (big ? (p[2] & 0xFC) != 0xDC : false)) {
      return char_invalid_unit(2, n);
    }
    return char_incomplete_unit(4 - n, 2, n);
  }
  uint32_t low = unit16(p + 2, big);
  if (!IS_LOW_SURROGATE(low)) {
    return char_invalid_unit(2, n);
  }
  return char_valid(0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00), 4);
}

static nk_char_t wtf_16_next(const uint8_t* p, size_t n, bool big) {
  if (n < 2) {
    return char_incomplete_unit(2 - n, 2, n);
  }
  uint32_t u = unit16(p, big);
  if (IS_HIGH_SURROGATE(u) && n >= 4) {
    uint32_t low = unit16(p + 2, big);
    if (IS_LOW_SURROGATE(low)) {
      return char_valid(0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00), 4);
    }
  }
  return char_valid(u, 2);
}

// The caller checks the bytes.
static inline uint32_t surrogate_of(const uint8_t* p) {
  return 0xD000 | ((uint32_t)(p[1] & 0x3F) << 6) | (uint32_t)(p[2] & 0x3F);
}

// WTF-8: a surrogate code point is valid, except a high surrogate followed by
// a low one, which must be one 4-byte sequence.
static nk_char_t wtf_8_next(const uint8_t* p, size_t n) {
  if (p[0] != 0xED || n < 2 || p[1] < 0xA0 || p[1] > 0xBF) {
    return nk_scheme_utf_8_next_inline(p, n);
  }
  if (n < 3) {
    return char_incomplete(1);
  }
  if (!is_cont(p[2])) {
    return char_invalid();
  }
  uint32_t u = surrogate_of(p);
  if (IS_HIGH_SURROGATE(u) && n >= 6 && p[3] == 0xED && p[4] >= 0xB0 && p[4] <= 0xBF && is_cont(p[5])) {
    return char_invalid();
  }
  return char_valid(u, 3);
}

// CESU-8: a supplementary character is a surrogate pair of 3 bytes each.
static nk_char_t cesu_8_next(const uint8_t* p, size_t n) {
  uint8_t b0 = p[0];
  if (b0 >= 0xF0) {
    return char_invalid();
  }
  if (b0 != 0xED || n < 2 || p[1] < 0xA0 || p[1] > 0xBF) {
    return nk_scheme_utf_8_next_inline(p, n);
  }
  if (p[1] >= 0xB0) {
    return char_invalid();
  }
  if (n < 3) {
    return char_incomplete(4);
  }
  if (!is_cont(p[2])) {
    return char_invalid();
  }
  if (n < 4) {
    return char_incomplete(3);
  }
  if (p[3] != 0xED) {
    return char_invalid();
  }
  if (n < 5) {
    return char_incomplete(2);
  }
  if (p[4] < 0xB0 || p[4] > 0xBF) {
    return char_invalid();
  }
  if (n < 6) {
    return char_incomplete(1);
  }
  if (!is_cont(p[5])) {
    return char_invalid();
  }
  uint32_t high = surrogate_of(p);
  uint32_t low = surrogate_of(p + 3);
  return char_valid(0x10000 + ((high - 0xD800) << 10) + (low - 0xDC00), 6);
}

static nk_char_t utf_32_next(const uint8_t* p, size_t n, bool big) {
  if (n < 4) {
    return char_incomplete_unit(4 - n, 4, n);
  }
  uint32_t u = unit32(p, big);
  if (u > 0x10FFFF || (u >= 0xD800 && u <= 0xDFFF)) {
    return char_invalid_unit(4, n);
  }
  return char_valid(u, 4);
}

nk_char_t nk_scheme_next(nk_scheme_t s, const uint8_t* p, size_t n) {
  switch (s) {
    case NK_SCHEME_SINGLE_BYTE:
      return char_valid(p[0], 1);
    case NK_SCHEME_US_ASCII:
      return p[0] < 0x80 ? char_valid(p[0], 1) : char_invalid();
    case NK_SCHEME_UTF_8:
      return utf_8_next(p, n);
    case NK_SCHEME_SHIFT_JIS:
      return shift_jis_next(p, n);
    case NK_SCHEME_UTF_16LE:
      return utf_16_next(p, n, false);
    case NK_SCHEME_UTF_16BE:
      return utf_16_next(p, n, true);
    case NK_SCHEME_UTF_32LE:
      return utf_32_next(p, n, false);
    case NK_SCHEME_UTF_32BE:
      return utf_32_next(p, n, true);
    case NK_SCHEME_WTF_8:
      return wtf_8_next(p, n);
    case NK_SCHEME_CESU_8:
      return cesu_8_next(p, n);
    case NK_SCHEME_EUC_JP:
      return euc_jp_next(p, n);
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
    case NK_SCHEME_GBK:
    case NK_SCHEME_CP949:
      return dbcs_next(s, p, n);
    case NK_SCHEME_GB18030:
      return gb18030_next(p, n);
    case NK_SCHEME_EUC_TW:
      return euc_tw_next(p, n);
    case NK_SCHEME_EMACS_MULE:
      return emacs_mule_next(p, n);
    case NK_SCHEME_WTF_16LE:
      return wtf_16_next(p, n, false);
    case NK_SCHEME_WTF_16BE:
      return wtf_16_next(p, n, true);
    default:
      return char_invalid();
  }
}

int nk_scheme_length(nk_scheme_t s, const uint8_t* p, size_t n) {
  nk_char_t r = nk_scheme_next(s, p, n);
  if (r.status == NK_CHAR_VALID) {
    return (int)r.len;
  }
  return r.status == NK_CHAR_INVALID ? 0 : -(int)r.missing;
}
