/**
 * @file naraku/encoding.h
 * @group encodings
 *
 * The charset and encoding API. An encoding is a scheme and two charsets: the
 * compat charset, which reproduces the current Ruby, and the consistent
 * charset (under `(*unicode_consistent)`), derived from Unicode.
 */

#ifndef NARAKU_ENCODING_H
#define NARAKU_ENCODING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <naraku/case_fold.h>
#include <naraku/common.h>
#include <naraku/error.h>
#include <naraku/scheme.h>

#include <naraku/prop_names.h>
#include <naraku/unfold_limit.h>
#include <naraku/unicode_versions.h>

#ifdef __cplusplus
extern "C" {
#endif

/** A charset (opaque). */
struct ink_charset;

/** The case mapping of strings of a compat charset (opaque). */
struct ink_case_map_table;

/**
 * An encoding: a scheme and its two charsets. No field is `NULL`, except
 * `case_map_table`.
 * @kikyo opaque
 */
typedef struct nk_encoding {
  nk_scheme_t scheme;
  const struct ink_charset* compat_charset;
  /**
   * The same as `compat_charset` for Unicode encodings but the UTF-8 of the
   * Japanese mobile carriers; for the others, it maps the codes to Unicode.
   */
  const struct ink_charset* consistent_charset;
  /** For a non-Unicode encoding whose compat charset follows Onigmo; `NULL` for the others. */
  const struct ink_case_map_table* case_map_table;
} nk_encoding_t;

/** Which of the two charsets of an encoding to use. */
typedef enum {
  NK_CHARSET_COMPAT = 0,
  NK_CHARSET_CONSISTENT = 1,
} nk_charset_mode_t;

// ============================================================================
//
// Encodings defined by Naraku
//
// ============================================================================

NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ascii_8bit;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_us_ascii;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf_8;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_1;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_shift_jis;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_euc_jp;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_31j;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_sjis_docomo;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_sjis_kddi;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_sjis_softbank;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_cp51932;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_eucjp_ms;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_euc_jis_2004;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_shift_jis_2004;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf_16le;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf_16be;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf_32le;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf_32be;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_cesu_8;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_wtf_8;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_wtf_16le;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_wtf_16be;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf8_mac;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf8_docomo;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf8_kddi;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_utf8_softbank;

// ---- Korean
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_euc_kr;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_cp949;

// ---- Simplified Chinese
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_gb2312;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_gb12345;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_gbk;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_gb18030;

// ---- Traditional Chinese
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_big5;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_cp950;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_big5_hkscs;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_cp951;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_big5_uao;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_euc_tw;

// ---- Special
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_mac_japanese;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_emacs_mule;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_stateless_iso_2022_jp;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_stateless_iso_2022_jp_kddi;

// ---- Single-byte
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_2;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_3;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_4;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_5;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_6;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_7;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_8;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_9;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_10;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_11;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_13;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_14;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_15;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_iso_8859_16;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1250;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1251;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1252;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1253;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1254;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1255;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1256;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_1257;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_windows_1258;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_windows_874;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_koi8_r;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_koi8_u;
NARAKU_EXPORTED_DATA const nk_encoding_t nk_encoding_tis_620;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm437;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm720;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm737;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm775;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_cp850;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm852;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_cp852;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm855;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_cp855;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm857;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm860;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm861;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm862;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm863;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm864;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm865;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm866;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_ibm869;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_cent_euro;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_croatian;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_cyrillic;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_greek;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_iceland;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_roman;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_romania;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_thai;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_turkish;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_mac_ukraine;
NARAKU_EXPORTED_DATA NARAKU_CONST_UNLESS_IMPORTED nk_encoding_t nk_encoding_gb1988;

// ============================================================================
//
// Character properties
//
// ============================================================================

/**
 * A property of characters, one namespace for all charsets; 0..14 are in the
 * order of Onigmo's `ONIGENC_CTYPE_*`. A number out of
 * `NK_MIN_CHAR_PROP..NK_MAX_CHAR_PROP` is a property that no charset has.
 * @group unicode.props
 */
typedef uint32_t nk_char_prop_t;

/**
 * A property of strings (`RGI_Emoji` and its parts); the numbers are above
 * every property of characters.
 * @group unicode.props
 */
typedef uint32_t nk_string_prop_t;

/**
 * Whether a `\p{...}` name is of a property of characters or of strings.
 * @group unicode.props
 */
typedef enum {
  NK_PROP_NAME_CHAR = 0,
  NK_PROP_NAME_STRING = 1,
} nk_prop_name_kind_t;

/**
 * The property of a `\p{...}` name; the field of the other kind is 0.
 * @group unicode.props
 */
typedef struct {
  nk_prop_name_kind_t kind;
  nk_char_prop_t char_prop;
  nk_string_prop_t string_prop;
} nk_prop_name_t;

/**
 * Resolves a `\p{...}` name in ASCII to a property of characters or of strings.
 * Names match loosely as UAX44-LM3, but an initial "is" is not ignored.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_prop_name_lookup(const uint8_t* name, size_t n, nk_prop_name_t* out_prop);

/**
 * Resolves a `\p{...}` name written in `enc` as `nk_prop_name_lookup` does, but
 * returns `NK_ERR_UNSUPPORTED_CHAR_PROPERTY` for a property that a pattern
 * cannot name with the charset of mode `m`.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_prop_name_lookup(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* name,
  size_t n,
  nk_prop_name_t* out_prop
);

/**
 * How a charset has a property.
 * @group unicode.props
 */
typedef enum {
  NK_PROP_UNSUPPORTED = 0,
  NK_PROP_STATIC = 1,
  /** Derived from the table from codes to Unicode, and given only with a cache. */
  NK_PROP_DERIVED = 2,
} nk_prop_kind_t;

/**
 * Returns how the charset of mode `m` has `char_prop`. A property may be there
 * only for internal use: `nk_encoding_prop_name_lookup` decides which `\p{...}`
 * may name.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_prop_kind_t nk_encoding_prop_kind(const nk_encoding_t* enc, nk_charset_mode_t m, nk_char_prop_t char_prop);

/**
 * Returns whether `code` has `char_prop` in the charset of mode `m`; `false`
 * when the charset does not have the property.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
bool nk_encoding_has(const nk_encoding_t* enc, nk_charset_mode_t m, uint32_t code, nk_char_prop_t char_prop);

/**
 * Returns whether the character `code` begins a constant name of Ruby with the
 * charset of mode `m`, as Ruby's `rb_sym_constant_char_p`.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
bool nk_encoding_starts_constant(const nk_encoding_t* enc, nk_charset_mode_t m, uint32_t code);

/**
 * An inclusive range of codes, `first..last`.
 * @group unicode.props
 */
typedef struct {
  uint32_t first;
  uint32_t last;
} nk_code_range_t;

/**
 * Ranges of codes, sorted, neither overlapping nor adjacent.
 * @group unicode.props
 */
typedef struct {
  size_t len;
  const nk_code_range_t* ranges;
  /** The number of the ranges allocated for the caller, 0 when the caller does not own them. */
  size_t cap;
} nk_code_ranges_t;

/**
 * Frees the ranges if the caller owns them.
 * @kikyo skip: cleanup after copying
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
void nk_code_ranges_free(nk_code_ranges_t* ranges);

/**
 * The cache of an encoding's data built on demand. A cache may be shared by all
 * the encodings and modes.
 * @kikyo free: nk_encoding_cache_free
 */
typedef struct nk_encoding_cache nk_encoding_cache_t;

/**
 * Creates an empty cache, or returns NULL if the allocation fails.
 * @kikyo owned: return
 */
NARAKU_EXPORTED_FUNCTION
nk_encoding_cache_t* nk_encoding_cache_new(void);

/** Frees a cache; the data given from it become invalid. */
NARAKU_EXPORTED_FUNCTION
void nk_encoding_cache_free(nk_encoding_cache_t* cache);

/**
 * Writes the ranges of `char_prop` to `out_ranges`: those of a `NK_PROP_STATIC`
 * property are static data and may contain codes that are not valid characters
 * of the scheme; those of a `NK_PROP_DERIVED` property are derived into `cache`,
 * or allocated for the caller if `cache` is NULL, and contain only valid codes,
 * except that a range of the four-byte codes of GB18030 may cover invalid codes.
 * @kikyo cleanup: out_ranges, nk_code_ranges_free
 * @kikyo nullable: cache
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_prop_ranges(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_char_prop_t char_prop,
  nk_encoding_cache_t* cache,
  nk_code_ranges_t* out_ranges
);

// ============================================================================
//
// Properties of strings
//
// ============================================================================

/**
 * `count` strings of codes in the `size` elements of `data`, each its length
 * (at least 1) and then its codes. `data` is not NULL, also for no strings.
 * @group unicode.props
 */
typedef struct {
  size_t count;
  size_t size;
  const uint32_t* data;
  /** The number of the elements allocated for the caller, 0 when the caller does not own them. */
  size_t cap;
} nk_strings_t;

/**
 * Frees the strings if the caller owns them.
 * @kikyo skip: cleanup after copying
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
void nk_strings_free(nk_strings_t* strings);

/**
 * Returns how the charset of mode `m` has the property of strings
 * `string_prop`: `NK_PROP_DERIVED` in the consistent mode of the UTF-8 of the
 * Japanese mobile carriers, and `NK_PROP_UNSUPPORTED` in the compat mode of an
 * encoding that is not of Unicode codes.
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_prop_kind_t
nk_encoding_string_prop_kind(const nk_encoding_t* enc, nk_charset_mode_t m, nk_string_prop_t string_prop);

/**
 * Writes the strings of `string_prop` in the codes of the charset of mode `m`
 * to `out_strings`: static data for a `NK_PROP_STATIC` property, built into
 * `cache`, or allocated for the caller if `cache` is NULL, for a
 * `NK_PROP_DERIVED` one. They are without duplicates, in the order of the parts
 * of `NK_STRING_PROP_RGI_EMOJI`, each part sorted by the codes.
 * @kikyo cleanup: out_strings, nk_strings_free
 * @kikyo nullable: cache
 * @group unicode.props
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_string_prop_strings(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_string_prop_t string_prop,
  nk_encoding_cache_t* cache,
  nk_strings_t* out_strings
);

// ============================================================================
//
// Names of characters
//
// ============================================================================

/**
 * Whether a `\N{...}` name is of a character or of a named character sequence.
 * @group unicode.names
 */
typedef enum {
  NK_CHAR_NAME_CHAR = 0,
  NK_CHAR_NAME_SEQUENCE = 1,
} nk_char_name_kind_t;

/**
 * The maximum length of `codes` of `nk_char_name_t`.
 * @group unicode.names
 */
#define NK_CHAR_NAME_MAX_CODES 4

/**
 * The codes of the character or the named character sequence of a `\N{...}` name.
 * @group unicode.names
 */
typedef struct {
  nk_char_name_kind_t kind;
  uint32_t codes[NK_CHAR_NAME_MAX_CODES];
  size_t codes_len;
} nk_char_name_t;

/**
 * Looks up a character or a named character sequence by its name in ASCII (as
 * in `\N{...}`, matched by UAX44-LM2) and writes its Unicode code points to
 * `out_char_name`.
 * @group unicode.names
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_char_name_lookup(const uint8_t* name, size_t n, nk_char_name_t* out_char_name);

/**
 * Looks up a name written in `enc` as `nk_char_name_lookup` does, and writes
 * the codes in the charset of mode `m`. An encoding not of Unicode codes
 * returns `NK_ERR_UNSUPPORTED_ENCODING` in the compat mode.
 * @group unicode.names
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_char_name_lookup(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* name,
  size_t n,
  nk_char_name_t* out_char_name
);

// ============================================================================
//
// Case folding
//
// ============================================================================

/**
 * The maximum number of codes a code folds to.
 * @group case.fold
 */
#define NK_MAX_FOLD_LEN 3

/**
 * Writes the case folding of `code` to `out_codes` (`NK_MAX_FOLD_LEN` codes)
 * and returns their number, or 0 for an invalid `case_fold`. A folding to
 * several codes is used only when all of them are in the charset.
 * @kikyo fixed: out_codes, NK_MAX_FOLD_LEN
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_fold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  uint32_t code,
  uint32_t* out_codes
);

/**
 * Writes the codes, other than `codes[0]`, that fold to the folded codes
 * `codes[0..len)` to `out_codes` (`NK_MAX_UNFOLD_LEN` codes), and returns
 * their number, or 0 for an invalid `case_fold` or `len` out of
 * 1..`NK_MAX_FOLD_LEN`.
 * @kikyo fixed: out_codes, NK_MAX_UNFOLD_LEN
 * @kikyo buffer: codes, NK_MAX_FOLD_LEN
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_unfold(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  uint32_t* out_codes
);

/**
 * A code that folds to the first `folded_len` codes of the sequence given to
 * `nk_encoding_unfold_prefixes`.
 * @group case.fold
 */
typedef struct {
  size_t folded_len;
  uint32_t code;
} nk_unfold_prefix_t;

/**
 * Writes the codes, other than `codes[0]`, that fold to a prefix of the folded
 * codes `codes[0..len)` to `out_prefixes` (`NK_MAX_UNFOLD_PREFIXES`
 * prefixes), and returns their number, or 0 for an invalid `case_fold` or `len`
 * out of 1..`NK_MAX_FOLD_LEN`.
 * @kikyo fixed: out_prefixes, NK_MAX_UNFOLD_PREFIXES
 * @kikyo buffer: codes, NK_MAX_FOLD_LEN
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_unfold_prefixes(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  const uint32_t* codes,
  size_t len,
  nk_unfold_prefix_t* out_prefixes
);

/**
 * The classes of case folding in the `len` elements of `elements`, each a
 * folded sequence and the sorted other codes that fold to it, each its length
 * and then its codes. `elements` is not NULL, also for no class.
 * @group case.fold
 */
typedef struct {
  size_t len;
  const uint32_t* elements;
  /** The number of the elements allocated for the caller, 0 when the caller does not own them. */
  size_t cap;
} nk_fold_classes_t;

/**
 * Frees the classes if the caller owns them.
 * @kikyo skip: cleanup after copying
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
void nk_fold_classes_free(nk_fold_classes_t* classes);

/**
 * Builds the classes of case folding into `cache`, or allocates them for the
 * caller if `cache` is NULL, and writes them to `out_classes`.
 * @kikyo cleanup: out_classes, nk_fold_classes_free
 * @kikyo nullable: cache
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_fold_classes(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  nk_fold_classes_t* out_classes
);

/**
 * Writes to `out_folded` whether some other code folds to a sequence
 * containing `code`, by the classes built into `cache`, or without a cache if
 * `cache` is NULL.
 * @kikyo nullable: cache
 * @group case.fold
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_folded_from_others(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_fold_t case_fold,
  nk_encoding_cache_t* cache,
  uint32_t code,
  bool* out_folded
);

// ============================================================================
//
// Case mapping (String#upcase and so on)
//
// ============================================================================

/**
 * Operations of case mapping, as Ruby's `String` methods.
 * @group case.map
 */
typedef enum {
  NK_CASE_MAP_UPCASE = 0,
  NK_CASE_MAP_DOWNCASE = 1,
  /** A first character of Georgian Mtavruli is downcased to Mkhedruli, as Ruby does. */
  NK_CASE_MAP_CAPITALIZE = 2,
  /** A titlecase character swaps the case of each of its letters, as Ruby does. */
  NK_CASE_MAP_SWAPCASE = 3,
  /** `String#downcase(:fold)`. */
  NK_CASE_MAP_FOLD = 4,
} nk_case_map_op_t;

/**
 * The locale of case mapping. The values are those of `nk_case_fold_locale_t`.
 * @group case.map
 */
typedef enum {
  NK_CASE_MAP_LOCALE_NONE = 0,
  NK_CASE_MAP_LOCALE_TURKIC = 1,
  /** `NK_CASE_MAP_FOLD` is the default case folding with it. */
  NK_CASE_MAP_LOCALE_LITHUANIAN = 2,
  /** Only ASCII characters are changed. */
  NK_CASE_MAP_LOCALE_ASCII = 3,
} nk_case_map_locale_t;

/**
 * The maximum number of codes one code maps to.
 * @group case.map
 */
#define NK_MAX_CASE_MAP_LEN 3

/**
 * The result of `nk_encoding_case_map`.
 * @group case.map
 */
typedef struct {
  size_t read;
  size_t written;
  /**
   * `NK_ERR_INVALID_BYTE_SEQUENCE` for an invalid or incomplete character at
   * `read`. US-ASCII in the compat mode keeps a byte from 0x80 as it is, as Ruby does.
   */
  nk_error_t error;
  /** The next character does not fit: not an error; grow the output and call again. */
  bool no_room;
  bool modified;
} nk_case_map_t;

/**
 * The state of a case mapping that continues over calls of
 * `nk_encoding_case_map`. Start with `NK_CASE_MAP_STATE_INIT`.
 * @group case.map
 */
typedef struct {
  uint32_t bits;
} nk_case_map_state_t;

/** @group case.map */
#define NK_CASE_MAP_STATE_INIT {0}

/**
 * Maps the case of `src[0..n)` into `out_bytes[0..cap)` with the charset of mode
 * `m`, writing whole characters only; call it again with the rest of the input
 * and the same `state` (or NULL for a text mapped in one call) to continue.
 * `src` must extend to the end of the text, as the conditions of
 * SpecialCasing.txt look at the characters after.
 * @kikyo inout: state
 * @kikyo nullable: state
 * @group case.map
 */
NARAKU_EXPORTED_FUNCTION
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
);

/**
 * Returns an upper bound of the number of the bytes `nk_encoding_case_map`
 * writes for `n` bytes of input.
 * @group case.map
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_case_map_bound(const nk_encoding_t* enc, nk_case_map_op_t op, size_t n);

/**
 * Maps the case of one code, as a text of the code alone, to `out_codes`
 * (`NK_MAX_CASE_MAP_LEN` codes) and returns their number, or 0 for an invalid
 * locale.
 * @kikyo fixed: out_codes, NK_MAX_CASE_MAP_LEN
 * @group case.map
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_case_map_code(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_case_map_op_t op,
  nk_case_map_locale_t locale,
  uint32_t code,
  uint32_t* out_codes
);

// ============================================================================
//
// Unicode normalization (String#unicode_normalize and so on)
//
// ============================================================================

/**
 * The normalization forms of Unicode (UAX #15).
 * @group normalize
 */
typedef enum {
  NK_NORMALIZATION_NFC = 0,
  NK_NORMALIZATION_NFD = 1,
  NK_NORMALIZATION_NFKC = 2,
  NK_NORMALIZATION_NFKD = 3,
} nk_normalization_form_t;

/**
 * The result of `nk_encoding_normalize`.
 * @group normalize
 */
typedef struct {
  size_t read;
  size_t written;
  /**
   * `NK_ERR_INVALID_BYTE_SEQUENCE` for an invalid or incomplete character at
   * `read`; with the other errors, nothing is read.
   */
  nk_error_t error;
  /** The next piece does not fit: not an error; grow the output and call again. */
  bool no_room;
  bool modified;
} nk_normalize_t;

/**
 * Normalizes `src[0..n)` to `form` into `out_bytes[0..cap)`, writing whole pieces
 * only; call it again with the rest of the input to continue. `src` must extend
 * to the end of the text. The encodings not of Unicode codes but US-ASCII and
 * GB18030 normalize only in the consistent mode, through Unicode. Nothing is
 * allocated: a piece longer than a buffer on the stack is read again from `src`.
 * @group normalize
 */
NARAKU_EXPORTED_FUNCTION
nk_normalize_t nk_encoding_normalize(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  uint8_t* out_bytes,
  size_t cap
);

/**
 * Returns an upper bound of the number of the bytes `nk_encoding_normalize`
 * writes for `n` bytes of input, or `SIZE_MAX` when it does not fit.
 * @group normalize
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_normalize_bound(const nk_encoding_t* enc, nk_normalization_form_t form, size_t n);

/**
 * Sets `*out_normalized` to whether `src[0..n)` is in `form`, or returns an
 * error of `nk_encoding_normalize`, also for an invalid character after a
 * piece that is not normalized.
 * @group normalize
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_is_normalized(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  bool* out_normalized
);

/**
 * Sets `*out_span` to the length of the text before the first piece of
 * `src[0..n)` that the normalization to `form` changes, or to `n`. Unlike
 * `nk_encoding_is_normalized`, an invalid character after that piece is not an
 * error.
 * @group normalize
 */
NARAKU_EXPORTED_FUNCTION
nk_error_t nk_encoding_normalized_span(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_normalization_form_t form,
  const uint8_t* src,
  size_t n,
  size_t* out_span
);

// ============================================================================
//
// Grapheme clusters
//
// ============================================================================

/**
 * The state of a forward scan of the grapheme clusters at a boundary (opaque).
 * @group graphemes
 */
typedef struct {
  uint32_t value;
} nk_grapheme_state_t;

/**
 * The state at the start of the text.
 * @group graphemes
 */
#define NK_GRAPHEME_STATE_INIT {0}

/**
 * Returns the length of the grapheme cluster at `p`, where `p[0..n)` is the
 * text from a boundary to the end, and updates `*state` (NULL at the start of
 * the text) to the next boundary. The boundaries are those of UAX #29, except
 * that the compat mode of an encoding not of Unicode codes takes CR LF or one
 * character, as Ruby's `(?>\r\n|(?m:.))`.
 * @kikyo inout: state
 * @kikyo nullable: state
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_grapheme_next(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_grapheme_state_t* state,
  const uint8_t* p,
  size_t n
);

/**
 * Returns the number of the grapheme clusters of the text `p[0..n)`.
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_grapheme_count(const nk_encoding_t* enc, nk_charset_mode_t m, const uint8_t* p, size_t n);

/**
 * `nk_encoding_grapheme_next` when the scheme decides the cluster without the
 * tables of the charset, or 0 otherwise.
 * @kikyo skip: C fast path
 * @group graphemes
 */
NARAKU_INLINE size_t nk_encoding_grapheme_next_simple(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_grapheme_state_t* state,
  const uint8_t* p,
  size_t n
) {
  nk_scheme_t s = enc->scheme;
  bool ascii_unicode = s == NK_SCHEME_UTF_8 || s == NK_SCHEME_WTF_8 || s == NK_SCHEME_CESU_8;
  bool unicode_codes = ascii_unicode || s == NK_SCHEME_UTF_16LE || s == NK_SCHEME_UTF_16BE || s == NK_SCHEME_WTF_16LE ||
                       s == NK_SCHEME_WTF_16BE || s == NK_SCHEME_UTF_32LE || s == NK_SCHEME_UTF_32BE;
  if (n == 0) {
    return 0;
  }
  // Every boundary of these clusters has the state at the start of the text.
  if (m == NK_CHARSET_COMPAT && !unicode_codes) {
    // A non-Unicode scheme is ASCII-compatible.
    int len = nk_scheme_length_inline(s, p, n);
    if (state != NULL) {
      state->value = 0;
    }
    if (p[0] == 0x0D && n >= 2 && p[1] == 0x0A) {
      return 2;
    }
    return len > 0 ? (size_t)len : 1;
  }
  if (ascii_unicode && p[0] >= 0x20 && p[0] < 0x7F && (n == 1 || p[1] < 0x80)) {
    if (state != NULL) {
      state->value = 0;
    }
    return 1;
  }
  return 0;
}

/**
 * `nk_encoding_grapheme_next`, inline for the loops of a host.
 * @kikyo skip: C fast path
 * @group graphemes
 */
NARAKU_INLINE size_t nk_encoding_grapheme_next_inline(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  nk_grapheme_state_t* state,
  const uint8_t* p,
  size_t n
) {
  size_t len = nk_encoding_grapheme_next_simple(enc, m, state, p, n);
  return len != 0 ? len : nk_encoding_grapheme_next(enc, m, state, p, n);
}

/**
 * A cache of the boundaries of the grapheme clusters of a text, valid only for
 * the same `(enc, m, p, n)`, in the storage `bits` that the caller owns. The
 * fields are internal.
 * @kikyo opaque
 * @group graphemes
 */
typedef struct {
  uint64_t* bits;
  size_t bits_cap;
  size_t origin;
  size_t scanned_to;
  nk_grapheme_state_t state;
} nk_grapheme_cache_t;

/**
 * Initializes `cache` with the storage `bits` of `bits_cap` words (NULL with
 * none), which need not be initialized.
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
void nk_grapheme_cache_init(nk_grapheme_cache_t* cache, uint64_t* bits, size_t bits_cap);

/**
 * Returns whether the position `pos` (at most `n`) of the text `p[0..n)` is a
 * boundary of the grapheme clusters. `cache` may be NULL.
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
bool nk_encoding_grapheme_is_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
);

/**
 * Returns the first boundary after the position `pos` (`n` when `pos` is `n`
 * or more). `cache` may be NULL.
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_grapheme_next_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
);

/**
 * Returns the last boundary before the position `pos` (at most `n`), or 0 when
 * `pos` is 0. `cache` may be NULL.
 * @group graphemes
 */
NARAKU_EXPORTED_FUNCTION
size_t nk_encoding_grapheme_prev_boundary(
  const nk_encoding_t* enc,
  nk_charset_mode_t m,
  const uint8_t* p,
  size_t n,
  size_t pos,
  nk_grapheme_cache_t* cache
);

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_ENCODING_H
