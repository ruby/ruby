/**********************************************************************

  encoding.c -

  $Author$
  created at: Thu May 24 17:23:27 JST 2007

  Copyright (C) 2007 Yukihiro Matsumoto

**********************************************************************/

#include "encoding_common.c"

static inline int
enc_precise_mbclen(const char *p, const char *e, rb_encoding *enc)
{
    return ONIGENC_PRECISE_MBC_ENC_LEN(enc, (UChar*)p, (UChar*)e);
}

static VALUE
enc_unicode_version(void)
{
    extern const char onigenc_unicode_version_string[];

    return rb_usascii_str_new_static(onigenc_unicode_version_string,
                                     strlen(onigenc_unicode_version_string));
}

int
rb_enc_fast_mbclen(const char *p, const char *e, rb_encoding *enc)
{
    return ONIGENC_MBC_ENC_LEN(enc, (UChar*)p, (UChar*)e);
}
