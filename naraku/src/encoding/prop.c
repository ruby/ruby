#include <naraku/internal/charset.h>

#include <naraku/internal/name_hash.h>

#include <string.h>

#include "generated/name2prop.h"

// Looks up the normalized name by its hash slot, which has the only name of
// the table that it may be.
static nk_error_t lookup_name(const uint8_t* name, size_t n, uint16_t* out_value) {
  // 8 bytes of zeros after the name for its last word.
  uint8_t normalized[PROP_NAME_MAX_BYTES + 8];
  size_t len = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = name[i];
    if (c >= 0x80) {
      return NK_ERR_INVALID_CHAR_PROP_NAME;
    }
    // ASCII case, `_`, `-` and white space are ignored, as Ruby's names of
    // the properties and UAX44-LM3.
    if (c == '_' || c == '-' || c == ' ' || (c >= '\t' && c <= '\r')) {
      continue;
    }
    if (len == PROP_NAME_MAX_BYTES) {
      return NK_ERR_INVALID_CHAR_PROP_NAME;
    }
    normalized[len++] = (uint8_t)(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
  }
  if (len == 0) {
    return NK_ERR_INVALID_CHAR_PROP_NAME;
  }
  memset(normalized + len, 0, 8);

  uint32_t slot = ink_name_hash_slot(
    ink_name_hash(normalized, len),
    PROP_NAME_DISPLACEMENTS,
    PROP_NAME_BUCKET_COUNT,
    PROP_NAME_SLOT_COUNT
  );
  uint32_t entry = PROP_NAME_SLOTS[slot];
  if ((entry & 63) != len || memcmp(PROP_NAME_POOL + (entry >> 6), normalized, len) != 0) {
    return NK_ERR_INVALID_CHAR_PROP_NAME;
  }
  *out_value = PROP_NAME_PROPS[slot];
  return NK_SUCCESS;
}

nk_error_t nk_prop_name_lookup(const uint8_t* name, size_t n, nk_prop_name_t* out_prop) {
  uint16_t value;
  nk_error_t err = lookup_name(name, n, &value);
  if (err != NK_SUCCESS) {
    return err;
  }
  bool string = value >= NK_MIN_STRING_PROP;
  out_prop->kind = string ? NK_PROP_NAME_STRING : NK_PROP_NAME_CHAR;
  out_prop->char_prop = string ? 0 : (nk_char_prop_t)value;
  out_prop->string_prop = string ? (nk_string_prop_t)value : 0;
  return NK_SUCCESS;
}

bool ink_name_to_ascii(nk_scheme_t scheme, const uint8_t* name, size_t n, uint8_t* out, size_t cap, size_t* out_len) {
  size_t len = 0;
  const uint8_t* end = name + n;
  while (name < end) {
    nk_char_t r = nk_scheme_next(scheme, name, (size_t)(end - name));
    if (r.status != NK_CHAR_VALID || r.code >= 0x80 || len >= cap) {
      return false;
    }
    out[len++] = (uint8_t)r.code;
    name += r.len;
  }
  *out_len = len;
  return true;
}

// Newline and XPosixPunct are internal and not allowed in `\p{...}`.
static bool char_prop_name_allowed(nk_charset_mode_t mode, nk_scheme_t scheme, nk_char_prop_t char_prop) {
  if (char_prop > NK_MAX_CHAR_PROP) {
    return false;
  }
  nk_scheme_flag_t flags = nk_scheme_info(scheme)->flags;
  if (mode == NK_CHARSET_CONSISTENT || (flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0) {
    return char_prop != NK_CHAR_PROP_NEWLINE;
  }
  if (char_prop >= NK_CHAR_PROP_ALPHA && char_prop <= NK_CHAR_PROP_PUNCT) {
    return char_prop != NK_CHAR_PROP_XPOSIXPUNCT;
  }
  if ((flags & NK_SCHEME_FLAG_COMPAT_JIS_SCRIPT_NAMES) != 0) {
    return char_prop == NK_CHAR_PROP_SCRIPT_LATIN || char_prop == NK_CHAR_PROP_SCRIPT_GREEK ||
           char_prop == NK_CHAR_PROP_SCRIPT_CYRILLIC || char_prop == NK_CHAR_PROP_SCRIPT_HIRAGANA ||
           char_prop == NK_CHAR_PROP_SCRIPT_KATAKANA || char_prop == NK_CHAR_PROP_SCRIPT_HAN;
  }
  return false;
}

nk_error_t nk_encoding_prop_name_lookup(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* name,
  size_t n,
  nk_prop_name_t* out_prop
) {
  uint8_t ascii[256];
  size_t len = 0;
  if (!ink_name_to_ascii(enc->scheme, name, n, ascii, sizeof(ascii), &len)) {
    return NK_ERR_INVALID_CHAR_PROP_NAME;
  }
  nk_prop_name_t prop;
  nk_error_t err = nk_prop_name_lookup(ascii, len, &prop);
  if (err != NK_SUCCESS) {
    return err;
  }
  bool allowed = prop.kind == NK_PROP_NAME_CHAR
                   ? char_prop_name_allowed(m, enc->scheme, prop.char_prop)
                   : nk_encoding_string_prop_kind(enc, m, prop.string_prop) != NK_PROP_UNSUPPORTED;
  if (!allowed) {
    return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
  }
  *out_prop = prop;
  return NK_SUCCESS;
}

bool ink_code_ranges_contain(const nk_code_ranges_t* ranges, uint32_t code) {
  size_t left = 0;
  size_t right = ranges->len;
  while (left < right) {
    size_t mid = left + (right - left) / 2;
    if (code < ranges->ranges[mid].first) {
      right = mid;
    } else if (code > ranges->ranges[mid].last) {
      left = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}
