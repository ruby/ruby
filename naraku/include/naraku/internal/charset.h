/**
 * @file naraku/internal/charset.h
 *
 * The private layout of charsets, made only by Naraku's generators and
 * verified at build time, not at runtime.
 */

#ifndef NARAKU_INTERNAL_CHARSET_H
#define NARAKU_INTERNAL_CHARSET_H

#include <naraku/encoding.h>

/** Increase it on any change of the layout. */
#define INK_CHARSET_FORMAT_VERSION 16

#define INK_CHARSET_SEQUENCE_MAX_CHARS 4

typedef struct ink_charset ink_charset_t;

typedef struct ink_case_map_table ink_case_map_table_t;

typedef enum {
  INK_CHARSET_KIND_UNICODE = 1,
  INK_CHARSET_KIND_TABLE = 2,
  INK_CHARSET_KIND_MAPPED = 3,
} ink_charset_kind_t;

typedef struct {
  uint32_t code;
  uint32_t unicode;
} ink_charset_mapping_t;

/**
 * The codes `(row << 8) | b` for `b` in `first..first + count - 1` map to
 * `mapping_values[offset + b - first]`: 0 is no mapping (but for the code 0),
 * and 0xFFFF is in `mapping_exceptions`.
 */
typedef struct {
  uint32_t row;
  uint16_t first;
  uint16_t count;
  uint32_t offset;
} ink_charset_mapping_row_t;

typedef enum {
  INK_CHARSET_LINEAR_NONE = 0,
  /** By the pointer of the WHATWG Encoding Standard. */
  INK_CHARSET_LINEAR_GB18030_FOUR_BYTE = 1,
  /** `folds`, `unfolds` and `constant_start` have only the codes out of the ranges, which follow Unicode. */
  INK_CHARSET_LINEAR_UNICODE = 2,
} ink_charset_linear_form_t;

typedef struct {
  uint32_t first;
  uint32_t last;
  uint32_t unicode;
} ink_charset_linear_range_t;

/** For codes without a Unicode mapping: sorted, the POSIX ones included. */
typedef struct {
  size_t char_prop_count;
  const uint16_t* char_props;
} ink_charset_direct_props_t;

/** `set` indexes `direct_props_sets`. */
typedef struct {
  uint32_t code;
  uint32_t set;
} ink_charset_direct_props_code_t;

typedef struct {
  nk_char_prop_t char_prop;
  nk_code_ranges_t ranges;
} ink_charset_prop_t;

#define INK_CHARSET_FOLD_FULL_ONLY (1U << 0)

typedef struct {
  uint32_t code;
  uint8_t flags;
  uint8_t len;
  uint32_t to[NK_MAX_FOLD_LEN];
} ink_charset_fold_t;

/** Sorted by `to` (lexicographically, shorter first), then by `code`. */
typedef struct {
  uint32_t to[NK_MAX_FOLD_LEN];
  uint8_t flags;
  uint8_t len;
  uint32_t code;
} ink_charset_unfold_t;

typedef enum {
  INK_CHARSET_CASE_MAP_OPTION_NONE = 0,
  INK_CHARSET_CASE_MAP_OPTION_ASCII = 1,
  INK_CHARSET_CASE_MAP_OPTION_TURKIC = 2,
} ink_charset_case_map_option_t;

/**
 * Sorted by `code`, `op` and `option`, only for the codes that change;
 * `NK_CASE_MAP_CAPITALIZE` is the titlecase.
 */
typedef struct {
  uint32_t code;
  uint8_t op;
  uint8_t option;
  uint8_t len;
  uint32_t to[NK_MAX_CASE_MAP_LEN];
} ink_charset_case_map_t;

/** Apart from the charset so that a host without the case mapping of strings does not link it. */
struct ink_case_map_table {
  uint32_t format_version;
  size_t count;
  const ink_charset_case_map_t* entries;
  /** For single-byte codes: the first byte, and the second (or 0) in the high byte; NULL otherwise. */
  const uint16_t (*bytes)[3][256];
};

/**
 * A code begins a Ruby constant name if uppercase, or if neither uppercase nor
 * lowercase but changed by the full case folding. The codes above 0xFF are
 * sorted ranges `[from, to]`.
 */
typedef struct ink_constant_start_set {
  uint64_t bytes[4];
  size_t range_count;
  const uint32_t* ranges;
} ink_constant_start_set_t;

/** All the properties of strings but `NK_MAX_STRING_PROP`, their union. */
#define INK_STRING_PROP_PART_COUNT (NK_MAX_STRING_PROP - NK_MIN_STRING_PROP)

/**
 * The part `p` is `data[starts[p]..starts[p + 1])`, each string as its length
 * and its codes, sorted (a prefix first) without duplicates.
 */
typedef struct {
  uint32_t starts[INK_STRING_PROP_PART_COUNT + 1];
  uint32_t counts[INK_STRING_PROP_PART_COUNT];
  const uint32_t* data;
} ink_string_props_t;

struct ink_charset {
  uint32_t format_version;
  ink_charset_kind_t kind;
  bool unicode_codes;
  nk_scheme_t scheme;

  // INK_CHARSET_KIND_UNICODE:

  /** The codes above are Cn, and a case folding or mapping to one falls back as in a mapped charset. */
  uint32_t max_code;

  // INK_CHARSET_KIND_TABLE:

  size_t prop_count;
  const ink_charset_prop_t* props;
  /** Sorted by `code`. */
  size_t fold_count;
  const ink_charset_fold_t* folds;
  size_t unfold_count;
  const ink_charset_unfold_t* unfolds;
  /** NULL for the Unicode charsets. */
  const ink_constant_start_set_t* constant_start;
  /** For a charset of single-byte codes, or whose codes above 0xFF all have `wide_ctypes`; NULL otherwise. */
  const uint16_t* byte_ctypes;
  /** Word, graph and print for the CJK compat charsets, as Onigmo decides them by the length of the code. */
  uint16_t wide_ctypes;
  uint32_t wide_first;
  uint32_t wide_last;

  // INK_CHARSET_KIND_MAPPED (and `folds` and `unfolds` above):

  const ink_case_map_table_t* sequence_case_maps;

  /** Sorted by `row`. */
  size_t mapping_row_count;
  const ink_charset_mapping_row_t* mapping_rows;
  const uint16_t* mapping_values;
  /** Sorted by the code. */
  size_t mapping_exception_count;
  const ink_charset_mapping_t* mapping_exceptions;
  /**
   * The characters that a case mapping or the normalization can give, sorted
   * by the Unicode character, with an entry per slot for a character of
   * several codes (the first is its code in encoding).
   */
  size_t reverse_mapping_count;
  const ink_charset_mapping_t* reverse_mappings;
  bool ascii_identity;
  /** Sorted; the mapping table has their base character for the properties. */
  size_t sequence_count;
  const uint32_t* sequence_codes;
  /** Ended by 0 when shorter, without the transcoding hints of Apple's tables (U+F860..U+F87F). */
  const uint32_t (*sequence_chars)[INK_CHARSET_SEQUENCE_MAX_CHARS];
  /**
   * `linear_ranges` are sorted by both `first` and `unicode`. A code of the
   * area out of the ranges and the rows has no mapping unless it is in
   * `linear_exceptions`.
   */
  ink_charset_linear_form_t linear_form;
  size_t linear_range_count;
  const ink_charset_linear_range_t* linear_ranges;
  /** `{index, unicode}`, sorted. */
  size_t linear_exception_count;
  const ink_charset_mapping_t* linear_exceptions;
  /** Ranges `[from, to]`. */
  size_t valid_count;
  const uint32_t* valid;
  /** Co; the other valid codes without a mapping are Cn. */
  size_t private_use_count;
  const uint32_t* private_use;
  /** Sorted by `code`; looked up only for the codes without a mapping. */
  size_t direct_props_code_count;
  const ink_charset_direct_props_code_t* direct_props_codes;
  const ink_charset_direct_props_t* direct_props_sets;
  /** `{first, last, slot}` sorted by `first`; the codes out of them are one more slot. */
  size_t slot_range_count;
  const uint32_t* slot_ranges;
  /** NULL for the Unicode charset and those of `ink_charset_builds_string_props`. */
  const ink_string_props_t* string_props;
};

/** The char_props from `NK_CHAR_PROP_NEWLINE` to `NK_CHAR_PROP_PUNCT` have the tables of bits. */
#define INK_CTYPE_CHAR_PROP_COUNT 16

// ============================================================================
//
// Charsets defined by Naraku
//
// ============================================================================

/*
 * A host that builds some encodings into another shared library than the
 * common sources defines NARAKU_SHARED_DATA to make the data visible between
 * the libraries.
 */
#if !defined(NARAKU_SHARED_DATA)
#define NARAKU_SHARED_DATA extern
#endif

/*
 * With MSVC, the address of data imported from a DLL is not a constant, so the
 * pointers to the common data are NULL until the library of the encoding calls
 * `INK_ENCODING_NAME_INIT()` when it is loaded.
 */
#if defined(NARAKU_SHARED_DATA_IMPORTED)
#define INK_ADDRESS_UNLESS_IMPORTED(address) NULL
#else
#define INK_ADDRESS_UNLESS_IMPORTED(address) (address)
#endif

NARAKU_SHARED_DATA const ink_charset_t ink_charset_unicode;
NARAKU_SHARED_DATA const ink_charset_t ink_charset_unicode_ascii;

#define INK_CHARSET_UNICODE_IS_LIMITED(cs) ((cs)->max_code < 0x10FFFF)

#include <naraku/internal/charsets.h>

// ============================================================================
//
// Operations per kind
//
// ============================================================================

bool ink_code_ranges_contain(const nk_code_ranges_t* ranges, uint32_t code);

bool ink_name_to_ascii(nk_scheme_t scheme, const uint8_t* name, size_t n, uint8_t* out, size_t cap, size_t* out_len);

nk_prop_kind_t ink_charset_unicode_prop_kind(nk_char_prop_t char_prop);
nk_error_t ink_charset_unicode_prop_ranges(nk_char_prop_t char_prop, nk_code_ranges_t* out_ranges);
size_t ink_charset_unicode_fold(nk_case_fold_t case_fold, uint32_t code, uint32_t* out_codes);
size_t ink_charset_unicode_unfold(
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
);
/** For the conditions of the case mapping (the Unicode Standard, 3.13, Table 3-17). */
enum {
  INK_CASE_CONTEXT_CASED = 1U << 0,
  INK_CASE_CONTEXT_CASE_IGNORABLE = 1U << 1,
  INK_CASE_CONTEXT_SOFT_DOTTED = 1U << 2,
  INK_CASE_CONTEXT_CCC_ZERO = 1U << 3,
  INK_CASE_CONTEXT_CCC_ABOVE = 1U << 4,
  INK_CASE_INFO_UNFOLD2_HEAD = 1U << 5,
  INK_CASE_INFO_UNFOLD3_HEAD = 1U << 6,
  INK_CASE_INFO_CONDITIONAL = 1U << 7,
};
uint8_t ink_charset_unicode_case_context_classes(uint32_t code);

/**
 * `item` is 0 for none, a fold item i as i + 1, or a case map item j as
 * `INK_UNICODE_CASE_INFO_CASE_MAP_ITEM | (j + 1)`; `simple` indexes
 * `INK_UNICODE_CASE_SIMPLE_DELTAS` (0 for none).
 */
struct ink_unicode_case_info {
  uint16_t item;
  uint8_t classes;
  uint8_t simple;
};
#define INK_UNICODE_CASE_INFO_CASE_MAP_ITEM 0x8000
extern const struct ink_unicode_case_info INK_UNICODE_CASE_INFOS[];

/** Indexed by 1..127 for a lowercase code, and `INK_UNICODE_CASE_SIMPLE_TO_LOWER` | 1..127 for an uppercase one. */
extern const int32_t INK_UNICODE_CASE_SIMPLE_DELTAS[256];
#define INK_UNICODE_CASE_SIMPLE_TO_LOWER 0x80

/**
 * `ink_charset_unicode_case_map` for `info->simple != 0`, but neither
 * `NK_CASE_MAP_CAPITALIZE` nor `NK_CASE_MAP_LOCALE_ASCII`.
 */
static inline uint32_t
ink_unicode_case_simple_map(const struct ink_unicode_case_info* info, nk_case_map_op_t op, uint32_t code) {
  bool to_lower = (info->simple & INK_UNICODE_CASE_SIMPLE_TO_LOWER) != 0;
  bool maps = op == NK_CASE_MAP_SWAPCASE ||
              (to_lower ? op == NK_CASE_MAP_DOWNCASE || op == NK_CASE_MAP_FOLD : op == NK_CASE_MAP_UPCASE);
  return maps ? (uint32_t)((int32_t)code + INK_UNICODE_CASE_SIMPLE_DELTAS[info->simple]) : code;
}

/** The conditions of SpecialCasing.txt. */
enum {
  INK_CASE_CONDITION_NONE = 0,
  INK_CASE_CONDITION_FINAL_SIGMA = 1,
  INK_CASE_CONDITION_AFTER_SOFT_DOTTED = 2,
  INK_CASE_CONDITION_MORE_ABOVE = 3,
  INK_CASE_CONDITION_BEFORE_DOT = 4,
  INK_CASE_CONDITION_NOT_BEFORE_DOT = 5,
  INK_CASE_CONDITION_AFTER_I = 6,
};
#define INK_CASE_CONDITION_BIT(condition) (1U << (condition))
/** The conditions that hold for a code alone in the text. */
#define INK_CASE_CONDITIONS_ISOLATED \
  (INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_NONE) | INK_CASE_CONDITION_BIT(INK_CASE_CONDITION_NOT_BEFORE_DOT))

uint32_t ink_charset_unicode_case_conditions(nk_case_map_op_t op, nk_case_map_locale_t locale, uint32_t code);

// Below this, making the cache of the case mapping ready does not pay.
#define INK_CASE_MAP_CACHE_MIN_BYTES 64

/** UnicodeData.txt, or the simple case folding for `NK_CASE_MAP_FOLD`: always one code. */
size_t ink_charset_unicode_case_map_simple(nk_case_map_op_t op, uint32_t code, uint32_t* out_codes);

/** `char_prop` is less than `INK_CTYPE_CHAR_PROP_COUNT`. */
bool ink_charset_unicode_has_ctype(uint32_t code, nk_char_prop_t char_prop);

/** `satisfied` is the set of the conditions that hold at the code. May return 0. */
size_t ink_charset_unicode_case_map(
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t satisfied,
  uint32_t* out_codes
);
size_t ink_charset_unicode_case_map_info(
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  const struct ink_unicode_case_info* info,
  uint32_t conditions,
  uint32_t satisfied,
  uint32_t* out_codes
);
/** `folded` is not `code` itself. A value other than `NK_SUCCESS` stops the visits and is returned. */
typedef nk_error_t (*ink_fold_visit_t)(uint32_t code, const uint32_t* folded, size_t folded_len, void* user_data);

nk_error_t ink_charset_unicode_each_fold(nk_case_fold_t case_fold, ink_fold_visit_t callback, void* user_data);

#define INK_CHARSET_UNMAPPED UINT32_MAX
uint32_t ink_charset_mapped_to_unicode(const ink_charset_t* cs, uint32_t code);
/** `INK_CHARSET_UNMAPPED` also for a code mapped to a sequence. */
uint32_t ink_charset_mapped_case_unicode(const ink_charset_t* cs, uint32_t code);
const uint32_t* ink_charset_mapped_sequence_chars(const ink_charset_t* cs, uint32_t code);
/** `INK_CHARSET_UNMAPPED` if `code` is not in the area. */
uint32_t ink_charset_linear_index(ink_charset_linear_form_t form, uint32_t code);
/** The code of `u` in the slot of `original` if any, or else its code in encoding. */
uint32_t ink_charset_mapped_from_unicode_near(const ink_charset_t* cs, uint32_t u, uint32_t original);
/**
 * Of the codes mapped to `u`, the one that encoding gives: a code out of every
 * slot first, then the slots in their order, and the smallest in a slot.
 */
uint32_t ink_charset_mapped_from_unicode(const ink_charset_t* cs, uint32_t u);
bool ink_charset_unicode_starts_constant_by_rule(uint32_t code);
bool ink_unicode_is_upper_or_titlecase(uint32_t code, uint32_t unicode_version);

/** Without the locales, as the tables of the mapped charsets. */
static inline nk_case_fold_t ink_charset_unicode_form_case_fold(nk_case_fold_t case_fold) {
  case_fold.locale = NK_CASE_FOLD_LOCALE_NONE;
  return case_fold;
}

/** The other codes fold as Unicode. */
static inline bool ink_charset_unicode_form_may_fold(const ink_charset_t* cs, uint32_t code) {
  return cs->fold_count > 0 && code >= cs->folds[0].code && code <= cs->folds[cs->fold_count - 1].code;
}

/** The prefixes of the unfolding are in the same order as `ink_charset_table_unfold`. */
size_t
ink_charset_unicode_form_fold(const ink_charset_t* cs, nk_case_fold_t case_fold, uint32_t code, uint32_t* out_codes);
size_t ink_charset_unicode_form_unfold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
);
nk_error_t ink_charset_unicode_form_each_fold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  ink_fold_visit_t callback,
  void* user_data
);
bool ink_charset_unicode_form_starts_constant(const ink_charset_t* cs, uint32_t code);

/** Built at run time, as the strings combine every code of their characters, too many to list. */
static inline bool ink_charset_builds_string_props(const ink_charset_t* cs) {
  return cs->kind == INK_CHARSET_KIND_MAPPED && cs->linear_form == INK_CHARSET_LINEAR_UNICODE;
}
/** `*out_data` is freed with `NARAKU_XFREE_SIZED`; nothing is left allocated on failure. */
nk_error_t
ink_string_props_build(const ink_charset_t* cs, ink_string_props_t* out_props, uint32_t** out_data, size_t* out_cap);
/** `out_props->data` is valid until the cache is freed. */
nk_error_t ink_encoding_cache_string_props(
  nk_encoding_cache_t* cache,
  const ink_charset_t* cs,
  nk_scheme_t scheme,
  ink_string_props_t* out_props
);

nk_prop_kind_t ink_charset_mapped_prop_kind(nk_char_prop_t char_prop);
bool ink_charset_mapped_has(const ink_charset_t* cs, uint32_t code, nk_char_prop_t char_prop);
/** `*out_ranges` is newly allocated, freed with `NARAKU_XFREE_SIZED`. */
nk_error_t ink_charset_mapped_prop_ranges(
  const ink_charset_t* cs,
  nk_char_prop_t char_prop,
  nk_code_range_t** out_ranges,
  size_t* out_len,
  size_t* out_cap
);
bool ink_charset_unicode_limited_has(
  const ink_charset_t* cs,
  nk_scheme_t scheme,
  uint32_t code,
  nk_char_prop_t char_prop
);
/** As `ink_charset_mapped_prop_ranges`. */
nk_error_t ink_charset_unicode_limited_prop_ranges(
  const ink_charset_t* cs,
  nk_scheme_t scheme,
  nk_char_prop_t char_prop,
  nk_code_range_t** out_ranges,
  size_t* out_len,
  size_t* out_cap
);

const ink_charset_prop_t* ink_charset_table_find_prop(const ink_charset_t* cs, nk_char_prop_t char_prop);
size_t ink_charset_table_fold(const ink_charset_t* cs, nk_case_fold_t case_fold, uint32_t code, uint32_t* out_codes);
size_t ink_charset_table_unfold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes,
  size_t cap,
  bool exact
);
/** `table` NULL: no mapping. */
size_t ink_charset_table_case_map(
  const ink_case_map_table_t* table,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t* out_codes
);
bool ink_constant_start_set_contains(const ink_constant_start_set_t* set, uint32_t code);

nk_error_t ink_charset_table_each_fold(
  const ink_charset_t* cs,
  nk_case_fold_t case_fold,
  ink_fold_visit_t callback,
  void* user_data
);

#define INK_NORMALIZE_WITHOUT_QUICK_CHECK (1U << 0)
#define INK_NORMALIZE_STREAM_PIECES (1U << 1)

/** With `dst` NULL, only tells whether the text changes. */
nk_normalize_t ink_encoding_normalize_for_test(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  unsigned options,
  const uint8_t* src,
  size_t n,
  uint8_t* dst,
  size_t cap
);

#endif  // NARAKU_INTERNAL_CHARSET_H
