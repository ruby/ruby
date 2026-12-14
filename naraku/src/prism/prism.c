// The encodings of prism's minimal build, and the check of constant names.

#include <naraku/internal/charset.h>
#include <naraku_prism.h>

#include "generated/prism_encodings_minimal.h"

bool nk_prism_encoding_starts_constant(const nk_prism_encoding_t* enc, uint32_t code, uint32_t unicode_version) {
  if (enc->constant_start == NULL) {
    return ink_unicode_is_upper_or_titlecase(code, unicode_version);
  }
  return ink_constant_start_set_contains(enc->constant_start, code);
}
