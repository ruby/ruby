#include <naraku/internal/charset.h>

const ink_charset_prop_t* ink_charset_table_find_prop(const ink_charset_t* cs, nk_char_prop_t char_prop) {
  for (size_t i = 0; i < cs->prop_count; i++) {
    if (cs->props[i].char_prop == char_prop) {
      return &cs->props[i];
    }
  }
  return NULL;
}

static bool fold_applies(uint8_t entry_flags, nk_case_fold_t case_fold) {
  return (entry_flags & INK_CHARSET_FOLD_FULL_ONLY) == 0 || case_fold.kind != NK_CASE_FOLD_SIMPLE;
}

// A code may have two entries, its simple folding and then its full folding.
static size_t first_fold_of(const ink_charset_t* cs, uint32_t code) {
  if (cs->fold_count == 0) {
    return 0;
  }
  // Without branches on the codes, which are not predictable for the codes
  // without a folding.
  const ink_charset_fold_t* base = cs->folds;
  size_t len = cs->fold_count;
  while (len > 1) {
    size_t half = len / 2;
    base = base[half].code < code ? base + half : base;
    len -= half;
  }
  return (size_t)(base - cs->folds) + (base->code < code ? 1 : 0);
}

static const ink_charset_fold_t* fold_entry(const ink_charset_t* cs, nk_case_fold_t case_fold, uint32_t code) {
  // Most codes of a multibyte charset are above the last code with a folding.
  if (cs->fold_count == 0 || code > cs->folds[cs->fold_count - 1].code) {
    return NULL;
  }
  const ink_charset_fold_t* found = NULL;
  for (size_t i = first_fold_of(cs, code); i < cs->fold_count && cs->folds[i].code == code; i++) {
    const ink_charset_fold_t* fold = &cs->folds[i];
    if ((fold->flags & INK_CHARSET_FOLD_FULL_ONLY) != 0) {
      if (case_fold.kind != NK_CASE_FOLD_SIMPLE) {
        return fold;
      }
    } else {
      found = fold;
    }
  }
  return found;
}

static bool has_full_only_fold(const ink_charset_t* cs, uint32_t code) {
  for (size_t i = first_fold_of(cs, code); i < cs->fold_count && cs->folds[i].code == code; i++) {
    if ((cs->folds[i].flags & INK_CHARSET_FOLD_FULL_ONLY) != 0) {
      return true;
    }
  }
  return false;
}

// A full entry applies only with the full case folding, and a simple one
// unless the full folding takes its place.
static bool entry_applies(const ink_charset_t* cs, uint8_t entry_flags, nk_case_fold_t case_fold, uint32_t code) {
  if (!fold_applies(entry_flags, case_fold)) {
    return false;
  }
  return (entry_flags & INK_CHARSET_FOLD_FULL_ONLY) != 0 || case_fold.kind == NK_CASE_FOLD_SIMPLE ||
         !has_full_only_fold(cs, code);
}

size_t ink_charset_table_fold(const ink_charset_t* cs, nk_case_fold_t case_fold, uint32_t code, uint32_t* out_codes) {
  const ink_charset_fold_t* fold = fold_entry(cs, case_fold, code);
  if (fold != NULL) {
    for (size_t i = 0; i < fold->len; i++) {
      out_codes[i] = fold->to[i];
    }
    return fold->len;
  }

  out_codes[0] = code;
  return 1;
}

static int unfold_key_compare(const ink_charset_unfold_t* unfold, const uint32_t* codes, size_t len) {
  if (unfold->len != len) {
    return unfold->len < len ? -1 : 1;
  }
  for (size_t j = 0; j < len; j++) {
    if (unfold->to[j] != codes[j]) {
      return unfold->to[j] < codes[j] ? -1 : 1;
    }
  }
  return 0;
}

size_t ink_charset_table_unfold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
) {
  size_t count = 0;
  // The reverse table is sorted by the length of the folding, the folding, and
  // the code.
  for (size_t k = exact ? len : 1; k <= len && k <= NK_MAX_FOLD_LEN; k++) {
    size_t lo = 0;
    size_t hi = cs->unfold_count;
    while (lo < hi) {
      size_t mid = lo + (hi - lo) / 2;
      if (unfold_key_compare(&cs->unfolds[mid], codes, k) < 0) {
        lo = mid + 1;
      } else {
        hi = mid;
      }
    }

    for (size_t i = lo; i < cs->unfold_count && unfold_key_compare(&cs->unfolds[i], codes, k) == 0; i++) {
      const ink_charset_unfold_t* unfold = &cs->unfolds[i];
      if (!entry_applies(cs, unfold->flags, case_fold, unfold->code)) {
        continue;
      }
      if (count < cap) {
        out_prefixes[count].folded_len = unfold->len;
        out_prefixes[count].code = unfold->code;
      }
      count++;
    }
  }
  return count;
}

nk_error_t ink_charset_table_each_fold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  ink_fold_visit_t callback,
  void* user_data
) {
  for (size_t i = 0; i < cs->fold_count; i++) {
    const ink_charset_fold_t* fold = &cs->folds[i];
    if (!entry_applies(cs, fold->flags, case_fold, fold->code)) {
      continue;
    }

    nk_error_t err = callback(fold->code, fold->to, fold->len, user_data);
    if (err != NK_SUCCESS) {
      return err;
    }
  }
  return NK_SUCCESS;
}

size_t ink_charset_table_case_map(
  const ink_case_map_table_t* table,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t* out_codes
) {
  out_codes[0] = code;
  if (table == NULL) {
    return 1;
  }
  uint8_t option = INK_CHARSET_CASE_MAP_OPTION_NONE;
  if (locale == NK_CASE_MAP_LOCALE_ASCII) {
    option = INK_CHARSET_CASE_MAP_OPTION_ASCII;
  } else if (locale == NK_CASE_MAP_LOCALE_TURKIC) {
    option = INK_CHARSET_CASE_MAP_OPTION_TURKIC;
  }

  size_t lo = 0;
  size_t hi = table->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    if (table->entries[mid].code < code) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }

  for (size_t i = lo; i < table->count && table->entries[i].code == code; i++) {
    const ink_charset_case_map_t* entry = &table->entries[i];
    if (entry->op == (uint8_t)op && entry->option == option) {
      for (size_t k = 0; k < entry->len; k++) {
        out_codes[k] = entry->to[k];
      }
      return entry->len;
    }
  }
  return 1;
}
