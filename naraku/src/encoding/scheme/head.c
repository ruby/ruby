#include "common.h"

#include <string.h>

// Backward scanning finds the start of the sequence that covers `pos`, where a
// sequence is what its first byte declares, valid or not, as Onigmo's
// left_adjust_char_head does.

static inline size_t utf_8_declared_len(uint8_t b) {
  int8_t width = nk_scheme_utf_8_width[b];
  return width > 0 ? (size_t)width : 1;
}

static size_t utf_8_char_head(const uint8_t* p, size_t pos) {
  size_t k = 0;
  while (k < 3 && k < pos && (p[pos - k] & 0xC0) == 0x80) {
    k++;
  }
  size_t q = pos - k;
  if (q == pos || (p[q] & 0xC0) == 0x80) {
    return pos;
  }
  return q + utf_8_declared_len(p[q]) > pos ? q : pos;
}

// A byte that cannot be a second byte is never covered.
static inline size_t shift_jis_declared_len(const uint8_t* p, size_t n, size_t i) {
  if (nk_scheme_shift_jis_first_bytes[p[i]] != 2) {
    return 1;
  }
  return i + 1 < n && nk_scheme_shift_jis_second_bytes[p[i + 1]] != 2 ? 1 : 2;
}

static size_t shift_jis_char_head(const uint8_t* p, size_t pos) {
  if (nk_scheme_shift_jis_second_bytes[p[pos]] != 2) {
    return pos;
  }

  // No sequence crosses `k` after a byte that cannot be a first byte.
  size_t k = pos;
  while (k > 0 && nk_scheme_shift_jis_first_bytes[p[k - 1]] == 2) {
    k--;
  }

  // Every sequence from `k` has 2 bytes.
  return k + ((pos - k) & ~(size_t)1);
}

// A byte that cannot be a trail byte is never covered.
static inline size_t euc_jp_declared_len(const uint8_t* p, size_t n, size_t i) {
  uint8_t b = p[i];
  size_t declared = b == 0x8F ? 3 : (b == 0x8E || is_euc_trail(b)) ? 2 : 1;
  size_t len = 1;
  while (len < declared && i + len < n && is_euc_trail(p[i + len])) {
    len++;
  }
  return i + len >= n ? declared : len;
}

static size_t euc_jp_char_head(const uint8_t* p, size_t n, size_t pos) {
  if (!is_euc_trail(p[pos])) {
    return pos;
  }
  size_t k = pos;
  while (k > 0 && is_euc_trail(p[k - 1])) {
    k--;
  }
  if (k > 0 && (p[k - 1] == 0x8E || p[k - 1] == 0x8F)) {
    k--;
    size_t len = euc_jp_declared_len(p, n, k);
    if (k + len > pos) {
      return k;
    }
    k += len;
  }
  // Every sequence in the run of trail bytes up to `pos` has 2 bytes.
  return k + ((pos - k) & ~(size_t)1);
}

static inline size_t dbcs_declared_len(nk_scheme_t s, const uint8_t* p, size_t n, size_t i) {
  if (dbcs_single(s, p[i]) || !dbcs_first(s, p[i])) {
    return 1;
  }
  return i + 1 < n && !dbcs_second(s, p[i + 1]) ? 1 : 2;
}

static size_t dbcs_char_head(nk_scheme_t s, const uint8_t* p, size_t pos) {
  if (!dbcs_second(s, p[pos])) {
    return pos;
  }

  // The first bytes of Big5-HKSCS and Big5-UAO below A1 cannot be second
  // bytes.
  uint8_t lo = s == NK_SCHEME_GBK || s == NK_SCHEME_CP949 ? 0x81 : 0xA1;
  uint8_t width = (uint8_t)(0xFE - lo);
  size_t k = pos;
  while (k > 0 && (uint8_t)(p[k - 1] - lo) <= width) {
    k--;
  }

  // A first byte that cannot be a second byte starts a sequence.
  if (k > 0 && dbcs_first(s, p[k - 1])) {
    k--;
  }

  // Every sequence from `k` has 2 bytes.
  return k + ((pos - k) & ~(size_t)1);
}

// Also the third byte of a four-byte sequence.
static inline bool is_gb18030_lead(uint8_t b) {
  return b >= 0x81 && b <= 0xFE;
}

// A byte that cannot continue the sequence is never covered.
static inline size_t gb18030_declared_len(const uint8_t* p, size_t n, size_t i) {
  if (p[i] < 0x81 || p[i] > 0xFE) {
    return 1;
  }
  if (i + 1 >= n) {
    return 2;
  }
  if (dbcs_second(NK_SCHEME_GB18030, p[i + 1])) {
    return 2;
  }
  if (!is_gb18030_digit(p[i + 1])) {
    return 1;
  }
  if (i + 2 >= n) {
    return 4;
  }
  if (p[i + 2] < 0x81 || p[i + 2] > 0xFE) {
    return 2;
  }
  if (i + 3 >= n) {
    return 4;
  }
  return is_gb18030_digit(p[i + 3]) ? 4 : 3;
}

static size_t gb18030_char_head(const uint8_t* p, size_t n, size_t pos) {
  if (!dbcs_second(NK_SCHEME_GB18030, p[pos]) && !is_gb18030_digit(p[pos])) {
    return pos;
  }

  // A sequence crosses `k` only if the byte before `k` is its first byte or
  // third byte (81..FE), or its second byte (30..39 after 81..FE).
  size_t k = pos;
  while (k > 0 && is_gb18030_lead(p[k - 1])) {
    k--;
  }
  if (k < 2 || !is_gb18030_digit(p[k - 1]) || !is_gb18030_lead(p[k - 2])) {
    // No sequence crosses `k`, and every sequence from `k` has 2 bytes.
    return k + ((pos - k) & ~(size_t)1);
  }

  // The run goes on over a second byte of a four-byte sequence: walk from the
  // start of the run up to the last 30..39, then by the parity.
  size_t last_digit = k - 1;
  while (k > 0 && (is_gb18030_lead(p[k - 1]) || (is_gb18030_digit(p[k - 1]) && k >= 2 && is_gb18030_lead(p[k - 2])))) {
    k--;
  }
  size_t i = k;
  while (i <= last_digit) {
    size_t len = gb18030_declared_len(p, n, i);
    if (i + len > pos) {
      return i;
    }
    i += len;
  }
  return i + ((pos - i) & ~(size_t)1);
}

static inline size_t euc_tw_declared_len(const uint8_t* p, size_t n, size_t i) {
  uint8_t b = p[i];
  size_t declared = b == 0x8E ? 4 : is_euc_trail(b) ? 2 : 1;
  size_t len = 1;
  while (len < declared && i + len < n &&
         (declared == 4 && len == 1 ? is_euc_tw_plane(p[i + len]) : is_euc_trail(p[i + len]))) {
    len++;
  }
  return i + len >= n ? declared : len;
}

static size_t euc_tw_char_head(const uint8_t* p, size_t n, size_t pos) {
  if (!is_euc_trail(p[pos])) {
    return pos;
  }
  size_t k = pos;
  while (k > 0 && is_euc_trail(p[k - 1])) {
    k--;
  }
  if (k > 0 && p[k - 1] == 0x8E) {
    k--;
  }
  size_t i = k;
  while (i < pos) {
    size_t len = euc_tw_declared_len(p, n, i);
    if (i + len > pos) {
      return i;
    }
    i += len;
  }
  return pos;
}

static inline size_t emacs_mule_declared_len(const uint8_t* p, size_t n, size_t i) {
  uint8_t lo;
  uint8_t hi;
  size_t declared = emacs_mule_declared(p[i], &lo, &hi);
  size_t len = 1;
  while (len < declared && i + len < n &&
         (len == 1 ? p[i + len] >= lo && p[i + len] <= hi : is_emacs_mule_trail(p[i + len]))) {
    len++;
  }
  return i + len >= n ? declared : len;
}

// Emacs-Mule is self-synchronizing.
static size_t emacs_mule_char_head(const uint8_t* p, size_t n, size_t pos) {
  size_t k = 0;
  while (k < 3 && k < pos && is_emacs_mule_trail(p[pos - k])) {
    k++;
  }
  size_t q = pos - k;
  if (q == pos || is_emacs_mule_trail(p[q])) {
    return pos;
  }
  return q + emacs_mule_declared_len(p, n, q) > pos ? q : pos;
}

static inline size_t declared_len(nk_scheme_t s, const uint8_t* p, size_t n, size_t i) {
  switch (s) {
    case NK_SCHEME_SHIFT_JIS:
      return shift_jis_declared_len(p, n, i);
    case NK_SCHEME_EUC_JP:
      return euc_jp_declared_len(p, n, i);
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
    case NK_SCHEME_GBK:
    case NK_SCHEME_CP949:
      return dbcs_declared_len(s, p, n, i);
    case NK_SCHEME_GB18030:
      return gb18030_declared_len(p, n, i);
    case NK_SCHEME_EUC_TW:
      return euc_tw_declared_len(p, n, i);
    default:
      return 1;
  }
}

size_t nk_scheme_char_head(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos) {
  if (pos >= n) {
    return n;
  }

  switch (s) {
    case NK_SCHEME_UTF_8:
      return utf_8_char_head(p, pos);
    case NK_SCHEME_SHIFT_JIS:
      return shift_jis_char_head(p, pos);
    case NK_SCHEME_EUC_JP:
      return euc_jp_char_head(p, n, pos);
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
    case NK_SCHEME_GBK:
    case NK_SCHEME_CP949:
      return dbcs_char_head(s, p, pos);
    case NK_SCHEME_GB18030:
      return gb18030_char_head(p, n, pos);
    case NK_SCHEME_EUC_TW:
      return euc_tw_char_head(p, n, pos);
    case NK_SCHEME_EMACS_MULE:
      return emacs_mule_char_head(p, n, pos);
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
    {
      bool big = s == NK_SCHEME_UTF_16BE;
      size_t unit = pos & ~(size_t)1;
      if (
        unit >= 2 && unit + 2 <= n && IS_LOW_SURROGATE(unit16(p + unit, big)) &&
        IS_HIGH_SURROGATE(unit16(p + unit - 2, big))
      ) {
        return unit - 2;
      }
      return unit;
    }
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      return pos & ~(size_t)3;
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
    {
      bool big = s == NK_SCHEME_WTF_16BE;
      size_t unit = pos & ~(size_t)1;
      if (
        unit >= 2 && unit + 2 <= n && IS_LOW_SURROGATE(unit16(p + unit, big)) &&
        IS_HIGH_SURROGATE(unit16(p + unit - 2, big))
      ) {
        return unit - 2;
      }
      return unit;
    }
    case NK_SCHEME_WTF_8:
      return utf_8_char_head(p, pos);
    case NK_SCHEME_CESU_8:
    {
      // As UTF-8 without 4-byte sequences, and a low surrogate goes back to
      // the high surrogate before it.
      size_t q = p[utf_8_char_head(p, pos)] >= 0xF0 ? pos : utf_8_char_head(p, pos);
      if (
        q >= 3 && q + 2 < n && p[q] == 0xED && p[q + 1] >= 0xB0 && p[q + 1] <= 0xBF && is_cont(p[q + 2]) &&
        p[q - 3] == 0xED && p[q - 2] >= 0xA0 && p[q - 2] <= 0xAF && is_cont(p[q - 1])
      ) {
        return q - 3;
      }
      return q;
    }
    default:
      return pos;
  }
}

void nk_head_cache_init(nk_head_cache_t* cache, uint64_t* bits, size_t bits_cap) {
  cache->bits = bits;
  cache->bits_cap = bits != NULL ? bits_cap : 0;
  cache->filled_to = 0;
  if (cache->bits_cap > 0) {
    memset(bits, 0, bits_cap * sizeof(uint64_t));
  }
}

static inline bool head_cache_get(const nk_head_cache_t* cache, size_t offset) {
  return (cache->bits[offset / 64] & ((uint64_t)1 << (offset % 64))) != 0;
}

size_t nk_scheme_char_head_cached(nk_scheme_t s, const uint8_t* p, size_t n, size_t pos, nk_head_cache_t* cache) {
  if (pos >= n) {
    return n;
  }

  const nk_scheme_info_t* info = &ink_scheme_info_table[s];
  if (
    (info->flags & NK_SCHEME_FLAG_BACK_LINEAR) == 0 || (info->flags & NK_SCHEME_FLAG_UNIMPLEMENTED) != 0 ||
    cache == NULL || cache->bits_cap == 0
  ) {
    return nk_scheme_char_head(s, p, n, pos);
  }

  size_t limit = cache->bits_cap * 64;
  if (pos >= limit) {
    return nk_scheme_char_head(s, p, n, pos);
  }

  size_t i = cache->filled_to;
  while (i <= pos) {
    cache->bits[i / 64] |= (uint64_t)1 << (i % 64);
    i += declared_len(s, p, n, i);
  }
  if (i > cache->filled_to) {
    cache->filled_to = i;
  }

  for (size_t k = 0; k < info->max_len && k <= pos; k++) {
    if (head_cache_get(cache, pos - k)) {
      return pos - k;
    }
  }
  return pos;
}
