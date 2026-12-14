#include <naraku/encoding.h>
#include <naraku/error.h>
#include <naraku/internal/onigmo_encoding.h>
#include <naraku/scheme.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

static nk_scheme_t scheme_of(OnigEncoding enc) {
  return enc->naraku_encoding->scheme;
}

int ink_onigmo_mbc_enc_len(const OnigUChar* p, const OnigUChar* e, OnigEncoding enc) {
  if (p >= e) {
    return ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(1);
  }
  nk_scheme_t scheme = scheme_of(enc);
  if (scheme == NK_SCHEME_SINGLE_BYTE) {
    return ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(1);
  }
  int len = nk_scheme_length_inline(scheme, p, (size_t)(e - p));
  if (NARAKU_LIKELY(len > 0)) {
    return ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(len);
  }
  return len == 0 ? ONIGENC_CONSTRUCT_MBCLEN_INVALID() : ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(-len);
}

int ink_onigmo_is_mbc_newline(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc) {
  if (p >= end) {
    return 0;
  }
  nk_char_t c = nk_scheme_next(scheme_of(enc), p, (size_t)(end - p));
  return c.status == NK_CHAR_VALID && c.code == '\n';
}

// For an invalid character, Onigmo gives the first byte, and INVALID_CODE_FE and INVALID_CODE_FF for 0xFE and 0xFF of
// UTF-8.
OnigCodePoint ink_onigmo_mbc_to_code(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc) {
  if (p >= end) {
    return 0;
  }
  nk_scheme_t scheme = scheme_of(enc);
  nk_char_t c = nk_scheme_next(scheme, p, (size_t)(end - p));
  if (c.status == NK_CHAR_VALID) {
    return c.code;
  }
  if (scheme == NK_SCHEME_UTF_8 && *p >= 0xFE) {
    return *p == 0xFE ? 0xFFFFFFFEU : 0xFFFFFFFFU;
  }
  return *p;
}

static int encode_error(nk_scheme_t scheme, nk_encode_t encoded) {
  if (encoded.status == NK_ENCODE_OUT_OF_RANGE && scheme == NK_SCHEME_UTF_8) {
    return ONIGERR_TOO_BIG_WIDE_CHAR_VALUE;
  }
  return ONIGERR_INVALID_CODE_POINT_VALUE;
}

// As onigenc_mb2_code_to_mbclen and onigenc_mb2_code_to_mbc, or the mb4 ones with `mb4`: code_to_mbc also writes the
// bytes of a code it rejects, and accepts a single byte only when it is not the first byte of a longer character.
static int mb_code_to_mbc(nk_scheme_t scheme, bool mb4, OnigCodePoint code, OnigUChar* buf) {
  int len;
  if (mb4) {
    len = (code & 0xFF000000) ? 4 : (code & 0xFF0000) ? 3 : (code & 0xFF00) ? 2 : 1;
  } else if (buf == NULL) {
    return code <= 0xFF ? 1 : code <= 0xFFFF ? 2 : ONIGERR_TOO_BIG_WIDE_CHAR_VALUE;
  } else {
    len = (code & 0xFF00) ? 2 : 1;
  }
  if (buf == NULL) {
    return len;
  }
  for (int i = 0; i < len; i++) {
    buf[i] = (OnigUChar)(code >> (8 * (len - 1 - i)));
  }
  return len == 1 && nk_scheme_next(scheme, buf, 1).status != NK_CHAR_INCOMPLETE ? 1 : 0;
}

static void put_utf_8_surrogate(OnigCodePoint code, OnigUChar* buf) {
  buf[0] = (OnigUChar)(0xE0 | (code >> 12));
  buf[1] = (OnigUChar)(0x80 | ((code >> 6) & 0x3F));
  buf[2] = (OnigUChar)(0x80 | (code & 0x3F));
}

// Onigmo's code_to_mbclen (with `buf` NULL) and code_to_mbc of a code that Naraku does not encode, which Ruby relies
// on: the length, or 0 for a code that Onigmo rejects, or an error of code_to_mbclen. code_to_mbc of EUC-JP and of the
// encodings of mb_code_to_mbc writes the bytes also when it rejects the code.
static int code_to_mbc_as_onigmo(nk_scheme_t scheme, OnigCodePoint code, OnigUChar* buf) {
  switch (scheme) {
    case NK_SCHEME_UTF_8:
    case NK_SCHEME_CESU_8:
      if (code >= 0xD800 && code <= 0xDFFF) {
        if (buf != NULL) {
          put_utf_8_surrogate(code, buf);
        }
        return 3;
      }
      if (code == 0xFFFFFFFEU || code == 0xFFFFFFFFU) {
        if (buf != NULL) {
          buf[0] = (OnigUChar)(code & 0xFF);
        }
        return 1;
      }
      return 0;
    case NK_SCHEME_SHIFT_JIS:
      if (code < 0x100) {
        if ((code >= 0x81 && code <= 0x9F) || (code >= 0xE0 && code <= 0xFC)) {
          return 0;
        }
        if (buf != NULL) {
          buf[0] = (OnigUChar)code;
        }
        return 1;
      }
      if (code <= 0xFFFF && nk_scheme_can_be_non_first_byte(scheme, (uint8_t)(code & 0xFF))) {
        if (buf != NULL) {
          buf[0] = (OnigUChar)(code >> 8);
          buf[1] = (OnigUChar)(code & 0xFF);
        }
        return 2;
      }
      return 0;
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
      if (code >= 0xD800 && code <= 0xDFFF) {
        if (buf != NULL) {
          OnigUChar high = (OnigUChar)(code >> 8);
          OnigUChar low = (OnigUChar)code;
          buf[0] = scheme == NK_SCHEME_UTF_16BE ? high : low;
          buf[1] = scheme == NK_SCHEME_UTF_16BE ? low : high;
        }
        return 2;
      }
      // code_to_mbclen gives 4 above U+FFFF, and code_to_mbc rejects the code.
      return buf != NULL ? 0 : (code > 0xFFFF ? 4 : 2);
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      if (buf != NULL) {
        for (int i = 0; i < 4; i++) {
          buf[scheme == NK_SCHEME_UTF_32BE ? i : 3 - i] = (OnigUChar)(code >> (8 * (3 - i)));
        }
      }
      return 4;
    case NK_SCHEME_EUC_JP:
      if (buf == NULL) {
        if (code <= 0xFFFFFF && (code & 0xFF808080) == 0x808080) {
          return 3;
        }
        return (code & 0xFFFF8080) == 0x8080 ? 2 : 0;
      } else {
        int len = 0;
        if (code & 0xFF0000) {
          buf[len++] = (OnigUChar)(code >> 16);
        }
        if (code & 0xFF00) {
          buf[len++] = (OnigUChar)(code >> 8);
        }
        buf[len++] = (OnigUChar)code;
        nk_char_t c = nk_scheme_next(scheme, buf, (size_t)len);
        return c.status == NK_CHAR_VALID && c.len == len ? len : 0;
      }
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_CP949:
    case NK_SCHEME_GBK:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
      return mb_code_to_mbc(scheme, false, code, buf);
    case NK_SCHEME_GB18030:
    case NK_SCHEME_EUC_TW:
      return mb_code_to_mbc(scheme, true, code, buf);
    case NK_SCHEME_EMACS_MULE:
      // code_to_mbclen by the bits of the bytes, and code_to_mbc as onigenc_mb4_code_to_mbc.
      if (buf == NULL) {
        if ((code & 0x80808080) == 0x80808080) {
          return 4;
        }
        if ((code & 0xFF808080) == 0x00808080) {
          return 3;
        }
        return (code & 0xFFFF8080) == 0x00008080 ? 2 : 0;
      }
      return mb_code_to_mbc(scheme, true, code, buf);
    default:
      if (code > 0xFF) {
        return 0;
      }
      if (buf != NULL) {
        buf[0] = (OnigUChar)code;
      }
      return 1;
  }
}

int ink_onigmo_code_to_mbclen(OnigCodePoint code, OnigEncoding enc) {
  nk_scheme_t scheme = scheme_of(enc);
  nk_encode_t encoded = nk_scheme_encode(scheme, code, NULL, 0);
  if (encoded.status == NK_ENCODE_OK) {
    return encoded.written;
  }
  int len = code_to_mbc_as_onigmo(scheme, code, NULL);
  return len != 0 ? len : encode_error(scheme, encoded);
}

int ink_onigmo_code_to_mbc(OnigCodePoint code, OnigUChar* buf, OnigEncoding enc) {
  nk_scheme_t scheme = scheme_of(enc);
  nk_encode_t encoded = nk_scheme_encode(scheme, code, buf, ONIGENC_CODE_TO_MBC_MAXLEN);
  if (encoded.status == NK_ENCODE_OK) {
    return encoded.written;
  }
  int len = code_to_mbc_as_onigmo(scheme, code, buf);
  return len > 0 ? len : encode_error(scheme, encoded);
}

static nk_case_fold_t case_fold_of(OnigCaseFoldType flag) {
  nk_case_fold_t fold = nk_case_fold_default();
  if (!(flag & INTERNAL_ONIGENC_CASE_FOLD_MULTI_CHAR)) {
    fold.kind = NK_CASE_FOLD_SIMPLE;
  }
  if (flag & ONIGENC_CASE_ASCII_ONLY) {
    fold.locale = NK_CASE_FOLD_LOCALE_ASCII;
  } else if (flag & ONIGENC_CASE_FOLD_TURKISH_AZERI) {
    fold.locale = NK_CASE_FOLD_LOCALE_TURKIC;
  }
  return fold;
}

int ink_onigmo_mbc_case_fold(
  OnigCaseFoldType flag,
  const OnigUChar** pp,
  const OnigUChar* end,
  OnigUChar* to,
  OnigEncoding enc
) {
  const OnigUChar* p = *pp;
  if (p >= end) {
    return 0;
  }
  const nk_encoding_t* nk = enc->naraku_encoding;
  nk_char_t c = nk_scheme_next(nk->scheme, p, (size_t)(end - p));
  *pp += c.len;
  nk_case_fold_t fold = case_fold_of(flag);
  // As Onigmo, a Unicode encoding folds a character to several ones whatever the flag.
  if (nk_scheme_info(nk->scheme)->flags & NK_SCHEME_FLAG_UNICODE_CODES) {
    fold.kind = NK_CASE_FOLD_FULL;
  }
  uint32_t codes[NK_MAX_FOLD_LEN];
  size_t n = c.status == NK_CHAR_VALID ? nk_encoding_fold(nk, NK_CHARSET_COMPAT, fold, c.code, codes) : 0;
  if (n > 1 || (n == 1 && codes[0] != c.code)) {
    OnigUChar folded[ONIGENC_MBC_CASE_FOLD_MAXLEN];
    size_t len = 0;
    size_t i = 0;
    for (; i < n; i++) {
      nk_encode_t encoded = nk_scheme_encode(nk->scheme, codes[i], folded + len, sizeof(folded) - len);
      if (encoded.status != NK_ENCODE_OK) {
        break;
      }
      len += encoded.written;
    }
    if (i == n) {
      memcpy(to, folded, len);
      return (int)len;
    }
  }
  memcpy(to, p, c.len);
  return c.len;
}

int ink_onigmo_apply_all_case_fold(OnigCaseFoldType flag, OnigApplyAllCaseFoldFunc f, void* arg, OnigEncoding enc) {
  (void)flag;
  (void)f;
  (void)arg;
  (void)enc;
  return ONIG_NO_SUPPORT_CONFIG;
}

static int expanded_fold_items(
  const nk_encoding_t* enc,
  nk_case_fold_t fold,
  const uint32_t* folded,
  size_t len,
  int bytes,
  OnigCaseFoldCodeItem acs[]
) {
  acs[0] = (OnigCaseFoldCodeItem){.byte_len = bytes, .code_len = (int)len};
  for (size_t i = 0; i < len; i++) {
    acs[0].code[i] = folded[i];
  }
  int count = 1;
  for (size_t i = 0; i < len; i++) {
    uint32_t variants[NK_MAX_UNFOLD_LEN];
    size_t n = nk_encoding_unfold(enc, NK_CHARSET_COMPAT, fold, &folded[i], 1, variants);
    int before = count;
    for (size_t j = 0; j < n; j++) {
      if (count + before > ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM) {
        return ONIG_NO_SUPPORT_CONFIG;
      }
      for (int k = 0; k < before; k++) {
        acs[count] = acs[k];
        acs[count++].code[i] = variants[j];
      }
    }
  }
  return count;
}

int ink_onigmo_get_case_fold_codes_by_str(
  OnigCaseFoldType flag,
  const OnigUChar* p,
  const OnigUChar* end,
  OnigCaseFoldCodeItem acs[],
  OnigEncoding enc
) {
  nk_case_fold_t fold = case_fold_of(flag);
  const nk_encoding_t* nk = enc->naraku_encoding;
  const OnigUChar* start = p;
  uint32_t folded[NK_MAX_FOLD_LEN];
  size_t len = 0;
  int count = 0;
  while (p < end && len < NK_MAX_FOLD_LEN) {
    nk_char_t c = nk_scheme_next(nk->scheme, p, (size_t)(end - p));
    if (c.status != NK_CHAR_VALID) {
      break;
    }
    uint32_t codes[NK_MAX_FOLD_LEN];
    size_t n = nk_encoding_fold(nk, NK_CHARSET_COMPAT, fold, c.code, codes);
    if (n > NK_MAX_FOLD_LEN - len) {
      break;
    }
    bool first = p == start;
    p += c.len;
    int bytes = (int)(p - start);
    if (first && n > 1) {
      count = expanded_fold_items(nk, fold, codes, n, bytes, acs);
      if (count < 0) {
        return count;
      }
    } else if (first && codes[0] != c.code) {
      acs[count++] = (OnigCaseFoldCodeItem){.byte_len = bytes, .code_len = 1, .code = {codes[0]}};
    }

    memcpy(folded + len, codes, n * sizeof(*codes));
    len += n;
    uint32_t unfolded[NK_MAX_UNFOLD_LEN];
    size_t matches = nk_encoding_unfold(nk, NK_CHARSET_COMPAT, fold, folded, len, unfolded);
    for (size_t i = 0; i < matches; i++) {
      if (first && unfolded[i] == c.code) {
        continue;
      }
      if (count == ONIGENC_GET_CASE_FOLD_CODES_MAX_NUM) {
        return ONIG_NO_SUPPORT_CONFIG;
      }
      acs[count++] = (OnigCaseFoldCodeItem){.byte_len = bytes, .code_len = 1, .code = {unfolded[i]}};
    }
    if (fold.kind == NK_CASE_FOLD_SIMPLE) {
      break;
    }
  }
  return count;
}

int ink_onigmo_property_name_to_ctype(OnigEncoding enc, const OnigUChar* p, const OnigUChar* end) {
  uint8_t name[64];
  size_t n = 0;
  while (p < end) {
    nk_char_t c = nk_scheme_next(scheme_of(enc), p, (size_t)(end - p));
    if (c.status != NK_CHAR_VALID || c.code >= 0x80 || n == sizeof(name)) {
      return ONIGERR_INVALID_CHAR_PROPERTY_NAME;
    }
    name[n++] = (uint8_t)c.code;
    p += c.len;
  }
  nk_prop_name_t prop;
  if (
    nk_prop_name_lookup(name, n, &prop) != NK_SUCCESS || prop.kind != NK_PROP_NAME_CHAR ||
    nk_encoding_prop_kind(enc->naraku_encoding, NK_CHARSET_COMPAT, prop.char_prop) != NK_PROP_STATIC
  ) {
    return ONIGERR_INVALID_CHAR_PROPERTY_NAME;
  }
  return (int)prop.char_prop;
}

int ink_onigmo_is_code_ctype(OnigCodePoint code, OnigCtype ctype, OnigEncoding enc) {
  return ctype <= NK_MAX_CHAR_PROP &&
         nk_encoding_has(enc->naraku_encoding, NK_CHARSET_COMPAT, code, (nk_char_prop_t)ctype);
}

int ink_onigmo_get_ctype_code_range(
  OnigCtype ctype,
  OnigCodePoint* sb_out,
  const OnigCodePoint* ranges[],
  OnigEncoding enc
) {
  (void)ctype;
  (void)sb_out;
  (void)ranges;
  (void)enc;
  return ONIG_NO_SUPPORT_CONFIG;
}

OnigUChar*
ink_onigmo_left_adjust_char_head(const OnigUChar* start, const OnigUChar* s, const OnigUChar* end, OnigEncoding enc) {
  nk_scheme_t scheme = scheme_of(enc);
  if (scheme == NK_SCHEME_SINGLE_BYTE || s <= start || s >= end) {
    return (OnigUChar*)s;
  }
  return (OnigUChar*)start + nk_scheme_char_head(scheme, start, (size_t)(end - start), (size_t)(s - start));
}

int ink_onigmo_is_allowed_reverse_match(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc) {
  nk_scheme_t scheme = scheme_of(enc);
  if (nk_scheme_info(scheme)->flags & NK_SCHEME_FLAG_SELF_SYNC) {
    return 1;
  }
  return p < end && !nk_scheme_can_be_non_first_byte(scheme, *p);
}

int ink_onigmo_case_map(
  OnigCaseFoldType* flagP,
  const OnigUChar** pp,
  const OnigUChar* end,
  OnigUChar* to,
  OnigUChar* to_end,
  OnigEncoding enc
) {
  (void)flagP;
  (void)pp;
  (void)end;
  (void)to;
  (void)to_end;
  (void)enc;
  return ONIG_NO_SUPPORT_CONFIG;
}
