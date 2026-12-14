/**********************************************************************

  naraku_encoding.c -

  $Author$
  created at: Thu May 24 17:23:27 JST 2007

  Copyright (C) 2007 Yukihiro Matsumoto

**********************************************************************/

#include "encoding_common.c"
#include <naraku/encoding.h>
#include <naraku/scheme.h>

static inline nk_scheme_t
enc_scheme(rb_encoding *enc)
{
    return enc->naraku_encoding->scheme;
}

/* A call, so that the compiler does not select the length of a valid character among constants after the loads it waits for. */
static __attribute__((__noinline__, __cold__)) int
enc_precise_mbclen_failure(int len)
{
    return len == 0 ? ONIGENC_CONSTRUCT_MBCLEN_INVALID() : ONIGENC_CONSTRUCT_MBCLEN_NEEDMORE(-len);
}

/* The length of the character at p as Onigmo's precise_mbc_enc_len, for n > 0. */
static inline __attribute__((always_inline)) int
enc_scheme_precise_mbclen(nk_scheme_t scheme, const uint8_t *p, size_t n)
{
    int len = nk_scheme_length_inline(scheme, p, n);
    if (NARAKU_LIKELY(len > 0)) return ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(len);
    return enc_precise_mbclen_failure(len);
}

/* The schemes whose codes are the bytes of their characters packed, big endian. */
static inline __attribute__((always_inline)) int
enc_packed_scheme(nk_scheme_t scheme)
{
    switch (scheme) {
      case NK_SCHEME_SHIFT_JIS:
      case NK_SCHEME_EUC_JP:
      case NK_SCHEME_EUC_KR:
      case NK_SCHEME_CP949:
      case NK_SCHEME_GBK:
      case NK_SCHEME_GB18030:
      case NK_SCHEME_BIG5:
      case NK_SCHEME_BIG5_HKSCS:
      case NK_SCHEME_BIG5_UAO:
      case NK_SCHEME_EUC_TW:
      case NK_SCHEME_EMACS_MULE:
        return 1;
      default:
        return 0;
    }
}

/* Returns the length of the valid character at p < end and writes its code, or returns 0 or less. */
static inline __attribute__((always_inline)) int
enc_decode(nk_scheme_t scheme, const UChar *p, const UChar *end, OnigCodePoint *code)
{
    if (enc_packed_scheme(scheme)) {
        int len = nk_scheme_length_inline(scheme, p, (size_t)(end - p));
        if (len > 0) {
            OnigCodePoint c = p[0];
            if (len >= 2) {
                c = c << 8 | p[1];
                if (len >= 3) {
                    c = c << 8 | p[2];
                    if (len >= 4) c = c << 8 | p[3];
                }
            }
            *code = c;
        }
        return len;
    }
    else {
        nk_char_t r = nk_scheme_next_inline(scheme, p, (size_t)(end - p));
        *code = r.code;
        return r.status == NK_CHAR_VALID ? (int)r.len : 0;
    }
}

/* The inline functions of Naraku test these schemes last unless the scheme is a constant, which specializes them. */
#define ENC_FOREACH_WIDE_SCHEME(f) f(UTF_16LE) f(UTF_16BE) f(WTF_16LE) f(WTF_16BE) f(UTF_32LE) f(UTF_32BE)

/* The length of the character at p as Onigmo's precise_mbc_enc_len, for p < e. */
static inline int
enc_precise_mbclen(const char *p, const char *e, rb_encoding *enc)
{
    nk_scheme_t scheme = enc_scheme(enc);

    if (scheme == NK_SCHEME_SINGLE_BYTE) return ONIGENC_CONSTRUCT_MBCLEN_CHARFOUND(1);
    if (scheme == NK_SCHEME_UTF_8) return enc_scheme_precise_mbclen(NK_SCHEME_UTF_8, (const uint8_t *)p, (size_t)(e - p));
    switch (scheme) {
#define ENC_SCHEME_CASE(name) case NK_SCHEME_##name: return enc_scheme_precise_mbclen(NK_SCHEME_##name, (const uint8_t *)p, (size_t)(e - p));
        ENC_FOREACH_WIDE_SCHEME(ENC_SCHEME_CASE)
#undef ENC_SCHEME_CASE
      default:
        return enc_scheme_precise_mbclen(scheme, (const uint8_t *)p, (size_t)(e - p));
    }
}

static VALUE
enc_unicode_version(void)
{
    char version[sizeof("255.255.255")];

    snprintf(version, sizeof(version), "%d.%d.%d",
             (NK_UNICODE_VERSION >> 16) & 0xFF, (NK_UNICODE_VERSION >> 8) & 0xFF, NK_UNICODE_VERSION & 0xFF);
    return rb_usascii_str_new_cstr(version);
}

int
rb_enc_fast_mbclen(const char *p, const char *e, rb_encoding *enc)
{
    int n = enc_precise_mbclen(p, e, enc);
    if (MBCLEN_CHARFOUND_P(n))
        return MBCLEN_CHARFOUND_LEN(n);
    else if (MBCLEN_NEEDMORE_P(n))
        return (int)(e-p) + MBCLEN_NEEDMORE_LEN(n);
    return 1;
}

OnigCodePoint
rb_enc_mbc_to_codepoint(const char *p, const char *e, rb_encoding *enc)
{
    nk_scheme_t scheme = enc_scheme(enc);
    OnigCodePoint code;
    int len = 0;

    if (p < e && scheme == NK_SCHEME_UTF_8) {
        nk_char_t r = nk_scheme_utf_8_next_inline((const uint8_t *)p, (size_t)(e - p));
        if (NARAKU_LIKELY(r.status == NK_CHAR_VALID)) return r.code;
    }
    else if (p < e && scheme == NK_SCHEME_SINGLE_BYTE) {
        return (unsigned char)*p;
    }
    else if (p < e) {
        switch (scheme) {
#define ENC_SCHEME_CASE(name) case NK_SCHEME_##name: len = enc_decode(NK_SCHEME_##name, (const UChar *)p, (const UChar *)e, &code); break;
            ENC_FOREACH_WIDE_SCHEME(ENC_SCHEME_CASE)
#undef ENC_SCHEME_CASE
          default:
            len = enc_decode(scheme, (const UChar *)p, (const UChar *)e, &code);
            break;
        }
    }
    if (len > 0) return code;
    return ONIGENC_MBC_TO_CODE(enc, (const UChar *)p, (const UChar *)e);
}

int
rb_enc_code_to_mbclen(int c, rb_encoding *enc)
{
    nk_scheme_t scheme = enc_scheme(enc);
    OnigCodePoint code = (OnigCodePoint)c;

    if (scheme == NK_SCHEME_UTF_8 && code <= 0x10FFFF) return code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    if (scheme == NK_SCHEME_SINGLE_BYTE && code <= 0xFF) return 1;
    if (code < 0x80 && scheme != NK_SCHEME_UTF_16LE && scheme != NK_SCHEME_UTF_16BE && scheme != NK_SCHEME_UTF_32LE &&
        scheme != NK_SCHEME_UTF_32BE) {
        return 1;
    }
    return ONIGENC_CODE_TO_MBCLEN(enc, code);
}

int
rb_enc_mbcput(unsigned int c, void *buf, rb_encoding *enc)
{
    if (enc_packed_scheme(enc_scheme(enc)) && c <= 0xFFFF) {
        UChar bytes[2];
        int len = c <= 0xFF ? 1 : 2;
        bytes[0] = (UChar)(len == 1 ? c : c >> 8);
        bytes[1] = (UChar)c;
        if (nk_scheme_length_inline(enc_scheme(enc), bytes, (size_t)len) == len) {
            ((UChar *)buf)[0] = bytes[0];
            if (len == 2) ((UChar *)buf)[1] = bytes[1];
            return len;
        }
    }
    return ONIGENC_CODE_TO_MBC(enc, c, buf);
}

char *
rb_enc_left_char_head(const char *s, const char *p, const char *e, rb_encoding *enc)
{
    nk_scheme_t scheme = enc_scheme(enc);
    if (scheme == NK_SCHEME_SINGLE_BYTE || p <= s || p >= e) return (char *)p;
    if (scheme == NK_SCHEME_UTF_8) {
        return (char *)s + nk_scheme_char_head_inline(NK_SCHEME_UTF_8, (const uint8_t *)s, (size_t)(e - s), (size_t)(p - s));
    }
    switch (scheme) {
#define ENC_SCHEME_CASE(name) case NK_SCHEME_##name: return (char *)s + nk_scheme_char_head_inline(NK_SCHEME_##name, (const uint8_t *)s, (size_t)(e - s), (size_t)(p - s));
        ENC_FOREACH_WIDE_SCHEME(ENC_SCHEME_CASE)
#undef ENC_SCHEME_CASE
      default:
        return (char *)s + nk_scheme_char_head_inline(scheme, (const uint8_t *)s, (size_t)(e - s), (size_t)(p - s));
    }
}

char *
rb_enc_prev_char(const char *s, const char *p, const char *e, rb_encoding *enc)
{
    if (p <= s) return NULL;
    return rb_enc_left_char_head(s, p - 1, e, enc);
}

char *
rb_enc_right_char_head(const char *s, const char *p, const char *e, rb_encoding *enc)
{
    char *head = rb_enc_left_char_head(s, p, e, enc);
    if (head < p) head += rb_enc_fast_mbclen(head, e, enc);
    return head;
}

char *
rb_enc_step_back(const char *s, const char *p, const char *e, int n, rb_encoding *enc)
{
    while (n-- > 0) {
        if (p <= s) return NULL;
        p = rb_enc_left_char_head(s, p - 1, e, enc);
    }
    return (char *)p;
}

bool
rb_enc_is_newline(const char *p, const char *e, rb_encoding *enc)
{
    nk_char_t r;
    if (p >= e) return false;
    r = nk_scheme_next_inline(enc_scheme(enc), (const uint8_t *)p, (size_t)(e - p));
    return r.status == NK_CHAR_VALID && r.code == 0x0A;
}

bool
rb_enc_isctype(OnigCodePoint c, OnigCtype t, rb_encoding *enc)
{
    if (t > NK_MAX_CHAR_PROP) return false;
    return nk_encoding_has(enc->naraku_encoding, NK_CHARSET_COMPAT, c, (nk_char_prop_t)t);
}

