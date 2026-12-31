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
 * @brief      Defines #RBIMPL_ATTR_DEALLOC.
 */
#include "ruby/internal/compiler_since.h"

/**
 * Associates  an allocation  with a  function that  frees its  first argument.
 * This    is     independent    of     the    non-aliasing     guarantee    of
 * RBIMPL_ATTR_RESTRICT(). A  return  value  of  a function  marked  with  this
 * attribute is expected to be reclaimed by the specified deallocator function.
 *
 * @note  This attribute is  cumulative.  You can apply it  multiple times with
 *        different deallocator functions;  means that the return  value can be
 *        reclaimed by any of the specified deallocator functions.
 * @see   https://gcc.gnu.org/gcc-11/changes.html#c-family
 * @see   https://gcc.gnu.org/onlinedocs/gcc/Common-Attributes.html#index-malloc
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

#endif /* RBIMPL_ATTR_DEALLOC_H */
