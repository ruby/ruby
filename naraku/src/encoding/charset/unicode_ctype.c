// The Unicode charsets.

#include <naraku/internal/charset.h>

const ink_charset_t ink_charset_unicode = {
  .format_version = INK_CHARSET_FORMAT_VERSION,
  .kind = INK_CHARSET_KIND_UNICODE,
  .unicode_codes = true,
  .scheme = NK_SCHEME_UTF_8,
  .prop_count = 0,
  .props = NULL,
  .fold_count = 0,
  .folds = NULL,
  .unfold_count = 0,
  .unfolds = NULL,
  .max_code = 0x10FFFF,
};

// The codes 0x00..0x7F, for US-ASCII and ASCII-8BIT.
const ink_charset_t ink_charset_unicode_ascii = {
  .format_version = INK_CHARSET_FORMAT_VERSION,
  .kind = INK_CHARSET_KIND_UNICODE,
  .unicode_codes = true,
  .scheme = NK_SCHEME_US_ASCII,
  .prop_count = 0,
  .props = NULL,
  .fold_count = 0,
  .folds = NULL,
  .unfold_count = 0,
  .unfolds = NULL,
  .max_code = 0x7F,
};
