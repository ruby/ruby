/**
 * @file naraku/common.h
 * @group macros
 */

#ifndef NARAKU_COMMON_H
#define NARAKU_COMMON_H

#if !defined(NARAKU_EXPORTED_FUNCTION) && !defined(NARAKU_EXPORTED_DATA)
#ifdef NARAKU_EXPORT_SYMBOLS
#ifdef _WIN32
#define NARAKU_EXPORTED_FUNCTION __declspec(dllexport) extern
#define NARAKU_EXPORTED_DATA __declspec(dllexport) extern
#else
#define NARAKU_EXPORTED_FUNCTION __attribute__((__visibility__("default"))) extern
#define NARAKU_EXPORTED_DATA __attribute__((__visibility__("default"))) extern
#endif
#else
#define NARAKU_EXPORTED_FUNCTION
#define NARAKU_EXPORTED_DATA extern
#endif
#endif

/*
 * For the data that point to the data of another library: with
 * NARAKU_SHARED_DATA_IMPORTED, the host fills their pointers when it loads it.
 */
#if defined(NARAKU_SHARED_DATA_IMPORTED)
#define NARAKU_CONST_UNLESS_IMPORTED
#else
#define NARAKU_CONST_UNLESS_IMPORTED const
#endif

#if !defined(NARAKU_ARG_UNUSED)
#if defined(__GNUC__) || defined(__clang__)
#define NARAKU_ARG_UNUSED __attribute__((unused))
#else
#define NARAKU_ARG_UNUSED
#endif
#endif

#if !defined(NARAKU_FALLTHROUGH)
#if defined(__GNUC__) || defined(__clang__)
#define NARAKU_FALLTHROUGH __attribute__((fallthrough))
#else
#define NARAKU_FALLTHROUGH
#endif
#endif

// Always inlined, so that a constant argument specializes the function.
#if !defined(NARAKU_INLINE)
#if defined(__GNUC__) || defined(__clang__)
#define NARAKU_INLINE static inline __attribute__((always_inline))
#else
#define NARAKU_INLINE static inline
#endif
#endif

// Keeps a branch where the compiler would select between two constants, so that
// a caller that advances by the length of a character is not serialized on the loads.
#if !defined(NARAKU_LIKELY)
#if defined(__GNUC__) || defined(__clang__)
#define NARAKU_LIKELY(cond) __builtin_expect(!!(cond), 1)
#else
#define NARAKU_LIKELY(cond) (cond)
#endif
#endif

// Unlike NARAKU_LIKELY, it keeps a return on each of the other paths: GCC would
// make them jump to the return of `cond`.
#if !defined(NARAKU_PROBABLY) && defined(__has_builtin)
#if __has_builtin(__builtin_expect_with_probability)
#define NARAKU_PROBABLY(cond) __builtin_expect_with_probability(!!(cond), 1, 0.6)
#endif
#endif
#if !defined(NARAKU_PROBABLY)
#define NARAKU_PROBABLY(cond) (cond)
#endif

#endif  // NARAKU_COMMON_H
