#include "common.h"

static inline nk_encode_t encode_fail(nk_encode_status_t status) {
  return (nk_encode_t){.written = 0, .status = (uint8_t)status};
}

static nk_encode_t encode_write(uint32_t packed, size_t len, uint8_t* buf, size_t cap) {
  if (buf == NULL) {
    return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
  }
  if (cap < len) {
    return encode_fail(NK_ENCODE_NO_ROOM);
  }
  for (size_t i = 0; i < len; i++) {
    buf[i] = (uint8_t)(packed >> (8 * (len - 1 - i)));
  }
  return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
}

static nk_encode_t utf_8_encode(uint32_t code, uint8_t* buf, size_t cap) {
  size_t len;
  if (code <= 0x7F) {
    len = 1;
  } else if (code <= 0x7FF) {
    len = 2;
  } else if (code <= 0xFFFF) {
    if (code >= 0xD800 && code <= 0xDFFF) {
      return encode_fail(NK_ENCODE_INVALID_CODE);
    }
    len = 3;
  } else if (code <= 0x10FFFF) {
    len = 4;
  } else {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }

  if (buf == NULL) {
    return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
  }
  if (cap < len) {
    return encode_fail(NK_ENCODE_NO_ROOM);
  }

  switch (len) {
    case 1:
      buf[0] = (uint8_t)code;
      break;
    case 2:
      buf[0] = (uint8_t)(0xC0 | (code >> 6));
      buf[1] = (uint8_t)(0x80 | (code & 0x3F));
      break;
    case 3:
      buf[0] = (uint8_t)(0xE0 | (code >> 12));
      buf[1] = (uint8_t)(0x80 | ((code >> 6) & 0x3F));
      buf[2] = (uint8_t)(0x80 | (code & 0x3F));
      break;
    default:
      buf[0] = (uint8_t)(0xF0 | (code >> 18));
      buf[1] = (uint8_t)(0x80 | ((code >> 12) & 0x3F));
      buf[2] = (uint8_t)(0x80 | ((code >> 6) & 0x3F));
      buf[3] = (uint8_t)(0x80 | (code & 0x3F));
      break;
  }
  return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
}

static nk_encode_t shift_jis_encode(uint32_t code, uint8_t* buf, size_t cap) {
  if (code > 0xFFFF) {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }

  if (code > 0xFF) {
    uint8_t first = (uint8_t)(code >> 8);
    uint8_t second = (uint8_t)code;
    if (nk_scheme_shift_jis_first_bytes[first] != 2 || nk_scheme_shift_jis_second_bytes[second] != 2) {
      return encode_fail(NK_ENCODE_INVALID_CODE);
    }
    return encode_write(code, 2, buf, cap);
  }

  if (nk_scheme_shift_jis_first_bytes[code] != 1) {
    return encode_fail(NK_ENCODE_INVALID_CODE);
  }
  return encode_write(code, 1, buf, cap);
}

static inline void utf_8_encode_surrogate(uint32_t u, uint8_t* buf) {
  buf[0] = 0xED;
  buf[1] = (uint8_t)(0x80 | ((u >> 6) & 0x3F));
  buf[2] = (uint8_t)(0x80 | (u & 0x3F));
}

static inline void put_unit16(uint8_t* buf, uint32_t u, bool big) {
  buf[big ? 0 : 1] = (uint8_t)(u >> 8);
  buf[big ? 1 : 0] = (uint8_t)u;
}

static nk_encode_t utf_16_encode(uint32_t code, uint8_t* buf, size_t cap, bool big) {
  if (code > 0x10FFFF) {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }
  if (code >= 0xD800 && code <= 0xDFFF) {
    return encode_fail(NK_ENCODE_INVALID_CODE);
  }
  size_t len = code <= 0xFFFF ? 2 : 4;
  if (buf == NULL) {
    return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
  }
  if (cap < len) {
    return encode_fail(NK_ENCODE_NO_ROOM);
  }
  if (len == 2) {
    put_unit16(buf, code, big);
  } else {
    uint32_t c = code - 0x10000;
    put_unit16(buf, 0xD800 + (c >> 10), big);
    put_unit16(buf + 2, 0xDC00 + (c & 0x3FF), big);
  }
  return (nk_encode_t){.written = (uint8_t)len, .status = NK_ENCODE_OK};
}

static nk_encode_t utf_32_encode(uint32_t code, uint8_t* buf, size_t cap, bool big) {
  if (code > 0x10FFFF) {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }
  if (code >= 0xD800 && code <= 0xDFFF) {
    return encode_fail(NK_ENCODE_INVALID_CODE);
  }
  if (buf == NULL) {
    return (nk_encode_t){.written = 4, .status = NK_ENCODE_OK};
  }
  if (cap < 4) {
    return encode_fail(NK_ENCODE_NO_ROOM);
  }
  for (size_t i = 0; i < 4; i++) {
    buf[big ? i : 3 - i] = (uint8_t)(code >> (8 * (3 - i)));
  }
  return (nk_encode_t){.written = 4, .status = NK_ENCODE_OK};
}

static nk_encode_t euc_jp_encode(uint32_t code, uint8_t* buf, size_t cap) {
  if (code <= 0x7F) {
    return encode_write(code, 1, buf, cap);
  }
  if (code > 0xFFFFFF) {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }
  uint8_t b2 = (uint8_t)(code >> 16);
  uint8_t b1 = (uint8_t)(code >> 8);
  uint8_t b0 = (uint8_t)code;
  if (code <= 0xFFFF) {
    if ((b1 == 0x8E || is_euc_trail(b1)) && is_euc_trail(b0)) {
      return encode_write(code, 2, buf, cap);
    }
  } else if (b2 == 0x8F && is_euc_trail(b1) && is_euc_trail(b0)) {
    return encode_write(code, 3, buf, cap);
  }
  return encode_fail(NK_ENCODE_INVALID_CODE);
}

static nk_encode_t dbcs_encode(nk_scheme_t s, uint32_t code, uint8_t* buf, size_t cap) {
  if (code > 0xFFFF) {
    return encode_fail(NK_ENCODE_OUT_OF_RANGE);
  }
  if (code <= 0xFF) {
    return dbcs_single(s, (uint8_t)code) ? encode_write(code, 1, buf, cap) : encode_fail(NK_ENCODE_INVALID_CODE);
  }
  uint8_t first = (uint8_t)(code >> 8);
  if (dbcs_single(s, first) || !dbcs_first(s, first) || !dbcs_second(s, (uint8_t)code)) {
    return encode_fail(NK_ENCODE_INVALID_CODE);
  }
  return encode_write(code, 2, buf, cap);
}

static nk_encode_t gb18030_encode(uint32_t code, uint8_t* buf, size_t cap) {
  if (code <= 0xFFFF) {
    return code >= 0x80 && code <= 0xFF ? encode_fail(NK_ENCODE_INVALID_CODE)
                                        : dbcs_encode(NK_SCHEME_GBK, code, buf, cap);
  }
  uint8_t b3 = (uint8_t)(code >> 24);
  uint8_t b2 = (uint8_t)(code >> 16);
  uint8_t b1 = (uint8_t)(code >> 8);
  uint8_t b0 = (uint8_t)code;
  if (b3 >= 0x81 && b3 <= 0xFE && is_gb18030_digit(b2) && b1 >= 0x81 && b1 <= 0xFE && is_gb18030_digit(b0)) {
    return encode_write(code, 4, buf, cap);
  }
  return encode_fail(code > 0xFEFFFFFF ? NK_ENCODE_OUT_OF_RANGE : NK_ENCODE_INVALID_CODE);
}

static nk_encode_t euc_tw_encode(uint32_t code, uint8_t* buf, size_t cap) {
  if (code <= 0x7F) {
    return encode_write(code, 1, buf, cap);
  }
  uint8_t b3 = (uint8_t)(code >> 24);
  uint8_t b2 = (uint8_t)(code >> 16);
  uint8_t b1 = (uint8_t)(code >> 8);
  uint8_t b0 = (uint8_t)code;
  if (code <= 0xFFFF) {
    if (is_euc_trail(b1) && is_euc_trail(b0)) {
      return encode_write(code, 2, buf, cap);
    }
  } else if (b3 == 0x8E && is_euc_tw_plane(b2) && is_euc_trail(b1) && is_euc_trail(b0)) {
    return encode_write(code, 4, buf, cap);
  }
  return encode_fail(NK_ENCODE_INVALID_CODE);
}

static nk_encode_t emacs_mule_encode(uint32_t code, uint8_t* buf, size_t cap) {
  if (code <= 0x7F) {
    return encode_write(code, 1, buf, cap);
  }
  uint8_t bytes[4];
  size_t len = code <= 0xFFFF ? 2 : code <= 0xFFFFFF ? 3 : 4;
  for (size_t i = 0; i < len; i++) {
    bytes[i] = (uint8_t)(code >> (8 * (len - 1 - i)));
  }
  nk_char_t c = nk_scheme_next(NK_SCHEME_EMACS_MULE, bytes, len);
  if (c.status != NK_CHAR_VALID || c.len != len) {
    return encode_fail(NK_ENCODE_INVALID_CODE);
  }
  return encode_write(code, len, buf, cap);
}

nk_encode_t nk_scheme_encode(nk_scheme_t s, uint32_t code, uint8_t* out_bytes, size_t cap) {
  switch (s) {
    case NK_SCHEME_SINGLE_BYTE:
      return code <= 0xFF ? encode_write(code, 1, out_bytes, cap) : encode_fail(NK_ENCODE_OUT_OF_RANGE);
    case NK_SCHEME_US_ASCII:
      return code <= 0x7F ? encode_write(code, 1, out_bytes, cap) : encode_fail(NK_ENCODE_OUT_OF_RANGE);
    case NK_SCHEME_UTF_8:
      return utf_8_encode(code, out_bytes, cap);
    case NK_SCHEME_SHIFT_JIS:
      return shift_jis_encode(code, out_bytes, cap);
    case NK_SCHEME_EUC_JP:
      return euc_jp_encode(code, out_bytes, cap);
    case NK_SCHEME_EUC_KR:
    case NK_SCHEME_BIG5:
    case NK_SCHEME_BIG5_HKSCS:
    case NK_SCHEME_BIG5_UAO:
    case NK_SCHEME_GBK:
    case NK_SCHEME_CP949:
      return dbcs_encode(s, code, out_bytes, cap);
    case NK_SCHEME_GB18030:
      return gb18030_encode(code, out_bytes, cap);
    case NK_SCHEME_EUC_TW:
      return euc_tw_encode(code, out_bytes, cap);
    case NK_SCHEME_EMACS_MULE:
      return emacs_mule_encode(code, out_bytes, cap);
    case NK_SCHEME_UTF_16LE:
    case NK_SCHEME_UTF_16BE:
      return utf_16_encode(code, out_bytes, cap, s == NK_SCHEME_UTF_16BE);
    case NK_SCHEME_UTF_32LE:
    case NK_SCHEME_UTF_32BE:
      return utf_32_encode(code, out_bytes, cap, s == NK_SCHEME_UTF_32BE);
    case NK_SCHEME_WTF_8:
      if (code >= 0xD800 && code <= 0xDFFF) {
        return encode_write(0xED0000 | (0x80 | ((code >> 6) & 0x3F)) << 8 | (0x80 | (code & 0x3F)), 3, out_bytes, cap);
      }
      return utf_8_encode(code, out_bytes, cap);
    case NK_SCHEME_WTF_16LE:
    case NK_SCHEME_WTF_16BE:
      if (code >= 0xD800 && code <= 0xDFFF) {
        if (out_bytes != NULL && cap < 2) {
          return encode_fail(NK_ENCODE_NO_ROOM);
        }
        if (out_bytes != NULL) {
          put_unit16(out_bytes, code, s == NK_SCHEME_WTF_16BE);
        }
        return (nk_encode_t){.written = 2, .status = NK_ENCODE_OK};
      }
      return utf_16_encode(code, out_bytes, cap, s == NK_SCHEME_WTF_16BE);
    case NK_SCHEME_CESU_8:
      if (code > 0xFFFF && code <= 0x10FFFF) {
        uint32_t c = code - 0x10000;
        uint32_t high = 0xD800 + (c >> 10);
        uint32_t low = 0xDC00 + (c & 0x3FF);
        if (out_bytes != NULL && cap < 6) {
          return encode_fail(NK_ENCODE_NO_ROOM);
        }
        if (out_bytes != NULL) {
          utf_8_encode_surrogate(high, out_bytes);
          utf_8_encode_surrogate(low, out_bytes + 3);
        }
        return (nk_encode_t){.written = 6, .status = NK_ENCODE_OK};
      }
      return utf_8_encode(code, out_bytes, cap);
    default:
      return encode_fail(NK_ENCODE_INVALID_CODE);
  }
}
