#ifndef NARAKU_INTERNAL_ENGINE_BYTES_H
#define NARAKU_INTERNAL_ENGINE_BYTES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t ink_find_byte2(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2);

size_t ink_find_byte3(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2, uint8_t b3);

/** The caller makes sure that the bytes at `i + k1` and `i + k2` are in the string for each `i`. */
size_t ink_find_pair(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2);

size_t ink_rfind_pair(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2);

size_t ink_find_byte2_scalar(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2);
size_t ink_find_byte3_scalar(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2, uint8_t b3);
size_t ink_find_pair_scalar(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2);
size_t ink_rfind_pair_scalar(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2);

typedef struct {
  bool by_pair;
  size_t credit;
  size_t pair_until;
  size_t span;
} ink_pair_scan_t;

#define INK_PAIR_START_SPAN 512

static inline ink_pair_scan_t ink_pair_scan_begin(size_t from) {
  ink_pair_scan_t scan;
  scan.by_pair = true;
  scan.credit = 0;
  scan.pair_until = from < SIZE_MAX - INK_PAIR_START_SPAN ? from + INK_PAIR_START_SPAN : SIZE_MAX;
  scan.span = 0;
  return scan;
}

/** Rounded to whole blocks of 16 positions, which cost no more, so that none is left to search byte by byte. */
static inline size_t ink_pair_span_end(size_t from, size_t until, size_t end) {
  if (until >= end) {
    return end;
  }
  until += (from - until) & 15;
  return until < end ? until : end;
}

size_t ink_find_pair_adaptive_rest(
  ink_pair_scan_t* scan,
  const uint8_t* str,
  size_t from,
  size_t end,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2
);

/** By the first byte alone with `memchr` while it is rare, and by the pair for growing spans while it is common. */
static inline size_t ink_find_pair_adaptive(
  ink_pair_scan_t* scan,
  const uint8_t* str,
  size_t from,
  size_t end,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2
) {
  if (scan->by_pair && from < scan->pair_until) {
    size_t until = ink_pair_span_end(from, scan->pair_until, end);
    size_t found = ink_find_pair(str, from, until, k1, b1, k2, b2);
    if (found < until || until == end) {
      return found;
    }
    from = until;
  }
  return ink_find_pair_adaptive_rest(scan, str, from, end, k1, b1, k2, b2);
}

#define INK_TEDDY_MIN_LITERALS 2
#define INK_TEDDY_MAX_LITERALS 64

#define INK_TEDDY_BUCKETS 8

#define INK_TEDDY_MAX_MASKS 3

/** The literals are in a string, each a byte of its length (at least 1) and its bytes. */
typedef struct {
  uint8_t lo[INK_TEDDY_MAX_MASKS][16];
  uint8_t hi[INK_TEDDY_MAX_MASKS][16];
  uint32_t num_masks;
  uint8_t begins[INK_TEDDY_BUCKETS + 1];
  uint16_t offsets[INK_TEDDY_MAX_LITERALS];
  uint8_t lens[INK_TEDDY_MAX_LITERALS];
  /** Whether every literal is a byte; `bytes` has them then. */
  bool single_bytes;
  /** Whether each literal is a byte of its length and as many sets, each a bitmap of 32 bytes. */
  bool sets;
  uint8_t bytes[32];
} ink_teddy_t;

bool ink_teddy_valid(const uint8_t* lits, size_t len);

/** `lits` must be valid. */
void ink_teddy_init(ink_teddy_t* teddy, const uint8_t* lits, size_t len);

bool ink_teddy_valid_sets(const uint8_t* lits, size_t len);

/** `lits` must be valid. */
void ink_teddy_init_sets(ink_teddy_t* teddy, const uint8_t* lits, size_t len);

/** Returns `SIZE_MAX` for none. */
size_t ink_teddy_find(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from);

size_t
ink_teddy_find_scalar(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from);

size_t ink_teddy_rfind(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
);

size_t ink_teddy_rfind_scalar(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
);

#if !defined(NARAKU_NO_SIMD) && (defined(__x86_64__) || defined(_M_X64))
#define INK_TEDDY_X86 1

bool ink_has_ssse3(void);
bool ink_has_avx2(void);

/** The CPU must have SSSE3. */
size_t ink_teddy_find_ssse3(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from);

size_t ink_teddy_rfind_ssse3(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
);

/** The CPU must have AVX2. */
size_t ink_teddy_find_avx2(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from);

size_t ink_teddy_rfind_avx2(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
);
#endif

#endif
