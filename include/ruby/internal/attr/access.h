#ifndef RBIMPL_ATTR_ACCESS_H                         /*-*-C++-*-vi:se ft=cpp:*/
#define RBIMPL_ATTR_ACCESS_H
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
 * @brief      Defines #RBIMPL_ATTR_ACCESS.
 */
#include "ruby/internal/has/attribute.h"

/**
 * Wraps (or simulates) `__attribute__((access))`.
 *
 * @param[in]  tuple  Access mode,  pointer argument  index, and  optional size
 *                    argument index, e.g. `(__read_only__, 1, 2)`.
 * @note  Argument  indices  start at  1.   The  size  counts elements  of  the
 *        pointed-to type, or bytes for a pointer to void.
 */
#if RBIMPL_HAS_ATTRIBUTE(access)
# define RBIMPL_ATTR_ACCESS(tuple) __attribute__((__access__ tuple))
#else
# define RBIMPL_ATTR_ACCESS(tuple) /* void */
#endif

#endif /* RBIMPL_ATTR_ACCESS_H */
