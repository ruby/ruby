// The stable sort of the items of an array by a comparison, for a type of the
// items and a comparison. Read it after defining these, which it undefines:
//
// - `INK_SORT_NAME`: the name of the function that sorts, which takes the
//   compiler, an arena, the items, their number and the context. It takes room
//   as large as the items from the arena while it sorts.
// - `INK_SORT_ITEM`: the type of the items.
// - `INK_SORT_CONTEXT`: the type of the context passed to the comparison.
// - `INK_SORT_COMPARE`: the comparison of two items, which takes pointers to
//   them (`INK_SORT_ITEM const*`) and the context, and gives an `int` less than,
//   equal to or greater than 0.
//
// Unlike `sort_by!` of Ruby, the items that compare equal keep their order.
//
// Without them, it has nothing.

#ifdef INK_SORT_NAME

#include <naraku/internal/compiler_runtime/runtime.h>

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#ifndef INK_SORT_RUN
#define INK_SORT_RUN 16
#define INK_SORT_JOIN2(name, part) name##_##part
#define INK_SORT_JOIN(name, part) INK_SORT_JOIN2(name, part)
#endif

#define INK_SORT_INSERTION INK_SORT_JOIN(INK_SORT_NAME, insertion)
#define INK_SORT_REVERSE INK_SORT_JOIN(INK_SORT_NAME, reverse)
#define INK_SORT_REVERSE_DESCENDING INK_SORT_JOIN(INK_SORT_NAME, reverse_descending)
#define INK_SORT_MERGE INK_SORT_JOIN(INK_SORT_NAME, merge)

static void INK_SORT_INSERTION(INK_SORT_ITEM* items, size_t len, INK_SORT_CONTEXT context) {
  for (size_t i = 1; i < len; i++) {
    if (INK_SORT_COMPARE(&items[i - 1], &items[i], context) <= 0) {
      continue;
    }
    INK_SORT_ITEM item = items[i];
    size_t j = i;
    do {
      items[j] = items[j - 1];
      j--;
    } while (j > 0 && INK_SORT_COMPARE(&items[j - 1], &item, context) > 0);
    items[j] = item;
  }
}

static void INK_SORT_REVERSE(INK_SORT_ITEM* items, size_t len) {
  for (size_t i = 0, j = len - 1; i < j; i++, j--) {
    INK_SORT_ITEM item = items[i];
    items[i] = items[j];
    items[j] = item;
  }
}

__attribute__((noinline)) static bool
INK_SORT_REVERSE_DESCENDING(INK_SORT_ITEM* items, size_t len, size_t sorted, INK_SORT_CONTEXT context) {
  if (sorted > 1 && INK_SORT_COMPARE(&items[0], &items[sorted - 1], context) != 0) {
    return false;
  }
  size_t descending = sorted + 1;
  bool ties = sorted > 1;
  while (descending < len) {
    int order = INK_SORT_COMPARE(&items[descending - 1], &items[descending], context);
    if (order < 0) {
      return false;
    }
    ties |= order == 0;
    descending++;
  }
  INK_SORT_REVERSE(items, len);
  for (size_t lo = 0; ties && lo < len;) {
    size_t hi = lo + 1;
    while (hi < len && INK_SORT_COMPARE(&items[lo], &items[hi], context) == 0) {
      hi++;
    }
    INK_SORT_REVERSE(&items[lo], hi - lo);
    lo = hi;
  }
  return true;
}

// Stable: on a tie, the item of the first run goes first.
static void INK_SORT_MERGE(
  INK_SORT_ITEM const* src,
  INK_SORT_ITEM* dst,
  size_t lo,
  size_t mid,
  size_t hi,
  INK_SORT_CONTEXT context
) {
  if (mid == hi || INK_SORT_COMPARE(&src[mid], &src[mid - 1], context) >= 0) {
    memcpy(&dst[lo], &src[lo], (hi - lo) * sizeof(INK_SORT_ITEM));
    return;
  }
  size_t i = lo;
  size_t j = mid;
  size_t k = lo;
  while (i < mid && j < hi) {
    if (INK_SORT_COMPARE(&src[j], &src[i], context) < 0) {
      dst[k] = src[j];
      j++;
    } else {
      dst[k] = src[i];
      i++;
    }
    k++;
  }
  memcpy(&dst[k], &src[i], (mid - i) * sizeof(INK_SORT_ITEM));
  k += mid - i;
  memcpy(&dst[k], &src[j], (hi - j) * sizeof(INK_SORT_ITEM));
}

static void INK_SORT_NAME(
  ink_compiler_t* compiler,
  ink_arena_t* arena,
  INK_SORT_ITEM* items,
  size_t len,
  INK_SORT_CONTEXT context
) {
  size_t sorted = 1;
  while (sorted < len && INK_SORT_COMPARE(&items[sorted - 1], &items[sorted], context) <= 0) {
    sorted++;
  }
  if (sorted >= len) {
    return;
  }
  if (INK_SORT_REVERSE_DESCENDING(items, len, sorted, context)) {
    return;
  }
  if (len <= INK_SORT_RUN) {
    INK_SORT_INSERTION(items, len, context);
    return;
  }

  // The items are in memory, so that their size does not overflow.
  size_t bytes = len * sizeof(INK_SORT_ITEM);
  ink_compiler_frame_t frame;
  ink_compiler_enter(compiler, &frame, arena);
  INK_SORT_ITEM* room = ink_compiler_alloc(compiler, arena, bytes);
  for (size_t lo = 0; lo < len; lo += INK_SORT_RUN) {
    INK_SORT_INSERTION(&items[lo], len - lo < INK_SORT_RUN ? len - lo : INK_SORT_RUN, context);
  }
  INK_SORT_ITEM* src = items;
  INK_SORT_ITEM* dst = room;
  size_t width = INK_SORT_RUN;
  while (width < len) {
    for (size_t lo = 0; lo < len;) {
      size_t mid = len - lo <= width ? len : lo + width;
      size_t hi = len - mid <= width ? len : mid + width;
      INK_SORT_MERGE(src, dst, lo, mid, hi, context);
      lo = hi;
    }
    INK_SORT_ITEM* merged = dst;
    dst = src;
    src = merged;
    // The last runs have all the items, so `width` does not overflow.
    width = width > len / 2 ? len : width * 2;
  }
  if (src != items) {
    memcpy(items, src, bytes);
  }
  ink_compiler_leave(compiler, &frame);
}

#undef INK_SORT_INSERTION
#undef INK_SORT_REVERSE
#undef INK_SORT_REVERSE_DESCENDING
#undef INK_SORT_MERGE
#undef INK_SORT_NAME
#undef INK_SORT_ITEM
#undef INK_SORT_CONTEXT
#undef INK_SORT_COMPARE

#endif  // INK_SORT_NAME
