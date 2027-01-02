#ifndef RBIMPL_ATTR_DEALLOC_H                        /*-*-C++-*-vi:se ft=cpp:*/
#define RBIMPL_ATTR_DEALLOC_H
/**
 * @file
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @warning    Symbols   prefixed  with   either  `RBIMPL`   or  `rbimpl`   are
 *             implementation details.   Don't take  them as canon.  They could
 *             rapidly appear then vanish.  The name (path) of this header file
 *             is also an  implementation detail.  Do not expect  it to persist
 *             at the place it is now.  Developers are free to move it anywhere
 *             anytime at will.
 * @note       To  ruby-core:  remember  that   this  header  can  be  possibly
 *             recursively included  from extension  libraries written  in C++.
 *             Do not  expect for  instance `__VA_ARGS__` is  always available.
 *             We assume C99  for ruby itself but we don't  assume languages of
 *             extension libraries.  They could be written in C++98.
 * @brief      Allocation and deallocation attributes.
 */
#include "ruby/internal/compiler_since.h"

/**
 * Associates  an allocator  with one  of its  permitted deallocators,  in GCC.
 * This is independent of  the non-aliasing guarantee of #RBIMPL_ATTR_RESTRICT.
 * A return value  of a function marked  with this attribute is  expected to be
 * reclaimed by the specified deallocator function.
 *
 * @param[in]  func  A previously  declared function that takes  the pointer to
 *                   release as its first argument.
 * @note       This attribute  is cumulative.   Repeat this attribute  for each
 *             function that can release the returned storage.
 * @see        #RBIMPL_ATTR_RESTRICT
 * @see        https://gcc.gnu.org/gcc-11/changes.html#c-family
 * @see        https://gcc.gnu.org/onlinedocs/gcc/Common-Attributes.html#index-malloc
 */
#if RBIMPL_COMPILER_SINCE(GCC, 11, 1, 0)
# /*
#  * GCC r11-5732  added the forms taking a deallocator and an  optional pointer
#  * index.   GCC  11.1.0  was the first  release to include  them.   Clang also
#  * supports  the  plain  malloc attribute,  so  __has_attribute(malloc)  alone
#  * cannot detect these forms.
#  *
#  * https://gcc.gnu.org/cgit/gcc/commit/?id=dce6c58db87ebf7f4477bd3126228e73e4eeee97
#  */
# define RBIMPL_ATTR_DEALLOC(func) __attribute__((__malloc__(func, 1)))
#else
# define RBIMPL_ATTR_DEALLOC(func) /* void */
#endif

/*
 * Clang accepted these  attributes before its analyzer  learned to distinguish
 * custom families in Clang 20.  Apple Clang uses separate version numbers.
 *
 * https://releases.llvm.org/20.1.0/tools/clang/docs/ReleaseNotes.html#static-analyzer
 */
#if defined(__DOXYGEN__) || RBIMPL_COMPILER_SINCE(Clang, 20, 0, 0) || RBIMPL_COMPILER_SINCE(Apple, 21, 0, 0)

/**
 * Tells the Clang Static Analyzer that the caller owns the returned storage.
 *
 * @param[in]  tuple  `(family)` or  `(family, size_index)`, where `size_index`
 *                    is  the one-based  position of  the byte  count argument.
 *                    Omit it for sizes computed from multiple arguments.
 *
 * For example, ruby_xmalloc() uses `(ruby_heap, 1)` because its first argument
 * is a size in bytes.  Using the special family `malloc` here would also allow
 * the caller to use the system free().
 *
 * @see #RBIMPL_ATTR_OWNERSHIP_TAKES
 * @see https://clang.llvm.org/docs/AttributeReference.html#ownership-holds-ownership-returns-ownership-takes-clang-static-analyzer
 */
# define RBIMPL_ATTR_OWNERSHIP_RETURNS(tuple) __attribute__((__ownership_returns__ tuple))

/**
 * Tells the Clang Static Analyzer that the function releases owned storage.
 *
 * @param[in]  tuple  `(family, ptr_index)`, where `ptr_index` is the one-based
 *                    position of the pointer to release.
 *
 * Match the  family identifier used  by the allocator.  Both  ruby_xfree() and
 * ruby_xfree_sized() use  `(ruby_heap, 1)` because the first  argument of each
 * is the pointer to release.
 *
 * @see #RBIMPL_ATTR_OWNERSHIP_RETURNS
 * @see https://clang.llvm.org/docs/AttributeReference.html#ownership-holds-ownership-returns-ownership-takes-clang-static-analyzer
 */
# define RBIMPL_ATTR_OWNERSHIP_TAKES(tuple)   __attribute__((__ownership_takes__ tuple))
#else
# define RBIMPL_ATTR_OWNERSHIP_RETURNS(tuple) /* void */
# define RBIMPL_ATTR_OWNERSHIP_TAKES(tuple)   /* void */
#endif

#endif /* RBIMPL_ATTR_DEALLOC_H */
