#ifndef INTERNAL_COMPILERS_H                             /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_COMPILERS_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header absorbing C compiler differences.
 */
#include "ruby/internal/compiler_since.h"
#include "ruby/internal/has/attribute.h"
#include "ruby/internal/has/builtin.h"
#include "ruby/internal/has/c_attribute.h"
#include "ruby/internal/has/declspec_attribute.h"
#include "ruby/internal/has/extension.h"
#include "ruby/internal/has/feature.h"
#include "ruby/internal/has/warning.h"
#include "ruby/backward/2/gcc_version_since.h"

#ifndef __has_attribute
# define __has_attribute(...) RBIMPL_HAS_ATTRIBUTE(__VA_ARGS__)
#endif

#ifndef __has_c_attribute
# /* As  of writing  everything  that lacks  __has_c_attribute also  completely
#  * lacks C2x attributes as well.  Might change in future? */
# define __has_c_attribute(...) 0
#endif

#ifndef __has_declspec_attribute
# define __has_declspec_attribute(...) RBIMPL_HAS_DECLSPEC_ATTRIBUTE(__VA_ARGS__)
#endif

#ifndef __has_builtin
# define __has_builtin(...) RBIMPL_HAS_BUILTIN(__VA_ARGS__)
#endif

#ifndef __has_feature
# define __has_feature(...) RBIMPL_HAS_FEATURE(__VA_ARGS__)
#endif

#ifndef __has_extension
# define __has_extension(...) RBIMPL_HAS_EXTENSION(__VA_ARGS__)
#endif

#ifndef __has_warning
# define __has_warning(...) RBIMPL_HAS_WARNING(__VA_ARGS__)
#endif

#ifndef __GNUC__
# define __extension__ /* void */
#endif

#ifndef MAYBE_UNUSED
# define MAYBE_UNUSED(x) x
#endif

#ifndef WARN_UNUSED_RESULT
# define WARN_UNUSED_RESULT(x) x
#endif

#define RB_OBJ_BUILTIN_TYPE(obj) rb_obj_builtin_type(obj)
#define OBJ_BUILTIN_TYPE(obj) RB_OBJ_BUILTIN_TYPE(obj)
#ifdef __GNUC__
#define rb_obj_builtin_type(obj) \
__extension__({ \
    VALUE arg_obj = (obj); \
    RB_SPECIAL_CONST_P(arg_obj) ? -1 : \
        (int)RB_BUILTIN_TYPE(arg_obj);    \
    })
#else
# include "ruby/ruby.h"
static inline int
rb_obj_builtin_type(VALUE obj)
{
    return RB_SPECIAL_CONST_P(obj) ? -1 :
        (int)RB_BUILTIN_TYPE(obj);
}
#endif

/* Only C99 flexible array members accept counted_by, not the [0] or [1] fallbacks. */
#if !defined(__STDC_VERSION__)
# define RBIMPL_ATTR_COUNTED_BY(n)
#elif __STDC_VERSION__ < 199901L
# define RBIMPL_ATTR_COUNTED_BY(n)
#elif __has_attribute(counted_by)
# define RBIMPL_ATTR_COUNTED_BY(n) __attribute__((__counted_by__(n)))
#else
# define RBIMPL_ATTR_COUNTED_BY(n)
#endif

/* A macro for defining a flexible array, like: VALUE ary[FLEX_ARY_LEN]; */
#if (defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 199901L)) || defined(_MSC_VER)
# define FLEX_ARY_LEN   /* VALUE ary[]; */
#elif defined(__GNUC__) && !defined(__STRICT_ANSI__)
# define FLEX_ARY_LEN 0 /* VALUE ary[0]; */
#else
# define FLEX_ARY_LEN 1 /* VALUE ary[1]; */
#endif

/*
 * For declaring bitfields out of non-unsigned int types:
 *   struct date {
 *      BITFIELD(enum months, month, 4);
 *      ...
 *   };
 */
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 199901L) && !defined(_MSC_VER)
# define BITFIELD(type, name, size) type name : size
#else
# define BITFIELD(type, name, size) unsigned int name : size
#endif

/*
 * RUBY_DEBUG_EXPORT(name, target) gives `target`, a function or variable
 * defined in the same file, the additional exported name `name`, so that
 * tools outside the process, such as profilers, can still find it after
 * libruby is stripped.  Ruby itself keeps using `target`, so its generated
 * code does not change.  These names are best-effort debugging aids, not an
 * API, and may change or disappear at any time.
 */
#if defined(__linux__) && defined(HAVE_ATTRIBUTE_FUNCTION_ALIAS)
# define RUBY_DEBUG_EXPORT_DECL(decl, target) \
    extern decl __attribute__((__alias__(STRINGIZE(target)), __visibility__("protected")));
#else
# define RUBY_DEBUG_EXPORT_DECL(decl, target) /* not supported */
#endif
#define RUBY_DEBUG_EXPORT(name, target) \
    RUBY_DEBUG_EXPORT_DECL(__typeof__(target) name, target)
#define RUBY_DEBUG_EXPORT_TLS(name, target) \
    RUBY_DEBUG_EXPORT_DECL(RB_THREAD_LOCAL_SPECIFIER __typeof__(target) name, target)

#endif /* INTERNAL_COMPILERS_H */
