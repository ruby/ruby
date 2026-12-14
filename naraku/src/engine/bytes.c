// The searches of bytes and of the needles for the prefilters, by SIMD where it
// is the baseline of the target. A search reads no byte past the range that the
// caller gives. The scalar versions are always compiled for the tests.

#include <naraku/internal/engine/bytes.h>
#include <naraku/internal/engine/prefilter.h>

#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define BYTES_NOINLINE __attribute__((noinline))
#else
#define BYTES_NOINLINE
#endif

#if !defined(NARAKU_NO_SIMD) && (defined(__x86_64__) || defined(_M_X64))
#define SIMD_SSE2 1
#include <emmintrin.h>
#if defined(__GNUC__) || defined(__clang__)
#define SIMD_SSSE3 1
#define TARGET_SSSE3 __attribute__((target("ssse3")))
#define TARGET_AVX2 __attribute__((target("avx2")))
#include <immintrin.h>
#elif defined(_MSC_VER)
#define SIMD_SSSE3 1
#define TARGET_SSSE3
#define TARGET_AVX2
#include <immintrin.h>
#endif
#elif !defined(NARAKU_NO_SIMD) && (defined(__aarch64__) || defined(_M_ARM64)) && !defined(__AARCH64EB__)
#define SIMD_NEON 1
#include <arm_neon.h>
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

// ============================================================================
//
// The lowest bits set
//
// ============================================================================

#if defined(SIMD_SSE2)
// `x` is not 0.
static inline unsigned ctz32(uint32_t x) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_ctz(x);
#elif defined(_MSC_VER)
  unsigned long i;
  _BitScanForward(&i, x);
  return (unsigned)i;
#else
  unsigned i = 0;
  while ((x & 1) == 0) {
    x >>= 1;
    i++;
  }
  return i;
#endif
}
#endif

#if defined(SIMD_SSE2)
static inline unsigned top32(uint32_t x) {
#if defined(__GNUC__) || defined(__clang__)
  return 31 - (unsigned)__builtin_clz(x);
#elif defined(_MSC_VER)
  unsigned long i;
  _BitScanReverse(&i, x);
  return (unsigned)i;
#else
  unsigned i = 31;
  while ((x >> i) == 0) {
    i--;
  }
  return i;
#endif
}
#endif

#if defined(SIMD_NEON)
static inline unsigned top64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
  return 63 - (unsigned)__builtin_clzll(x);
#elif defined(_MSC_VER)
  unsigned long i;
  _BitScanReverse64(&i, x);
  return (unsigned)i;
#else
  unsigned i = 63;
  while ((x >> i) == 0) {
    i--;
  }
  return i;
#endif
}

// `x` is not 0.
static inline unsigned ctz64(uint64_t x) {
#if defined(__GNUC__) || defined(__clang__)
  return (unsigned)__builtin_ctzll(x);
#elif defined(_MSC_VER)
  unsigned long i;
  _BitScanForward64(&i, x);
  return (unsigned)i;
#else
  unsigned i = 0;
  while ((x & 1) == 0) {
    x >>= 1;
    i++;
  }
  return i;
#endif
}

// Four bits for each byte of `eq`, the first byte in the lowest bits.
static inline uint64_t neon_mask(uint8x16_t eq) {
  return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(eq), 4)), 0);
}
#endif

// ============================================================================
//
// The scalar versions
//
// ============================================================================

size_t ink_find_byte2_scalar(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2) {
  size_t at = from;
  while (at < len && str[at] != b1 && str[at] != b2) {
    at++;
  }
  return at < len ? at : len;
}

size_t ink_find_byte3_scalar(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2, uint8_t b3) {
  size_t at = from;
  while (at < len && str[at] != b1 && str[at] != b2 && str[at] != b3) {
    at++;
  }
  return at < len ? at : len;
}

size_t ink_find_pair_scalar(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2) {
  size_t at = from;
  while (at < end && (str[at + k1] != b1 || str[at + k2] != b2)) {
    at++;
  }
  return at < end ? at : end;
}

size_t
ink_rfind_pair_scalar(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2) {
  for (size_t at = end; at > from; at--) {
    if (str[at - 1 + k1] == b1 && str[at - 1 + k2] == b2) {
      return at - 1;
    }
  }
  return SIZE_MAX;
}

// ============================================================================
//
// The searches
//
// ============================================================================

size_t ink_find_byte2(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2) {
  size_t at = from;
#if defined(SIMD_SSE2)
  const __m128i v1 = _mm_set1_epi8((char)b1);
  const __m128i v2 = _mm_set1_epi8((char)b2);
  while (at < len && len - at >= 16) {
    __m128i x = _mm_loadu_si128((const __m128i*)(const void*)(str + at));
    __m128i eq = _mm_or_si128(_mm_cmpeq_epi8(x, v1), _mm_cmpeq_epi8(x, v2));
    uint32_t mask = (uint32_t)_mm_movemask_epi8(eq);
    if (mask != 0) {
      return at + ctz32(mask);
    }
    at += 16;
  }
#elif defined(SIMD_NEON)
  const uint8x16_t v1 = vdupq_n_u8(b1);
  const uint8x16_t v2 = vdupq_n_u8(b2);
  while (at < len && len - at >= 16) {
    uint8x16_t x = vld1q_u8(str + at);
    uint64_t mask = neon_mask(vorrq_u8(vceqq_u8(x, v1), vceqq_u8(x, v2)));
    if (mask != 0) {
      return at + (ctz64(mask) >> 2);
    }
    at += 16;
  }
#endif
  return ink_find_byte2_scalar(str, len, at, b1, b2);
}

size_t ink_find_byte3(const uint8_t* str, size_t len, size_t from, uint8_t b1, uint8_t b2, uint8_t b3) {
  size_t at = from;
#if defined(SIMD_SSE2)
  const __m128i v1 = _mm_set1_epi8((char)b1);
  const __m128i v2 = _mm_set1_epi8((char)b2);
  const __m128i v3 = _mm_set1_epi8((char)b3);
  while (at < len && len - at >= 16) {
    __m128i x = _mm_loadu_si128((const __m128i*)(const void*)(str + at));
    __m128i eq = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(x, v1), _mm_cmpeq_epi8(x, v2)), _mm_cmpeq_epi8(x, v3));
    uint32_t mask = (uint32_t)_mm_movemask_epi8(eq);
    if (mask != 0) {
      return at + ctz32(mask);
    }
    at += 16;
  }
#elif defined(SIMD_NEON)
  const uint8x16_t v1 = vdupq_n_u8(b1);
  const uint8x16_t v2 = vdupq_n_u8(b2);
  const uint8x16_t v3 = vdupq_n_u8(b3);
  while (at < len && len - at >= 16) {
    uint8x16_t x = vld1q_u8(str + at);
    uint64_t mask = neon_mask(vorrq_u8(vorrq_u8(vceqq_u8(x, v1), vceqq_u8(x, v2)), vceqq_u8(x, v3)));
    if (mask != 0) {
      return at + (ctz64(mask) >> 2);
    }
    at += 16;
  }
#endif
  return ink_find_byte3_scalar(str, len, at, b1, b2, b3);
}

#if defined(SIMD_SSE2)
static inline __m128i sse2_splat(uint8_t b) {
  return _mm_shuffle_epi32(_mm_cvtsi32_si128((int)(UINT32_C(0x01010101) * b)), 0);
}

static inline __m128i sse2_pair_block(const uint8_t* p, size_t k1, __m128i v1, size_t k2, __m128i v2) {
  __m128i x1 = _mm_loadu_si128((const __m128i*)(const void*)(p + k1));
  __m128i x2 = _mm_loadu_si128((const __m128i*)(const void*)(p + k2));
  return _mm_and_si128(_mm_cmpeq_epi8(x1, v1), _mm_cmpeq_epi8(x2, v2));
}
#elif defined(SIMD_NEON)
static inline uint8x16_t neon_pair_block(const uint8_t* p, size_t k1, uint8x16_t v1, size_t k2, uint8x16_t v2) {
  return vandq_u8(vceqq_u8(vld1q_u8(p + k1), v1), vceqq_u8(vld1q_u8(p + k2), v2));
}
#endif

static inline size_t
find_pair(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2) {
  if (from >= end) {
    return end;
  }
  size_t at = from;
  // A block reads the positions up to `at + 15`, below `end`. The first 256
  // positions go one block at a time, for a pair near `from`.
  size_t near = end - at > 256 ? at + 256 : end;
#if defined(SIMD_SSE2)
  const __m128i v1 = sse2_splat(b1);
  const __m128i v2 = sse2_splat(b2);
  while (near - at >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_pair_block(str + at, k1, v1, k2, v2));
    if (mask != 0) {
      return at + ctz32(mask);
    }
    at += 16;
  }
  while (end - at >= 64) {
    __m128i e0 = sse2_pair_block(str + at, k1, v1, k2, v2);
    __m128i e1 = sse2_pair_block(str + at + 16, k1, v1, k2, v2);
    __m128i e2 = sse2_pair_block(str + at + 32, k1, v1, k2, v2);
    __m128i e3 = sse2_pair_block(str + at + 48, k1, v1, k2, v2);
    if (_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(e0, e1), _mm_or_si128(e2, e3))) != 0) {
      uint32_t mask = (uint32_t)_mm_movemask_epi8(e0) | ((uint32_t)_mm_movemask_epi8(e1) << 16);
      if (mask != 0) {
        return at + ctz32(mask);
      }
      mask = (uint32_t)_mm_movemask_epi8(e2) | ((uint32_t)_mm_movemask_epi8(e3) << 16);
      return at + 32 + ctz32(mask);
    }
    at += 64;
  }
  while (end - at >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_pair_block(str + at, k1, v1, k2, v2));
    if (mask != 0) {
      return at + ctz32(mask);
    }
    at += 16;
  }
  if (at < end && end - from >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_pair_block(str + end - 16, k1, v1, k2, v2));
    return mask != 0 ? end - 16 + ctz32(mask) : end;
  }
#elif defined(SIMD_NEON)
  const uint8x16_t v1 = vdupq_n_u8(b1);
  const uint8x16_t v2 = vdupq_n_u8(b2);
  while (near - at >= 16) {
    uint64_t mask = neon_mask(neon_pair_block(str + at, k1, v1, k2, v2));
    if (mask != 0) {
      return at + (ctz64(mask) >> 2);
    }
    at += 16;
  }
  while (end - at >= 64) {
    uint8x16_t e[4];
    for (size_t j = 0; j < 4; j++) {
      e[j] = neon_pair_block(str + at + 16 * j, k1, v1, k2, v2);
    }
    if (neon_mask(vorrq_u8(vorrq_u8(e[0], e[1]), vorrq_u8(e[2], e[3]))) != 0) {
      for (size_t j = 0; j < 3; j++) {
        uint64_t mask = neon_mask(e[j]);
        if (mask != 0) {
          return at + 16 * j + (ctz64(mask) >> 2);
        }
      }
      return at + 48 + (ctz64(neon_mask(e[3])) >> 2);
    }
    at += 64;
  }
  while (end - at >= 16) {
    uint64_t mask = neon_mask(neon_pair_block(str + at, k1, v1, k2, v2));
    if (mask != 0) {
      return at + (ctz64(mask) >> 2);
    }
    at += 16;
  }
  if (at < end && end - from >= 16) {
    uint64_t mask = neon_mask(neon_pair_block(str + end - 16, k1, v1, k2, v2));
    return mask != 0 ? end - 16 + (ctz64(mask) >> 2) : end;
  }
#else
  (void)near;
#endif
  return ink_find_pair_scalar(str, at, end, k1, b1, k2, b2);
}

size_t ink_find_pair(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2) {
  return find_pair(str, from, end, k1, b1, k2, b2);
}

#if defined(SIMD_SSE2)
static inline __m128i
sse2_folded_block(const uint8_t* p, size_t k1, __m128i m1, __m128i v1, size_t k2, __m128i m2, __m128i v2) {
  __m128i x1 = _mm_or_si128(_mm_loadu_si128((const __m128i*)(const void*)(p + k1)), m1);
  __m128i x2 = _mm_or_si128(_mm_loadu_si128((const __m128i*)(const void*)(p + k2)), m2);
  return _mm_and_si128(_mm_cmpeq_epi8(x1, v1), _mm_cmpeq_epi8(x2, v2));
}
#elif defined(SIMD_NEON)
static inline uint8x16_t
neon_folded_block(const uint8_t* p, size_t k1, uint8x16_t m1, uint8x16_t v1, size_t k2, uint8x16_t m2, uint8x16_t v2) {
  return vandq_u8(vceqq_u8(vorrq_u8(vld1q_u8(p + k1), m1), v1), vceqq_u8(vorrq_u8(vld1q_u8(p + k2), m2), v2));
}
#endif

// The first position `at` in `[from, end)` where `str[at + k1] | m1` is `b1`
// and `str[at + k2] | m2` is `b2`, or `end`.
static size_t find_pair_folded(
  const uint8_t* str,
  size_t from,
  size_t end,
  size_t k1,
  uint8_t b1,
  uint8_t m1,
  size_t k2,
  uint8_t b2,
  uint8_t m2
) {
  size_t at = from;
#if defined(SIMD_SSE2)
  const __m128i v1 = sse2_splat(b1);
  const __m128i v2 = sse2_splat(b2);
  const __m128i n1 = sse2_splat(m1);
  const __m128i n2 = sse2_splat(m2);
  while (end - at >= 64) {
    __m128i e0 = sse2_folded_block(str + at, k1, n1, v1, k2, n2, v2);
    __m128i e1 = sse2_folded_block(str + at + 16, k1, n1, v1, k2, n2, v2);
    __m128i e2 = sse2_folded_block(str + at + 32, k1, n1, v1, k2, n2, v2);
    __m128i e3 = sse2_folded_block(str + at + 48, k1, n1, v1, k2, n2, v2);
    if (_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(e0, e1), _mm_or_si128(e2, e3))) != 0) {
      uint32_t mask = (uint32_t)_mm_movemask_epi8(e0) | ((uint32_t)_mm_movemask_epi8(e1) << 16);
      if (mask != 0) {
        return at + ctz32(mask);
      }
      mask = (uint32_t)_mm_movemask_epi8(e2) | ((uint32_t)_mm_movemask_epi8(e3) << 16);
      return at + 32 + ctz32(mask);
    }
    at += 64;
  }
  while (end - at >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_folded_block(str + at, k1, n1, v1, k2, n2, v2));
    if (mask != 0) {
      return at + ctz32(mask);
    }
    at += 16;
  }
  if (at < end && end - from >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_folded_block(str + end - 16, k1, n1, v1, k2, n2, v2));
    return mask != 0 ? end - 16 + ctz32(mask) : end;
  }
#elif defined(SIMD_NEON)
  const uint8x16_t v1 = vdupq_n_u8(b1);
  const uint8x16_t v2 = vdupq_n_u8(b2);
  const uint8x16_t n1 = vdupq_n_u8(m1);
  const uint8x16_t n2 = vdupq_n_u8(m2);
  while (end - at >= 16) {
    uint64_t mask = neon_mask(neon_folded_block(str + at, k1, n1, v1, k2, n2, v2));
    if (mask != 0) {
      return at + (ctz64(mask) >> 2);
    }
    at += 16;
  }
  if (at < end && end - from >= 16) {
    uint64_t mask = neon_mask(neon_folded_block(str + end - 16, k1, n1, v1, k2, n2, v2));
    return mask != 0 ? end - 16 + (ctz64(mask) >> 2) : end;
  }
#endif
  while (at < end && ((str[at + k1] | m1) != b1 || (str[at + k2] | m2) != b2)) {
    at++;
  }
  return at;
}

size_t ink_rfind_pair(const uint8_t* str, size_t from, size_t end, size_t k1, uint8_t b1, size_t k2, uint8_t b2) {
  size_t at = end;
#if defined(SIMD_SSE2)
  const __m128i v1 = _mm_set1_epi8((char)b1);
  const __m128i v2 = _mm_set1_epi8((char)b2);
  while (at > from && at - from >= 16) {
    uint32_t mask = (uint32_t)_mm_movemask_epi8(sse2_pair_block(str + at - 16, k1, v1, k2, v2));
    if (mask != 0) {
      return at - 16 + top32(mask);
    }
    at -= 16;
  }
#elif defined(SIMD_NEON)
  const uint8x16_t v1 = vdupq_n_u8(b1);
  const uint8x16_t v2 = vdupq_n_u8(b2);
  while (at > from && at - from >= 16) {
    uint64_t mask = neon_mask(neon_pair_block(str + at - 16, k1, v1, k2, v2));
    if (mask != 0) {
      return at - 16 + (top64(mask) >> 2);
    }
    at -= 16;
  }
#endif
  return ink_rfind_pair_scalar(str, from, at, k1, b1, k2, b2);
}

// The adaptive search goes by `memchr` of the first byte while it is rare, and
// by the pair for doubling spans while it is common. A position that `memchr`
// finds costs `PAIR_COST` bytes read, which the bytes read before it pay for.
#define PAIR_COST 256
#define PAIR_MAX_CREDIT (16 * PAIR_COST)
#define PAIR_FIRST_SPAN 2048
#define PAIR_MAX_SPAN ((size_t)1 << 20)

size_t ink_find_pair_adaptive_rest(
  ink_pair_scan_t* scan,
  const uint8_t* str,
  size_t from,
  size_t end,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2
) {
  size_t at = from;
  while (at < end) {
    if (scan->by_pair) {
      if (at < scan->pair_until) {
        size_t until = ink_pair_span_end(at, scan->pair_until, end);
        at = find_pair(str, at, until, k1, b1, k2, b2);
        if (at < until || at == end) {
          return at;
        }
      }
      scan->by_pair = false;
      continue;
    }
    // The positions `i` in `[at, end)` have their bytes `i + k1` in the string.
    const uint8_t* found = memchr(str + at + k1, b1, end - at);
    if (found == NULL) {
      return end;
    }
    size_t i = (size_t)(found - str) - k1;
    size_t read = i - at;
    size_t credit = read < PAIR_MAX_CREDIT - scan->credit ? scan->credit + read : PAIR_MAX_CREDIT;
    if (credit >= PAIR_COST) {
      scan->credit = credit - PAIR_COST;
    } else {
      size_t span = scan->span != 0 ? scan->span : PAIR_FIRST_SPAN;
      scan->by_pair = true;
      scan->credit = credit;
      scan->pair_until = span < SIZE_MAX - i - 1 ? i + 1 + span : SIZE_MAX;
      scan->span = span < PAIR_MAX_SPAN ? 2 * span : PAIR_MAX_SPAN;
    }
    if (str[i + k2] == b2) {
      return i;
    }
    at = i + 1;
  }
  return end;
}

// ============================================================================
//
// Teddy
//
// ============================================================================

bool ink_teddy_valid(const uint8_t* lits, size_t len) {
  size_t n = 0;
  for (size_t at = 0; at < len; at += 1 + (size_t)lits[at]) {
    if (lits[at] == 0 || lits[at] > len - at - 1 || n == INK_TEDDY_MAX_LITERALS) {
      return false;
    }
    n++;
  }
  return n >= INK_TEDDY_MIN_LITERALS;
}

static int compare_literals(const uint8_t* lits, size_t a, size_t b) {
  size_t na = lits[a];
  size_t nb = lits[b];
  int c = memcmp(lits + a + 1, lits + b + 1, na < nb ? na : nb);
  return c != 0 ? c : (na > nb) - (na < nb);
}

void ink_teddy_init(ink_teddy_t* teddy, const uint8_t* lits, size_t len) {
  memset(teddy, 0, sizeof(*teddy));
  size_t at[INK_TEDDY_MAX_LITERALS];
  size_t n = 0;
  size_t shortest = SIZE_MAX;
  for (size_t i = 0; i < len; i += 1 + (size_t)lits[i]) {
    size_t j = n++;
    while (j > 0 && compare_literals(lits, at[j - 1], i) > 0) {
      at[j] = at[j - 1];
      j--;
    }
    at[j] = i;
    shortest = lits[i] < shortest ? lits[i] : shortest;
  }
  teddy->num_masks = (uint32_t)(shortest < INK_TEDDY_MAX_MASKS ? shortest : INK_TEDDY_MAX_MASKS);
  teddy->single_bytes = true;
  for (size_t i = 0; i < len; i += 1 + (size_t)lits[i]) {
    teddy->single_bytes = teddy->single_bytes && lits[i] == 1;
    teddy->bytes[lits[i + 1] >> 3] |= (uint8_t)(1U << (lits[i + 1] & 7));
  }
  for (size_t i = 0; i < n; i++) {
    teddy->offsets[i] = (uint16_t)(at[i] + 1);
    teddy->lens[i] = lits[at[i]];
  }
  for (size_t b = 0; b <= INK_TEDDY_BUCKETS; b++) {
    teddy->begins[b] = (uint8_t)(b * n / INK_TEDDY_BUCKETS);
  }
  for (size_t b = 0; b < INK_TEDDY_BUCKETS; b++) {
    for (size_t i = teddy->begins[b]; i < teddy->begins[b + 1]; i++) {
      const uint8_t* lit = lits + teddy->offsets[i];
      for (size_t j = 0; j < teddy->num_masks; j++) {
        teddy->lo[j][lit[j] & 15] |= (uint8_t)(1U << b);
        teddy->hi[j][lit[j] >> 4] |= (uint8_t)(1U << b);
      }
    }
  }
}

bool ink_teddy_valid_sets(const uint8_t* lits, size_t len) {
  size_t n = 0;
  for (size_t at = 0; at < len; at += 1 + 32 * (size_t)lits[at]) {
    if (lits[at] == 0 || 32 * (size_t)lits[at] > len - at - 1 || n == INK_TEDDY_MAX_LITERALS) {
      return false;
    }
    n++;
  }
  return n >= 1 && len <= UINT16_MAX;
}

void ink_teddy_init_sets(ink_teddy_t* teddy, const uint8_t* lits, size_t len) {
  memset(teddy, 0, sizeof(*teddy));
  teddy->sets = true;
  size_t n = 0;
  size_t shortest = SIZE_MAX;
  teddy->single_bytes = true;
  for (size_t i = 0; i < len; i += 1 + 32 * (size_t)lits[i]) {
    teddy->offsets[n] = (uint16_t)(i + 1);
    teddy->lens[n] = lits[i];
    n++;
    shortest = lits[i] < shortest ? lits[i] : shortest;
    teddy->single_bytes = teddy->single_bytes && lits[i] == 1;
    for (size_t k = 0; k < 32; k++) {
      teddy->bytes[k] |= lits[i + 1 + k];
    }
  }
  teddy->num_masks = (uint32_t)(shortest < INK_TEDDY_MAX_MASKS ? shortest : INK_TEDDY_MAX_MASKS);
  for (size_t b = 0; b <= INK_TEDDY_BUCKETS; b++) {
    teddy->begins[b] = (uint8_t)(b * n / INK_TEDDY_BUCKETS);
  }
  for (size_t b = 0; b < INK_TEDDY_BUCKETS; b++) {
    for (size_t i = teddy->begins[b]; i < teddy->begins[b + 1]; i++) {
      const uint8_t* sets = lits + teddy->offsets[i];
      for (size_t j = 0; j < teddy->num_masks; j++) {
        for (size_t c = 0; c < 256; c++) {
          if (((sets[32 * j + (c >> 3)] >> (c & 7)) & 1) != 0) {
            teddy->lo[j][c & 15] |= (uint8_t)(1U << b);
            teddy->hi[j][c >> 4] |= (uint8_t)(1U << b);
          }
        }
      }
    }
  }
}

static inline bool teddy_sets_at(const uint8_t* sets, size_t n, const uint8_t* p) {
  for (const uint8_t* end = p + n; p < end; p++, sets += 32) {
    if (((sets[*p >> 3] >> (*p & 7)) & 1) == 0) {
      return false;
    }
  }
  return true;
}

static inline bool teddy_literal_at(const uint8_t* lit, size_t n, const uint8_t* p) {
  size_t k = 0;
  while (k < n && p[k] == lit[k]) {
    k++;
  }
  return k == n;
}

NARAKU_INLINE bool teddy_verify_by(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t at,
  uint32_t bits,
  bool sets
) {
  for (size_t b = 0; b < INK_TEDDY_BUCKETS; b++) {
    if (((bits >> b) & 1) == 0) {
      continue;
    }
    for (size_t i = teddy->begins[b]; i < teddy->begins[b + 1]; i++) {
      size_t n = teddy->lens[i];
      const uint8_t* lit = lits + teddy->offsets[i];
      if (n > len - at) {
        continue;
      }
      if (sets ? teddy_sets_at(lit, n, str + at) : teddy_literal_at(lit, n, str + at)) {
        return true;
      }
    }
  }
  return false;
}

static inline bool
teddy_verify(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t at, uint32_t bits) {
  if (teddy->single_bytes) {
    return ((teddy->bytes[str[at] >> 3] >> (str[at] & 7)) & 1) != 0;
  }
  if (teddy->sets) {
    return teddy_verify_by(teddy, lits, str, len, at, bits, true);
  }
  return teddy_verify_by(teddy, lits, str, len, at, bits, false);
}

// Tries the positions from `from` up to `until`.
static size_t teddy_find_scalar_until(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t until
) {
  if (teddy->single_bytes) {
    for (size_t at = from; at < until; at++) {
      if (((teddy->bytes[str[at] >> 3] >> (str[at] & 7)) & 1) != 0) {
        return at;
      }
    }
    return SIZE_MAX;
  }
  size_t m = teddy->num_masks;
  // A literal has at least `m` bytes.
  for (size_t at = from; at < until && len - at >= m; at++) {
    uint32_t bits = 0xFF;
    for (size_t j = 0; j < m; j++) {
      uint8_t c = str[at + j];
      bits &= (uint32_t)(teddy->lo[j][c & 15] & teddy->hi[j][c >> 4]);
    }
    if (bits != 0 && teddy_verify(teddy, lits, str, len, at, bits)) {
      return at;
    }
  }
  return SIZE_MAX;
}

size_t
ink_teddy_find_scalar(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from) {
  return teddy_find_scalar_until(teddy, lits, str, len, from, len);
}

size_t ink_teddy_rfind_scalar(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
) {
  size_t m = teddy->num_masks;
  if (len < m || from > len - m) {
    return SIZE_MAX;
  }
  size_t at = upto < len - m ? upto : len - m;
  for (; at >= from; at--) {
    uint32_t bits = 0xFF;
    for (size_t j = 0; j < m; j++) {
      uint8_t c = str[at + j];
      bits &= (uint32_t)(teddy->lo[j][c & 15] & teddy->hi[j][c >> 4]);
    }
    if (bits != 0 && teddy_verify(teddy, lits, str, len, at, bits)) {
      return at;
    }
    if (at == 0) {
      break;
    }
  }
  return SIZE_MAX;
}

// A block of `w` lanes reads the bytes up to `at + w - 1 + m - 1`. Its lanes are
// verified from the first, so that the first literal found is the first in the
// string.

#if defined(SIMD_SSSE3)
#if defined(__GNUC__) || defined(__clang__)
bool ink_has_ssse3(void) {
  return __builtin_cpu_supports("ssse3") != 0;
}

bool ink_has_avx2(void) {
  return __builtin_cpu_supports("avx2") != 0;
}
#else
enum { CPU_UNCHECKED, CPU_PRESENT, CPU_ABSENT };

// An exception to keeping no mutable global state: the CPU decides the values,
// so the threads that race to write them write the same ones.
static volatile long ssse3_state = CPU_UNCHECKED;
static volatile long avx2_state = CPU_UNCHECKED;

bool ink_has_ssse3(void) {
  long state = ssse3_state;
  if (state == CPU_UNCHECKED) {
    int info[4];
    __cpuid(info, 1);
    state = ((info[2] >> 9) & 1) != 0 ? CPU_PRESENT : CPU_ABSENT;
    _InterlockedExchange(&ssse3_state, state);
  }
  return state == CPU_PRESENT;
}

bool ink_has_avx2(void) {
  long state = avx2_state;
  if (state == CPU_UNCHECKED) {
    int info[4];
    __cpuid(info, 0);
    bool avx2 = false;
    if (info[0] >= 7) {
      __cpuid(info, 1);
      // The OS must save the upper halves of the registers.
      bool os_saves_ymm = ((info[2] >> 27) & 1) != 0 && (_xgetbv(0) & 6) == 6;
      __cpuidex(info, 7, 0);
      avx2 = os_saves_ymm && ((info[1] >> 5) & 1) != 0;
    }
    state = avx2 ? CPU_PRESENT : CPU_ABSENT;
    _InterlockedExchange(&avx2_state, state);
  }
  return state == CPU_PRESENT;
}
#endif

TARGET_SSSE3 size_t
ink_teddy_find_ssse3(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from) {
  size_t m = teddy->num_masks;
  if (from >= len || len - from < m) {
    return SIZE_MAX;
  }
  const __m128i nibble = _mm_set1_epi8(0x0F);
  const __m128i zero = _mm_setzero_si128();
  uint8_t copy[16 + INK_TEDDY_MAX_MASKS - 1];
  const uint8_t* bytes = str;
  size_t last = 0;
  uint32_t lanes_in = 0xFFFF;
  if (len < 15 + m) {
    memset(copy, 0, sizeof(copy));
    memcpy(copy, str, len);
    bytes = copy;
    lanes_in = (UINT32_C(2) << (len - m)) - 1;
  } else {
    last = len - 15 - m;
  }
  size_t at = from;
  for (;;) {
    size_t block = at < last ? at : last;
    __m128i res = _mm_set1_epi8((char)0xFF);
    for (size_t j = 0; j < m; j++) {
      __m128i x = _mm_loadu_si128((const __m128i*)(const void*)(bytes + block + j));
      __m128i lo = _mm_loadu_si128((const __m128i*)(const void*)teddy->lo[j]);
      __m128i hi = _mm_loadu_si128((const __m128i*)(const void*)teddy->hi[j]);
      __m128i l = _mm_shuffle_epi8(lo, _mm_and_si128(x, nibble));
      __m128i h = _mm_shuffle_epi8(hi, _mm_and_si128(_mm_srli_epi16(x, 4), nibble));
      res = _mm_and_si128(res, _mm_and_si128(l, h));
    }
    uint32_t mask =
      ~(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(res, zero)) & lanes_in & (UINT32_C(0xFFFF) << (at - block));
    if (mask != 0) {
      uint8_t lanes[16];
      _mm_storeu_si128((__m128i*)(void*)lanes, res);
      while (mask != 0) {
        unsigned i = ctz32(mask);
        mask &= mask - 1;
        if (teddy_verify(teddy, lits, str, len, block + i, lanes[i])) {
          return block + i;
        }
      }
    }
    if (block == last) {
      return SIZE_MAX;
    }
    at = block + 16;
  }
}

TARGET_SSSE3 size_t ink_teddy_rfind_ssse3(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
) {
  size_t m = teddy->num_masks;
  if (len < m || from > len - m || upto < from) {
    return SIZE_MAX;
  }
  __m128i lo[INK_TEDDY_MAX_MASKS];
  __m128i hi[INK_TEDDY_MAX_MASKS];
  for (size_t j = 0; j < m; j++) {
    lo[j] = _mm_loadu_si128((const __m128i*)(const void*)teddy->lo[j]);
    hi[j] = _mm_loadu_si128((const __m128i*)(const void*)teddy->hi[j]);
  }
  const __m128i nibble = _mm_set1_epi8(0x0F);
  const __m128i zero = _mm_setzero_si128();
  size_t end = (upto < len - m ? upto : len - m) + 1;
  while (end - from >= 16) {
    size_t at = end - 16;
    __m128i res = _mm_set1_epi8((char)0xFF);
    for (size_t j = 0; j < m; j++) {
      __m128i x = _mm_loadu_si128((const __m128i*)(const void*)(str + at + j));
      __m128i l = _mm_shuffle_epi8(lo[j], _mm_and_si128(x, nibble));
      __m128i h = _mm_shuffle_epi8(hi[j], _mm_and_si128(_mm_srli_epi16(x, 4), nibble));
      res = _mm_and_si128(res, _mm_and_si128(l, h));
    }
    uint32_t mask = ~(uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(res, zero)) & 0xFFFF;
    if (mask != 0) {
      uint8_t lanes[16];
      _mm_storeu_si128((__m128i*)(void*)lanes, res);
      while (mask != 0) {
        unsigned i = top32(mask);
        mask &= ~(UINT32_C(1) << i);
        if (teddy_verify(teddy, lits, str, len, at + i, lanes[i])) {
          return at + i;
        }
      }
    }
    end = at;
  }
  return end > from ? ink_teddy_rfind_scalar(teddy, lits, str, len, from, end - 1) : SIZE_MAX;
}

TARGET_AVX2 size_t
ink_teddy_find_avx2(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from) {
  size_t m = teddy->num_masks;
  if (from >= len || len - from < 31 + m) {
    return ink_teddy_find_ssse3(teddy, lits, str, len, from);
  }
  __m256i lo[INK_TEDDY_MAX_MASKS];
  __m256i hi[INK_TEDDY_MAX_MASKS];
  for (size_t j = 0; j < m; j++) {
    lo[j] = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)teddy->lo[j]));
    hi[j] = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)teddy->hi[j]));
  }
  const __m256i nibble = _mm256_set1_epi8(0x0F);
  const __m256i zero = _mm256_setzero_si256();
  size_t at = from;
  while (at < len && len - at >= 31 + m) {
    __m256i res = _mm256_set1_epi8((char)0xFF);
    for (size_t j = 0; j < m; j++) {
      __m256i x = _mm256_loadu_si256((const __m256i*)(const void*)(str + at + j));
      __m256i l = _mm256_shuffle_epi8(lo[j], _mm256_and_si256(x, nibble));
      __m256i h = _mm256_shuffle_epi8(hi[j], _mm256_and_si256(_mm256_srli_epi16(x, 4), nibble));
      res = _mm256_and_si256(res, _mm256_and_si256(l, h));
    }
    uint32_t mask = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(res, zero));
    if (mask != 0) {
      uint8_t lanes[32];
      _mm256_storeu_si256((__m256i*)(void*)lanes, res);
      while (mask != 0) {
        unsigned i = ctz32(mask);
        mask &= mask - 1;
        if (teddy_verify(teddy, lits, str, len, at + i, lanes[i])) {
          return at + i;
        }
      }
    }
    at += 32;
  }
  return ink_teddy_find_ssse3(teddy, lits, str, len, at);
}

TARGET_AVX2 size_t ink_teddy_rfind_avx2(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
) {
  size_t m = teddy->num_masks;
  if (len < m || from > len - m || upto < from) {
    return SIZE_MAX;
  }
  size_t end = (upto < len - m ? upto : len - m) + 1;
  if (end - from < 32) {
    return ink_teddy_rfind_ssse3(teddy, lits, str, len, from, upto);
  }
  __m256i lo[INK_TEDDY_MAX_MASKS];
  __m256i hi[INK_TEDDY_MAX_MASKS];
  for (size_t j = 0; j < m; j++) {
    lo[j] = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)teddy->lo[j]));
    hi[j] = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i*)(const void*)teddy->hi[j]));
  }
  const __m256i nibble = _mm256_set1_epi8(0x0F);
  const __m256i zero = _mm256_setzero_si256();
  while (end - from >= 32) {
    size_t at = end - 32;
    __m256i res = _mm256_set1_epi8((char)0xFF);
    for (size_t j = 0; j < m; j++) {
      __m256i x = _mm256_loadu_si256((const __m256i*)(const void*)(str + at + j));
      __m256i l = _mm256_shuffle_epi8(lo[j], _mm256_and_si256(x, nibble));
      __m256i h = _mm256_shuffle_epi8(hi[j], _mm256_and_si256(_mm256_srli_epi16(x, 4), nibble));
      res = _mm256_and_si256(res, _mm256_and_si256(l, h));
    }
    uint32_t mask = ~(uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(res, zero));
    if (mask != 0) {
      uint8_t lanes[32];
      _mm256_storeu_si256((__m256i*)(void*)lanes, res);
      while (mask != 0) {
        unsigned i = top32(mask);
        mask &= ~(UINT32_C(1) << i);
        if (teddy_verify(teddy, lits, str, len, at + i, lanes[i])) {
          return at + i;
        }
      }
    }
    end = at;
  }
  return end > from ? ink_teddy_rfind_ssse3(teddy, lits, str, len, from, end - 1) : SIZE_MAX;
}
#endif

#if defined(SIMD_NEON)
static size_t
teddy_find_neon(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from) {
  size_t m = teddy->num_masks;
  if (from >= len || len - from < m) {
    return SIZE_MAX;
  }
  const uint8x16_t nibble = vdupq_n_u8(0x0F);
  uint8_t copy[16 + INK_TEDDY_MAX_MASKS - 1];
  const uint8_t* bytes = str;
  size_t last = 0;
  uint64_t lanes_in = UINT64_MAX;
  if (len < 15 + m) {
    memset(copy, 0, sizeof(copy));
    memcpy(copy, str, len);
    bytes = copy;
    lanes_in = (UINT64_C(1) << (4 * (len - m + 1))) - 1;
  } else {
    last = len - 15 - m;
  }
  size_t at = from;
  for (;;) {
    size_t block = at < last ? at : last;
    uint8x16_t res = vdupq_n_u8(0xFF);
    for (size_t j = 0; j < m; j++) {
      uint8x16_t x = vld1q_u8(bytes + block + j);
      uint8x16_t l = vqtbl1q_u8(vld1q_u8(teddy->lo[j]), vandq_u8(x, nibble));
      uint8x16_t h = vqtbl1q_u8(vld1q_u8(teddy->hi[j]), vshrq_n_u8(x, 4));
      res = vandq_u8(res, vandq_u8(l, h));
    }
    uint64_t mask = neon_mask(vtstq_u8(res, res)) & lanes_in & (UINT64_MAX << (4 * (at - block)));
    if (mask != 0) {
      uint8_t lanes[16];
      vst1q_u8(lanes, res);
      while (mask != 0) {
        unsigned i = ctz64(mask) >> 2;
        mask &= ~(UINT64_C(0xF) << (4 * i));
        if (teddy_verify(teddy, lits, str, len, block + i, lanes[i])) {
          return block + i;
        }
      }
    }
    if (block == last) {
      return SIZE_MAX;
    }
    at = block + 16;
  }
}

static size_t teddy_rfind_neon(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
) {
  size_t m = teddy->num_masks;
  if (len < m || from > len - m || upto < from) {
    return SIZE_MAX;
  }
  uint8x16_t lo[INK_TEDDY_MAX_MASKS];
  uint8x16_t hi[INK_TEDDY_MAX_MASKS];
  for (size_t j = 0; j < m; j++) {
    lo[j] = vld1q_u8(teddy->lo[j]);
    hi[j] = vld1q_u8(teddy->hi[j]);
  }
  const uint8x16_t nibble = vdupq_n_u8(0x0F);
  size_t end = (upto < len - m ? upto : len - m) + 1;
  while (end - from >= 16) {
    size_t at = end - 16;
    uint8x16_t res = vdupq_n_u8(0xFF);
    for (size_t j = 0; j < m; j++) {
      uint8x16_t x = vld1q_u8(str + at + j);
      uint8x16_t l = vqtbl1q_u8(lo[j], vandq_u8(x, nibble));
      uint8x16_t h = vqtbl1q_u8(hi[j], vshrq_n_u8(x, 4));
      res = vandq_u8(res, vandq_u8(l, h));
    }
    uint64_t mask = neon_mask(vtstq_u8(res, res));
    if (mask != 0) {
      uint8_t lanes[16];
      vst1q_u8(lanes, res);
      while (mask != 0) {
        unsigned i = top64(mask) >> 2;
        mask &= ~(UINT64_C(0xF) << (4 * i));
        if (teddy_verify(teddy, lits, str, len, at + i, lanes[i])) {
          return at + i;
        }
      }
    }
    end = at;
  }
  return end > from ? ink_teddy_rfind_scalar(teddy, lits, str, len, from, end - 1) : SIZE_MAX;
}
#endif

// The positions tried one by one before the vectors, which take longer to
// begin than a literal near `from` takes to be found.
#define TEDDY_PROBE 8

size_t ink_teddy_find(const ink_teddy_t* teddy, const uint8_t* lits, const uint8_t* str, size_t len, size_t from) {
#if defined(SIMD_SSSE3) || defined(SIMD_NEON)
  size_t m = teddy->num_masks;
  if (from >= len || len - from < TEDDY_PROBE + m || (len < 15 + m && teddy->single_bytes)) {
    return ink_teddy_find_scalar(teddy, lits, str, len, from);
  }
  if (len - from >= TEDDY_PROBE + 31 + m) {
    size_t found = teddy_find_scalar_until(teddy, lits, str, len, from, from + TEDDY_PROBE);
    if (found != SIZE_MAX) {
      return found;
    }
    from += TEDDY_PROBE;
  }
#endif
#if defined(SIMD_SSSE3)
  if (ink_has_avx2() && len - from >= 31 + m) {
    return ink_teddy_find_avx2(teddy, lits, str, len, from);
  }
  if (ink_has_ssse3()) {
    return ink_teddy_find_ssse3(teddy, lits, str, len, from);
  }
  return ink_teddy_find_scalar(teddy, lits, str, len, from);
#elif defined(SIMD_NEON)
  return teddy_find_neon(teddy, lits, str, len, from);
#else
  return ink_teddy_find_scalar(teddy, lits, str, len, from);
#endif
}

size_t ink_teddy_rfind(
  const ink_teddy_t* teddy,
  const uint8_t* lits,
  const uint8_t* str,
  size_t len,
  size_t from,
  size_t upto
) {
#if defined(SIMD_SSSE3)
  if (ink_has_avx2()) {
    return ink_teddy_rfind_avx2(teddy, lits, str, len, from, upto);
  }
  if (ink_has_ssse3()) {
    return ink_teddy_rfind_ssse3(teddy, lits, str, len, from, upto);
  }
  return ink_teddy_rfind_scalar(teddy, lits, str, len, from, upto);
#elif defined(SIMD_NEON)
  return teddy_rfind_neon(teddy, lits, str, len, from, upto);
#else
  return ink_teddy_rfind_scalar(teddy, lits, str, len, from, upto);
#endif
}

// ============================================================================
//
// The needles of the prefilters
//
// ============================================================================

static inline bool sets_at(const uint8_t* sets, size_t n, const uint8_t* p) {
  for (const uint8_t* end = p + n; p < end; p++, sets += 32) {
    if (((sets[*p >> 3] >> (*p & 7)) & 1) == 0) {
      return false;
    }
  }
  return true;
}

// The search of pairs reads fewer positions than a block one by one, which
// costs more than `memchr` of the first byte.
#define PAIR_MIN_POSITIONS 16

static inline bool needle_at(const uint8_t* str, size_t at, const uint8_t* s_bytes, size_t n, bool sets) {
  return sets ? sets_at(s_bytes, n, str + at) : memcmp(str + at, s_bytes, n) == 0;
}

static BYTES_NOINLINE size_t needle_find_pair_long(
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t end,
  size_t at,
  const uint8_t* s_bytes,
  size_t n,
  bool sets,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2
) {
  ink_pair_scan_t scan = ink_pair_scan_begin(at);
  while (at < end) {
    size_t piece = ink_scan_end(cur, at, end);
    size_t next;
    if (k1 == k2) {
      const uint8_t* found = memchr(str + at + k1, b1, piece - at);
      next = found == NULL ? piece : (size_t)(found - str) - k1;
    } else {
      next = ink_find_pair_adaptive(&scan, str, at, piece, k1, b1, k2, b2);
    }
    bool candidate = next < piece;
    if (!ink_scan_count(cur, at, next + candidate)) {
      return SIZE_MAX;
    }
    if (candidate && needle_at(str, next, s_bytes, n, sets)) {
      return next;
    }
    at = next + candidate;
  }
  return SIZE_MAX;
}

NARAKU_INLINE size_t needle_scan(
  const uint8_t* str,
  size_t at,
  size_t end,
  const uint8_t* s_bytes,
  size_t n,
  bool sets,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2,
  bool pair
) {
  for (;;) {
    if (pair) {
      at = find_pair(str, at, end, k1, b1, k2, b2);
    } else {
      const uint8_t* found = memchr(str + at + k1, b1, end - at);
      at = found == NULL ? end : (size_t)(found - str) - k1;
    }
    if (at == end || needle_at(str, at, s_bytes, n, sets)) {
      return at;
    }
    at++;
  }
}

NARAKU_INLINE size_t needle_find_pair(
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t at,
  const uint8_t* s_bytes,
  size_t n,
  bool sets,
  size_t k1,
  uint8_t b1,
  size_t k2,
  uint8_t b2
) {
  if (at > len || len - at < n) {
    return SIZE_MAX;
  }
  size_t end = len - n + 1;
  if (end - at >= cur->scan_left || (k1 != k2 && end - at > INK_PAIR_START_SPAN)) {
    return needle_find_pair_long(cur, str, end, at, s_bytes, n, sets, k1, b1, k2, b2);
  }
  bool pair = k1 != k2 && end - at >= PAIR_MIN_POSITIONS;
  size_t found = pair ? needle_scan(str, at, end, s_bytes, n, sets, k1, b1, k2, b2, true)
                      : needle_scan(str, at, end, s_bytes, n, sets, k1, b1, k2, b2, false);
  cur->scan_left -= found + (found < end) - at;
  return found < end ? found : SIZE_MAX;
}

static BYTES_NOINLINE size_t needle_find_folded(
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t at,
  const uint8_t* sets,
  size_t n,
  size_t k1,
  uint8_t b1,
  uint8_t m1,
  size_t k2,
  uint8_t b2,
  uint8_t m2
) {
  if (at > len || len - at < n) {
    return SIZE_MAX;
  }
  size_t end = len - n + 1;
  while (at < end) {
    size_t piece = ink_scan_end(cur, at, end);
    size_t next = k1 == k2 ? ink_find_byte2(str + k1, piece, at, b1, (uint8_t)(b1 ^ m1))
                           : find_pair_folded(str, at, piece, k1, b1, m1, k2, b2, m2);
    bool candidate = next < piece;
    if (!ink_scan_count(cur, at, next + candidate)) {
      return SIZE_MAX;
    }
    if (candidate && sets_at(sets, n, str + next)) {
      return next;
    }
    at = next + candidate;
  }
  return SIZE_MAX;
}

size_t ink_needle_find(
  const ink_program_body_t* prog,
  ink_prefilter_cursor_t* cur,
  const uint8_t* str,
  size_t len,
  size_t from
) {
  const ink_prefilter_t* pf = &prog->prefilter;
  const ink_str_t* s = &prog->strs[pf->str];
  const uint8_t* s_bytes = ink_str_bytes(prog, pf->str);
  size_t at = from;
  if (pf->kind == INK_PREFILTER_LITERAL) {
    size_t k1 = pf->offset;
    size_t k2 = pf->offset2;
    return needle_find_pair(cur, str, len, at, s_bytes, s->len, false, k1, s_bytes[k1], k2, s_bytes[k2]);
  }
  if (pf->kind == INK_PREFILTER_LITERALS && prog->prefilter_num_literal_bytes != 0) {
    while (at < len) {
      size_t piece = ink_scan_end(cur, at, len);
      size_t found;
      switch (prog->prefilter_num_literal_bytes) {
        case 1:
        {
          const uint8_t* p = memchr(str + at, s_bytes[1], piece - at);
          found = p == NULL ? piece : (size_t)(p - str);
          break;
        }
        case 2:
          found = ink_find_byte2(str, piece, at, s_bytes[1], s_bytes[3]);
          break;
        default:
          found = ink_find_byte3(str, piece, at, s_bytes[1], s_bytes[3], s_bytes[5]);
          break;
      }
      if (found < piece) {
        return ink_scan_count(cur, at, found + 1) ? found : SIZE_MAX;
      }
      if (!ink_scan_count(cur, at, piece)) {
        return SIZE_MAX;
      }
      at = piece;
    }
    return SIZE_MAX;
  }
  if (pf->kind == INK_PREFILTER_LITERALS) {
    // A piece is searched with the bytes of the longest literal after it, so
    // that a literal that begins in it is found whole.
    while (at < len) {
      size_t piece = ink_scan_end(cur, at, len);
      size_t window = len - piece > UINT8_MAX ? piece + UINT8_MAX : len;
      size_t found = ink_teddy_find(prog->prefilter_needle.teddy, s_bytes, str, window, at);
      if (found < piece) {
        return ink_scan_count(cur, at, found + 1) ? found : SIZE_MAX;
      }
      if (!ink_scan_count(cur, at, piece)) {
        return SIZE_MAX;
      }
      at = piece;
    }
    return SIZE_MAX;
  }
  // INK_PREFILTER_SETS
  size_t n = s->len / 32;
  const uint8_t* sets = s_bytes;
  if (pf->offset < n && (prog->prefilter_pair_mask[0] | prog->prefilter_pair_mask[1]) != 0) {
    return needle_find_folded(
      cur,
      str,
      len,
      at,
      sets,
      n,
      pf->offset,
      prog->prefilter_pair[0],
      prog->prefilter_pair_mask[0],
      pf->offset2,
      prog->prefilter_pair[1],
      prog->prefilter_pair_mask[1]
    );
  }
  if (pf->offset < n) {
    return needle_find_pair(
      cur,
      str,
      len,
      at,
      sets,
      n,
      true,
      pf->offset,
      prog->prefilter_pair[0],
      pf->offset2,
      prog->prefilter_pair[1]
    );
  }
  size_t counted = at;
  while (at <= len && len - at >= n) {
    if (at - counted >= cur->scan_left) {
      if (!ink_scan_count(cur, counted, at)) {
        return SIZE_MAX;
      }
      counted = at;
    }
    if (sets_at(sets, n, str + at)) {
      return ink_scan_count(cur, counted, at) ? at : SIZE_MAX;
    }
    if (len - at == n) {
      break;
    }
    at += prog->prefilter_needle.shift[str[at + n]];
  }
  (void)ink_scan_count(cur, counted, at);
  return SIZE_MAX;
}
