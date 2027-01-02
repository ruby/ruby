#ifndef RBIMPL_INTERN_RANGE_H                        /*-*-C++-*-vi:se ft=cpp:*/
#define RBIMPL_INTERN_RANGE_H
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
 * @brief      Public APIs related to ::rb_cRange.
 */
#include "ruby/internal/attr/access.h"
#include "ruby/internal/attr/nonnull.h"
#include "ruby/internal/dllexport.h"
#include "ruby/internal/value.h"

RBIMPL_SYMBOL_EXPORT_BEGIN()

/* range.c */

/**
 * Creates a new Range.
 *
 * @param[in]  beg           Beginning endpoint of the range.
 * @param[in]  end           Ending endpoint of the range.
 * @param[in]  excl          Whether the end of the range is excluded.
 * @exception  rb_eArgError  `beg` and `end` are not comparable.
 * @note       These days both  endpoints can be ::RUBY_Qnil,  which means that
 *             endpoint is unbound.
 */
VALUE rb_range_new(VALUE beg, VALUE end, int excl);

RBIMPL_ATTR_NONNULL(())
/**
 * Deconstructs a  numerical range.  As the arguments are ::rb_len_t based, it
 * expects everything are in the ::rb_len_t domain.
 *
 * @param[in]   range           A  range or  range-like  object with  numerical
 *                              endpoints.
 * @param[out]  begp            Return buffer for the starting offset.
 * @param[out]  lenp            Return buffer for the length of the range.
 * @param[in]   len             Length  of  the  sequence to  which  the  range
 *                              applies.
 * @param[in]   err             How to handle out-of-range endpoints:
 *                                - `0`: truncate  the end to `len`,  or return
 *                                  ::RUBY_Qnil  if  the  beginning is  out  of
 *                                  range.
 *                                - `1`: allow the beginning  and end to exceed
 *                                  `len`;   raise   ::rb_eRangeError  if   the
 *                                  adjusted beginning is negative.
 *                                - `2`: truncate  the end  to `len`,  or raise
 *                                  ::rb_eRangeError if the beginning is out of
 *                                  range.
 * @exception   rb_eTypeError   An endpoint cannot be converted to an integer.
 * @exception   rb_eRangeError  An endpoint  is out  of range for  the selected
 *                              mode or cannot fit into ::rb_len_t.
 * @retval      RUBY_Qfalse     rb_range_values()   could   not   extract   the
 *                              endpoints.
 * @retval      RUBY_Qnil       The  beginning is  out  of range  and `err`  is
 *                              zero.
 * @retval      RUBY_Qtrue      Success.
 * @post        On  success, `*begp`  and  `*lenp` hold  the adjusted  starting
 *              offset and length, respectively.
 *
 * @internal
 *
 * The complex  error handling  switch reflects the  fact that  `Array#[]=` and
 * `String#[]=` behave differently when they take ranges.
 */
VALUE rb_range_beg_len(VALUE range, rb_len_t *begp, rb_len_t *lenp, rb_len_t len, int err);

RBIMPL_ATTR_ACCESS((__write_only__, 2))
RBIMPL_ATTR_ACCESS((__write_only__, 3))
RBIMPL_ATTR_ACCESS((__write_only__, 4))
RBIMPL_ATTR_NONNULL(())
/**
 * Deconstructs a range into its components.
 *
 * @param[in]   range        Range or range-ish object.
 * @param[out]  begp         Return value buffer.
 * @param[out]  endp         Return value buffer.
 * @param[out]  exclp        Return value buffer.
 * @retval      RUBY_Qfalse  The endpoints  could not be extracted,  or `range`
 *                           is an `Enumerator::ArithmeticSequence`.
 * @retval      RUBY_Qtrue   Argument pointers are updated.
 * @post        On success, `*begp` holds the beginning of the range.
 * @post        On success, `*endp` holds the end of the range.
 * @post        On success, `*exclp`  is  whether  the  end  of  the  range  is
 *              excluded.
 */
int rb_range_values(VALUE range, VALUE *begp, VALUE *endp, int *exclp);

RBIMPL_SYMBOL_EXPORT_END()

#endif /* RBIMPL_INTERN_RANGE_H */
