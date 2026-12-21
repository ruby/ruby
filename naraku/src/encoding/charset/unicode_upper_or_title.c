// Whether a code is uppercase or titlecase in the versions of Unicode, apart
// from the Unicode charset for a build that only asks this.

#include <naraku/internal/charset.h>

#include "generated/upper_or_title_unicode.h"

#define UNICODE_OLDER_VERSION_COUNT (sizeof(UNICODE_OLDER_VERSIONS) / sizeof(UNICODE_OLDER_VERSIONS[0]))
#define UNICODE_UPPER_OR_TITLE_DIFF_COUNT \
  (sizeof(UNICODE_UPPER_OR_TITLE_DIFFS) / sizeof(UNICODE_UPPER_OR_TITLE_DIFFS[0]))

static bool unicode_upper_or_titlecase_in_older(uint32_t code, uint32_t unicode_version, bool latest) {
  // The oldest one for a version older than all of them.
  size_t version_index = 0;
  while (version_index + 1 < UNICODE_OLDER_VERSION_COUNT &&
         UNICODE_OLDER_VERSIONS[version_index + 1] <= unicode_version) {
    version_index++;
  }

  size_t low = 0;
  size_t high = UNICODE_UPPER_OR_TITLE_DIFF_COUNT;
  while (low < high) {
    size_t mid = low + (high - low) / 2;
    if (UNICODE_UPPER_OR_TITLE_DIFFS[mid].to < code) {
      low = mid + 1;
    } else {
      high = mid;
    }
  }
  if (low < UNICODE_UPPER_OR_TITLE_DIFF_COUNT && UNICODE_UPPER_OR_TITLE_DIFFS[low].from <= code) {
    return ((UNICODE_UPPER_OR_TITLE_DIFFS[low].older_members >> version_index) & 1) != 0;
  }
  return latest;
}

bool ink_unicode_is_upper_or_titlecase(uint32_t code, uint32_t unicode_version) {
  if (code >= 0x110000) {
    return false;
  }
  bool result = unicode_upper_or_title_bit(code);
  if (unicode_version < NK_UNICODE_VERSION) {
    result = unicode_upper_or_titlecase_in_older(code, unicode_version, result);
  }
  return result;
}
