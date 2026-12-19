/**
 * @file naraku/internal/onigmo_encoding.h
 *
 * The functions of the encodings of the API of Onigmo, the same for every
 * encoding: the structure of each encoding is in a source of its own, which a
 * host may build into the library of the encoding.
 */

#ifndef NARAKU_INTERNAL_ONIGMO_ENCODING_H
#define NARAKU_INTERNAL_ONIGMO_ENCODING_H

#include <naraku_onigmo.h>

ONIG_EXTERN
int ink_onigmo_mbc_enc_len(const OnigUChar* p, const OnigUChar* e, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_is_mbc_newline(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc);
ONIG_EXTERN
OnigCodePoint ink_onigmo_mbc_to_code(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_code_to_mbclen(OnigCodePoint code, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_code_to_mbc(OnigCodePoint code, OnigUChar* buf, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_mbc_case_fold(
  OnigCaseFoldType flag,
  const OnigUChar** pp,
  const OnigUChar* end,
  OnigUChar* to,
  OnigEncoding enc
);
ONIG_EXTERN
int ink_onigmo_apply_all_case_fold(OnigCaseFoldType flag, OnigApplyAllCaseFoldFunc f, void* arg, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_get_case_fold_codes_by_str(
  OnigCaseFoldType flag,
  const OnigUChar* p,
  const OnigUChar* end,
  OnigCaseFoldCodeItem acs[],
  OnigEncoding enc
);
ONIG_EXTERN
int ink_onigmo_property_name_to_ctype(OnigEncoding enc, const OnigUChar* p, const OnigUChar* end);
ONIG_EXTERN
int ink_onigmo_is_code_ctype(OnigCodePoint code, OnigCtype ctype, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_get_ctype_code_range(
  OnigCtype ctype,
  OnigCodePoint* sb_out,
  const OnigCodePoint* ranges[],
  OnigEncoding enc
);
ONIG_EXTERN
OnigUChar*
ink_onigmo_left_adjust_char_head(const OnigUChar* start, const OnigUChar* s, const OnigUChar* end, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_is_allowed_reverse_match(const OnigUChar* p, const OnigUChar* end, OnigEncoding enc);
ONIG_EXTERN
int ink_onigmo_case_map(
  OnigCaseFoldType* flagP,
  const OnigUChar** pp,
  const OnigUChar* end,
  OnigUChar* to,
  OnigUChar* to_end,
  OnigEncoding enc
);

/** The initializer of the structure of `encoding`, an `nk_encoding_t`. */
#define INK_ONIGMO_ENCODING(name, max_len, min_len, case_map, flags, encoding) \
  {ink_onigmo_mbc_enc_len,                                                     \
   name,                                                                       \
   max_len,                                                                    \
   min_len,                                                                    \
   ink_onigmo_is_mbc_newline,                                                  \
   ink_onigmo_mbc_to_code,                                                     \
   ink_onigmo_code_to_mbclen,                                                  \
   ink_onigmo_code_to_mbc,                                                     \
   ink_onigmo_mbc_case_fold,                                                   \
   ink_onigmo_apply_all_case_fold,                                             \
   ink_onigmo_get_case_fold_codes_by_str,                                      \
   ink_onigmo_property_name_to_ctype,                                          \
   ink_onigmo_is_code_ctype,                                                   \
   ink_onigmo_get_ctype_code_range,                                            \
   ink_onigmo_left_adjust_char_head,                                           \
   ink_onigmo_is_allowed_reverse_match,                                        \
   case_map,                                                                   \
   0,                                                                          \
   flags,                                                                      \
   &(encoding)}

#endif  // NARAKU_INTERNAL_ONIGMO_ENCODING_H
