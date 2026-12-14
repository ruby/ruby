// The lookup of the codes that begin a constant name of Ruby in a non-Unicode
// charset.

#include <naraku/internal/charset.h>

bool ink_constant_start_set_contains(const ink_constant_start_set_t* set, uint32_t code) {
  if (code < 0x100) {
    return ((set->bytes[code / 64] >> (code % 64)) & 1) != 0;
  }
  size_t count = set->range_count;
  const uint32_t* ranges = set->ranges;
  if (count == 0 || code > ranges[2 * count - 1]) {
    return false;
  }
  size_t lo = 0;
  size_t hi = count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (ranges[2 * mid + 1] < code) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return ranges[2 * lo] <= code;
}
