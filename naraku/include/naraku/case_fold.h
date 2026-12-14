/**
 * @file naraku/case_fold.h
 * @group case.fold
 */

#ifndef NARAKU_CASE_FOLD_H
#define NARAKU_CASE_FOLD_H

#include <naraku/common.h>

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The kind of case folding (`(*case_fold=...)` in a pattern). */
typedef enum {
  NK_CASE_FOLD_FULL = 0,
  NK_CASE_FOLD_SIMPLE = 1,
} nk_case_fold_kind_t;

/** The locale of case folding (`(*case_fold_locale=...)` in a pattern). */
typedef enum {
  NK_CASE_FOLD_LOCALE_NONE = 0,
  /** Only for the Unicode charset. */
  NK_CASE_FOLD_LOCALE_TURKIC = 1,
  /** The same as no rules: Unicode has no Lithuanian rules of case folding. */
  NK_CASE_FOLD_LOCALE_LITHUANIAN = 2,
  /** Only `A`-`Z` fold, in both modes. */
  NK_CASE_FOLD_LOCALE_ASCII = 3,
} nk_case_fold_locale_t;

/**
 * The case folding: its kind and its locale. With a value out of their
 * enumerations, the functions return 0 or `NK_ERR_INVALID_CASE_FOLD`.
 */
typedef struct {
  nk_case_fold_kind_t kind;
  nk_case_fold_locale_t locale;
} nk_case_fold_t;

/**
 * The default case folding: full, without the rules of a locale.
 * @memberof nk_case_fold_t
 * @kikyo skip: Ruby default arguments
 */
static inline nk_case_fold_t nk_case_fold_default(void) {
  nk_case_fold_t case_fold = {NK_CASE_FOLD_FULL, NK_CASE_FOLD_LOCALE_NONE};
  return case_fold;
}

/**
 * Whether `case_fold` is valid.
 * @memberof nk_case_fold_t
 */
static inline bool nk_case_fold_valid(nk_case_fold_t case_fold) {
  return (uint32_t)case_fold.kind <= NK_CASE_FOLD_SIMPLE && (uint32_t)case_fold.locale <= NK_CASE_FOLD_LOCALE_ASCII;
}

#ifdef __cplusplus
}
#endif

#endif  // NARAKU_CASE_FOLD_H
