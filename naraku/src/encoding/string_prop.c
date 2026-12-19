#include <naraku/internal/allocator.h>
#include <naraku/internal/charset.h>

#include <string.h>

#include "generated/string_props_unicode.h"

// `data` is never NULL.
static const uint32_t NO_STRINGS[1] = {0};

static nk_prop_kind_t string_prop_kind_of(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_string_prop_t string_prop,
  const ink_charset_t** out_cs
) {
  if (string_prop < NK_MIN_STRING_PROP || string_prop > NK_MAX_STRING_PROP) {
    return NK_PROP_UNSUPPORTED;
  }
  bool unicode_codes = (nk_scheme_info(enc->scheme)->flags & NK_SCHEME_FLAG_UNICODE_CODES) != 0;
  if (!unicode_codes && m != NK_CHARSET_CONSISTENT) {
    return NK_PROP_UNSUPPORTED;
  }
  const ink_charset_t* cs = m == NK_CHARSET_COMPAT ? enc->compat_charset : enc->consistent_charset;
  *out_cs = cs;
  return ink_charset_builds_string_props(cs) ? NK_PROP_DERIVED : NK_PROP_STATIC;
}

static nk_strings_t strings_of(const ink_string_props_t* props, nk_string_prop_t string_prop) {
  if (string_prop == NK_MAX_STRING_PROP) {
    size_t count = 0;
    for (size_t p = 0; p < INK_STRING_PROP_PART_COUNT; p++) {
      count += props->counts[p];
    }
    return (nk_strings_t){.count = count, .size = props->starts[INK_STRING_PROP_PART_COUNT], .data = props->data};
  }
  uint32_t part = string_prop - NK_MIN_STRING_PROP;
  uint32_t start = props->starts[part];
  return (nk_strings_t){
    .count = props->counts[part],
    .size = props->starts[part + 1] - start,
    .data = props->data + start,
  };
}

nk_prop_kind_t
nk_encoding_string_prop_kind(const nk_encoding_t* enc, nk_charset_mode_t m, nk_string_prop_t string_prop) {
  const ink_charset_t* cs = NULL;
  return string_prop_kind_of(enc, m, string_prop, &cs);
}

nk_error_t nk_encoding_string_prop_strings(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_string_prop_t string_prop,
  nk_encoding_cache_t* cache,
  nk_strings_t* out_strings
) {
  *out_strings = (nk_strings_t){.data = NO_STRINGS};
  const ink_charset_t* cs = NULL;
  nk_prop_kind_t kind = string_prop_kind_of(enc, m, string_prop, &cs);
  if (kind == NK_PROP_UNSUPPORTED) {
    return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
  }
  if (kind == NK_PROP_DERIVED && cache == NULL) {
    ink_string_props_t props;
    uint32_t* data;
    size_t cap;
    nk_error_t err = ink_string_props_build(cs, &props, &data, &cap);
    if (err != NK_SUCCESS) {
      return err;
    }
    nk_strings_t strings = strings_of(&props, string_prop);
    memmove(data, strings.data, strings.size * sizeof(uint32_t));
    *out_strings = (nk_strings_t){.count = strings.count, .size = strings.size, .data = data, .cap = cap};
    return NK_SUCCESS;
  }
  if (kind == NK_PROP_DERIVED) {
    ink_string_props_t props;
    nk_error_t err = ink_encoding_cache_string_props(cache, cs, enc->scheme, &props);
    if (err != NK_SUCCESS) {
      return err;
    }
    *out_strings = strings_of(&props, string_prop);
    return NK_SUCCESS;
  }

  // No string of emoji fits in the Unicode charset limited to ASCII.
  const ink_string_props_t* props = NULL;
  if (cs->kind == INK_CHARSET_KIND_UNICODE && !INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
    props = &STRING_PROPS_UNICODE;
  } else if (cs->kind == INK_CHARSET_KIND_MAPPED) {
    props = cs->string_props;
  }
  if (props == NULL) {
    *out_strings = (nk_strings_t){.count = 0, .size = 0, .data = NO_STRINGS};
    return NK_SUCCESS;
  }
  *out_strings = strings_of(props, string_prop);
  return NK_SUCCESS;
}

void nk_strings_free(nk_strings_t* strings) {
  if (strings->cap > 0) {
    NARAKU_XFREE_SIZED((uint32_t*)(uintptr_t)strings->data, strings->cap * sizeof(uint32_t));
  }
}

// The strings built at run time are those of Unicode with every code of each
// of their characters, and the codes mapped to a whole string. They are made
// in their order without sorting, as the strings of a part of Unicode are
// sorted.

// Most keys are already in order.
static void sort_keys(uint64_t* keys, uint64_t* tmp, size_t n) {
  size_t in_order = 1;
  while (in_order < n && keys[in_order - 1] < keys[in_order]) {
    in_order++;
  }
  if (in_order >= n) {
    return;
  }
  for (size_t width = 1; width < n; width *= 2) {
    for (size_t lo = 0; lo < n; lo += 2 * width) {
      size_t mid = lo + width < n ? lo + width : n;
      size_t hi = lo + 2 * width < n ? lo + 2 * width : n;
      size_t i = lo;
      size_t j = mid;
      size_t k = lo;
      while (i < mid && j < hi) {
        tmp[k++] = keys[j] < keys[i] ? keys[j++] : keys[i++];
      }
      while (i < mid) {
        tmp[k++] = keys[i++];
      }
      while (j < hi) {
        tmp[k++] = keys[j++];
      }
    }
    memcpy(keys, tmp, n * sizeof(uint64_t));
  }
}

typedef struct {
  uint32_t* data;
  size_t len;
  size_t cap;
} words_t;

typedef struct {
  uint64_t* data;
  size_t len;
  size_t cap;
} keys_t;

static bool grow(void** data, size_t* cap, size_t need, size_t elem_size) {
  if (need <= *cap) {
    return true;
  }
  size_t grown_cap = *cap == 0 ? 256 : *cap;
  while (grown_cap < need) {
    grown_cap *= 2;
  }
  void* grown = NARAKU_XREALLOC_SIZED(*data, grown_cap * elem_size, *cap * elem_size);
  if (grown == NULL) {
    return false;
  }
  *data = grown;
  *cap = grown_cap;
  return true;
}

static bool words_reserve(words_t* w, size_t more) {
  void* data = w->data;
  bool ok = grow(&data, &w->cap, w->len + more, sizeof(uint32_t));
  w->data = data;
  return ok;
}

static bool keys_reserve(keys_t* k, size_t more) {
  void* data = k->data;
  bool ok = grow(&data, &k->cap, k->len + more, sizeof(uint64_t));
  k->data = data;
  return ok;
}

#define KEY(code, group) (((uint64_t)(code) << 32) | (group))
#define SEQUENCE_GROUP UINT32_MAX

typedef struct {
  const ink_charset_t* cs;
  const uint32_t* unicode;
  uint32_t* offsets;
  size_t offsets_cap;
  uint32_t part_count;
  // The codes mapped to another character than themselves, sorted.
  uint64_t* others;
  size_t other_count;
  size_t others_cap;
  uint32_t max_codes;
  // `choices` has the codes of the characters of the rest of one string, their
  // numbers and the choices of the walk over them.
  uint32_t* prefix;
  size_t prefix_cap;
  uint32_t* choices;
  size_t choices_cap;
  keys_t keys;
  words_t groups;
  words_t out;
  uint32_t count;
} build_t;

static void build_free(build_t* b) {
  NARAKU_XFREE_SIZED(b->offsets, b->offsets_cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(b->others, b->others_cap * sizeof(uint64_t));
  NARAKU_XFREE_SIZED(b->prefix, b->prefix_cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(b->choices, b->choices_cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(b->keys.data, b->keys.cap * sizeof(uint64_t));
  NARAKU_XFREE_SIZED(b->groups.data, b->groups.cap * sizeof(uint32_t));
  NARAKU_XFREE_SIZED(b->out.data, b->out.cap * sizeof(uint32_t));
}

static nk_error_t list_others(build_t* b) {
  const ink_charset_t* cs = b->cs;
  size_t cap = 0;
  for (size_t r = 0; r < cs->mapping_row_count; r++) {
    cap += cs->mapping_rows[r].count;
  }
  b->others_cap = cap > 0 ? cap : 1;
  b->others = NARAKU_XMALLOC(b->others_cap * sizeof(uint64_t));
  uint64_t* tmp = NARAKU_XMALLOC(b->others_cap * sizeof(uint64_t));
  if (b->others == NULL || tmp == NULL) {
    NARAKU_XFREE_SIZED(tmp, b->others_cap * sizeof(uint64_t));
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  for (size_t r = 0; r < cs->mapping_row_count; r++) {
    const ink_charset_mapping_row_t* row = &cs->mapping_rows[r];
    for (uint32_t i = 0; i < row->count; i++) {
      uint32_t code = (row->row << 8) | (row->first + i);
      // A code mapped to a string is not a code of its first character.
      uint32_t u = ink_charset_mapped_case_unicode(cs, code);
      if (u != INK_CHARSET_UNMAPPED && u != code) {
        b->others[b->other_count++] = KEY(u, code);
      }
    }
  }
  sort_keys(b->others, tmp, b->other_count);
  NARAKU_XFREE_SIZED(tmp, b->others_cap * sizeof(uint64_t));

  b->max_codes = 1;
  for (size_t i = 0, run = 0; i < b->other_count; i++) {
    run = i > 0 && b->others[i] >> 32 == b->others[i - 1] >> 32 ? run + 1 : 1;
    b->max_codes = run + 1 > b->max_codes ? (uint32_t)(run + 1) : b->max_codes;
  }
  return NK_SUCCESS;
}

static size_t first_other(const build_t* b, uint32_t u) {
  size_t lo = 0;
  size_t hi = b->other_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (b->others[mid] >> 32 < u) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return lo;
}

// The codes of the character `u` in increasing order.
static uint32_t codes_of(const build_t* b, uint32_t u, uint32_t* out) {
  bool itself = ink_charset_mapped_case_unicode(b->cs, u) == u;
  uint32_t n = 0;
  for (size_t o = first_other(b, u); o < b->other_count && b->others[o] >> 32 == u; o++) {
    uint32_t code = (uint32_t)b->others[o];
    if (itself && u < code) {
      out[n++] = u;
      itself = false;
    }
    out[n++] = code;
  }
  if (itself) {
    out[n++] = u;
  }
  return n;
}

static int compare_string(const uint32_t* a, const uint32_t* chars, uint32_t len) {
  uint32_t n = a[0] < len ? a[0] : len;
  for (uint32_t k = 0; k < n; k++) {
    if (a[1 + k] != chars[k]) {
      return a[1 + k] < chars[k] ? -1 : 1;
    }
  }
  return (a[0] > len) - (a[0] < len);
}

static bool part_has(const build_t* b, const uint32_t* chars, uint32_t len) {
  size_t lo = 0;
  size_t hi = b->part_count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int c = compare_string(b->unicode + b->offsets[mid], chars, len);
    if (c < 0) {
      lo = mid + 1;
    } else if (c > 0) {
      hi = mid;
    } else {
      return true;
    }
  }
  return false;
}

static nk_error_t emit(build_t* b, const uint32_t* codes, uint32_t len) {
  if (!words_reserve(&b->out, 1 + (size_t)len)) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  b->out.data[b->out.len++] = len;
  memcpy(b->out.data + b->out.len, codes, len * sizeof(uint32_t));
  b->out.len += len;
  b->count++;
  return NK_SUCCESS;
}

// The strings of the part `lo..hi` have the same first `depth` characters.
static nk_error_t walk(build_t* b, uint32_t lo, uint32_t hi, uint32_t depth) {
  const ink_charset_t* cs = b->cs;
  nk_error_t err;
  if (b->unicode[b->offsets[lo]] == depth) {
    err = emit(b, b->prefix, depth);
    if (err != NK_SUCCESS) {
      return err;
    }
    lo++;
  }
  if (lo == hi) {
    return NK_SUCCESS;
  }
  // The rest of one string: every combination of the codes of its characters.
  if (depth > 0 && hi - lo == 1) {
    const uint32_t* string = b->unicode + b->offsets[lo];
    uint32_t len = string[0];
    uint32_t* codes = b->choices;
    uint32_t* counts = codes + b->prefix_cap * b->max_codes;
    uint32_t* choice = counts + b->prefix_cap;
    for (uint32_t k = depth; k < len; k++) {
      counts[k] = codes_of(b, string[1 + k], codes + (size_t)k * b->max_codes);
      if (counts[k] == 0) {
        return NK_SUCCESS;
      }
      choice[k] = 0;
      b->prefix[k] = codes[(size_t)k * b->max_codes];
    }
    for (;;) {
      err = emit(b, b->prefix, len);
      if (err != NK_SUCCESS) {
        return err;
      }
      uint32_t k = len;
      while (k > depth && ++choice[k - 1] == counts[k - 1]) {
        choice[k - 1] = 0;
        b->prefix[k - 1] = codes[(size_t)(k - 1) * b->max_codes];
        k--;
      }
      if (k == depth) {
        return NK_SUCCESS;
      }
      b->prefix[k - 1] = codes[(size_t)(k - 1) * b->max_codes + choice[k - 1]];
    }
  }

  size_t key_base = b->keys.len;
  size_t group_base = b->groups.len;
  for (uint32_t i = lo; i < hi;) {
    uint32_t u = b->unicode[b->offsets[i] + 1 + depth];
    uint32_t j = i + 1;
    while (j < hi && b->unicode[b->offsets[j] + 1 + depth] == u) {
      j++;
    }
    uint32_t group = (uint32_t)((b->groups.len - group_base) / 2);
    if (!words_reserve(&b->groups, 2) || !keys_reserve(&b->keys, 1)) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    b->groups.data[b->groups.len++] = i;
    b->groups.data[b->groups.len++] = j;
    if (ink_charset_mapped_case_unicode(cs, u) == u) {
      b->keys.data[b->keys.len++] = KEY(u, group);
    }
    for (size_t o = first_other(b, u); o < b->other_count && b->others[o] >> 32 == u; o++) {
      if (!keys_reserve(&b->keys, 1)) {
        return NK_ERR_MEMORY_ALLOCATION_FAILED;
      }
      b->keys.data[b->keys.len++] = KEY((uint32_t)b->others[o], group);
    }
    i = j;
  }
  // The codes mapped to a whole string of the part, as strings of one code.
  if (depth == 0) {
    for (size_t s = 0; s < cs->sequence_count; s++) {
      const uint32_t* chars = cs->sequence_chars[s];
      uint32_t len = 0;
      while (len < INK_CHARSET_SEQUENCE_MAX_CHARS && chars[len] != 0) {
        len++;
      }
      if (part_has(b, chars, len)) {
        if (!keys_reserve(&b->keys, 1)) {
          return NK_ERR_MEMORY_ALLOCATION_FAILED;
        }
        b->keys.data[b->keys.len++] = KEY(cs->sequence_codes[s], SEQUENCE_GROUP);
      }
    }
  }

  size_t n = b->keys.len - key_base;
  if (!keys_reserve(&b->keys, n)) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  sort_keys(b->keys.data + key_base, b->keys.data + key_base + n, n);
  for (size_t k = 0; k < n; k++) {
    uint64_t key = b->keys.data[key_base + k];
    uint32_t code = (uint32_t)(key >> 32);
    uint32_t group = (uint32_t)key;
    if (group == SEQUENCE_GROUP) {
      err = emit(b, &code, 1);
    } else {
      b->prefix[depth] = code;
      err = walk(b, b->groups.data[group_base + 2 * group], b->groups.data[group_base + 2 * group + 1], depth + 1);
    }
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  b->keys.len = key_base;
  b->groups.len = group_base;
  return NK_SUCCESS;
}

nk_error_t
ink_string_props_build(const ink_charset_t* cs, ink_string_props_t* out_props, uint32_t** out_data, size_t* out_cap) {
  const ink_string_props_t* unicode = &STRING_PROPS_UNICODE;
  build_t b = {.cs = cs, .unicode = unicode->data};
  nk_error_t err = list_others(&b);
  if (err != NK_SUCCESS) {
    build_free(&b);
    return err;
  }
  size_t max_len = 1;
  size_t max_count = 1;
  for (size_t p = 0; p < INK_STRING_PROP_PART_COUNT; p++) {
    max_count = unicode->counts[p] > max_count ? unicode->counts[p] : max_count;
  }
  for (uint32_t i = 0; i < unicode->starts[INK_STRING_PROP_PART_COUNT]; i += 1 + unicode->data[i]) {
    max_len = unicode->data[i] > max_len ? unicode->data[i] : max_len;
  }
  b.offsets_cap = max_count;
  b.offsets = NARAKU_XMALLOC(b.offsets_cap * sizeof(uint32_t));
  b.prefix_cap = max_len;
  b.prefix = NARAKU_XMALLOC(b.prefix_cap * sizeof(uint32_t));
  b.choices_cap = max_len * (b.max_codes + 2);
  b.choices = NARAKU_XMALLOC(b.choices_cap * sizeof(uint32_t));
  if (b.offsets == NULL || b.prefix == NULL || b.choices == NULL) {
    build_free(&b);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }

  for (size_t p = 0; p < INK_STRING_PROP_PART_COUNT; p++) {
    b.part_count = 0;
    for (uint32_t i = unicode->starts[p]; i < unicode->starts[p + 1]; i += 1 + unicode->data[i]) {
      b.offsets[b.part_count++] = i;
    }
    out_props->starts[p] = (uint32_t)b.out.len;
    b.count = 0;
    err = b.part_count > 0 ? walk(&b, 0, b.part_count, 0) : NK_SUCCESS;
    if (err != NK_SUCCESS) {
      build_free(&b);
      return err;
    }
    out_props->counts[p] = b.count;
  }
  out_props->starts[INK_STRING_PROP_PART_COUNT] = (uint32_t)b.out.len;

  size_t cap = b.out.len > 0 ? b.out.len : 1;
  uint32_t* data = NARAKU_XREALLOC_SIZED(b.out.data, cap * sizeof(uint32_t), b.out.cap * sizeof(uint32_t));
  if (data == NULL) {
    build_free(&b);
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  b.out = (words_t){0};
  build_free(&b);
  out_props->data = data;
  *out_data = data;
  *out_cap = cap;
  return NK_SUCCESS;
}
