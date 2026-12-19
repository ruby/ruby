#include <naraku/internal/allocator.h>
#include <naraku/internal/charset.h>
#include <naraku/internal/encoding_cache.h>

#include <string.h>
#include "charset/generated/ctype_unicode.h"
#include "generated/case_info_unicode.h"

// The encodings are defined each in a source of its own, so that a static
// link takes only the encodings it refers to.

// ============================================================================
//
// Dispatch to the charsets
//
// ============================================================================

static inline const ink_charset_t* charset_of(const nk_encoding_t* enc, nk_charset_mode_t m) {
  return m == NK_CHARSET_COMPAT ? enc->compat_charset : enc->consistent_charset;
}

static inline const ink_case_map_table_t* case_map_table_of(const nk_encoding_t* enc, const ink_charset_t* cs) {
  return cs->kind == INK_CHARSET_KIND_TABLE && cs == enc->compat_charset ? enc->case_map_table : NULL;
}

bool nk_encoding_starts_constant(const nk_encoding_t* enc, nk_charset_mode_t m, uint32_t code) {
  const ink_charset_t* cs = charset_of(enc, m);
  if (cs->kind == INK_CHARSET_KIND_UNICODE) {
    return code <= cs->max_code && ink_unicode_is_upper_or_titlecase(code, NK_UNICODE_VERSION);
  }
  if (cs->linear_form == INK_CHARSET_LINEAR_UNICODE) {
    return ink_charset_unicode_form_starts_constant(cs, code);
  }
  return ink_constant_start_set_contains(cs->constant_start, code);
}

nk_prop_kind_t nk_encoding_prop_kind(const nk_encoding_t* enc, nk_charset_mode_t m, nk_char_prop_t char_prop) {
  const ink_charset_t* cs = charset_of(enc, m);
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      return INK_CHARSET_UNICODE_IS_LIMITED(cs) ? ink_charset_mapped_prop_kind(char_prop)
                                                : ink_charset_unicode_prop_kind(char_prop);
    case INK_CHARSET_KIND_TABLE:
      return ink_charset_table_find_prop(cs, char_prop) != NULL ? NK_PROP_STATIC : NK_PROP_UNSUPPORTED;
    case INK_CHARSET_KIND_MAPPED:
      return ink_charset_mapped_prop_kind(char_prop);
  }
  return NK_PROP_UNSUPPORTED;
}

typedef char nk_range_is_two_codes[sizeof(nk_range_t) == 2 * sizeof(uint32_t) ? 1 : -1];

static nk_error_t
static_prop_ranges(const nk_encoding_t* enc, nk_charset_mode_t m, nk_char_prop_t char_prop, nk_ranges_t* out_ranges) {
  const ink_charset_t* cs = charset_of(enc, m);
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      if (INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
        return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
      }
      return ink_charset_unicode_prop_ranges(char_prop, out_ranges);
    case INK_CHARSET_KIND_TABLE:
    {
      const ink_charset_prop_t* prop = ink_charset_table_find_prop(cs, char_prop);
      if (prop == NULL) {
        return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
      }
      *out_ranges = prop->ranges;
      return NK_SUCCESS;
    }
    case INK_CHARSET_KIND_MAPPED:
      return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
  }
  return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
}

// ============================================================================
//
// The encoding cache
//
// ============================================================================

// The ranges of a limited Unicode charset depend on the scheme too: only
// ASCII-8BIT has the codes above 0x7F.
typedef struct {
  const ink_charset_t* charset;
  nk_scheme_t scheme;
  nk_char_prop_t char_prop;
  nk_range_t* ranges;
  size_t len;
  size_t cap;
} prop_ranges_cache_entry_t;

// `props.data` is `data`.
typedef struct {
  const ink_charset_t* charset;
  nk_scheme_t scheme;
  ink_string_props_t props;
  uint32_t* data;
  size_t data_cap;
} string_props_cache_entry_t;

// `folded` is the distinct codes of the folded sequences, sorted. `members`
// is as `ink_encoding_fold_members_cached` gives it. `classes` is NULL when
// there is no class; `folded` and `members` are made at their first use.
typedef struct {
  const ink_charset_t* charset;
  nk_case_fold_t case_fold;
  uint32_t* classes;
  size_t classes_len;
  uint32_t* folded;
  size_t folded_len;
  size_t folded_cap;
  uint32_t* members;
  size_t members_len;
} fold_classes_cache_entry_t;

// `data` is the key and then the classes.
typedef struct {
  nk_scheme_t scheme;
  const ink_charset_t* compat_charset;
  const ink_charset_t* consistent_charset;
  uint32_t* data;
  size_t key_len;
  size_t classes_len;
} alphabet_cache_entry_t;

struct nk_encoding_cache {
  size_t len;
  size_t cap;
  prop_ranges_cache_entry_t* entries;
  size_t strings_len;
  size_t strings_cap;
  string_props_cache_entry_t* strings;
  size_t fold_classes_len;
  size_t fold_classes_cap;
  fold_classes_cache_entry_t* fold_classes;
  size_t alphabets_len;
  size_t alphabets_cap;
  alphabet_cache_entry_t* alphabets;
};

nk_encoding_cache_t* nk_encoding_cache_new(void) {
  nk_encoding_cache_t* cache = NARAKU_XMALLOC(sizeof(nk_encoding_cache_t));
  if (cache != NULL) {
    cache->len = 0;
    cache->cap = 0;
    cache->entries = NULL;
    cache->strings_len = 0;
    cache->strings_cap = 0;
    cache->strings = NULL;
    cache->fold_classes_len = 0;
    cache->fold_classes_cap = 0;
    cache->fold_classes = NULL;
    cache->alphabets_len = 0;
    cache->alphabets_cap = 0;
    cache->alphabets = NULL;
  }
  return cache;
}

void nk_encoding_cache_free(nk_encoding_cache_t* cache) {
  if (cache == NULL) {
    return;
  }
  for (size_t i = 0; i < cache->len; i++) {
    NARAKU_XFREE_SIZED(cache->entries[i].ranges, cache->entries[i].cap * sizeof(nk_range_t));
  }
  NARAKU_XFREE_SIZED(cache->entries, cache->cap * sizeof(prop_ranges_cache_entry_t));
  for (size_t i = 0; i < cache->strings_len; i++) {
    NARAKU_XFREE_SIZED(cache->strings[i].data, cache->strings[i].data_cap * sizeof(uint32_t));
  }
  NARAKU_XFREE_SIZED(cache->strings, cache->strings_cap * sizeof(string_props_cache_entry_t));
  for (size_t i = 0; i < cache->fold_classes_len; i++) {
    fold_classes_cache_entry_t* entry = &cache->fold_classes[i];
    NARAKU_XFREE_SIZED(entry->classes, entry->classes_len * sizeof(uint32_t));
    NARAKU_XFREE_SIZED(entry->folded, entry->folded_cap * sizeof(uint32_t));
    NARAKU_XFREE_SIZED(entry->members, entry->members_len * sizeof(uint32_t));
  }
  NARAKU_XFREE_SIZED(cache->fold_classes, cache->fold_classes_cap * sizeof(fold_classes_cache_entry_t));
  for (size_t i = 0; i < cache->alphabets_len; i++) {
    alphabet_cache_entry_t* entry = &cache->alphabets[i];
    NARAKU_XFREE_SIZED(entry->data, (entry->key_len + entry->classes_len) * sizeof(uint32_t));
  }
  NARAKU_XFREE_SIZED(cache->alphabets, cache->alphabets_cap * sizeof(alphabet_cache_entry_t));
  NARAKU_XFREE_SIZED(cache, sizeof(nk_encoding_cache_t));
}

nk_error_t ink_encoding_cache_string_props(
  nk_encoding_cache_t* cache,
  const ink_charset_t* cs,
  nk_scheme_t scheme,
  ink_string_props_t* out_props
) {
  for (size_t i = 0; i < cache->strings_len; i++) {
    string_props_cache_entry_t* entry = &cache->strings[i];
    if (entry->charset == cs && entry->scheme == scheme) {
      *out_props = entry->props;
      return NK_SUCCESS;
    }
  }

  if (cache->strings_len == cache->strings_cap) {
    size_t cap = cache->strings_cap == 0 ? 4 : cache->strings_cap * 2;
    string_props_cache_entry_t* strings = NARAKU_XREALLOC_SIZED(
      cache->strings,
      cap * sizeof(string_props_cache_entry_t),
      cache->strings_cap * sizeof(string_props_cache_entry_t)
    );
    if (strings == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    cache->strings = strings;
    cache->strings_cap = cap;
  }

  string_props_cache_entry_t* entry = &cache->strings[cache->strings_len];
  nk_error_t err = ink_string_props_build(cs, &entry->props, &entry->data, &entry->data_cap);
  if (err != NK_SUCCESS) {
    return err;
  }
  entry->charset = cs;
  entry->scheme = scheme;
  cache->strings_len++;
  *out_props = entry->props;
  return NK_SUCCESS;
}

static nk_error_t derive_prop_ranges(
  const ink_charset_t* cs,
  nk_scheme_t scheme,
  nk_char_prop_t char_prop,
  nk_range_t** out_ranges,
  size_t* out_len,
  size_t* out_cap
) {
  return cs->kind == INK_CHARSET_KIND_UNICODE
           ? ink_charset_unicode_limited_prop_ranges(cs, scheme, char_prop, out_ranges, out_len, out_cap)
           : ink_charset_mapped_prop_ranges(cs, char_prop, out_ranges, out_len, out_cap);
}

nk_error_t nk_encoding_prop_ranges(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_char_prop_t char_prop,
  nk_encoding_cache_t* cache,
  nk_ranges_t* out_ranges
) {
  *out_ranges = (nk_ranges_t){0};
  if (char_prop > NK_MAX_CHAR_PROP) {
    return NK_ERR_UNSUPPORTED_CHAR_PROPERTY;
  }
  const ink_charset_t* cs = charset_of(enc, m);
  bool limited = cs->kind == INK_CHARSET_KIND_UNICODE && INK_CHARSET_UNICODE_IS_LIMITED(cs);
  if (cs->kind != INK_CHARSET_KIND_MAPPED && !limited) {
    return static_prop_ranges(enc, m, char_prop, out_ranges);
  }

  nk_range_t* ranges;
  size_t len;
  size_t cap;
  if (cache == NULL) {
    nk_error_t err = derive_prop_ranges(cs, enc->scheme, char_prop, &ranges, &len, &cap);
    if (err == NK_SUCCESS) {
      *out_ranges = (nk_ranges_t){.len = len, .ranges = ranges, .cap = cap};
    }
    return err;
  }

  for (size_t i = 0; i < cache->len; i++) {
    prop_ranges_cache_entry_t* entry = &cache->entries[i];
    if (entry->charset == cs && entry->scheme == enc->scheme && entry->char_prop == char_prop) {
      out_ranges->len = entry->len;
      out_ranges->ranges = entry->ranges;
      return NK_SUCCESS;
    }
  }

  if (cache->len == cache->cap) {
    size_t entries_cap = cache->cap == 0 ? 8 : cache->cap * 2;
    prop_ranges_cache_entry_t* entries = NARAKU_XREALLOC_SIZED(
      cache->entries,
      entries_cap * sizeof(prop_ranges_cache_entry_t),
      cache->cap * sizeof(prop_ranges_cache_entry_t)
    );
    if (entries == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    cache->entries = entries;
    cache->cap = entries_cap;
  }

  nk_error_t err = derive_prop_ranges(cs, enc->scheme, char_prop, &ranges, &len, &cap);
  if (err != NK_SUCCESS) {
    return err;
  }
  cache->entries[cache->len++] = (prop_ranges_cache_entry_t){
    .charset = cs,
    .scheme = enc->scheme,
    .char_prop = char_prop,
    .ranges = ranges,
    .len = len,
    .cap = cap,
  };
  out_ranges->len = len;
  out_ranges->ranges = ranges;
  return NK_SUCCESS;
}

void nk_ranges_free(nk_ranges_t* ranges) {
  if (ranges->cap > 0) {
    NARAKU_XFREE_SIZED((nk_range_t*)(uintptr_t)ranges->ranges, ranges->cap * sizeof(nk_range_t));
  }
}

typedef char ctype_char_props_are_0_to_15
  [(NK_CHAR_PROP_NEWLINE == 0 && NK_CHAR_PROP_PUNCT == INK_CTYPE_CHAR_PROP_COUNT - 1) ? 1 : -1];

bool ink_charset_unicode_has_ctype(uint32_t code, nk_char_prop_t char_prop) {
  if (code < 0x100) {
    return ((UNICODE_CTYPE_LATIN_1[code] >> char_prop) & 1) != 0;
  }
  return code < 0x110000 && ((unicode_ctype_bits(code) >> char_prop) & 1) != 0;
}

#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

// Out of `nk_encoding_has`, so that its paths for ctypes need no frame.
static NOINLINE bool charset_has(
  const nk_encoding_t* enc,
  const ink_charset_t* cs,
  nk_charset_mode_t m,
  uint32_t code,
  nk_char_prop_t char_prop
) {
  if (cs->kind == INK_CHARSET_KIND_MAPPED) {
    return ink_charset_mapped_has(cs, code, char_prop);
  }
  if (cs->kind == INK_CHARSET_KIND_UNICODE && INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
    return ink_charset_unicode_limited_has(cs, enc->scheme, code, char_prop);
  }
  nk_ranges_t ranges;
  if (static_prop_ranges(enc, m, char_prop, &ranges) != NK_SUCCESS) {
    return false;
  }
  return ink_ranges_contain(&ranges, code);
}

bool nk_encoding_has(const nk_encoding_t* enc, nk_charset_mode_t m, uint32_t code, nk_char_prop_t char_prop) {
  const ink_charset_t* cs = charset_of(enc, m);
  if (char_prop < INK_CTYPE_CHAR_PROP_COUNT) {
    // In the CJK compat charsets, the codes above 0xFF have the char_props of
    // `wide_ctypes`, as Onigmo decides them by the length of the code.
    if (cs->byte_ctypes != NULL) {
      if (code < 0x100) {
        return ((cs->byte_ctypes[code] >> char_prop) & 1) != 0;
      }
      return ((cs->wide_ctypes >> char_prop) & 1) != 0 && code >= cs->wide_first && code <= cs->wide_last;
    }
    if (cs->kind == INK_CHARSET_KIND_UNICODE && !INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
      return ink_charset_unicode_has_ctype(code, char_prop);
    }
  }
  return charset_has(enc, cs, m, code, char_prop);
}

// A limited Unicode charset falls back until all the codes of the folding are
// in the charset.
#define LIMITED_UNICODE_FOLD_TRIES 3

static void limited_unicode_fold_tries(nk_case_fold_t case_fold, nk_case_fold_t* out_tries) {
  out_tries[0] = case_fold;
  out_tries[1] = case_fold;
  if (out_tries[1].locale == NK_CASE_FOLD_LOCALE_TURKIC) {
    out_tries[1].locale = NK_CASE_FOLD_LOCALE_NONE;
  }
  out_tries[2] = out_tries[1];
  out_tries[2].kind = NK_CASE_FOLD_SIMPLE;
}

static bool same_case_fold(nk_case_fold_t a, nk_case_fold_t b) {
  return a.kind == b.kind && a.locale == b.locale;
}

static size_t
limited_unicode_fold(const ink_charset_t* cs, nk_case_fold_t case_fold, uint32_t code, uint32_t* out_codes) {
  if (code <= cs->max_code) {
    nk_case_fold_t tries[LIMITED_UNICODE_FOLD_TRIES];
    limited_unicode_fold_tries(case_fold, tries);
    for (size_t t = 0; t < LIMITED_UNICODE_FOLD_TRIES; t++) {
      size_t n = ink_charset_unicode_fold(tries[t], code, out_codes);
      bool within = true;
      for (size_t i = 0; i < n; i++) {
        within &= out_codes[i] <= cs->max_code;
      }
      if (within) {
        return n;
      }
    }
  }
  out_codes[0] = code;
  return 1;
}

static size_t limited_unicode_unfold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
) {
  for (size_t i = 0; i < len; i++) {
    if (codes[i] > cs->max_code) {
      return 0;
    }
  }
  nk_case_fold_t tries[LIMITED_UNICODE_FOLD_TRIES];
  limited_unicode_fold_tries(case_fold, tries);
  nk_unfold_prefix_t found[LIMITED_UNICODE_FOLD_TRIES * NK_MAX_UNFOLD_PREFIXES];
  size_t count = 0;
  for (size_t t = 0; t < LIMITED_UNICODE_FOLD_TRIES; t++) {
    if (t > 0 && same_case_fold(tries[t], tries[t - 1])) {
      continue;
    }
    nk_unfold_prefix_t prefixes[NK_MAX_UNFOLD_PREFIXES];
    size_t n = ink_charset_unicode_unfold(tries[t], codes, len, prefixes, NK_MAX_UNFOLD_PREFIXES, exact);
    for (size_t i = 0; i < n && i < NK_MAX_UNFOLD_PREFIXES; i++) {
      uint32_t code = prefixes[i].code;
      size_t folded_len = prefixes[i].folded_len;
      uint32_t folded[NK_MAX_FOLD_LEN];
      if (code > cs->max_code || limited_unicode_fold(cs, case_fold, code, folded) != folded_len) {
        continue;
      }
      bool fresh = true;
      for (size_t j = 0; j < folded_len; j++) {
        fresh &= folded[j] == codes[j];
      }
      for (size_t j = 0; j < count && fresh; j++) {
        fresh = found[j].code != code || found[j].folded_len != folded_len;
      }
      if (fresh) {
        found[count++] = prefixes[i];
      }
    }
  }
  for (size_t i = 0; i < count && i < cap; i++) {
    out_prefixes[i] = found[i];
  }
  return count;
}

size_t nk_encoding_fold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  uint32_t code,
  uint32_t* out_codes
) {
  if (!nk_case_fold_valid(case_fold)) {
    return 0;
  }
  if (case_fold.locale == NK_CASE_FOLD_LOCALE_ASCII) {
    return ink_charset_table_fold(&ink_charset_ascii, case_fold, code, out_codes);
  }

  const ink_charset_t* cs = charset_of(enc, m);
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      if (INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
        return limited_unicode_fold(cs, case_fold, code, out_codes);
      }
      return ink_charset_unicode_fold(case_fold, code, out_codes);
    case INK_CHARSET_KIND_MAPPED:
      if (cs->linear_form == INK_CHARSET_LINEAR_UNICODE) {
        return ink_charset_unicode_form_may_fold(cs, code)
                 ? ink_charset_unicode_form_fold(cs, case_fold, code, out_codes)
                 : ink_charset_unicode_fold(ink_charset_unicode_form_case_fold(case_fold), code, out_codes);
      }
      return ink_charset_table_fold(cs, case_fold, code, out_codes);
    case INK_CHARSET_KIND_TABLE:
      return ink_charset_table_fold(cs, case_fold, code, out_codes);
  }

  out_codes[0] = code;
  return 1;
}

static size_t unfold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
) {
  if (len == 0 || len > NK_MAX_FOLD_LEN || !nk_case_fold_valid(case_fold)) {
    return 0;
  }

  if (case_fold.locale == NK_CASE_FOLD_LOCALE_ASCII) {
    return ink_charset_table_unfold(&ink_charset_ascii, case_fold, codes, len, out_prefixes, cap, exact);
  }

  const ink_charset_t* cs = charset_of(enc, m);
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      if (INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
        return limited_unicode_unfold(cs, case_fold, codes, len, out_prefixes, cap, exact);
      }
      return ink_charset_unicode_unfold(case_fold, codes, len, out_prefixes, cap, exact);
    case INK_CHARSET_KIND_MAPPED:
      if (cs->linear_form == INK_CHARSET_LINEAR_UNICODE) {
        return ink_charset_unicode_form_unfold(cs, case_fold, codes, len, out_prefixes, cap, exact);
      }
      return ink_charset_table_unfold(cs, case_fold, codes, len, out_prefixes, cap, exact);
    case INK_CHARSET_KIND_TABLE:
      return ink_charset_table_unfold(cs, case_fold, codes, len, out_prefixes, cap, exact);
  }
  return 0;
}

size_t nk_encoding_unfold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  uint32_t* out_codes
) {
  nk_unfold_prefix_t prefixes[NK_MAX_UNFOLD_LEN];
  size_t count = unfold(enc, m, case_fold, codes, len, prefixes, NK_MAX_UNFOLD_LEN, true);
  for (size_t i = 0; i < count && i < NK_MAX_UNFOLD_LEN; i++) {
    out_codes[i] = prefixes[i].code;
  }
  return count;
}

size_t nk_encoding_unfold_prefixes(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes
) {
  return unfold(enc, m, case_fold, codes, len, out_prefixes, NK_MAX_UNFOLD_PREFIXES, false);
}

static nk_error_t each_fold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  ink_fold_visit_t callback,
  void* user_data
) {
  if (case_fold.locale == NK_CASE_FOLD_LOCALE_ASCII) {
    return ink_charset_table_each_fold(&ink_charset_ascii, case_fold, callback, user_data);
  }

  const ink_charset_t* cs = charset_of(enc, m);
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      if (INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
        for (uint32_t code = 0; code <= cs->max_code; code++) {
          uint32_t folded[NK_MAX_FOLD_LEN];
          size_t n = limited_unicode_fold(cs, case_fold, code, folded);
          if (n != 1 || folded[0] != code) {
            nk_error_t err = callback(code, folded, n, user_data);
            if (err != NK_SUCCESS) {
              return err;
            }
          }
        }
        return NK_SUCCESS;
      }
      return ink_charset_unicode_each_fold(case_fold, callback, user_data);
    case INK_CHARSET_KIND_MAPPED:
      if (cs->linear_form == INK_CHARSET_LINEAR_UNICODE) {
        return ink_charset_unicode_form_each_fold(cs, case_fold, callback, user_data);
      }
      return ink_charset_table_each_fold(cs, case_fold, callback, user_data);
    case INK_CHARSET_KIND_TABLE:
      return ink_charset_table_each_fold(cs, case_fold, callback, user_data);
  }
  return NK_SUCCESS;
}

// ============================================================================
//
// Case mapping
//
// ============================================================================

static size_t case_map_code(
  const ink_charset_t* cs,
  const ink_case_map_table_t* table,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t satisfied,
  uint32_t* out_codes
) {
  switch (cs->kind) {
    case INK_CHARSET_KIND_UNICODE:
      return ink_charset_unicode_case_map(op, locale, code, satisfied, out_codes);
    case INK_CHARSET_KIND_TABLE:
      return ink_charset_table_case_map(table, op, locale, code, out_codes);
    case INK_CHARSET_KIND_MAPPED:
      break;  // the callers do not come here
  }
  out_codes[0] = code;
  return 1;
}

// Capitalize downcases Georgian Mtavruli instead of titlecasing it, as Ruby
// since 3628eae2e7.
#define GEORGIAN_MTAVRULI_FIRST 0x1C90
#define GEORGIAN_MTAVRULI_LAST 0x1CBF

// `NK_CASE_MAP_CAPITALIZE` is for the first character of the text.
static size_t map_code(
  const ink_charset_t* cs,
  const ink_case_map_table_t* table,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t satisfied,
  uint32_t* out_codes
) {
  if (op == NK_CASE_MAP_CAPITALIZE && code >= GEORGIAN_MTAVRULI_FIRST && code <= GEORGIAN_MTAVRULI_LAST) {
    op = NK_CASE_MAP_DOWNCASE;
  }
  return case_map_code(cs, table, op, locale, code, satisfied, out_codes);
}

// Returns whether all of the characters are in the charset.
static bool to_charset_codes(
  const ink_charset_t* mapped,
  const uint32_t* codes,
  size_t count,
  uint32_t original,
  uint32_t* out_codes
) {
  for (size_t i = 0; i < count; i++) {
    if (mapped->kind == INK_CHARSET_KIND_UNICODE) {
      out_codes[i] = codes[i];
      if (codes[i] > mapped->max_code) {
        return false;
      }
      continue;
    }
    out_codes[i] = ink_charset_mapped_from_unicode_near(mapped, codes[i], original);
    if (out_codes[i] == INK_CHARSET_UNMAPPED) {
      return false;
    }
  }
  return true;
}

// Falls back to the mapping without the conditions and the locale, then to the
// simple one, until it is in the charset. Returns SIZE_MAX when none is, or
// when the mapping taken is the character itself.
static size_t mapped_case_map(
  const ink_charset_t* mapped,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t u,
  uint32_t original,
  uint32_t satisfied,
  uint32_t* out_codes
) {
  uint32_t codes[NK_MAX_CASE_MAP_LEN];
  size_t count = map_code(&ink_charset_unicode, NULL, op, locale, u, satisfied, codes);
  if (count == 1 && codes[0] == u) {
    return SIZE_MAX;
  }
  if (to_charset_codes(mapped, codes, count, original, out_codes)) {
    return count;
  }

  nk_case_map_locale_t plain = locale == NK_CASE_MAP_LOCALE_ASCII ? NK_CASE_MAP_LOCALE_ASCII : NK_CASE_MAP_LOCALE_NONE;
  count = map_code(&ink_charset_unicode, NULL, op, plain, u, INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_NONE), codes);
  if (count == 1 && codes[0] == u) {
    return SIZE_MAX;
  }
  if (to_charset_codes(mapped, codes, count, original, out_codes)) {
    return count;
  }

  if (plain == NK_CASE_MAP_LOCALE_ASCII && u >= 0x80) {
    return SIZE_MAX;
  }
  nk_case_map_op_t simple_op =
    op == NK_CASE_MAP_CAPITALIZE && u >= GEORGIAN_MTAVRULI_FIRST && u <= GEORGIAN_MTAVRULI_LAST ? NK_CASE_MAP_DOWNCASE
                                                                                                : op;
  count = ink_charset_unicode_case_map_simple(simple_op, u, codes);
  if (count == 1 && codes[0] == u) {
    return SIZE_MAX;
  }
  if (to_charset_codes(mapped, codes, count, original, out_codes)) {
    return count;
  }
  return SIZE_MAX;
}

// Every operation accepts every locale: the case folding with the Lithuanian
// one is the default case folding.
static bool case_map_locale_valid(nk_case_map_op_t op, nk_case_map_locale_t locale) {
  (void)op;
  switch (locale) {
    case NK_CASE_MAP_LOCALE_NONE:
    case NK_CASE_MAP_LOCALE_TURKIC:
    case NK_CASE_MAP_LOCALE_LITHUANIAN:
    case NK_CASE_MAP_LOCALE_ASCII:
      return true;
  }
  return false;
}

size_t nk_encoding_case_map_code(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t* out_codes
) {
  if (!case_map_locale_valid(op, locale)) {
    return 0;
  }
  const ink_charset_t* cs = charset_of(enc, m);
  if (cs->kind == INK_CHARSET_KIND_MAPPED) {
    uint32_t u = ink_charset_mapped_case_unicode(cs, code);
    if (u == INK_CHARSET_UNMAPPED) {
      if (cs->sequence_case_maps != NULL) {
        return ink_charset_table_case_map(cs->sequence_case_maps, op, locale, code, out_codes);
      }
      out_codes[0] = code;
      return 1;
    }
    size_t count = mapped_case_map(cs, op, locale, u, code, INK_CASE_CONDITIONS_ISOLATED, out_codes);
    if (count == SIZE_MAX || count == 0) {
      out_codes[0] = code;
      return 1;
    }
    return count;
  }
  if (cs->kind == INK_CHARSET_KIND_UNICODE && INK_CHARSET_UNICODE_IS_LIMITED(cs)) {
    size_t count = code <= cs->max_code
                     ? mapped_case_map(cs, op, locale, code, code, INK_CASE_CONDITIONS_ISOLATED, out_codes)
                     : SIZE_MAX;
    if (count == SIZE_MAX || count == 0) {
      out_codes[0] = code;
      return 1;
    }
    return count;
  }
  return map_code(cs, case_map_table_of(enc, cs), op, locale, code, INK_CASE_CONDITIONS_ISOLATED, out_codes);
}

// The bits of `nk_case_map_state_t`: what precedes the next character.
enum {
  STATE_STARTED = 1U << 0,
  STATE_CASED_BEFORE = 1U << 1,
  STATE_SOFT_DOTTED_BEFORE = 1U << 2,
  STATE_I_BEFORE = 1U << 3,
};

static uint32_t next_state(uint32_t state, uint32_t code, uint8_t classes) {
  uint32_t next = STATE_STARTED;
  bool blocks = (classes & (INK_CASE_CONTEXT_CCC_ZERO | INK_CASE_CONTEXT_CCC_ABOVE)) != 0;
  if (
    (classes & INK_CASE_CONTEXT_CASED) != 0 ||
    ((classes & INK_CASE_CONTEXT_CASE_IGNORABLE) != 0 && (state & STATE_CASED_BEFORE) != 0)
  ) {
    next |= STATE_CASED_BEFORE;
  }
  if ((classes & INK_CASE_CONTEXT_SOFT_DOTTED) != 0 || (!blocks && (state & STATE_SOFT_DOTTED_BEFORE) != 0)) {
    next |= STATE_SOFT_DOTTED_BEFORE;
  }
  if (code == 'I' || (!blocks && (state & STATE_I_BEFORE) != 0)) {
    next |= STATE_I_BEFORE;
  }
  return next;
}

// The operations without a locale other than upcase track only
// STATE_CASED_BEFORE, whose update is short.
NARAKU_INLINE uint32_t advance_state(uint32_t state, uint32_t tracked, uint32_t code, uint8_t classes) {
  if (tracked == 0) {
    return state | STATE_STARTED;
  }
  if (tracked == STATE_CASED_BEFORE) {
    bool cased = (classes & INK_CASE_CONTEXT_CASED) != 0 ||
                 ((classes & INK_CASE_CONTEXT_CASE_IGNORABLE) != 0 && (state & STATE_CASED_BEFORE) != 0);
    return STATE_STARTED | (cased ? STATE_CASED_BEFORE : 0);
  }
  return next_state(state, code, classes) & (tracked | STATE_STARTED);
}

static uint32_t satisfied_conditions(
  nk_scheme_t scheme,
  const ink_charset_t* mapped,
  uint32_t limit,
  uint32_t conditions,
  uint32_t state,
  const uint8_t* src,
  size_t n
) {
  uint32_t satisfied = INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_NONE);
  if ((state & STATE_SOFT_DOTTED_BEFORE) != 0) {
    satisfied |= INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_AFTER_SOFT_DOTTED);
  }
  if ((state & STATE_I_BEFORE) != 0) {
    satisfied |= INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_AFTER_I);
  }

  bool cased_after = false;
  bool more_above = false;
  bool before_dot = false;
  bool scan_cased =
    (conditions & INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_FINAL_SIGMA)) != 0 && (state & STATE_CASED_BEFORE) != 0;
  bool scan_above = (conditions & INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_MORE_ABOVE)) != 0;
  bool scan_dot = (conditions & (INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_BEFORE_DOT) |
                                 INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_NOT_BEFORE_DOT))) != 0;
  size_t i = 0;
  while ((scan_cased || scan_above || scan_dot) && i < n) {
    nk_char_t c = nk_scheme_next(scheme, src + i, n - i);
    if (c.status != NK_CHAR_VALID) {
      break;
    }
    i += c.len;
    uint32_t code = mapped != NULL ? ink_charset_mapped_case_unicode(mapped, c.code) : c.code;
    if (code > limit) {
      code = INK_CHARSET_UNMAPPED;
    }
    uint8_t classes =
      code == INK_CHARSET_UNMAPPED ? INK_CASE_CONTEXT_CCC_ZERO : ink_charset_unicode_case_context_classes(code);
    bool blocks = (classes & (INK_CASE_CONTEXT_CCC_ZERO | INK_CASE_CONTEXT_CCC_ABOVE)) != 0;
    if (scan_cased) {
      if ((classes & INK_CASE_CONTEXT_CASED) != 0) {
        cased_after = true;
        scan_cased = false;
      } else if ((classes & INK_CASE_CONTEXT_CASE_IGNORABLE) == 0) {
        scan_cased = false;
      }
    }
    if (scan_above) {
      if ((classes & INK_CASE_CONTEXT_CCC_ABOVE) != 0) {
        more_above = true;
      }
      if (blocks) {
        scan_above = false;
      }
    }
    if (scan_dot) {
      if (code == 0x0307) {
        before_dot = true;
      }
      if (code == 0x0307 || blocks) {
        scan_dot = false;
      }
    }
  }

  if ((state & STATE_CASED_BEFORE) != 0 && !cased_after) {
    satisfied |= INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_FINAL_SIGMA);
  }
  if (more_above) {
    satisfied |= INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_MORE_ABOVE);
  }
  satisfied |= INK_CASE_CONDITION_BIT(before_dot ? INK_CASE_CONDITION_BEFORE_DOT : INK_CASE_CONDITION_NOT_BEFORE_DOT);
  return satisfied;
}

// Not a loop of bytes: GCC turns it into a call of memcpy, which costs more
// than the copy of a character.
static inline void copy_char(uint8_t* dst, const uint8_t* src, size_t len) {
  switch (len) {
    case 4:
      dst[3] = src[3];
      NARAKU_FALLTHROUGH;
    case 3:
      dst[2] = src[2];
      NARAKU_FALLTHROUGH;
    case 2:
      dst[1] = src[1];
      NARAKU_FALLTHROUGH;
    case 1:
      dst[0] = src[0];
      NARAKU_FALLTHROUGH;
    case 0:
      return;
    default:
      memcpy(dst, src, len);
      return;
  }
}

static inline size_t utf_8_code_length(uint32_t code) {
  if (code < 0x80) {
    return 1;
  }
  if (code < 0x800) {
    return 2;
  }
  if (code < 0x10000) {
    return code >= 0xD800 && code <= 0xDFFF ? 0 : 3;
  }
  return code <= 0x10FFFF ? 4 : 0;
}

static inline void utf_8_put_code(uint8_t* dst, uint32_t code, size_t len) {
  switch (len) {
    case 1:
      dst[0] = (uint8_t)code;
      return;
    case 2:
      dst[0] = (uint8_t)(0xC0 | (code >> 6));
      dst[1] = (uint8_t)(0x80 | (code & 0x3F));
      return;
    case 3:
      dst[0] = (uint8_t)(0xE0 | (code >> 12));
      dst[1] = (uint8_t)(0x80 | ((code >> 6) & 0x3F));
      dst[2] = (uint8_t)(0x80 | (code & 0x3F));
      return;
    default:
      dst[0] = (uint8_t)(0xF0 | (code >> 18));
      dst[1] = (uint8_t)(0x80 | ((code >> 12) & 0x3F));
      dst[2] = (uint8_t)(0x80 | ((code >> 6) & 0x3F));
      dst[3] = (uint8_t)(0x80 | (code & 0x3F));
      return;
  }
}

// Not for the Turkic and Lithuanian rules of the Unicode charset.
static inline uint8_t ascii_case_map(nk_case_map_op_t op, uint8_t b) {
  switch (op) {
    case NK_CASE_MAP_UPCASE:
    case NK_CASE_MAP_CAPITALIZE:
      return b >= 'a' && b <= 'z' ? (uint8_t)(b - ('a' - 'A')) : b;
    case NK_CASE_MAP_DOWNCASE:
    case NK_CASE_MAP_FOLD:
      return b >= 'A' && b <= 'Z' ? (uint8_t)(b + ('a' - 'A')) : b;
    case NK_CASE_MAP_SWAPCASE:
      if (b >= 'a' && b <= 'z') {
        return (uint8_t)(b - ('a' - 'A'));
      }
      return b >= 'A' && b <= 'Z' ? (uint8_t)(b + ('a' - 'A')) : b;
  }
  return b;
}

static uint8_t case_map_option(nk_case_map_locale_t locale) {
  switch (locale) {
    case NK_CASE_MAP_LOCALE_ASCII:
      return INK_CHARSET_CASE_MAP_OPTION_ASCII;
    case NK_CASE_MAP_LOCALE_TURKIC:
      return INK_CHARSET_CASE_MAP_OPTION_TURKIC;
    default:
      return INK_CHARSET_CASE_MAP_OPTION_NONE;
  }
}

static nk_case_map_t case_map_bytes(
  const nk_encoding_t* enc,
  const ink_case_map_table_t* case_maps,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  nk_case_map_state_t* state,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_case_map_t result = {.read = 0, .written = 0, .error = NK_SUCCESS, .modified = false};
  uint8_t option = case_map_option(locale);
  bool ascii_only_scheme = enc->scheme == NK_SCHEME_US_ASCII;
  const uint16_t* table = case_maps->bytes[op == NK_CASE_MAP_CAPITALIZE ? NK_CASE_MAP_DOWNCASE : op][option];

  size_t i = 0;
  size_t w = 0;
  bool modified = false;
  if (op == NK_CASE_MAP_CAPITALIZE && (state->bits & STATE_STARTED) == 0 && n > 0) {
    if (ascii_only_scheme && src[0] >= 0x80) {
      result.error = NK_ERR_INVALID_BYTE_SEQUENCE;
      return result;
    }
    uint16_t v = case_maps->bytes[NK_CASE_MAP_CAPITALIZE][option][src[0]];
    size_t len = v > 0xFF ? 2 : 1;
    if (len > cap) {
      return result;
    }
    dst[0] = (uint8_t)v;
    if (len == 2) {
      dst[1] = (uint8_t)(v >> 8);
    }
    modified = v != src[0];
    i = 1;
    w = len;
    state->bits |= STATE_STARTED;
  }

  for (; i < n; i++) {
    uint8_t b = src[i];
    if (ascii_only_scheme && b >= 0x80) {
      result.error = NK_ERR_INVALID_BYTE_SEQUENCE;
      break;
    }
    uint16_t v = table[b];
    if (v <= 0xFF) {
      if (w >= cap) {
        break;
      }
      dst[w++] = (uint8_t)v;
    } else {
      if (cap - w < 2) {
        break;
      }
      dst[w++] = (uint8_t)v;
      dst[w++] = (uint8_t)(v >> 8);
    }
    modified |= v != b;
  }
  if (i > 0) {
    state->bits |= STATE_STARTED;
  }
  result.read = i;
  result.written = w;
  result.modified = modified;
  return result;
}

typedef struct {
  const ink_charset_t* cs;
  const ink_case_map_table_t* table;
  const ink_charset_t* mapped;
  const ink_charset_t* limited;
  uint32_t limit;
  nk_case_map_op_t op;
  nk_case_map_locale_t locale;
  uint32_t tracked;
  bool unicode;
  bool contexts;
  bool ascii_fast;
  bool unit_ascii_fast;
  bool big_endian;
  uint32_t last_code;
} case_map_params_t;

// A text of a cased script repeats a few letters. Only the mappings without
// conditions are kept. `len` 0 means the character stays as it is.
#define CASE_MAP_CACHE_SIZE 128
#define CASE_MAP_CACHE_EMPTY UINT32_MAX
typedef struct {
  uint32_t code;
  uint8_t len;
  uint8_t classes;
  uint8_t bytes[NK_MAX_CASE_MAP_LEN * NK_SCHEME_MAX_CHAR_LEN];
} case_map_cache_entry_t;

static inline size_t case_map_cache_index(uint32_t code) {
  return (code ^ (code >> 7)) & (CASE_MAP_CACHE_SIZE - 1);
}

static inline void case_map_cache_put(
  case_map_cache_entry_t* cache,
  bool* ready,
  uint32_t code,
  uint8_t classes,
  const uint8_t* bytes,
  size_t len
) {
  if (!*ready) {
    for (size_t i = 0; i < CASE_MAP_CACHE_SIZE; i++) {
      cache[i].code = CASE_MAP_CACHE_EMPTY;
    }
    *ready = true;
  }
  case_map_cache_entry_t* entry = &cache[case_map_cache_index(code)];
  entry->code = code;
  entry->classes = classes;
  entry->len = (uint8_t)len;
  copy_char(entry->bytes, bytes, len);
}

NARAKU_INLINE nk_case_map_t case_map_run(
  nk_scheme_t scheme,
  bool untracked,
  const case_map_params_t* params,
  nk_case_map_state_t* state,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_case_map_t result = {.read = 0, .written = 0, .error = NK_SUCCESS, .modified = false};
  const ink_charset_t* cs = params->cs;
  const ink_case_map_table_t* table = params->table;
  const ink_charset_t* mapped = params->mapped;
  const ink_charset_t* limited = params->limited;
  uint32_t limit = params->limit;
  nk_case_map_op_t op = params->op;
  nk_case_map_locale_t locale = params->locale;
  // `untracked` is a constant at each call, so that the loop of upcase has no
  // update of the state.
  uint32_t tracked = untracked ? 0 : params->tracked;
  bool unicode = params->unicode;
  bool contexts = params->contexts;
  bool ascii_fast = params->ascii_fast;
  bool unit_ascii_fast = params->unit_ascii_fast;
  bool big_endian = params->big_endian;
  uint32_t last_code = params->last_code;

  uint32_t bits = state->bits;
  size_t read = 0;
  size_t written = 0;
  bool modified = false;

  bool cacheable = unicode && mapped == NULL && limited == NULL && n >= INK_CASE_MAP_CACHE_MIN_BYTES;
  nk_case_map_op_t cache_op = op == NK_CASE_MAP_CAPITALIZE ? NK_CASE_MAP_DOWNCASE : op;
  bool cache_ready = false;
  case_map_cache_entry_t cache[CASE_MAP_CACHE_SIZE];

  while (read < n) {
    nk_case_map_op_t char_op = op == NK_CASE_MAP_CAPITALIZE && (bits & STATE_STARTED) != 0 ? NK_CASE_MAP_DOWNCASE : op;

    uint8_t b = src[read];
    if (b < 0x80 && ascii_fast) {
      if (written >= cap) {
        break;
      }
      uint8_t to = ascii_case_map(char_op, b);
      dst[written++] = to;
      read++;
      modified |= to != b;
      bits = advance_state(bits, tracked, b, INK_UNICODE_ASCII_CASE_CLASSES[b]);
      continue;
    }

    nk_char_t c = nk_scheme_next_inline(scheme, src + read, n - read);
    if (c.status != NK_CHAR_VALID) {
      result.error = NK_ERR_INVALID_BYTE_SEQUENCE;
      break;
    }

    if (c.code < 0x80 && unit_ascii_fast) {
      if (c.len > cap - written) {
        break;
      }
      uint8_t to = ascii_case_map(char_op, (uint8_t)c.code);
      copy_char(dst + written, src + read, c.len);
      dst[written + (big_endian ? c.len - 1 : 0)] = to;
      written += c.len;
      read += c.len;
      modified |= to != c.code;
      bits = advance_state(bits, tracked, c.code, INK_UNICODE_ASCII_CASE_CLASSES[c.code]);
      continue;
    }

    if (cache_ready && char_op == cache_op) {
      const case_map_cache_entry_t* entry = &cache[case_map_cache_index(c.code)];
      if (entry->code == c.code) {
        size_t len = entry->len != 0 ? entry->len : c.len;
        if (len > cap - written) {
          break;
        }
        copy_char(dst + written, entry->len != 0 ? entry->bytes : src + read, len);
        written += len;
        read += c.len;
        modified |= entry->len != 0;
        bits = advance_state(bits, tracked, c.code, entry->classes);
        continue;
      }
    }

    uint32_t code = c.code;
    if (mapped != NULL) {
      code = ink_charset_mapped_case_unicode(mapped, c.code);
      if (code == INK_CHARSET_UNMAPPED) {
        uint32_t to = c.code;
        if (mapped->sequence_case_maps != NULL) {
          uint32_t sequence_codes[NK_MAX_CASE_MAP_LEN];
          ink_charset_table_case_map(mapped->sequence_case_maps, char_op, locale, c.code, sequence_codes);
          to = sequence_codes[0];
        }
        uint8_t to_bytes[NK_SCHEME_MAX_CHAR_LEN];
        nk_encode_t e = {.status = NK_ENCODE_INVALID_CODE, .written = 0};
        if (to != c.code) {
          e = nk_scheme_encode(scheme, to, to_bytes, sizeof(to_bytes));
        }
        bool mapped_by_sequence = e.status == NK_ENCODE_OK;
        size_t len = mapped_by_sequence ? e.written : c.len;
        if (len > cap - written) {
          break;
        }
        copy_char(dst + written, mapped_by_sequence ? to_bytes : src + read, len);
        written += len;
        read += c.len;
        modified |= mapped_by_sequence;
        bits = advance_state(bits, tracked, code, INK_CASE_CONTEXT_CCC_ZERO);
        continue;
      }
    }

    if (code > limit) {
      if (c.len > cap - written) {
        break;
      }
      copy_char(dst + written, src + read, c.len);
      written += c.len;
      read += c.len;
      bits = advance_state(bits, tracked, INK_CHARSET_UNMAPPED, INK_CASE_CONTEXT_CCC_ZERO);
      continue;
    }

    if (!unicode && c.code > last_code) {
      if (c.len > cap - written) {
        break;
      }
      copy_char(dst + written, src + read, c.len);
      written += c.len;
      read += c.len;
      bits |= STATE_STARTED;
      continue;
    }

    uint8_t classes = 0;
    const struct ink_unicode_case_info* info = NULL;
    uint32_t conditions = 0;
    if (unicode) {
      info = ink_unicode_case_info(code);
      classes = info->classes;
      if ((classes & INK_CASE_INFO_CONDITIONAL) != 0) {
        conditions = ink_charset_unicode_case_conditions(char_op, locale, code);
      }
      if (info->item == 0 && conditions == 0) {
        if (c.len > cap - written) {
          break;
        }
        copy_char(dst + written, src + read, c.len);
        written += c.len;
        read += c.len;
        bits = advance_state(bits, tracked, code, classes);
        continue;
      }
    }

    uint32_t satisfied = INK_CASE_CONDITIONS_ISOLATED;
    if (contexts && conditions != 0) {
      size_t next = read + c.len;
      satisfied = satisfied_conditions(scheme, mapped, limit, conditions, bits, src + next, n - next);
    }

    uint32_t codes[NK_MAX_CASE_MAP_LEN];
    size_t count;
    bool same;
    if (mapped != NULL || limited != NULL) {
      count = mapped_case_map(mapped != NULL ? mapped : limited, char_op, locale, code, c.code, satisfied, codes);
      same = count == SIZE_MAX || (count == 1 && codes[0] == c.code);
    } else if (
      unicode && info->simple != 0 && char_op != NK_CASE_MAP_CAPITALIZE && locale != NK_CASE_MAP_LOCALE_ASCII
    ) {
      codes[0] = ink_unicode_case_simple_map(info, char_op, code);
      count = 1;
      same = codes[0] == code;
    } else if (unicode) {
      nk_case_map_op_t code_op =
        char_op == NK_CASE_MAP_CAPITALIZE && code >= GEORGIAN_MTAVRULI_FIRST && code <= GEORGIAN_MTAVRULI_LAST
          ? NK_CASE_MAP_DOWNCASE
          : char_op;
      count = ink_charset_unicode_case_map_info(code_op, locale, code, info, conditions, satisfied, codes);
      same = count == 1 && codes[0] == code;
    } else {
      count = map_code(cs, table, char_op, locale, code, satisfied, codes);
      same = count == 1 && codes[0] == code;
    }

    if (scheme == NK_SCHEME_UTF_8 && !same) {
      size_t lens[NK_MAX_CASE_MAP_LEN];
      size_t len = 0;
      for (size_t i = 0; i < count; i++) {
        lens[i] = utf_8_code_length(codes[i]);
        if (lens[i] == 0) {
          // The charset maps only to the characters of the scheme; keep the character as it is.
          same = true;
          break;
        }
        len += lens[i];
      }
      if (!same) {
        if (len > cap - written) {
          break;
        }
        for (size_t i = 0; i < count; i++) {
          utf_8_put_code(dst + written, codes[i], lens[i]);
          written += lens[i];
        }
        if (cacheable && char_op == cache_op && conditions == 0) {
          case_map_cache_put(cache, &cache_ready, code, classes, dst + written - len, len);
        }
        modified = true;
        read += c.len;
        bits = advance_state(bits, tracked, code, classes);
        continue;
      }
    }

    // A character is written entirely or not at all.
    uint8_t buf[NK_MAX_CASE_MAP_LEN * NK_SCHEME_MAX_CHAR_LEN];
    size_t len = 0;
    if (!same) {
      for (size_t i = 0; i < count; i++) {
        nk_encode_t e = nk_scheme_encode(scheme, codes[i], buf + len, sizeof(buf) - len);
        if (e.status != NK_ENCODE_OK) {
          same = true;
          break;
        }
        len += e.written;
      }
    }

    if (same) {
      if (c.len > cap - written) {
        break;
      }
      copy_char(dst + written, src + read, c.len);
      written += c.len;
    } else {
      if (len > cap - written) {
        break;
      }
      copy_char(dst + written, buf, len);
      written += len;
      modified = true;
    }
    if (cacheable && char_op == cache_op && conditions == 0) {
      case_map_cache_put(cache, &cache_ready, code, classes, buf, same ? 0 : len);
    }
    read += c.len;
    bits = advance_state(bits, tracked, code, classes);
  }

  state->bits = bits;
  result.read = read;
  result.written = written;
  result.modified = modified;
  return result;
}

static nk_case_map_t case_map_any(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  nk_case_map_state_t* state,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
) {
  nk_case_map_t result = {.read = 0, .written = 0, .error = NK_SUCCESS, .modified = false};
  if (!case_map_locale_valid(op, locale)) {
    result.error = NK_ERR_INVALID_CASE_MAP_LOCALE;
    return result;
  }
  const ink_charset_t* cs = charset_of(enc, m);
  const ink_case_map_table_t* table = case_map_table_of(enc, cs);
  // A code without a Unicode character has no case in either mode, so it stays
  // as it is.
  const ink_charset_t* mapped = NULL;
  if (cs->kind == INK_CHARSET_KIND_MAPPED) {
    mapped = cs;
    cs = &ink_charset_unicode;
  }
  const ink_charset_t* limited = cs->kind == INK_CHARSET_KIND_UNICODE && INK_CHARSET_UNICODE_IS_LIMITED(cs) ? cs : NULL;
  uint32_t limit = limited != NULL ? limited->max_code : UINT32_MAX;

  nk_case_map_state_t local = {0};
  if (state == NULL) {
    state = &local;
  }

  if (
    table != NULL && table->bytes != NULL && (enc->scheme == NK_SCHEME_SINGLE_BYTE || enc->scheme == NK_SCHEME_US_ASCII)
  ) {
    return case_map_bytes(enc, table, op, locale, state, src, n, dst, cap);
  }

  bool unicode = cs->kind == INK_CHARSET_KIND_UNICODE;
  uint32_t tracked = 0;
  if (unicode && op != NK_CASE_MAP_FOLD && locale != NK_CASE_MAP_LOCALE_ASCII) {
    if (op != NK_CASE_MAP_UPCASE) {
      tracked |= STATE_CASED_BEFORE;
    }
    if (locale == NK_CASE_MAP_LOCALE_LITHUANIAN) {
      tracked |= STATE_SOFT_DOTTED_BEFORE;
    }
    if (locale == NK_CASE_MAP_LOCALE_TURKIC) {
      tracked |= STATE_I_BEFORE;
    }
  }
  bool contexts = unicode && op != NK_CASE_MAP_FOLD && locale != NK_CASE_MAP_LOCALE_ASCII;
  bool ascii_fast = (nk_scheme_info(enc->scheme)->flags & NK_SCHEME_FLAG_ASCII_COMPATIBLE) != 0 &&
                    (mapped == NULL || mapped->ascii_identity) && limit >= 0x7F &&
                    (!unicode || locale == NK_CASE_MAP_LOCALE_NONE || locale == NK_CASE_MAP_LOCALE_ASCII);
  bool unit_ascii_fast = unicode && mapped == NULL &&
                         (enc->scheme == NK_SCHEME_UTF_16LE || enc->scheme == NK_SCHEME_UTF_16BE ||
                          enc->scheme == NK_SCHEME_UTF_32LE || enc->scheme == NK_SCHEME_UTF_32BE) &&
                         (locale == NK_CASE_MAP_LOCALE_NONE || locale == NK_CASE_MAP_LOCALE_ASCII);
  bool big_endian = enc->scheme == NK_SCHEME_UTF_16BE || enc->scheme == NK_SCHEME_UTF_32BE;
  uint32_t last_code = !unicode && table != NULL && table->count > 0 ? table->entries[table->count - 1].code : 0;

  case_map_params_t params = {
    .cs = cs,
    .table = table,
    .mapped = mapped,
    .limited = limited,
    .limit = limit,
    .op = op,
    .locale = locale,
    .tracked = tracked,
    .unicode = unicode,
    .contexts = contexts,
    .ascii_fast = ascii_fast,
    .unit_ascii_fast = unit_ascii_fast,
    .big_endian = big_endian,
    .last_code = last_code,
  };
  switch (enc->scheme) {
    case NK_SCHEME_UTF_8:
      return tracked == 0 ? case_map_run(NK_SCHEME_UTF_8, true, &params, state, src, n, dst, cap)
                          : case_map_run(NK_SCHEME_UTF_8, false, &params, state, src, n, dst, cap);
    case NK_SCHEME_UTF_16LE:
      return case_map_run(NK_SCHEME_UTF_16LE, false, &params, state, src, n, dst, cap);
    case NK_SCHEME_UTF_16BE:
      return case_map_run(NK_SCHEME_UTF_16BE, false, &params, state, src, n, dst, cap);
    case NK_SCHEME_UTF_32LE:
      return case_map_run(NK_SCHEME_UTF_32LE, false, &params, state, src, n, dst, cap);
    case NK_SCHEME_UTF_32BE:
      return case_map_run(NK_SCHEME_UTF_32BE, false, &params, state, src, n, dst, cap);
    default:
      return case_map_run(enc->scheme, false, &params, state, src, n, dst, cap);
  }
}

nk_case_map_t nk_encoding_case_map(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  nk_case_map_state_t* state,
  const uint8_t* src,
  size_t n,
  uint8_t* out_bytes,
  size_t cap
) {
  nk_case_map_t result = case_map_any(enc, m, op, locale, state, src, n, out_bytes, cap);
  // When not even the first character fits, the caller must know that a
  // larger buffer is needed.
  if (result.error == NK_SUCCESS && result.read == 0 && n > 0) {
    result.no_room = true;
  }
  return result;
}

size_t nk_encoding_case_map_bound(const nk_encoding_t* enc, nk_case_map_op_t op, size_t n) {
  (void)op;
  // A character of k bytes maps to at most NK_MAX_CASE_MAP_LEN characters of at
  // most k bytes each, except that an ASCII character may map to a 2-byte one
  // in UTF-8. A mapped charset maps to characters of any length of the scheme.
  if (enc->consistent_charset->kind == INK_CHARSET_KIND_MAPPED) {
    return n * NK_MAX_CASE_MAP_LEN * nk_scheme_info(enc->scheme)->max_len;
  }
  if (enc->consistent_charset->kind == INK_CHARSET_KIND_UNICODE) {
    return n * NK_MAX_CASE_MAP_LEN;
  }
  return n * 2;
}

// ============================================================================
//
// Classes of case folding
//
// ============================================================================

typedef struct {
  const nk_encoding_t* enc;
  nk_charset_mode_t mode;
  nk_case_fold_t case_fold;
  uint32_t* out;
  size_t cap;
  size_t size;
  bool failed;
} fold_classes_t;

static void fold_classes_put(fold_classes_t* c, uint32_t value) {
  if (c->failed) {
    return;
  }
  if (c->size == c->cap) {
    size_t cap = c->cap == 0 ? 1024 : c->cap * 2;
    uint32_t* out = NARAKU_XREALLOC_SIZED(c->out, cap * sizeof(uint32_t), c->cap * sizeof(uint32_t));
    if (out == NULL) {
      c->failed = true;
      return;
    }
    c->out = out;
    c->cap = cap;
  }
  c->out[c->size++] = value;
}

static nk_error_t fold_class_visit(uint32_t code, const uint32_t* folded, size_t folded_len, void* user_data) {
  fold_classes_t* c = (fold_classes_t*)user_data;
  uint32_t unfolded[NK_MAX_UNFOLD_LEN];
  size_t total = nk_encoding_unfold(c->enc, c->mode, c->case_fold, folded, folded_len, unfolded);

  uint32_t codes[NK_MAX_UNFOLD_LEN];
  size_t count = 0;
  for (size_t i = 0; i < total; i++) {
    size_t j = count++;
    while (j > 0 && codes[j - 1] > unfolded[i]) {
      codes[j] = codes[j - 1];
      j--;
    }
    codes[j] = unfolded[i];
  }

  // Write each class once, at its smallest code.
  if (count == 0 || codes[0] != code) {
    return NK_SUCCESS;
  }
  fold_classes_put(c, (uint32_t)folded_len);
  for (size_t i = 0; i < folded_len; i++) {
    fold_classes_put(c, folded[i]);
  }
  fold_classes_put(c, (uint32_t)count);
  for (size_t i = 0; i < count; i++) {
    fold_classes_put(c, codes[i]);
  }
  return NK_SUCCESS;
}

static nk_error_t build_fold_classes(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  uint32_t** out_classes,
  size_t* out_len,
  size_t* out_cap
) {
  fold_classes_t c = {.enc = enc, .mode = m, .case_fold = case_fold};
  each_fold(enc, m, case_fold, fold_class_visit, &c);
  if (c.failed || c.size == 0) {
    NARAKU_XFREE_SIZED(c.out, c.cap * sizeof(uint32_t));
    c = (fold_classes_t){.failed = c.failed};
  }
  *out_classes = c.out;
  *out_len = c.size;
  *out_cap = c.cap;
  return c.failed ? NK_ERR_MEMORY_ALLOCATION_FAILED : NK_SUCCESS;
}

#define SORT_DIGIT_BITS 11
#define SORT_DIGIT_MASK ((1u << SORT_DIGIT_BITS) - 1)

// Sorts the `n` records of `width` (1 or 2) elements by their first element,
// keeping the order of those of the same, by the digits from the lowest that
// differ among them.
static nk_error_t sort_records(uint32_t* records, size_t n, size_t width) {
  uint32_t any = 0;
  uint32_t all = UINT32_MAX;
  for (size_t i = 0; i < n; i++) {
    any |= records[i * width];
    all &= records[i * width];
  }
  uint32_t varying = any ^ all;
  if (varying == 0) {
    return NK_SUCCESS;
  }
  uint32_t* spare = NARAKU_XMALLOC(n * width * sizeof(uint32_t));
  if (spare == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  uint32_t* from = records;
  uint32_t* to = spare;
  for (unsigned shift = 0; shift < 32; shift += SORT_DIGIT_BITS) {
    if (((varying >> shift) & SORT_DIGIT_MASK) == 0) {
      continue;
    }
    uint32_t starts[SORT_DIGIT_MASK + 1] = {0};
    for (size_t i = 0; i < n; i++) {
      starts[(from[i * width] >> shift) & SORT_DIGIT_MASK]++;
    }
    uint32_t start = 0;
    for (size_t d = 0; d <= SORT_DIGIT_MASK; d++) {
      uint32_t count = starts[d];
      starts[d] = start;
      start += count;
    }
    if (width == 1) {
      for (size_t i = 0; i < n; i++) {
        to[starts[(from[i] >> shift) & SORT_DIGIT_MASK]++] = from[i];
      }
    } else {
      for (size_t i = 0; i < n; i++) {
        size_t at = 2 * (size_t)starts[(from[2 * i] >> shift) & SORT_DIGIT_MASK]++;
        to[at] = from[2 * i];
        to[at + 1] = from[2 * i + 1];
      }
    }
    uint32_t* sorted = to;
    to = from;
    from = sorted;
  }
  if (from != records) {
    memcpy(records, from, n * width * sizeof(uint32_t));
  }
  NARAKU_XFREE_SIZED(spare, n * width * sizeof(uint32_t));
  return NK_SUCCESS;
}

// Makes `folded` of `entry` at the first time.
static nk_error_t fold_classes_folded(fold_classes_cache_entry_t* entry) {
  if (entry->folded != NULL || entry->classes_len == 0) {
    return NK_SUCCESS;
  }
  const uint32_t* classes = entry->classes;
  size_t folded_cap = 0;
  for (size_t i = 0; i < entry->classes_len;) {
    folded_cap += classes[i];
    i += 1 + classes[i];
    i += 1 + classes[i];
  }
  uint32_t* folded = NARAKU_XMALLOC(folded_cap * sizeof(uint32_t));
  if (folded == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  size_t n = 0;
  for (size_t i = 0; i < entry->classes_len;) {
    for (size_t j = 0; j < classes[i]; j++) {
      folded[n++] = classes[i + 1 + j];
    }
    i += 1 + classes[i];
    i += 1 + classes[i];
  }
  nk_error_t err = sort_records(folded, n, 1);
  if (err != NK_SUCCESS) {
    NARAKU_XFREE_SIZED(folded, folded_cap * sizeof(uint32_t));
    return err;
  }
  size_t distinct = 0;
  for (size_t i = 0; i < n; i++) {
    if (distinct == 0 || folded[distinct - 1] != folded[i]) {
      folded[distinct++] = folded[i];
    }
  }
  entry->folded = folded;
  entry->folded_len = distinct;
  entry->folded_cap = folded_cap;
  return NK_SUCCESS;
}

// Makes `members` of `entry` at the first time.
static nk_error_t fold_classes_members(fold_classes_cache_entry_t* entry) {
  if (entry->members != NULL || entry->classes_len == 0) {
    return NK_SUCCESS;
  }
  const uint32_t* classes = entry->classes;
  size_t members_len = 0;
  for (size_t i = 0; i < entry->classes_len;) {
    size_t folded_len = classes[i];
    size_t count = classes[i + 1 + folded_len];
    members_len += 2 * (count + (folded_len == 1 ? 1 : 0));
    i += 2 + folded_len + count;
  }
  uint32_t* members = NARAKU_XMALLOC(members_len * sizeof(uint32_t));
  if (members == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  size_t m = 0;
  for (size_t i = 0; i < entry->classes_len;) {
    size_t folded_len = classes[i];
    size_t count = classes[i + 1 + folded_len];
    if (folded_len == 1) {
      members[m++] = classes[i + 1];
      members[m++] = (uint32_t)i;
    }
    for (size_t j = 0; j < count; j++) {
      members[m++] = classes[i + 2 + folded_len + j];
      members[m++] = (uint32_t)i;
    }
    i += 2 + folded_len + count;
  }
  nk_error_t err = sort_records(members, m / 2, 2);
  if (err != NK_SUCCESS) {
    NARAKU_XFREE_SIZED(members, members_len * sizeof(uint32_t));
    return err;
  }
  entry->members = members;
  entry->members_len = members_len;
  return NK_SUCCESS;
}

// On a failure, the cache is left as it was.
static nk_error_t fold_classes_cache_entry(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  fold_classes_cache_entry_t** out_entry
) {
  const ink_charset_t* cs = case_fold.locale == NK_CASE_FOLD_LOCALE_ASCII ? &ink_charset_ascii : charset_of(enc, m);
  for (size_t i = 0; i < cache->fold_classes_len; i++) {
    fold_classes_cache_entry_t* entry = &cache->fold_classes[i];
    if (entry->charset == cs && same_case_fold(entry->case_fold, case_fold)) {
      *out_entry = entry;
      return NK_SUCCESS;
    }
  }

  if (cache->fold_classes_len == cache->fold_classes_cap) {
    size_t cap = cache->fold_classes_cap == 0 ? 4 : cache->fold_classes_cap * 2;
    fold_classes_cache_entry_t* entries = NARAKU_XREALLOC_SIZED(
      cache->fold_classes,
      cap * sizeof(fold_classes_cache_entry_t),
      cache->fold_classes_cap * sizeof(fold_classes_cache_entry_t)
    );
    if (entries == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    cache->fold_classes = entries;
    cache->fold_classes_cap = cap;
  }

  uint32_t* built;
  size_t len;
  size_t cap;
  nk_error_t err = build_fold_classes(enc, m, case_fold, &built, &len, &cap);
  if (err != NK_SUCCESS) {
    return err;
  }
  fold_classes_cache_entry_t entry = {.charset = cs, .case_fold = case_fold};
  if (len > 0) {
    uint32_t* classes = NARAKU_XREALLOC_SIZED(built, len * sizeof(uint32_t), cap * sizeof(uint32_t));
    if (classes == NULL) {
      NARAKU_XFREE_SIZED(built, cap * sizeof(uint32_t));
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    entry.classes = classes;
    entry.classes_len = len;
  }
  cache->fold_classes[cache->fold_classes_len] = entry;
  *out_entry = &cache->fold_classes[cache->fold_classes_len++];
  return NK_SUCCESS;
}

// At file scope: a static variable of `nk_encoding_fold_classes` would
// have a symbol named as the data of an encoding.
static const uint32_t no_fold_classes[1] = {0};

nk_error_t nk_encoding_fold_classes(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  nk_fold_classes_t* out_classes
) {
  *out_classes = (nk_fold_classes_t){.elements = no_fold_classes};
  if (!nk_case_fold_valid(case_fold)) {
    return NK_ERR_INVALID_CASE_FOLD;
  }
  if (cache == NULL) {
    uint32_t* classes;
    size_t len;
    size_t cap;
    nk_error_t err = build_fold_classes(enc, m, case_fold, &classes, &len, &cap);
    if (err == NK_SUCCESS && len > 0) {
      *out_classes = (nk_fold_classes_t){.len = len, .elements = classes, .cap = cap};
    }
    return err;
  }
  fold_classes_cache_entry_t* entry;
  nk_error_t err = fold_classes_cache_entry(enc, m, case_fold, cache, &entry);
  if (err != NK_SUCCESS) {
    return err;
  }
  if (entry->classes != NULL) {
    out_classes->len = entry->classes_len;
    out_classes->elements = entry->classes;
  }
  return NK_SUCCESS;
}

void nk_fold_classes_free(nk_fold_classes_t* classes) {
  if (classes->cap > 0) {
    NARAKU_XFREE_SIZED((uint32_t*)(uintptr_t)classes->elements, classes->cap * sizeof(uint32_t));
  }
}

typedef struct {
  const nk_encoding_t* enc;
  nk_charset_mode_t mode;
  nk_case_fold_t case_fold;
  uint32_t code;
  bool found;
} folded_from_others_t;

static nk_error_t folded_from_others_visit(uint32_t code, const uint32_t* folded, size_t folded_len, void* user_data) {
  folded_from_others_t* f = (folded_from_others_t*)user_data;
  bool contains = false;
  for (size_t i = 0; i < folded_len; i++) {
    contains = contains || folded[i] == f->code;
  }
  if (!contains || f->found) {
    return NK_SUCCESS;
  }
  uint32_t unfolded[NK_MAX_UNFOLD_LEN];
  size_t total = nk_encoding_unfold(f->enc, f->mode, f->case_fold, folded, folded_len, unfolded);
  uint32_t smallest = UINT32_MAX;
  for (size_t i = 0; i < total; i++) {
    smallest = unfolded[i] < smallest ? unfolded[i] : smallest;
  }
  f->found = total > 0 && smallest == code;
  return NK_SUCCESS;
}

nk_error_t nk_encoding_folded_from_others(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  uint32_t code,
  bool* out_folded
) {
  if (!nk_case_fold_valid(case_fold)) {
    return NK_ERR_INVALID_CASE_FOLD;
  }
  const ink_charset_t* cs = charset_of(enc, m);
  if (
    code < 128 && case_fold.locale == NK_CASE_FOLD_LOCALE_NONE && cs->kind == INK_CHARSET_KIND_UNICODE &&
    !INK_CHARSET_UNICODE_IS_LIMITED(cs)
  ) {
    *out_folded = ((INK_UNICODE_ASCII_FOLDED_FROM_OTHERS[case_fold.kind][code / 64] >> (code % 64)) & 1) != 0;
    return NK_SUCCESS;
  }
  if (cache == NULL) {
    folded_from_others_t f = {.enc = enc, .mode = m, .case_fold = case_fold, .code = code};
    each_fold(enc, m, case_fold, folded_from_others_visit, &f);
    *out_folded = f.found;
    return NK_SUCCESS;
  }
  fold_classes_cache_entry_t* entry;
  nk_error_t err = fold_classes_cache_entry(enc, m, case_fold, cache, &entry);
  if (err == NK_SUCCESS) {
    err = fold_classes_folded(entry);
  }
  if (err != NK_SUCCESS) {
    return err;
  }
  size_t lo = 0;
  size_t hi = entry->folded_len;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (entry->folded[mid] < code) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  *out_folded = lo < entry->folded_len && entry->folded[lo] == code;
  return NK_SUCCESS;
}

nk_error_t ink_encoding_fold_members_cached(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  const uint32_t** out_members,
  size_t* out_len
) {
  if (!nk_case_fold_valid(case_fold)) {
    return NK_ERR_INVALID_CASE_FOLD;
  }
  fold_classes_cache_entry_t* entry;
  nk_error_t err = fold_classes_cache_entry(enc, m, case_fold, cache, &entry);
  if (err == NK_SUCCESS) {
    err = fold_classes_members(entry);
  }
  if (err != NK_SUCCESS) {
    return err;
  }
  *out_members = entry->members != NULL ? entry->members : no_fold_classes;
  *out_len = entry->members_len;
  return NK_SUCCESS;
}

static const alphabet_cache_entry_t*
find_alphabet(const nk_encoding_t* enc, const nk_encoding_cache_t* cache, const uint32_t* key, size_t key_len) {
  for (size_t i = 0; i < cache->alphabets_len; i++) {
    const alphabet_cache_entry_t* entry = &cache->alphabets[i];
    if (
      entry->scheme == enc->scheme && entry->compat_charset == enc->compat_charset &&
      entry->consistent_charset == enc->consistent_charset && entry->key_len == key_len &&
      (key_len == 0 || memcmp(entry->data, key, key_len * sizeof(uint32_t)) == 0)
    ) {
      return entry;
    }
  }
  return NULL;
}

nk_error_t ink_encoding_cached_alphabet(
  const nk_encoding_t* enc,
  nk_encoding_cache_t* cache,
  const uint32_t* key,
  size_t key_len,
  const uint32_t** out_classes,
  size_t* out_len
) {
  const alphabet_cache_entry_t* entry = find_alphabet(enc, cache, key, key_len);
  *out_classes = entry == NULL ? NULL : entry->data + entry->key_len;
  *out_len = entry == NULL ? 0 : entry->classes_len;
  return NK_SUCCESS;
}

nk_error_t ink_encoding_cache_alphabet(
  const nk_encoding_t* enc,
  nk_encoding_cache_t* cache,
  const uint32_t* key,
  size_t key_len,
  const uint32_t* classes,
  size_t classes_len
) {
  if (find_alphabet(enc, cache, key, key_len) != NULL) {
    return NK_SUCCESS;
  }
  if (key_len > SIZE_MAX / sizeof(uint32_t) - classes_len) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  if (cache->alphabets_len == cache->alphabets_cap) {
    size_t cap = cache->alphabets_cap == 0 ? 4 : cache->alphabets_cap * 2;
    alphabet_cache_entry_t* entries = NARAKU_XREALLOC_SIZED(
      cache->alphabets,
      cap * sizeof(alphabet_cache_entry_t),
      cache->alphabets_cap * sizeof(alphabet_cache_entry_t)
    );
    if (entries == NULL) {
      return NK_ERR_MEMORY_ALLOCATION_FAILED;
    }
    cache->alphabets = entries;
    cache->alphabets_cap = cap;
  }
  uint32_t* data = NARAKU_XMALLOC((key_len + classes_len) * sizeof(uint32_t));
  if (data == NULL) {
    return NK_ERR_MEMORY_ALLOCATION_FAILED;
  }
  if (key_len > 0) {
    memcpy(data, key, key_len * sizeof(uint32_t));
  }
  if (classes_len > 0) {
    memcpy(data + key_len, classes, classes_len * sizeof(uint32_t));
  }
  cache->alphabets[cache->alphabets_len++] = (alphabet_cache_entry_t){
    .scheme = enc->scheme,
    .compat_charset = enc->compat_charset,
    .consistent_charset = enc->consistent_charset,
    .data = data,
    .key_len = key_len,
    .classes_len = classes_len,
  };
  return NK_SUCCESS;
}
