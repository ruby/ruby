#include <naraku/internal/char_name.h>
#include <naraku/internal/charset.h>
#include <naraku/internal/name_hash.h>

#include <string.h>

#include "generated/char_names_unicode.h"

// The names of the characters, by the loose matching of UAX44-LM2.

#if CHAR_NAME_SEQUENCE_MAX_CODES > NK_CHAR_NAME_MAX_CODES
#error "a named sequence longer than NK_CHAR_NAME_MAX_CODES"
#endif

static bool starts_with(const uint8_t* key, size_t len, const char* prefix, size_t* rest) {
  // Most of the prefixes differ from the key at the first byte.
  if (prefix[0] != '\0' && (len == 0 || key[0] != (uint8_t)prefix[0])) {
    return false;
  }
  size_t k = strlen(prefix);
  if (k > len || memcmp(key, prefix, k) != 0) {
    return false;
  }
  *rest = k;
  return true;
}

static bool hangul_code(const uint8_t* key, size_t len, uint32_t* out_code) {
  for (uint32_t l = 0; l < sizeof(CHAR_NAME_JAMO_L) / sizeof(CHAR_NAME_JAMO_L[0]); l++) {
    size_t at_v;
    if (!starts_with(key, len, CHAR_NAME_JAMO_L[l], &at_v)) {
      continue;
    }
    for (uint32_t v = 0; v < sizeof(CHAR_NAME_JAMO_V) / sizeof(CHAR_NAME_JAMO_V[0]); v++) {
      size_t at_t;
      if (!starts_with(key + at_v, len - at_v, CHAR_NAME_JAMO_V[v], &at_t)) {
        continue;
      }
      at_t += at_v;
      for (uint32_t t = 0; t < sizeof(CHAR_NAME_JAMO_T) / sizeof(CHAR_NAME_JAMO_T[0]); t++) {
        size_t t_len = strlen(CHAR_NAME_JAMO_T[t]);
        if (t_len == len - at_t && memcmp(key + at_t, CHAR_NAME_JAMO_T[t], t_len) == 0) {
          // The Unicode Standard, 3.12: SBase + (LIndex * VCount + VIndex) * TCount + TIndex.
          *out_code = 0xAC00 + (l * 21 + v) * 28 + t;
          return true;
        }
      }
    }
  }
  return false;
}

static bool hex_code(const uint8_t* key, size_t len, uint32_t* out_code) {
  if (len < 4 || len > 6 || (len > 4 && key[0] == '0')) {
    return false;
  }
  uint32_t code = 0;
  for (size_t i = 0; i < len; i++) {
    uint8_t c = key[i];
    uint32_t digit;
    if (c >= '0' && c <= '9') {
      digit = (uint32_t)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = (uint32_t)(c - 'a' + 10);
    } else {
      return false;
    }
    code = code * 16 + digit;
  }
  *out_code = code;
  return true;
}

static bool derived_code(const uint8_t* key, size_t len, uint32_t* out_code) {
  size_t rest;
  if (starts_with(key, len, CHAR_NAME_HANGUL_KEY, &rest) && hangul_code(key + rest, len - rest, out_code)) {
    return true;
  }
  for (size_t p = 0; p < CHAR_NAME_PATTERN_COUNT; p++) {
    uint32_t code;
    if (!starts_with(key, len, CHAR_NAME_PATTERN_KEYS[p], &rest) || !hex_code(key + rest, len - rest, &code)) {
      continue;
    }
    for (size_t r = CHAR_NAME_PATTERN_RANGE_STARTS[p]; r < CHAR_NAME_PATTERN_RANGE_STARTS[p + 1]; r++) {
      if (code >= CHAR_NAME_PATTERN_RANGES[2 * r] && code <= CHAR_NAME_PATTERN_RANGES[2 * r + 1]) {
        *out_code = code;
        return true;
      }
    }
  }
  return false;
}

static const ink_char_name_table_t TABLE = {
  .displacements = CHAR_NAME_DISPLACEMENTS,
  .slots = CHAR_NAME_SLOTS,
  .record_blocks = CHAR_NAME_RECORD_BLOCKS,
  .phrases = CHAR_NAME_PHRASES,
  .word_blocks = CHAR_NAME_WORD_BLOCKS,
  .lexicon = CHAR_NAME_LEXICON,
  .bucket_count = CHAR_NAME_BUCKET_COUNT,
  .slot_count = CHAR_NAME_SLOT_COUNT,
  .one_byte_words = CHAR_NAME_ONE_BYTE_WORDS,
  .hyphen_kept_record = CHAR_NAME_HYPHEN_KEPT_RECORD,
};

static uint32_t name_code(uint32_t record) {
  size_t lo = 0;
  size_t hi = CHAR_NAME_RUN_COUNT;
  while (hi - lo > 1) {
    size_t mid = lo + (hi - lo) / 2;
    if (CHAR_NAME_RUN_RECORDS[mid] <= record) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return CHAR_NAME_RUN_CODES[lo] + (record - CHAR_NAME_RUN_RECORDS[lo]);
}

static bool lookup_unicode(const uint8_t* name, size_t n, uint32_t* out_codes, size_t* out_count, bool* out_sequence) {
  uint8_t key[CHAR_NAME_MAX_BYTES + INK_CHAR_NAME_KEY_PADDING];
  size_t len;
  if (!ink_char_name_key(name, n, key, sizeof(key), &len) || len == 0) {
    return false;
  }
  *out_sequence = false;
  *out_count = 1;
  if (derived_code(key, len, &out_codes[0])) {
    return true;
  }
  uint64_t hash = ink_name_hash(key, len);
  if (ink_char_name_ascii_code(key, len, hash, &out_codes[0])) {
    return true;
  }
  uint32_t record = ink_char_name_record(&TABLE, key, len, hash);
  if (record == INK_CHAR_NAME_NO_RECORD) {
    return false;
  }
  if (record < CHAR_NAME_NAME_COUNT) {
    out_codes[0] = name_code(record);
  } else if (record < CHAR_NAME_NAME_COUNT + CHAR_NAME_ALIAS_COUNT) {
    out_codes[0] = CHAR_NAME_ALIAS_CODES[record - CHAR_NAME_NAME_COUNT];
  } else {
    const uint32_t* string =
      CHAR_NAME_SEQUENCE_CODES + CHAR_NAME_SEQUENCE_STARTS[record - CHAR_NAME_NAME_COUNT - CHAR_NAME_ALIAS_COUNT];
    *out_sequence = true;
    *out_count = string[0];
    memcpy(out_codes, string + 1, string[0] * sizeof(uint32_t));
  }
  return true;
}

nk_error_t nk_char_name_lookup(const uint8_t* name, size_t n, nk_char_name_t* out_char_name) {
  uint32_t codes[CHAR_NAME_SEQUENCE_MAX_CODES];
  size_t count;
  bool sequence;
  if (!lookup_unicode(name, n, codes, &count, &sequence)) {
    return NK_ERR_INVALID_CHAR_NAME;
  }
  out_char_name->kind = sequence ? NK_CHAR_NAME_SEQUENCE : NK_CHAR_NAME_CHAR;
  memcpy(out_char_name->codes, codes, count * sizeof(uint32_t));
  out_char_name->codes_len = count;
  return NK_SUCCESS;
}

nk_error_t nk_encoding_char_name_lookup(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* name,
  size_t n,
  nk_char_name_t* out_char_name
) {
  uint8_t ascii[256];
  size_t len = 0;
  if (!ink_name_to_ascii(enc->scheme, name, n, ascii, sizeof(ascii), &len)) {
    return NK_ERR_INVALID_CHAR_NAME;
  }
  bool unicode_codes = (nk_scheme_info(enc->scheme)->flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0;
  // A compat charset has no mapping to Unicode.
  if (!unicode_codes && m == NK_CHARSET_COMPAT) {
    return NK_ERR_UNSUPPORTED_ENCODING;
  }
  nk_char_name_t char_name;
  nk_error_t err = nk_char_name_lookup(ascii, len, &char_name);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (!unicode_codes) {
    const ink_charset_t* cs = enc->consistent_charset;
    for (size_t i = 0; i < char_name.codes_len; i++) {
      uint32_t code = INK_CHARSET_UNMAPPED;
      if (cs->kind == INK_CHARSET_KIND_UNICODE) {
        code = char_name.codes[i] <= cs->max_code ? char_name.codes[i] : INK_CHARSET_UNMAPPED;
      } else if (cs->kind == INK_CHARSET_KIND_MAPPED) {
        code = ink_charset_mapped_from_unicode(cs, char_name.codes[i]);
      }
      if (code == INK_CHARSET_UNMAPPED) {
        return NK_ERR_CHAR_NAME_NOT_IN_ENCODING;
      }
      char_name.codes[i] = code;
    }
  }
  *out_char_name = char_name;
  return NK_SUCCESS;
}
