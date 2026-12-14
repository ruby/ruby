/**********************************************************************

  string.c -

  $Author$
  created at: Mon Aug  9 17:12:58 JST 1993

  Copyright (C) 1993-2007 Yukihiro Matsumoto
  Copyright (C) 2000  Network Applied Communication Laboratory, Inc.
  Copyright (C) 2000  Information-technology Promotion Agency, Japan

**********************************************************************/

#include "ruby/internal/config.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>

#ifdef HAVE_UNISTD_H
# include <unistd.h>
#endif

#include "debug_counter.h"
#include "encindex.h"
#include "id.h"
#include "internal.h"
#include "internal/array.h"
#include "internal/bits.h"
#include "internal/compar.h"
#include "internal/compilers.h"
#include "internal/concurrent_set.h"
#include "internal/encoding.h"
#include "internal/enumerator.h"
#include "internal/error.h"
#include "internal/gc.h"
#include "internal/hash.h"
#include "internal/numeric.h"
#include "internal/object.h"
#include "internal/proc.h"
#include "internal/re.h"
#include "internal/sanitizers.h"
#include "internal/simd.h"
#include "internal/string.h"
#include "internal/transcode.h"
#include "internal/vm.h"
#include "probes.h"
#include "ruby/encoding.h"
#include "ruby/re.h"
#include "ruby/thread.h"
#include "ruby/util.h"
#include "ruby/ractor.h"
#include "ruby_assert.h"
#include "shape.h"
#include "vm_core.h"
#include "builtin.h"
#include "vm_sync.h"
#include "zjit.h"
#include "ruby/internal/attr/nonstring.h"

#ifdef USE_NARAKU
#include "internal/naraku_re.h"
#include <naraku/encoding.h>
/* The bytes between the checks of the interrupts in the scans of the grapheme
 * clusters by Naraku: about the interval of the checks in a match of a regexp
 * (every 128 steps of the matcher), so that another thread runs and an
 * interrupt stops the scan of a long string as it did with \X. */
#define NARAKU_GRAPHEME_INTERRUPT_BYTES 1024

static bool
enc_allowed_reverse_match_p(rb_encoding *enc, unsigned char byte)
{
    nk_scheme_t scheme = enc->naraku_encoding->scheme;
    return (nk_scheme_info(scheme)->flags & NK_SCHEME_FLAG_SELF_SYNC) || !nk_scheme_can_be_non_first_byte(scheme, byte);
}
#endif

#if defined HAVE_CRYPT_R
# if defined HAVE_CRYPT_H
#  include <crypt.h>
# endif
#elif !defined HAVE_CRYPT
# include "missing/crypt.h"
# define HAVE_CRYPT_R 1
#endif

#undef rb_str_new
#undef rb_usascii_str_new
#undef rb_utf8_str_new
#undef rb_enc_str_new
#undef rb_str_new_cstr
#undef rb_usascii_str_new_cstr
#undef rb_utf8_str_new_cstr
#undef rb_enc_str_new_cstr
#undef rb_external_str_new_cstr
#undef rb_locale_str_new_cstr
#undef rb_str_dup_frozen
#undef rb_str_buf_new_cstr
#undef rb_str_buf_cat
#undef rb_str_buf_cat2
#undef rb_str_cat2
#undef rb_str_cat_cstr
#undef rb_fstring_cstr

VALUE rb_cString;
VALUE rb_cSymbol;

/* Flags of RString
 *
 * 0:     STR_SHARED (equal to ELTS_SHARED)
 *            The string is shared. The buffer this string points to is owned by
 *            another string (the shared root).
 * 1:     RSTRING_NOEMBED
 *            The string is not embedded. When a string is embedded, the contents
 *            follow the header. When a string is not embedded, the contents is
 *            on a separately allocated buffer.
 * 2:     STR_CHILLED (will be frozen in a future version)
 *            The string was allocated as a literal in a file without an explicit `frozen_string_literal` comment.
 *            It emits a deprecation warning when mutated for the first time.
 * 4:     STR_PRECOMPUTED_HASH
 *            The string is embedded and has its precomputed hashcode stored
 *            after the terminator.
 * 5:     STR_SHARED_ROOT
 *            Other strings may point to the contents of this string. When this
 *            flag is set, STR_SHARED must not be set.
 * 6:     STR_BORROWED
 *            When RSTRING_NOEMBED is set and klass is 0, this string is unsafe
 *            to be unshared by rb_str_tmp_frozen_release.
 * 7:     STR_TMPLOCK
 *            The pointer to the buffer is passed to a system call such as
 *            read(2). Any modification and realloc is prohibited.
 * 8-9:   ENC_CODERANGE
 *            Stores the coderange of the string.
 * 10-16: ENCODING
 *            Stores the encoding of the string.
 * 17:    RSTRING_FSTR
 *            The string is a fstring. The string is deduplicated in the fstring
 *            table.
 * 18:    STR_NOFREE
 *            Do not free this string's buffer when the string is reclaimed
 *            by the garbage collector. Used for when the string buffer is a C
 *            string literal.
 * 19:    STR_FAKESTR
 *            The string is not allocated or managed by the garbage collector.
 *            Typically, the string object header (struct RString) is temporarily
 *            allocated on C stack.
 */

#define RUBY_MAX_CHAR_LEN 16
#define STR_PRECOMPUTED_HASH FL_USER4
#define STR_SHARED_ROOT FL_USER5
#define STR_BORROWED FL_USER6

#define STR_SET_NOEMBED(str) do {\
    FL_SET((str), STR_NOEMBED);\
    FL_UNSET((str), STR_SHARED | STR_SHARED_ROOT | STR_BORROWED);\
} while (0)
#define STR_SET_EMBED(str) FL_UNSET((str), STR_NOEMBED | STR_SHARED | STR_NOFREE)

#define STR_SET_LEN(str, n) do { \
    RSTRING(str)->len = (n); \
} while (0)

#define TERM_LEN(str) (rb_str_enc_fastpath(str) ? 1 : rb_enc_mbminlen(rb_enc_from_index(ENCODING_GET(str))))
#define TERM_FILL(ptr, termlen) do {\
    char *const term_fill_ptr = (ptr);\
    const int term_fill_len = (termlen);\
    *term_fill_ptr = '\0';\
    if (UNLIKELY(term_fill_len > 1))\
        memset(term_fill_ptr, 0, term_fill_len);\
} while (0)

#define RESIZE_CAPA(str,capacity) do {\
    const int termlen = TERM_LEN(str);\
    RESIZE_CAPA_TERM(str,capacity,termlen);\
} while (0)
#define RESIZE_CAPA_TERM(str,capacity,termlen) do {\
    if (STR_EMBED_P(str)) {\
        if (str_embed_capa(str) < capacity + termlen) {\
            char *const tmp = str_heap_alloc_buffer(capacity, termlen);\
            const rb_len_t tlen = RSTRING_LEN(str);\
            memcpy(tmp, RSTRING_PTR(str), str_embed_capa(str));\
            RSTRING(str)->as.heap.ptr = tmp;\
            RSTRING(str)->len = tlen;\
            STR_SET_NOEMBED(str);\
            RSTRING(str)->as.heap.aux.capa = (capacity);\
        }\
    }\
    else {\
        RUBY_ASSERT(!FL_TEST((str), STR_SHARED)); \
        str_heap_realloc(str, capacity, termlen);\
    }\
} while (0)

#define STR_SET_SHARED(str, shared_str) do { \
    if (!FL_TEST(str, STR_FAKESTR)) { \
        RUBY_ASSERT(RSTRING_PTR(shared_str) <= RSTRING_PTR(str)); \
        RUBY_ASSERT(RSTRING_PTR(str) <= RSTRING_PTR(shared_str) + RSTRING_LEN(shared_str)); \
        RB_OBJ_WRITE((str), &RSTRING(str)->as.heap.aux.shared, (shared_str)); \
        FL_SET((str), STR_SHARED); \
        rb_gc_register_pinning_obj(str); \
        if (!FL_TEST_RAW((shared_str), STR_SHARED_ROOT)) FL_SET((shared_str), STR_SHARED_ROOT); \
        if (RBASIC_CLASS((shared_str)) == 0) /* for CoW-friendliness */ \
            FL_SET_RAW((shared_str), STR_BORROWED); \
    } \
} while (0)

#define STR_HEAP_PTR(str)  (RSTRING(str)->as.heap.ptr)
#define STR_HEAP_SIZE(str) ((size_t)RSTRING(str)->as.heap.aux.capa + TERM_LEN(str))
/* TODO: include the terminator size in capa. */

static char *
str_heap_alloc_buffer(size_t capa, size_t termlen)
{
    return rb_xmalloc_mul_add_mul(sizeof(char), capa, sizeof(char), termlen);
}

static char *
str_heap_calloc_buffer(size_t capa, size_t termlen)
{
    return rb_xcalloc_mul_add_mul(sizeof(char), capa, sizeof(char), termlen);
}

static void *
str_heap_realloc_ptr(void *ptr, size_t new_size, size_t old_size)
{
    return ruby_xrealloc_sized(ptr, new_size, old_size);
}

static void
str_heap_free_ptr(const void *ptr, size_t size)
{
    ruby_xfree_sized((void *)ptr, size);
}

static void
str_heap_free(VALUE str)
{
    str_heap_free_ptr(STR_HEAP_PTR(str), STR_HEAP_SIZE(str));
}

static void
str_heap_realloc(VALUE str, size_t capa, size_t termlen)
{
    RUBY_ASSERT(!OBJ_FROZEN(str));
    STR_HEAP_PTR(str) = str_heap_realloc_ptr(STR_HEAP_PTR(str), (size_t)capa + termlen, STR_HEAP_SIZE(str));
    RSTRING(str)->as.heap.aux.capa = capa;
}

#define STR_ENC_GET(str) get_encoding(str)

static inline bool
zero_filled(const char *s, int n)
{
    for (; n > 0; --n) {
        if (*s++) return false;
    }
    return true;
}

#if !defined SHARABLE_MIDDLE_SUBSTRING
# define SHARABLE_MIDDLE_SUBSTRING 0
#endif

static inline bool
SHARABLE_SUBSTRING_P(VALUE str, rb_len_t beg, rb_len_t len)
{
#if SHARABLE_MIDDLE_SUBSTRING
    return true;
#else
    rb_len_t end = beg + len;
    rb_len_t source_len = RSTRING_LEN(str);
    return end == source_len || zero_filled(RSTRING_PTR(str) + end, TERM_LEN(str));
#endif
}

static inline rb_len_t
str_embed_capa(VALUE str)
{
    return rb_obj_shape_slot_size(str) - offsetof(struct RString, as.embed.ary);
}

bool
rb_str_reembeddable_p(VALUE str)
{
    return !FL_TEST(str, STR_NOFREE|STR_SHARED_ROOT|STR_SHARED);
}

/* True when other strings read this string's bytes out of its own slot, so the slot
 * contents must stay valid for as long as the object does. */
bool
rb_str_embedded_shared_root_p(VALUE str)
{
    return STR_EMBED_P(str) && FL_TEST(str, STR_SHARED_ROOT);
}

void
rb_str_mark_shared_root(VALUE str)
{
    if (!STR_SHARED_P(str)) {
        FL_SET_RAW(str, STR_SHARED_ROOT);
    }
}

static inline size_t
rb_str_embed_size(rb_len_t capa, rb_len_t termlen)
{
    size_t size = offsetof(struct RString, as.embed.ary) + capa + termlen;
    if (size < sizeof(struct RString)) size = sizeof(struct RString);
    return size;
}

size_t
rb_str_size_as_embedded(VALUE str)
{
    size_t real_size;
    if (STR_EMBED_P(str)) {
        size_t capa = RSTRING(str)->len;
        if (FL_TEST_RAW(str, STR_PRECOMPUTED_HASH)) capa += sizeof(st_index_t);

        real_size = rb_str_embed_size(capa, TERM_LEN(str));
    }
    /* if the string is not currently embedded, but it can be embedded, how
     * much space would it require */
    else if (rb_str_reembeddable_p(str)) {
        size_t capa = RSTRING(str)->as.heap.aux.capa;
        if (FL_TEST_RAW(str, STR_PRECOMPUTED_HASH)) capa += sizeof(st_index_t);

        real_size = rb_str_embed_size(capa, TERM_LEN(str));
    }
    else {
        real_size = sizeof(struct RString);
    }

    return real_size;
}

static inline bool
STR_EMBEDDABLE_P(rb_len_t len, rb_len_t termlen)
{
    RUBY_ASSERT(len >= 0, "negative length: %" PRIdLEN, len);
    RUBY_ASSERT(termlen > 0, "non-positive termlen: %" PRIdLEN, termlen);
    return rb_gc_size_allocatable_p(rb_str_embed_size(len, termlen));
}

/* Substrings and duplicated strings that need a slot larger than this are shared
 * instead of copied. Larger slots hold fewer objects per page and trigger GC
 * more often, which outweighs the copy they save; see [Feature #22186] for the
 * benchmarks. */
#define STR_COPY_MAX_EMBED_SIZE 256

static VALUE str_replace_shared_without_enc(VALUE str2, VALUE str);
static VALUE str_new_frozen(VALUE klass, VALUE orig);
static VALUE str_new_frozen_buffer(VALUE klass, VALUE orig, int copy_encoding);
static VALUE str_new_static(VALUE klass, const char *ptr, rb_len_t len, int encindex);
static VALUE str_new(VALUE klass, const char *ptr, rb_len_t len);
static void str_make_independent_expand(VALUE str, rb_len_t len, rb_len_t expand, const int termlen);
static inline void str_modifiable(VALUE str);
static VALUE rb_str_downcase(int argc, VALUE *argv, VALUE str);
static inline VALUE str_alloc_embed(VALUE klass, size_t capa);

static inline void
str_make_independent(VALUE str)
{
    rb_len_t len = RSTRING_LEN(str);
    int termlen = TERM_LEN(str);
    str_make_independent_expand((str), len, 0L, termlen);
}

static inline int str_dependent_p(VALUE str);

void
rb_str_make_independent(VALUE str)
{
    if (str_dependent_p(str)) {
        str_make_independent(str);
    }
}

void
rb_str_make_embedded(VALUE str)
{
    RUBY_ASSERT(rb_str_reembeddable_p(str));
    RUBY_ASSERT(!STR_EMBED_P(str));

    int termlen = TERM_LEN(str);
    char *buf = RSTRING(str)->as.heap.ptr;
    rb_len_t old_capa = RSTRING(str)->as.heap.aux.capa + termlen;
    rb_len_t len = RSTRING(str)->len;

    STR_SET_EMBED(str);
    STR_SET_LEN(str, len);

    if (len > 0) {
        memcpy(RSTRING_PTR(str), buf, len);
    }

    /* `String#delete!` can leave an empty string with a heap buffer.
     * Free it even when there's nothing to copy. */
    str_heap_free_ptr(buf, old_capa);

    TERM_FILL(RSTRING(str)->as.embed.ary + len, termlen);
}

/* Converts an embedded string into a heap allocated string. The buffer of an
 * embedded string lives inside a GC heap slot, which the compactor may mprotect
 * to implement its read barrier.  A pointer to such a buffer must not be given
 * to a system call without the GVL. */
void
rb_str_make_heap(VALUE str)
{
    if (STR_EMBED_P(str)) {
        const int termlen = TERM_LEN(str);
        rb_len_t len = RSTRING_LEN(str);
        str_make_independent_expand(str, len, (rb_len_t)rb_str_capacity(str) - len, termlen);
    }
}

void
rb_debug_rstring_null_ptr(const char *func)
{
    fprintf(stderr, "%s is returning NULL!! "
            "SIGSEGV is highly expected to follow immediately.\n"
            "If you could reproduce, attach your debugger here, "
            "and look at the passed string.\n",
            func);
}

/* symbols for [up|down|swap]case/capitalize options */
static VALUE sym_ascii, sym_turkic, sym_lithuanian, sym_fold, sym_unicode_consistent;

static rb_encoding *
get_encoding(VALUE str)
{
    return rb_enc_from_index(ENCODING_GET(str));
}

void
rb_str_invalid_byte_sequence(VALUE str)
{
    rb_raise(rb_eArgError, "invalid byte sequence in %s", rb_enc_name(STR_ENC_GET(str)));
}

void
rb_str_unexpect_wchar(VALUE str)
{
    rb_raise(rb_eArgError, "wide char encoding: %s", rb_enc_name(STR_ENC_GET(str)));
}

static VALUE register_fstring(VALUE str, bool copy, bool force_precompute_hash);

#if SIZEOF_RB_LEN_T == SIZEOF_VOIDP
#define PRECOMPUTED_FAKESTR_HASH 1
#else
#endif

static inline bool
BARE_STRING_P(VALUE str)
{
    return RBASIC_CLASS(str) == rb_cString && !rb_obj_shape_has_ivars(str);
}

// Set in a string hash when the encoding was mixed in, so the fstring table can
// derive a coderange-independent hash from rb_str_hash or a precomputed hash.
#define STR_HASH_ENCODING_MIXED ((st_index_t)1 << (sizeof(st_index_t) * CHAR_BIT - 1))

static inline st_index_t
str_mix_encoding_hash(st_index_t h, int e)
{
    return rb_hash_end(rb_hash_uint32(h, (uint32_t)e)) | STR_HASH_ENCODING_MIXED;
}

static inline st_index_t
str_bytes_hash(VALUE str)
{
    return rb_memhash((const void *)RSTRING_PTR(str), RSTRING_LEN(str)) & ~STR_HASH_ENCODING_MIXED;
}

static inline st_index_t
str_do_hash(VALUE str)
{
    st_index_t h = str_bytes_hash(str);
    int e = RSTRING_LEN(str) ? ENCODING_GET(str) : 0;
    if (e && !is_ascii_string(str)) {
        h = str_mix_encoding_hash(h, e);
    }
    return h;
}

static inline st_index_t
str_precomputed_hash(VALUE str)
{
    st_index_t hash;
    memcpy(&hash, RSTRING_END(str) + TERM_LEN(str), sizeof(hash));
    return hash;
}

static VALUE
str_store_precomputed_hash(VALUE str, st_index_t hash)
{
    RUBY_ASSERT(!FL_TEST_RAW(str, STR_PRECOMPUTED_HASH));
    RUBY_ASSERT(STR_EMBED_P(str));

#if RUBY_DEBUG
    size_t used_bytes = (RSTRING_LEN(str) + TERM_LEN(str));
    size_t free_bytes = str_embed_capa(str) - used_bytes;
    RUBY_ASSERT(free_bytes >= sizeof(st_index_t));
#endif

    memcpy(RSTRING_END(str) + TERM_LEN(str), &hash, sizeof(hash));

    FL_SET(str, STR_PRECOMPUTED_HASH);

    return str;
}

VALUE
rb_fstring(VALUE str)
{
    VALUE fstr;
    int bare;

    Check_Type(str, T_STRING);

    if (FL_TEST(str, RSTRING_FSTR))
        return str;

    bare = BARE_STRING_P(str);

    if (RB_UNLIKELY(RB_OBJ_SHAREABLE_P(str))) {
        if (!bare) return str;

        VALUE copy = str_new(rb_cString, RSTRING_PTR(str), RSTRING_LEN(str));
        rb_enc_copy(copy, str);
        ENC_CODERANGE_SET(copy, ENC_CODERANGE(str));
        OBJ_FREEZE(copy);
        return register_fstring(copy, false, false);
    }

    if (!bare) {
        if (STR_EMBED_P(str)) {
            OBJ_FREEZE(str);
            return str;
        }

        if (FL_TEST_RAW(str, STR_SHARED_ROOT | STR_SHARED) == STR_SHARED_ROOT) {
            RUBY_ASSERT(OBJ_FROZEN(str));
            return str;
        }
    }

    if (!FL_TEST_RAW(str, FL_FREEZE | STR_NOFREE | STR_CHILLED))
        rb_str_resize(str, RSTRING_LEN(str));

    fstr = register_fstring(str, false, false);

    if (!bare) {
        str_replace_shared_without_enc(str, fstr);
        OBJ_FREEZE(str);
        return str;
    }
    return fstr;
}

static VALUE fstring_table_obj;

static VALUE
fstring_concurrent_set_hash(VALUE str)
{
    // Always mix in the encoding, whatever the coderange: the hash must stay stable
    // even if a bug changes an fstring's coderange, or the GC fails to delete it.
    st_index_t h;
#ifdef PRECOMPUTED_FAKESTR_HASH
    if (FL_TEST_RAW(str, STR_FAKESTR)) {
        // register_fstring precomputes the hash and stores it in capa for fake strings
        h = (st_index_t)RSTRING(str)->as.heap.aux.capa;
    }
    else
#endif
    if (FL_TEST_RAW(str, STR_PRECOMPUTED_HASH)) {
        h = str_precomputed_hash(str);
    }
    else {
        return (VALUE)str_mix_encoding_hash(str_bytes_hash(str), ENCODING_GET(str));
    }

    if (h & STR_HASH_ENCODING_MIXED) return (VALUE)h;
    return (VALUE)str_mix_encoding_hash(h, ENCODING_GET(str));
}

static bool
fstring_concurrent_set_cmp(VALUE a, VALUE b)
{
    rb_len_t alen, blen;
    const char *aptr, *bptr;

    RUBY_ASSERT(RB_TYPE_P(a, T_STRING));
    RUBY_ASSERT(RB_TYPE_P(b, T_STRING));

    RSTRING_GETMEM(a, aptr, alen);
    RSTRING_GETMEM(b, bptr, blen);
    return (alen == blen &&
            ENCODING_GET(a) == ENCODING_GET(b) &&
            memcmp(aptr, bptr, alen) == 0);
}

struct fstr_create_arg {
    bool copy;
    bool force_precompute_hash;
};

static VALUE
fstring_concurrent_set_create(VALUE str, void *data)
{
    struct fstr_create_arg *arg = data;

    // Unless the string is empty or binary, its coderange has been precomputed.
    int coderange = ENC_CODERANGE(str);

    if (FL_TEST_RAW(str, STR_FAKESTR)) {
        if (arg->copy) {
            VALUE new_str;
            rb_len_t len = RSTRING_LEN(str);
            rb_len_t capa = len + sizeof(st_index_t);
            int term_len = TERM_LEN(str);

            if (arg->force_precompute_hash && STR_EMBEDDABLE_P(capa, term_len)) {
                new_str = str_alloc_embed(rb_cString, capa + term_len);
                memcpy(RSTRING_PTR(new_str), RSTRING_PTR(str), len);
                STR_SET_LEN(new_str, RSTRING_LEN(str));
                TERM_FILL(RSTRING_END(new_str), TERM_LEN(str));
                rb_enc_copy(new_str, str);
                str_store_precomputed_hash(new_str, str_do_hash(str));
            }
            else {
                new_str = str_new(rb_cString, RSTRING(str)->as.heap.ptr, RSTRING(str)->len);
                rb_enc_copy(new_str, str);
#ifdef PRECOMPUTED_FAKESTR_HASH
                if (rb_str_capacity(new_str) >= RSTRING_LEN(str) + term_len + sizeof(st_index_t)) {
                    str_store_precomputed_hash(new_str, (st_index_t)RSTRING(str)->as.heap.aux.capa);
                }
#endif
            }
            str = new_str;
        }
        else {
            str = str_new_static(rb_cString, RSTRING(str)->as.heap.ptr,
                    RSTRING(str)->len,
                    ENCODING_GET(str));
        }
        OBJ_FREEZE(str);
    }
    else {
        if (!OBJ_FROZEN(str) || CHILLED_STRING_P(str)) {
            str = str_new_frozen(rb_cString, str);
        }
        if (STR_SHARED_P(str)) { /* str should not be shared */
            /* shared substring  */
            str_make_independent(str);
            RUBY_ASSERT(OBJ_FROZEN(str));
        }
        if (!BARE_STRING_P(str)) {
            str = str_new_frozen(rb_cString, str);
        }
    }

    if (!RB_OBJ_SHAREABLE_P(str) && (int)ENC_CODERANGE(str) != coderange) ENC_CODERANGE_SET(str, coderange);
    rb_obj_flags_update_atomic(str, RSTRING_FSTR, 0);
    if (!RB_OBJ_SHAREABLE_P(str)) {
        RB_OBJ_SET_SHAREABLE(str);
    }
    RUBY_ASSERT((rb_gc_verify_shareable(str), 1));
    RUBY_ASSERT(RB_TYPE_P(str, T_STRING));
    RUBY_ASSERT(OBJ_FROZEN(str));
    RUBY_ASSERT(!FL_TEST_RAW(str, STR_FAKESTR));
    RUBY_ASSERT(!rb_obj_shape_has_ivars(str));
    RUBY_ASSERT(RBASIC_CLASS(str) == rb_cString);
    RUBY_ASSERT(!rb_objspace_garbage_object_p(str));

    return str;
}

static const struct rb_concurrent_set_funcs fstring_concurrent_set_funcs = {
    .hash = fstring_concurrent_set_hash,
    .cmp = fstring_concurrent_set_cmp,
    .create = fstring_concurrent_set_create,
    .free = NULL,
};

void
Init_fstring_table(void)
{
    fstring_table_obj = rb_concurrent_set_new(&fstring_concurrent_set_funcs, 8192);
    rb_gc_register_address(&fstring_table_obj);
}

static VALUE
register_fstring(VALUE str, bool copy, bool force_precompute_hash)
{
    struct fstr_create_arg args = {
        .copy = copy,
        .force_precompute_hash = force_precompute_hash
    };

#ifdef PRECOMPUTED_FAKESTR_HASH
    if (FL_TEST_RAW(str, STR_FAKESTR)) {
        // if the string hasn't been interned, we'll need the hash twice, so we
        // compute it once and store it in capa
        RSTRING(str)->as.heap.aux.capa = (rb_len_t)str_do_hash(str);
    }
#endif

    VALUE result = rb_concurrent_set_find_or_insert(&fstring_table_obj, str, &args);

    RUBY_ASSERT(!rb_objspace_garbage_object_p(result));
    RUBY_ASSERT(RB_TYPE_P(result, T_STRING));
    RUBY_ASSERT(OBJ_FROZEN(result));
    RUBY_ASSERT(RB_OBJ_SHAREABLE_P(result));
    RUBY_ASSERT((rb_gc_verify_shareable(result), 1));
    RUBY_ASSERT(!FL_TEST_RAW(result, STR_FAKESTR));
    RUBY_ASSERT(RBASIC_CLASS(result) == rb_cString);

    return result;
}

bool
rb_obj_is_fstring_table(VALUE obj)
{
    ASSERT_vm_locking();

    return obj == fstring_table_obj;
}

void
rb_gc_free_fstring(VALUE obj)
{
    ASSERT_vm_locking_with_barrier();

    RUBY_ASSERT(FL_TEST(obj, RSTRING_FSTR));
    RUBY_ASSERT(OBJ_FROZEN(obj));
    RUBY_ASSERT(!FL_TEST(obj, STR_SHARED));

    rb_concurrent_set_delete_by_identity(fstring_table_obj, obj);

    RB_DEBUG_COUNTER_INC(obj_str_fstr);

    FL_UNSET(obj, RSTRING_FSTR);
}

void
rb_fstring_foreach_with_replace(int (*callback)(VALUE *str, void *data), void *data)
{
    if (fstring_table_obj) {
        rb_concurrent_set_foreach_with_replace(fstring_table_obj, callback, data);
    }
}

static VALUE
setup_fake_str(struct RString *fake_str, const char *name, rb_len_t len, int encidx)
{
    fake_str->basic.flags = T_STRING|RSTRING_NOEMBED|STR_NOFREE|STR_FAKESTR;
    RBASIC_SET_FULL_SHAPE_ID((VALUE)fake_str, ROOT_SHAPE_ID | SHAPE_ID_LAYOUT_OTHER);

    if (!name) {
        RUBY_ASSERT_ALWAYS(len == 0);
        name = "";
    }

    ENCODING_SET_INLINED((VALUE)fake_str, encidx);

    RBASIC_SET_CLASS_RAW((VALUE)fake_str, rb_cString);
    fake_str->len = len;
    fake_str->as.heap.ptr = (char *)name;
    fake_str->as.heap.aux.capa = len;
    return (VALUE)fake_str;
}

/*
 * set up a fake string which refers a static string literal.
 */
VALUE
rb_setup_fake_str(struct RString *fake_str, const char *name, rb_len_t len, rb_encoding *enc)
{
    return setup_fake_str(fake_str, name, len, rb_enc_to_index(enc));
}

/*
 * rb_fstring_new and rb_fstring_cstr family create or lookup a frozen
 * shared string which refers a static string literal.  `ptr` must
 * point a constant string.
 */
VALUE
rb_fstring_new(const char *ptr, rb_len_t len)
{
    struct RString fake_str = {RBASIC_INIT};
    return register_fstring(setup_fake_str(&fake_str, ptr, len, ENCINDEX_US_ASCII), false, false);
}

VALUE
rb_fstring_enc_new(const char *ptr, rb_len_t len, rb_encoding *enc)
{
    struct RString fake_str = {RBASIC_INIT};
    return register_fstring(rb_setup_fake_str(&fake_str, ptr, len, enc), false, false);
}

VALUE
rb_fstring_cstr(const char *ptr)
{
    return rb_fstring_new(ptr, strlen(ptr));
}

static inline bool
single_byte_optimizable(VALUE str)
{
    int encindex = ENCODING_GET(str);
    switch (encindex) {
      case ENCINDEX_ASCII_8BIT:
      case ENCINDEX_US_ASCII:
        return true;
      case ENCINDEX_UTF_8:
        // For UTF-8 it's worth scanning the string coderange when unknown.
        return rb_enc_str_coderange(str) == ENC_CODERANGE_7BIT;
    }
    /* Conservative.  It may be ENC_CODERANGE_UNKNOWN. */
    if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT) {
        return true;
    }

    if (rb_enc_mbmaxlen(rb_enc_from_index(encindex)) == 1) {
        return true;
    }

    /* Conservative.  Possibly single byte.
     * "\xa1" in Shift_JIS for example. */
    return false;
}

VALUE rb_fs;

static inline const char *
search_nonascii(const char *p, const char *e)
{
    const char *s, *t;

    if (p < e && !ISASCII(*p)) {
        return p;
    }

#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 199901L)
# if SIZEOF_UINTPTR_T == 8
#  define NONASCII_MASK UINT64_C(0x8080808080808080)
# elif SIZEOF_UINTPTR_T == 4
#  define NONASCII_MASK UINT32_C(0x80808080)
# else
#  error "don't know what to do."
# endif
#else
# if SIZEOF_UINTPTR_T == 8
#  define NONASCII_MASK ((uintptr_t)0x80808080UL << 32 | (uintptr_t)0x80808080UL)
# elif SIZEOF_UINTPTR_T == 4
#  define NONASCII_MASK 0x80808080UL /* or...? */
# else
#  error "don't know what to do."
# endif
#endif

    if (UNALIGNED_WORD_ACCESS || e - p >= SIZEOF_VOIDP) {
#if !UNALIGNED_WORD_ACCESS
        if ((uintptr_t)p % SIZEOF_VOIDP) {
            int l = SIZEOF_VOIDP - (uintptr_t)p % SIZEOF_VOIDP;
            p += l;
            switch (l) {
              default: UNREACHABLE;
#if SIZEOF_VOIDP > 4
              case 7: if (p[-7]&0x80) return p-7;
              case 6: if (p[-6]&0x80) return p-6;
              case 5: if (p[-5]&0x80) return p-5;
              case 4: if (p[-4]&0x80) return p-4;
#endif
              case 3: if (p[-3]&0x80) return p-3;
              case 2: if (p[-2]&0x80) return p-2;
              case 1: if (p[-1]&0x80) return p-1;
              case 0: break;
            }
        }
#endif
#if defined(HAVE_BUILTIN___BUILTIN_ASSUME_ALIGNED) &&! UNALIGNED_WORD_ACCESS
#define aligned_ptr(value) \
        __builtin_assume_aligned((value), sizeof(uintptr_t))
#else
#define aligned_ptr(value) (value)
#endif
        s = aligned_ptr(p);
        t = (e - (SIZEOF_VOIDP-1));
#undef aligned_ptr
        for (;s < t; s += sizeof(uintptr_t)) {
            uintptr_t word;
            memcpy(&word, s, sizeof(word));
            if (word & NONASCII_MASK) {
#ifdef WORDS_BIGENDIAN
                return (const char *)s + (nlz_intptr(word&NONASCII_MASK)>>3);
#else
                return (const char *)s + (ntz_intptr(word&NONASCII_MASK)>>3);
#endif
            }
        }
        p = (const char *)s;
    }

    switch (e - p) {
      default: UNREACHABLE;
#if SIZEOF_VOIDP > 4
      case 7: if (e[-7]&0x80) return e-7;
      case 6: if (e[-6]&0x80) return e-6;
      case 5: if (e[-5]&0x80) return e-5;
      case 4: if (e[-4]&0x80) return e-4;
#endif
      case 3: if (e[-3]&0x80) return e-3;
      case 2: if (e[-2]&0x80) return e-2;
      case 1: if (e[-1]&0x80) return e-1;
      case 0: return NULL;
    }
}

static int
coderange_scan(const char *p, rb_len_t len, rb_encoding *enc)
{
    const char *e = p + len;

    if (rb_enc_to_index(enc) == rb_ascii8bit_encindex()) {
        /* enc is ASCII-8BIT.  ASCII-8BIT string never be broken. */
        p = search_nonascii(p, e);
        return p ? ENC_CODERANGE_VALID : ENC_CODERANGE_7BIT;
    }

    if (rb_enc_asciicompat(enc)) {
        p = search_nonascii(p, e);
        if (!p) return ENC_CODERANGE_7BIT;
        for (;;) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (!MBCLEN_CHARFOUND_P(ret)) return ENC_CODERANGE_BROKEN;
            p += MBCLEN_CHARFOUND_LEN(ret);
            if (p == e) break;
            p = search_nonascii(p, e);
            if (!p) break;
        }
    }
    else {
        while (p < e) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (!MBCLEN_CHARFOUND_P(ret)) return ENC_CODERANGE_BROKEN;
            p += MBCLEN_CHARFOUND_LEN(ret);
        }
    }
    return ENC_CODERANGE_VALID;
}

rb_len_t
rb_str_coderange_scan_restartable(const char *s, const char *e, rb_encoding *enc, int *cr)
{
    const char *p = s;

    if (*cr == ENC_CODERANGE_BROKEN)
        return e - s;

    if (rb_enc_to_index(enc) == rb_ascii8bit_encindex()) {
        /* enc is ASCII-8BIT.  ASCII-8BIT string never be broken. */
        if (*cr == ENC_CODERANGE_VALID) return e - s;
        p = search_nonascii(p, e);
        *cr = p ? ENC_CODERANGE_VALID : ENC_CODERANGE_7BIT;
        return e - s;
    }
    else if (rb_enc_asciicompat(enc)) {
        p = search_nonascii(p, e);
        if (!p) {
            if (*cr != ENC_CODERANGE_VALID) *cr = ENC_CODERANGE_7BIT;
            return e - s;
        }
        for (;;) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (!MBCLEN_CHARFOUND_P(ret)) {
                *cr = MBCLEN_INVALID_P(ret) ? ENC_CODERANGE_BROKEN: ENC_CODERANGE_UNKNOWN;
                return p - s;
            }
            p += MBCLEN_CHARFOUND_LEN(ret);
            if (p == e) break;
            p = search_nonascii(p, e);
            if (!p) break;
        }
    }
    else {
        while (p < e) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (!MBCLEN_CHARFOUND_P(ret)) {
                *cr = MBCLEN_INVALID_P(ret) ? ENC_CODERANGE_BROKEN: ENC_CODERANGE_UNKNOWN;
                return p - s;
            }
            p += MBCLEN_CHARFOUND_LEN(ret);
        }
    }
    *cr = ENC_CODERANGE_VALID;
    return e - s;
}

static inline void
str_enc_copy(VALUE str1, VALUE str2)
{
    rb_enc_set_index(str1, ENCODING_GET(str2));
}

/* Like str_enc_copy, but does not check frozen status of str1.
 * You should use this only if you're certain that str1 is not frozen. */
static inline void
str_enc_copy_direct(VALUE str1, VALUE str2)
{
    RUBY_ASSERT(TERM_LEN(str2) <= TERM_LEN(str1) || str_dependent_p(str1) ||
                (STR_EMBED_P(str1) &&
                 str_embed_capa(str1) >= RSTRING_LEN(str1) + TERM_LEN(str2)));
    int inlined_encoding = RB_ENCODING_GET_INLINED(str2);
    if (inlined_encoding == ENCODING_INLINE_MAX) {
        rb_enc_set_index(str1, rb_enc_get_index(str2));
    }
    else {
        ENCODING_SET_INLINED(str1, inlined_encoding);
    }
}

static void
rb_enc_cr_str_copy_for_substr(VALUE dest, VALUE src)
{
    /* this function is designed for copying encoding and coderange
     * from src to new string "dest" which is made from the part of src.
     */
    str_enc_copy(dest, src);
    if (RSTRING_LEN(dest) == 0) {
        if (!rb_enc_asciicompat(STR_ENC_GET(src)))
            ENC_CODERANGE_SET(dest, ENC_CODERANGE_VALID);
        else
            ENC_CODERANGE_SET(dest, ENC_CODERANGE_7BIT);
        return;
    }
    switch (ENC_CODERANGE(src)) {
      case ENC_CODERANGE_7BIT:
        ENC_CODERANGE_SET(dest, ENC_CODERANGE_7BIT);
        break;
      case ENC_CODERANGE_VALID:
        if (!rb_enc_asciicompat(STR_ENC_GET(src)) ||
            search_nonascii(RSTRING_PTR(dest), RSTRING_END(dest)))
            ENC_CODERANGE_SET(dest, ENC_CODERANGE_VALID);
        else
            ENC_CODERANGE_SET(dest, ENC_CODERANGE_7BIT);
        break;
      default:
        break;
    }
}

static void
rb_enc_cr_str_exact_copy(VALUE dest, VALUE src)
{
    str_enc_copy(dest, src);
    ENC_CODERANGE_SET(dest, ENC_CODERANGE(src));
}

static int
enc_coderange_scan(VALUE str, rb_encoding *enc)
{
    return coderange_scan(RSTRING_PTR(str), RSTRING_LEN(str), enc);
}

int
rb_enc_str_coderange_scan(VALUE str, rb_encoding *enc)
{
    return enc_coderange_scan(str, enc);
}

static void
str_memoize_coderange(VALUE str, int cr)
{
    RUBY_ASSERT(!RB_OBJ_SHAREABLE_P(str));
    ENC_CODERANGE_SET(str, cr);
}

int
rbimpl_enc_str_coderange_scan(VALUE str)
{
    int cr = enc_coderange_scan(str, get_encoding(str));
    str_memoize_coderange(str, cr);
    return cr;
}

#undef rb_enc_str_coderange
int
rb_enc_str_coderange(VALUE str)
{
    int cr = ENC_CODERANGE(str);

    if (cr == ENC_CODERANGE_UNKNOWN) {
        cr = rbimpl_enc_str_coderange_scan(str);
    }
    return cr;
}
#define rb_enc_str_coderange rb_enc_str_coderange_inline

static inline bool
rb_enc_str_asciicompat(VALUE str)
{
    int encindex = ENCODING_GET_INLINED(str);
    return rb_str_encindex_fastpath(encindex) || rb_enc_asciicompat(rb_enc_get_from_index(encindex));
}

int
rb_enc_str_asciionly_p(VALUE str)
{
    switch(ENC_CODERANGE(str)) {
      case ENC_CODERANGE_UNKNOWN:
        return rb_enc_str_asciicompat(str) && is_ascii_string(str);
      case ENC_CODERANGE_7BIT:
        return true;
      default:
        return false;
    }
}

static inline void
str_mod_check(VALUE s, const char *p, rb_len_t len)
{
    if (RSTRING_PTR(s) != p || RSTRING_LEN(s) != len){
        rb_raise(rb_eRuntimeError, "string modified");
    }
}

static size_t
str_capacity(VALUE str, const int termlen)
{
    if (STR_EMBED_P(str)) {
        return str_embed_capa(str) - termlen;
    }
    else if (FL_ANY_RAW(str, STR_SHARED|STR_NOFREE)) {
        return RSTRING(str)->len;
    }
    else {
        return RSTRING(str)->as.heap.aux.capa;
    }
}

size_t
rb_str_capacity(VALUE str)
{
    return str_capacity(str, TERM_LEN(str));
}

static inline void
must_not_null(const char *ptr)
{
    if (!ptr) {
        rb_raise(rb_eArgError, "NULL pointer given");
    }
}

static inline VALUE
str_alloc_embed(VALUE klass, size_t capa)
{
    size_t size = rb_str_embed_size(capa, 0);
    RUBY_ASSERT(size > 0);
    RUBY_ASSERT(rb_gc_size_allocatable_p(size));

    NEWOBJ_OF(str, struct RString, klass, T_STRING, size);

    str->len = 0;
    str->as.embed.ary[0] = 0;

    return (VALUE)str;
}

static inline VALUE
str_alloc_heap(VALUE klass)
{
    NEWOBJ_OF(str, struct RString, klass, T_STRING | STR_NOEMBED, sizeof(struct RString));

    str->len = 0;
    str->as.heap.aux.capa = 0;
    str->as.heap.ptr = NULL;

    return (VALUE)str;
}

static inline VALUE
empty_str_alloc(VALUE klass)
{
    RUBY_DTRACE_CREATE_HOOK(STRING, 0);
    VALUE str = str_alloc_embed(klass, 0);
    memset(RSTRING(str)->as.embed.ary, 0, str_embed_capa(str));
    ENC_CODERANGE_SET(str, ENC_CODERANGE_7BIT);
    return str;
}

static VALUE
str_enc_new(VALUE klass, const char *ptr, rb_len_t len, rb_encoding *enc)
{
    VALUE str;

    if (len < 0) {
        rb_raise(rb_eArgError, "negative string size (or size too big)");
    }

    if (enc == NULL) {
        enc = rb_ascii8bit_encoding();
    }

    RUBY_DTRACE_CREATE_HOOK(STRING, len);

    int termlen = rb_enc_mbminlen(enc);

    if (STR_EMBEDDABLE_P(len, termlen)) {
        str = str_alloc_embed(klass, len + termlen);
        if (len == 0) {
            ENC_CODERANGE_SET(str, rb_enc_asciicompat(enc) ? ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID);
        }
    }
    else {
        str = str_alloc_heap(klass);
        RSTRING(str)->as.heap.aux.capa = len;
        RSTRING(str)->as.heap.ptr = str_heap_alloc_buffer(len, termlen);
    }

    rb_enc_raw_set(str, enc);

    if (ptr) {
        memcpy(RSTRING_PTR(str), ptr, len);
    }
    else {
        memset(RSTRING_PTR(str), 0, len);
    }

    STR_SET_LEN(str, len);
    TERM_FILL(RSTRING_PTR(str) + len, termlen);
    return str;
}

static VALUE
str_new(VALUE klass, const char *ptr, rb_len_t len)
{
    return str_enc_new(klass, ptr, len, rb_ascii8bit_encoding());
}

VALUE
rb_str_new(const char *ptr, rb_len_t len)
{
    return str_new(rb_cString, ptr, len);
}

VALUE
rb_usascii_str_new(const char *ptr, rb_len_t len)
{
    return str_enc_new(rb_cString, ptr, len, rb_usascii_encoding());
}

VALUE
rb_utf8_str_new(const char *ptr, rb_len_t len)
{
    return str_enc_new(rb_cString, ptr, len, rb_utf8_encoding());
}

VALUE
rb_enc_str_new(const char *ptr, rb_len_t len, rb_encoding *enc)
{
    return str_enc_new(rb_cString, ptr, len, enc);
}

VALUE
rb_str_new_cstr(const char *ptr)
{
    must_not_null(ptr);
    /* rb_str_new_cstr() can take pointer from non-malloc-generated
     * memory regions, and that cannot be detected by the MSAN.  Just
     * trust the programmer that the argument passed here is a sane C
     * string. */
    __msan_unpoison_string(ptr);
    return rb_str_new(ptr, strlen(ptr));
}

VALUE
rb_usascii_str_new_cstr(const char *ptr)
{
    return rb_enc_str_new_cstr(ptr, rb_usascii_encoding());
}

VALUE
rb_utf8_str_new_cstr(const char *ptr)
{
    return rb_enc_str_new_cstr(ptr, rb_utf8_encoding());
}

VALUE
rb_enc_str_new_cstr(const char *ptr, rb_encoding *enc)
{
    must_not_null(ptr);
    if (rb_enc_mbminlen(enc) != 1) {
        rb_raise(rb_eArgError, "wchar encoding given");
    }
    return rb_enc_str_new(ptr, strlen(ptr), enc);
}

static VALUE
str_new_static(VALUE klass, const char *ptr, rb_len_t len, int encindex)
{
    VALUE str;

    if (len < 0) {
        rb_raise(rb_eArgError, "negative string size (or size too big)");
    }

    if (!ptr) {
        str = str_enc_new(klass, ptr, len, rb_enc_from_index(encindex));
    }
    else {
        RUBY_DTRACE_CREATE_HOOK(STRING, len);
        str = str_alloc_heap(klass);
        RSTRING(str)->len = len;
        RSTRING(str)->as.heap.ptr = (char *)ptr;
        RSTRING(str)->as.heap.aux.capa = len;
        RBASIC(str)->flags |= STR_NOFREE;
        rb_enc_associate_index(str, encindex);
    }
    return str;
}

VALUE
rb_str_new_static(const char *ptr, rb_len_t len)
{
    return str_new_static(rb_cString, ptr, len, 0);
}

/* Take an xmalloc'd buffer as the String's body.  If len fits in an embedded slot,
 * copy the bytes into one and free the buffer, however much spare capacity it has;
 * otherwise the String takes ownership of the buffer.  ptr must hold capa
 * bytes plus the terminator for encindex, which is what a Ractor courier's string
 * node carries. */
VALUE
rb_str_new_owned(char *ptr, rb_len_t len, rb_len_t capa, int encindex)
{
    RUBY_DTRACE_CREATE_HOOK(STRING, len);
    rb_encoding *enc = rb_enc_from_index(encindex);
    int termlen = rb_enc_mbminlen(enc);

    VALUE str;
    RUBY_ASSERT(capa >= len);
    if (STR_EMBEDDABLE_P(len, termlen)) {
        str = str_alloc_embed(rb_cString, len + termlen);
        if (len > 0) memcpy(RSTRING_PTR(str), ptr, len);
        STR_SET_LEN(str, len);
        TERM_FILL(RSTRING_PTR(str) + len, termlen);

        str_heap_free_ptr(ptr, (size_t)capa + termlen);
    }
    else {
        str = str_alloc_heap(rb_cString);
        RSTRING(str)->len = len;
        RSTRING(str)->as.heap.ptr = ptr;
        /* Freed by size (STR_HEAP_SIZE = capa + terminator), so capa must describe the
        * allocation the caller made, not just the bytes in use. */
        RSTRING(str)->as.heap.aux.capa = capa;
    }

    /* capa and the buffer already account for encindex's terminator, so set the
     * encoding raw: rb_enc_associate_index would convert capa from the terminator
     * length of the encoding str was allocated with (binary) and get it wrong. */
    rb_enc_raw_set(str, enc);
    return str;
}

VALUE
rb_usascii_str_new_static(const char *ptr, rb_len_t len)
{
    return str_new_static(rb_cString, ptr, len, ENCINDEX_US_ASCII);
}

VALUE
rb_utf8_str_new_static(const char *ptr, rb_len_t len)
{
    return str_new_static(rb_cString, ptr, len, ENCINDEX_UTF_8);
}

VALUE
rb_enc_str_new_static(const char *ptr, rb_len_t len, rb_encoding *enc)
{
    return str_new_static(rb_cString, ptr, len, rb_enc_to_index(enc));
}

static VALUE str_cat_conv_enc_opts(VALUE newstr, rb_len_t ofs, const char *ptr, rb_len_t len,
                                   rb_encoding *from, rb_encoding *to,
                                   int ecflags, VALUE ecopts);

static inline bool
is_enc_ascii_string(VALUE str, rb_encoding *enc)
{
    int encidx = rb_enc_to_index(enc);
    if (rb_enc_get_index(str) == encidx)
        return is_ascii_string(str);
    return enc_coderange_scan(str, enc) == ENC_CODERANGE_7BIT;
}

VALUE
rb_str_conv_enc_opts(VALUE str, rb_encoding *from, rb_encoding *to, int ecflags, VALUE ecopts)
{
    rb_len_t len;
    const char *ptr;
    VALUE newstr;

    if (!to) return str;
    if (!from) from = rb_enc_get(str);
    if (from == to) return str;
    if ((rb_enc_asciicompat(to) && is_enc_ascii_string(str, from)) ||
        rb_is_ascii8bit_enc(to)) {
        if (STR_ENC_GET(str) != to) {
            str = rb_str_dup(str);
            rb_enc_associate(str, to);
        }
        return str;
    }

    RSTRING_GETMEM(str, ptr, len);
    newstr = str_cat_conv_enc_opts(rb_str_buf_new(len), 0, ptr, len,
                                   from, to, ecflags, ecopts);
    if (NIL_P(newstr)) {
        /* some error, return original */
        return str;
    }
    return newstr;
}

VALUE
rb_str_cat_conv_enc_opts(VALUE newstr, rb_len_t ofs, const char *ptr, rb_len_t len,
                         rb_encoding *from, int ecflags, VALUE ecopts)
{
    rb_len_t olen;

    olen = RSTRING_LEN(newstr);
    if (ofs < -olen || olen < ofs)
        rb_raise(rb_eIndexError, "index %"PRIdLEN" out of string", ofs);
    if (ofs < 0) ofs += olen;
    if (!from) {
        STR_SET_LEN(newstr, ofs);
        return rb_str_cat(newstr, ptr, len);
    }

    rb_str_modify(newstr);
    return str_cat_conv_enc_opts(newstr, ofs, ptr, len, from,
                                 rb_enc_get(newstr),
                                 ecflags, ecopts);
}

VALUE
rb_str_initialize(VALUE str, const char *ptr, rb_len_t len, rb_encoding *enc)
{
    STR_SET_LEN(str, 0);
    rb_enc_associate(str, enc);
    rb_str_cat(str, ptr, len);
    return str;
}

static VALUE
str_cat_conv_enc_opts(VALUE newstr, rb_len_t ofs, const char *ptr, rb_len_t len,
                      rb_encoding *from, rb_encoding *to,
                      int ecflags, VALUE ecopts)
{
    rb_econv_t *ec;
    rb_econv_result_t ret;
    rb_len_t olen;
    VALUE econv_wrapper;
    const unsigned char *start, *sp;
    unsigned char *dest, *dp;
    size_t converted_output = (size_t)ofs;

    olen = rb_str_capacity(newstr);

    econv_wrapper = rb_obj_alloc(rb_cEncodingConverter);
    RBASIC_CLEAR_CLASS(econv_wrapper);
    ec = rb_econv_open_opts(from->name, to->name, ecflags, ecopts);
    if (!ec) return Qnil;
    DATA_PTR(econv_wrapper) = ec;

    sp = (unsigned char*)ptr;
    start = sp;
    while ((dest = (unsigned char*)RSTRING_PTR(newstr)),
           (dp = dest + converted_output),
           (ret = rb_econv_convert(ec, &sp, start + len, &dp, dest + olen, 0)),
           ret == econv_destination_buffer_full) {
        /* destination buffer short */
        size_t converted_input = sp - start;
        size_t rest = len - converted_input;
        converted_output = dp - dest;
        rb_str_set_len(newstr, converted_output);
        if (converted_input && converted_output &&
            rest < (RB_LEN_MAX / converted_output)) {
            rest = (rest * converted_output) / converted_input;
        }
        else {
            rest = olen;
        }
        olen += rest < 2 ? 2 : rest;
        rb_str_resize(newstr, olen);
    }
    DATA_PTR(econv_wrapper) = 0;
    RB_GC_GUARD(econv_wrapper);
    rb_econv_close(ec);
    switch (ret) {
      case econv_finished:
        len = dp - (unsigned char*)RSTRING_PTR(newstr);
        rb_str_set_len(newstr, len);
        rb_enc_associate(newstr, to);
        return newstr;

      default:
        return Qnil;
    }
}

VALUE
rb_str_conv_enc(VALUE str, rb_encoding *from, rb_encoding *to)
{
    return rb_str_conv_enc_opts(str, from, to, 0, Qnil);
}

VALUE
rb_external_str_new_with_enc(const char *ptr, rb_len_t len, rb_encoding *eenc)
{
    rb_encoding *ienc;
    VALUE str;
    const int eidx = rb_enc_to_index(eenc);

    if (!ptr) {
        return rb_enc_str_new(ptr, len, eenc);
    }

    /* ASCII-8BIT case, no conversion */
    if ((eidx == rb_ascii8bit_encindex()) ||
        (eidx == rb_usascii_encindex() && search_nonascii(ptr, ptr + len))) {
        return rb_str_new(ptr, len);
    }
    /* no default_internal or same encoding, no conversion */
    ienc = rb_default_internal_encoding();
    if (!ienc || eenc == ienc) {
        return rb_enc_str_new(ptr, len, eenc);
    }
    /* ASCII compatible, and ASCII only string, no conversion in
     * default_internal */
    if ((eidx == rb_ascii8bit_encindex()) ||
        (eidx == rb_usascii_encindex()) ||
        (rb_enc_asciicompat(eenc) && !search_nonascii(ptr, ptr + len))) {
        return rb_enc_str_new(ptr, len, ienc);
    }
    /* convert from the given encoding to default_internal */
    str = rb_enc_str_new(NULL, 0, ienc);
    /* when the conversion failed for some reason, just ignore the
     * default_internal and result in the given encoding as-is. */
    if (NIL_P(rb_str_cat_conv_enc_opts(str, 0, ptr, len, eenc, 0, Qnil))) {
        rb_str_initialize(str, ptr, len, eenc);
    }
    return str;
}

VALUE
rb_external_str_with_enc(VALUE str, rb_encoding *eenc)
{
    int eidx = rb_enc_to_index(eenc);
    if (eidx == rb_usascii_encindex() &&
        !is_ascii_string(str)) {
        rb_enc_associate_index(str, rb_ascii8bit_encindex());
        return str;
    }
    rb_enc_associate_index(str, eidx);
    return rb_str_conv_enc(str, eenc, rb_default_internal_encoding());
}

VALUE
rb_external_str_new(const char *ptr, rb_len_t len)
{
    return rb_external_str_new_with_enc(ptr, len, rb_default_external_encoding());
}

VALUE
rb_external_str_new_cstr(const char *ptr)
{
    return rb_external_str_new_with_enc(ptr, strlen(ptr), rb_default_external_encoding());
}

VALUE
rb_locale_str_new(const char *ptr, rb_len_t len)
{
    return rb_external_str_new_with_enc(ptr, len, rb_locale_encoding());
}

VALUE
rb_locale_str_new_cstr(const char *ptr)
{
    return rb_external_str_new_with_enc(ptr, strlen(ptr), rb_locale_encoding());
}

VALUE
rb_filesystem_str_new(const char *ptr, rb_len_t len)
{
    return rb_external_str_new_with_enc(ptr, len, rb_filesystem_encoding());
}

VALUE
rb_filesystem_str_new_cstr(const char *ptr)
{
    return rb_external_str_new_with_enc(ptr, strlen(ptr), rb_filesystem_encoding());
}

VALUE
rb_str_export(VALUE str)
{
    return rb_str_export_to_enc(str, rb_default_external_encoding());
}

VALUE
rb_str_export_locale(VALUE str)
{
    return rb_str_export_to_enc(str, rb_locale_encoding());
}

VALUE
rb_str_export_to_enc(VALUE str, rb_encoding *enc)
{
    return rb_str_conv_enc(str, STR_ENC_GET(str), enc);
}

static VALUE
str_replace_shared_without_enc(VALUE str2, VALUE str)
{
    const int termlen = TERM_LEN(str);
    char *ptr;
    rb_len_t len;

    RSTRING_GETMEM(str, ptr, len);
    if (str_embed_capa(str2) >= len + termlen) {
        char *ptr2 = RSTRING(str2)->as.embed.ary;
        STR_SET_EMBED(str2);
        memcpy(ptr2, RSTRING_PTR(str), len);
        TERM_FILL(ptr2+len, termlen);
    }
    else {
        VALUE root;
        if (STR_SHARED_P(str)) {
            root = RSTRING(str)->as.heap.aux.shared;
            RSTRING_GETMEM(str, ptr, len);
        }
        else {
            root = rb_str_new_frozen(str);
            RSTRING_GETMEM(root, ptr, len);
        }
        RUBY_ASSERT(OBJ_FROZEN(root));

        if (!STR_EMBED_P(str2) && !FL_TEST_RAW(str2, STR_SHARED|STR_NOFREE)) {
            if (FL_TEST_RAW(str2, STR_SHARED_ROOT)) {
                rb_fatal("about to free a possible shared root");
            }
            char *ptr2 = STR_HEAP_PTR(str2);
            if (ptr2 != ptr) {
                str_heap_free_ptr(ptr2, STR_HEAP_SIZE(str2));
            }
        }
        FL_SET(str2, STR_NOEMBED);
        RSTRING(str2)->as.heap.ptr = ptr;
        STR_SET_SHARED(str2, root);
    }

    STR_SET_LEN(str2, len);

    return str2;
}

static VALUE
str_replace_shared(VALUE str2, VALUE str)
{
    str_replace_shared_without_enc(str2, str);
    rb_enc_cr_str_exact_copy(str2, str);
    return str2;
}

static VALUE
str_new_shared(VALUE klass, VALUE str)
{
    return str_replace_shared(str_alloc_heap(klass), str);
}

VALUE
rb_str_new_shared(VALUE str)
{
    return str_new_shared(rb_obj_class(str), str);
}

VALUE
rb_str_new_frozen(VALUE orig)
{
    if (RB_FL_TEST_RAW(orig, FL_FREEZE | STR_CHILLED) == FL_FREEZE) return orig;
    return str_new_frozen(rb_obj_class(orig), orig);
}

static VALUE
rb_str_new_frozen_String(VALUE orig)
{
    if (OBJ_FROZEN(orig) && rb_obj_class(orig) == rb_cString) return orig;
    return str_new_frozen(rb_cString, orig);
}


VALUE
rb_str_frozen_bare_string(VALUE orig)
{
    if (RB_LIKELY(BARE_STRING_P(orig) && OBJ_FROZEN_RAW(orig))) return orig;
    return str_new_frozen(rb_cString, orig);
}

VALUE
rb_str_tmp_frozen_acquire(VALUE orig)
{
    if (OBJ_FROZEN_RAW(orig)) return orig;
    return str_new_frozen_buffer(0, orig, FALSE);
}

/* rb_fstring may replace the buffer of a frozen shared or non-bare string. */
static inline bool
str_no_gvl_safe_p(VALUE str)
{
    return OBJ_FROZEN_RAW(str) && BARE_STRING_P(str) &&
        !STR_EMBED_P(str) && !STR_SHARED_P(str);
}

VALUE
rb_str_no_gvl_safe_acquire(VALUE orig)
{
    if (str_no_gvl_safe_p(orig)) return orig;
    if (STR_SHARED_P(orig) &&
            !STR_EMBED_P(RSTRING(orig)->as.heap.aux.shared) &&
            !STR_EMBEDDABLE_P(RSTRING_LEN(orig), 1) &&
            (!SHARABLE_MIDDLE_SUBSTRING ||
                zero_filled(RSTRING_END(orig), TERM_LEN(orig)))) {
        return str_new_frozen_buffer(0, orig, FALSE);
    }

    VALUE str = str_alloc_heap(0);
    OBJ_FREEZE(str);
    /* Always set the STR_SHARED_ROOT to ensure it does not get re-embedded. */
    FL_SET(str, STR_SHARED_ROOT);

    rb_len_t len = RSTRING_LEN(orig);
    int termlen = TERM_LEN(orig);
    size_t capa = str_capacity(orig, termlen);

    /* If the string is embedded then we want to create a copy that is heap
     * allocated. If the string is shared then the shared root must be
     * embedded, so we want to create a copy. If the string is a shared root
     * then it must be embedded, so we want to create a copy. */
    if (STR_EMBED_P(orig) || FL_TEST_RAW(orig, STR_SHARED | STR_SHARED_ROOT | RSTRING_FSTR)) {
        /* The capacity of a shared string is its length, so copying it would
         * leave out the terminator. Write the terminator explicitly. */
        RSTRING(str)->as.heap.ptr = str_heap_alloc_buffer(capa, termlen);
        memcpy(RSTRING(str)->as.heap.ptr, RSTRING_PTR(orig), len);
        TERM_FILL(RSTRING(str)->as.heap.ptr + len, termlen);
    }
    else {
        /* orig must be heap allocated and not shared, so we can safely transfer
         * the pointer to str. */
        RSTRING(str)->as.heap.ptr = RSTRING(orig)->as.heap.ptr;
        RBASIC(str)->flags |= RBASIC(orig)->flags & STR_NOFREE;
        RBASIC(orig)->flags &= ~STR_NOFREE;
        STR_SET_SHARED(orig, str);
        /* str was just allocated here, so orig is its only child and it is
         * safe for rb_str_tmp_frozen_release to give the buffer back. */
        FL_UNSET_RAW(str, STR_BORROWED);
        if (RB_OBJ_SHAREABLE_P(orig)) {
            RB_OBJ_SET_SHAREABLE(str);
            RUBY_ASSERT((rb_gc_verify_shareable(str), 1));
        }
    }

    RSTRING(str)->len = len;
    RSTRING(str)->as.heap.aux.capa = capa + (termlen - TERM_LEN(str));

    return str;
}

void
rb_str_no_gvl_safe_release(VALUE orig, VALUE tmp)
{
    rb_str_tmp_frozen_release(orig, tmp);
}

const char *
rb_str_no_gvl_safe_ptr(VALUE str, char *buf, size_t bufsize, rb_len_t *lenp, VALUE *tmp)
{
    rb_len_t len = RSTRING_LEN(str);

    *tmp = Qfalse;
    *lenp = len;

    if (str_no_gvl_safe_p(str)) {
        return RSTRING_PTR(str);
    }
    if ((size_t)len <= bufsize) {
        memcpy(buf, RSTRING_PTR(str), len);
        return buf;
    }

    *tmp = rb_str_no_gvl_safe_acquire(str);
    *lenp = RSTRING_LEN(*tmp);
    return RSTRING_PTR(*tmp);
}

void
rb_str_tmp_frozen_release(VALUE orig, VALUE tmp)
{
    if (RBASIC_CLASS(tmp) != 0)
        return;

    if (STR_EMBED_P(tmp)) {
        RUBY_ASSERT(OBJ_FROZEN_RAW(tmp));
    }
    else if (FL_TEST_RAW(orig, STR_SHARED | STR_TMPLOCK) == STR_SHARED &&
            !OBJ_FROZEN_RAW(orig)) {
        VALUE shared = RSTRING(orig)->as.heap.aux.shared;

        if (shared == tmp &&
                !FL_TEST_RAW(tmp, STR_BORROWED) &&
                /* It's possible that orig was modified since rb_str_tmp_frozen_acquire
                 * so we should not modify orig if that happened. */
                RSTRING(orig)->as.heap.ptr == RSTRING(tmp)->as.heap.ptr &&
                RSTRING_LEN(orig) == RSTRING_LEN(tmp)) {
            /* Unshare orig since the root (tmp) only has this one child. */
            FL_UNSET_RAW(orig, STR_SHARED);
            RSTRING(orig)->as.heap.aux.capa = RSTRING(tmp)->as.heap.aux.capa + TERM_LEN(tmp) - TERM_LEN(orig);
            RBASIC(orig)->flags |= RBASIC(tmp)->flags & STR_NOFREE;
            RUBY_ASSERT(OBJ_FROZEN_RAW(tmp));

            /* Make tmp embedded and empty so it is safe for sweeping. */
            STR_SET_EMBED(tmp);
            STR_SET_LEN(tmp, 0);
        }
    }
}

static VALUE
str_new_frozen(VALUE klass, VALUE orig)
{
    return str_new_frozen_buffer(klass, orig, TRUE);
}

/* Transfers ownership of orig's buffer to a new shared root string.
 * termlen is the terminator length of the returned string, which may differ
 * from orig's terminator length when the caller does not copy the encoding.
 * The capacity is stored without the terminator, so it must be adjusted for
 * the difference to keep the buffer size (capa + termlen) unchanged. */
static VALUE
heap_str_make_shared(VALUE klass, VALUE orig, int termlen)
{
    RUBY_ASSERT(!STR_EMBED_P(orig));
    RUBY_ASSERT(!STR_SHARED_P(orig));
    RUBY_ASSERT(!RB_OBJ_SHAREABLE_P(orig));

    VALUE str = str_alloc_heap(klass);
    STR_SET_LEN(str, RSTRING_LEN(orig));
    RSTRING(str)->as.heap.ptr = RSTRING_PTR(orig);
    RSTRING(str)->as.heap.aux.capa = RSTRING(orig)->as.heap.aux.capa + TERM_LEN(orig) - termlen;
    RBASIC(str)->flags |= RBASIC(orig)->flags & STR_NOFREE;
    RBASIC(orig)->flags &= ~STR_NOFREE;
    STR_SET_SHARED(orig, str);
    if (klass == 0)
      FL_UNSET_RAW(str, STR_BORROWED);
    return str;
}

static VALUE
str_new_frozen_buffer(VALUE klass, VALUE orig, int copy_encoding)
{
    VALUE str;

    rb_len_t len = RSTRING_LEN(orig);
    rb_encoding *enc = copy_encoding ? STR_ENC_GET(orig) : rb_ascii8bit_encoding();
    int termlen = copy_encoding ? TERM_LEN(orig) : 1;

    if (STR_EMBED_P(orig) || STR_EMBEDDABLE_P(len, termlen)) {
        str = str_enc_new(klass, RSTRING_PTR(orig), len, enc);
        RUBY_ASSERT(STR_EMBED_P(str));
    }
    else {
        if (FL_TEST_RAW(orig, STR_SHARED)) {
            VALUE shared = RSTRING(orig)->as.heap.aux.shared;
            rb_len_t ofs = RSTRING(orig)->as.heap.ptr - RSTRING_PTR(shared);
            rb_len_t rest = RSTRING_LEN(shared) - ofs - RSTRING_LEN(orig);
            RUBY_ASSERT(ofs >= 0);
            RUBY_ASSERT(rest >= 0);
            RUBY_ASSERT(ofs + rest <= RSTRING_LEN(shared));
            RUBY_ASSERT(OBJ_FROZEN(shared));

            if ((ofs > 0) || (rest > 0) ||
                (klass != RBASIC(shared)->klass) ||
                ENCODING_GET(shared) != ENCODING_GET(orig)) {
                str = str_new_shared(klass, shared);
                RUBY_ASSERT(!STR_EMBED_P(str));
                RSTRING(str)->as.heap.ptr += ofs;
                STR_SET_LEN(str, RSTRING_LEN(str) - (ofs + rest));
            }
            else {
                if (RBASIC_CLASS(shared) == 0)
                    FL_SET_RAW(shared, STR_BORROWED);
                return shared;
            }
        }
        else if (STR_EMBEDDABLE_P(RSTRING_LEN(orig), TERM_LEN(orig))) {
            str = str_alloc_embed(klass, RSTRING_LEN(orig) + TERM_LEN(orig));
            STR_SET_EMBED(str);
            memcpy(RSTRING_PTR(str), RSTRING_PTR(orig), RSTRING_LEN(orig));
            STR_SET_LEN(str, RSTRING_LEN(orig));
            ENC_CODERANGE_SET(str, ENC_CODERANGE(orig));
            TERM_FILL(RSTRING_END(str), TERM_LEN(orig));
        }
        else {
            if (RB_OBJ_SHAREABLE_P(orig)) {
                str = str_enc_new(klass, RSTRING_PTR(orig), RSTRING_LEN(orig), enc);
            }
            else {
                str = heap_str_make_shared(klass, orig, termlen);
            }
        }
    }

    if (copy_encoding) rb_enc_cr_str_exact_copy(str, orig);
    OBJ_FREEZE(str);
    return str;
}

VALUE
rb_str_new_with_class(VALUE obj, const char *ptr, rb_len_t len)
{
    return str_enc_new(rb_obj_class(obj), ptr, len, STR_ENC_GET(obj));
}

static VALUE
str_new_empty_String(VALUE str)
{
    VALUE v = rb_str_new(0, 0);
    rb_enc_copy(v, str);
    return v;
}

#define STR_BUF_MIN_SIZE 63

VALUE
rb_str_buf_new(rb_len_t capa)
{
    if (STR_EMBEDDABLE_P(capa, 1)) {
        return str_alloc_embed(rb_cString, capa + 1);
    }

    VALUE str = str_alloc_heap(rb_cString);

    RSTRING(str)->as.heap.aux.capa = capa;
    RSTRING(str)->as.heap.ptr = str_heap_alloc_buffer(capa, 1);
    RSTRING(str)->as.heap.ptr[0] = '\0';

    return str;
}

VALUE
rb_str_buf_new_cstr(const char *ptr)
{
    VALUE str;
    rb_len_t len = strlen(ptr);

    str = rb_str_buf_new(len);
    rb_str_buf_cat(str, ptr, len);

    return str;
}

VALUE
rb_str_tmp_new(rb_len_t len)
{
    return str_new(0, 0, len);
}

void
rb_str_free(VALUE str)
{
    if (STR_EMBED_P(str)) {
        RB_DEBUG_COUNTER_INC(obj_str_embed);
    }
    else if (FL_TEST(str, STR_SHARED | STR_NOFREE)) {
        (void)RB_DEBUG_COUNTER_INC_IF(obj_str_shared, FL_TEST(str, STR_SHARED));
        (void)RB_DEBUG_COUNTER_INC_IF(obj_str_shared, FL_TEST(str, STR_NOFREE));
    }
    else {
        RB_DEBUG_COUNTER_INC(obj_str_ptr);
        str_heap_free(str);
    }
}

size_t
rb_str_memsize(VALUE str)
{
    if (FL_TEST(str, STR_NOEMBED|STR_SHARED|STR_NOFREE) == STR_NOEMBED) {
        return STR_HEAP_SIZE(str);
    }
    else {
        return 0;
    }
}

VALUE
rb_str_to_str(VALUE str)
{
    return rb_convert_type_with_id(str, T_STRING, "String", idTo_str);
}

static inline void str_discard(VALUE str);
static void str_shared_replace(VALUE str, VALUE str2);

void
rb_str_shared_replace(VALUE str, VALUE str2)
{
    if (str != str2) str_shared_replace(str, str2);
}

static void
str_shared_replace(VALUE str, VALUE str2)
{
    rb_encoding *enc;
    int cr;
    int termlen;

    RUBY_ASSERT(str2 != str);
    enc = STR_ENC_GET(str2);
    cr = ENC_CODERANGE(str2);
    str_discard(str);
    termlen = rb_enc_mbminlen(enc);

    STR_SET_LEN(str, RSTRING_LEN(str2));

    if (str_embed_capa(str) >= RSTRING_LEN(str2) + termlen) {
        STR_SET_EMBED(str);
        memcpy(RSTRING_PTR(str), RSTRING_PTR(str2), (size_t)RSTRING_LEN(str2) + termlen);
    }
    else {
        if (STR_EMBED_P(str2)) {
            RUBY_ASSERT(!FL_TEST(str2, STR_SHARED));
            rb_len_t len = RSTRING_LEN(str2);
            RUBY_ASSERT(len + termlen <= str_embed_capa(str2));

            char *new_ptr = str_heap_alloc_buffer(len, termlen);
            memcpy(new_ptr, RSTRING(str2)->as.embed.ary, len + termlen);
            RSTRING(str2)->as.heap.ptr = new_ptr;
            STR_SET_LEN(str2, len);
            RSTRING(str2)->as.heap.aux.capa = len;
            STR_SET_NOEMBED(str2);
        }

        STR_SET_NOEMBED(str);
        FL_UNSET(str, STR_SHARED);
        RSTRING(str)->as.heap.ptr = RSTRING_PTR(str2);

        if (FL_TEST(str2, STR_SHARED)) {
            VALUE shared = RSTRING(str2)->as.heap.aux.shared;
            STR_SET_SHARED(str, shared);
        }
        else {
            RSTRING(str)->as.heap.aux.capa = RSTRING(str2)->as.heap.aux.capa;
        }

        /* abandon str2 */
        STR_SET_EMBED(str2);
        RSTRING_PTR(str2)[0] = 0;
        STR_SET_LEN(str2, 0);
    }

    // We used str2's termlen above so we set enc raw
    // to avoid adjusting it based on str1's old enc.
    rb_enc_raw_set(str, enc);
    ENC_CODERANGE_SET(str, cr);
}

VALUE
rb_obj_as_string(VALUE obj)
{
    VALUE str;

    if (RB_TYPE_P(obj, T_STRING)) {
        return obj;
    }
    str = rb_funcall(obj, idTo_s, 0);
    return rb_obj_as_string_result(str, obj);
}

VALUE
rb_obj_as_string_result(VALUE str, VALUE obj)
{
    if (!RB_TYPE_P(str, T_STRING))
        return rb_any_to_s(obj);
    return str;
}

static VALUE
str_replace(VALUE str, VALUE str2)
{
    rb_len_t len;

    len = RSTRING_LEN(str2);
    if (STR_SHARED_P(str2)) {
        VALUE shared = RSTRING(str2)->as.heap.aux.shared;
        RUBY_ASSERT(OBJ_FROZEN(shared));
        STR_SET_NOEMBED(str);
        STR_SET_LEN(str, len);
        RSTRING(str)->as.heap.ptr = RSTRING_PTR(str2);
        STR_SET_SHARED(str, shared);
        rb_enc_cr_str_exact_copy(str, str2);
    }
    else {
        str_replace_shared(str, str2);
    }

    return str;
}

static inline VALUE
ec_str_alloc_embed(struct rb_execution_context_struct *ec, VALUE klass, size_t capa)
{
    size_t size = rb_str_embed_size(capa, 0);
    RUBY_ASSERT(size > 0);
    RUBY_ASSERT(rb_gc_size_allocatable_p(size));

    EC_NEWOBJ_OF(str, struct RString, klass, T_STRING, size, ec);

    str->len = 0;

    return (VALUE)str;
}

static inline VALUE
ec_str_alloc_heap(struct rb_execution_context_struct *ec, VALUE klass)
{
    EC_NEWOBJ_OF(str, struct RString, klass, T_STRING | STR_NOEMBED, sizeof(struct RString), ec);

    str->as.heap.aux.capa = 0;
    str->as.heap.ptr = NULL;

    return (VALUE)str;
}

static inline void
str_duplicate_setup_encoding(VALUE str, VALUE dup, VALUE flags)
{
    int encidx = 0;
    if ((flags & ENCODING_MASK) == (ENCODING_INLINE_MAX<<ENCODING_SHIFT)) {
        encidx = rb_enc_get_index(str);
        flags &= ~ENCODING_MASK;
    }
    FL_SET_RAW(dup, flags & ~FL_FREEZE);
    if (encidx) rb_enc_associate_index(dup, encidx);
}

static const VALUE flag_mask = ENC_CODERANGE_MASK | ENCODING_MASK | FL_FREEZE;

static inline void
str_duplicate_setup_embed(VALUE klass, VALUE str, VALUE dup)
{
    VALUE flags = FL_TEST_RAW(str, flag_mask);
    rb_len_t len = RSTRING_LEN(str);

    RUBY_ASSERT(STR_EMBED_P(dup));
    RUBY_ASSERT(str_embed_capa(dup) >= len + TERM_LEN(str));
    MEMCPY(RSTRING(dup)->as.embed.ary, RSTRING(str)->as.embed.ary, char, len + TERM_LEN(str));
    STR_SET_LEN(dup, RSTRING_LEN(str));
    str_duplicate_setup_encoding(str, dup, flags);
}

static inline void
str_duplicate_setup_heap(VALUE klass, VALUE str, VALUE dup)
{
    VALUE flags = FL_TEST_RAW(str, flag_mask);
    VALUE root = str;
    if (FL_TEST_RAW(str, STR_SHARED)) {
        root = RSTRING(str)->as.heap.aux.shared;
    }
    else if (UNLIKELY(!OBJ_FROZEN_RAW(str))) {
        root = str = str_new_frozen(klass, str);
        flags = FL_TEST_RAW(str, flag_mask);
    }
    RUBY_ASSERT(!STR_SHARED_P(root));
    RUBY_ASSERT(RB_OBJ_FROZEN_RAW(root));

    RSTRING(dup)->as.heap.ptr = RSTRING_PTR(str);
    FL_SET_RAW(dup, RSTRING_NOEMBED);
    STR_SET_SHARED(dup, root);
    flags |= RSTRING_NOEMBED | STR_SHARED;

    STR_SET_LEN(dup, RSTRING_LEN(str));
    str_duplicate_setup_encoding(str, dup, flags);
}

static inline VALUE
str_duplicate(VALUE klass, VALUE str)
{
    VALUE dup;
    if (STR_EMBED_P(str) && rb_str_embed_size(RSTRING_LEN(str), 1) <= STR_COPY_MAX_EMBED_SIZE) {
        dup = str_alloc_embed(klass, RSTRING_LEN(str) + TERM_LEN(str));

        str_duplicate_setup_embed(klass, str, dup);
    }
    else {
        dup = str_alloc_heap(klass);

        str_duplicate_setup_heap(klass, str, dup);
    }

    return dup;
}

VALUE
rb_str_dup(VALUE str)
{
    return str_duplicate(rb_obj_class(str), str);
}

/* :nodoc: */
VALUE
rb_str_dup_m(VALUE str)
{
    if (LIKELY(BARE_STRING_P(str))) {
        return str_duplicate(rb_cString, str);
    }
    else {
        return rb_obj_dup(str);
    }
}

VALUE
rb_str_resurrect(VALUE str)
{
    RUBY_DTRACE_CREATE_HOOK(STRING, RSTRING_LEN(str));
    return str_duplicate(rb_cString, str);
}

VALUE
rb_ec_str_resurrect(struct rb_execution_context_struct *ec, VALUE str, bool chilled)
{
    RUBY_DTRACE_CREATE_HOOK(STRING, RSTRING_LEN(str));
    VALUE new_str, klass = rb_cString;

    if (!(chilled && RTEST(rb_ivar_defined(str, id_debug_created_info))) && STR_EMBED_P(str)) {
        new_str = ec_str_alloc_embed(ec, klass, RSTRING_LEN(str) + TERM_LEN(str));
        str_duplicate_setup_embed(klass, str, new_str);
    }
    else {
        new_str = ec_str_alloc_heap(ec, klass);
        str_duplicate_setup_heap(klass, str, new_str);
    }
    if (chilled) {
        FL_SET_RAW(new_str, STR_CHILLED);
    }
    return new_str;
}

#if USE_ZJIT
bool
rb_zjit_str_resurrect_fastpath(VALUE str, bool chilled, size_t *size_out,
                               VALUE *flags_out,
                               rb_len_t *len_out, size_t *byte_size_out)
{
    if (chilled && RTEST(rb_ivar_defined(str, id_debug_created_info))) return false;

    if (!STR_EMBED_P(str)) return false;

    rb_len_t len = RSTRING_LEN(str);
    rb_len_t termlen = TERM_LEN(str);
    size_t size = rb_str_embed_size(len + termlen, 0);
    if (!rb_gc_size_allocatable_p(size)) return false;

    VALUE flags = FL_TEST_RAW(str, flag_mask);

    if ((flags & ENCODING_MASK) == ((VALUE)ENCODING_INLINE_MAX << ENCODING_SHIFT)) {
        return false;
    }

    flags &= ~FL_FREEZE;
    flags |= T_STRING;
    if (chilled) flags |= STR_CHILLED;

    *size_out = size;
    *flags_out = flags;
    *len_out = len;
    *byte_size_out = (size_t)(len + termlen);
    return true;
}
#endif

VALUE
rb_str_with_debug_created_info(VALUE str, VALUE path, int line)
{
    VALUE debug_info = rb_ary_new_from_args(2, path, INT2NUM(line));
    if (OBJ_FROZEN_RAW(str)) str = rb_str_dup(str);
    rb_ivar_set(str, id_debug_created_info, rb_ary_freeze(debug_info));
    FL_SET_RAW(str, STR_CHILLED);
    return rb_str_freeze(str);
}

static VALUE
str_init(VALUE str, VALUE orig, VALUE venc, VALUE vcapa)
{
    orig = UNDEF_P(orig) ? 0 : StringValue(orig);

    rb_len_t capa = NUM2LEN(vcapa);
    if (capa < 0) {
        capa = 0;
    }

    rb_encoding *enc = UNDEF_P(venc) ? 0 : rb_to_encoding(venc);

    if (capa || enc) {
        if (capa) {
            rb_len_t len = 0;
            int termlen;

            str_modifiable(str);
            if (capa < STR_BUF_MIN_SIZE) {
                capa = STR_BUF_MIN_SIZE;
            }
            if (orig) {
                len = RSTRING_LEN(orig);
                if (capa < len) {
                    capa = len;
                }
                if (orig == str) orig = 0;
            }
            termlen = enc ? rb_enc_mbminlen(enc) : TERM_LEN(orig ? orig : str);

            const size_t size = (size_t)capa + termlen;

            if (STR_EMBED_P(str) && (size_t)str_embed_capa(str) >= size) {
                // noop
            }
            else if (STR_EMBED_P(str) || FL_TEST(str, STR_SHARED|STR_NOFREE)) {
                const char *const old_ptr = RSTRING_PTR(str);
                const size_t osize = RSTRING_LEN(str) + TERM_LEN(str);
                char *new_ptr = str_heap_alloc_buffer(capa, termlen);
                if (STR_EMBED_P(str)) RUBY_ASSERT((rb_len_t)osize <= str_embed_capa(str));
                memcpy(new_ptr, old_ptr, osize < size ? osize : size);
                FL_UNSET_RAW(str, STR_SHARED|STR_NOFREE);
                RSTRING(str)->as.heap.ptr = new_ptr;
                RSTRING(str)->as.heap.aux.capa = capa;
                FL_SET(str, STR_NOEMBED);
            }
            else if (STR_HEAP_SIZE(str) != (size_t)capa + termlen) {
                str_heap_realloc(str, capa, termlen);
            }
            if (!STR_EMBED_P(str)) {
                RSTRING(str)->as.heap.aux.capa = capa;
            }
            STR_SET_LEN(str, len);
            char *buf = RSTRING_PTR(str);
            TERM_FILL(buf + len, termlen);
            if (orig) {
                memcpy(buf, RSTRING_PTR(orig), len);
                if (!enc || rb_enc_get(orig) == enc) {
                    rb_enc_cr_str_exact_copy(str, orig);
                    enc = 0;
                }
            }
        }
        else if (orig) {
            rb_str_replace(str, orig);
        }
        if (enc) {
            str_modifiable(str);
            if (capa) {
                /* the buffer is already sized for enc's terminator */
                rb_enc_raw_set(str, enc);
            }
            else {
                rb_enc_associate(str, enc);
            }
            ENC_CODERANGE_CLEAR(str);
        }
    }
    else if (orig) {
        rb_str_replace(str, orig);
    }
    return str;
}

static VALUE
rb_str_init(rb_execution_context_t *ec, VALUE str, VALUE orig, VALUE venc, VALUE vcapa)
{
    if (UNSET_P(orig)) orig = Qundef;
    if (UNSET_P(venc)) venc = Qundef;

    return str_init(str, orig, venc, vcapa);
}

VALUE
rb_str_alloc_enc_capa(VALUE klass, VALUE encoding, VALUE capacity)
{
    rb_len_t capa = 0;
    if (FIXNUM_P(capacity)) {
        capa = NUM2LEN(capacity);
        if (capa < 0) capa = 0;
    }

    rb_encoding *enc = rb_ascii8bit_encoding();
    int termlen = 1;
    if (!UNDEF_P(encoding) && !NIL_P(encoding)) {
        enc = rb_to_encoding(encoding);
        termlen = rb_enc_mbmaxlen(enc);
    }

    RUBY_DTRACE_CREATE_HOOK(STRING, capa);

    if (STR_EMBEDDABLE_P(capa, termlen)) {
        return str_alloc_embed(klass, capa + termlen);
    }

    VALUE str = str_alloc_heap(klass);

    RSTRING(str)->as.heap.aux.capa = capa;
    RSTRING(str)->as.heap.ptr = str_heap_alloc_buffer(capa, 1);
    RSTRING(str)->as.heap.ptr[0] = '\0';

    return str;
}
/* :nodoc: */
VALUE
rb_str_s_new(int argc, VALUE *argv, VALUE klass)
{
    if (klass != rb_cString) {
        return rb_class_new_instance_pass_kw(argc, argv, klass);
    }

    VALUE venc = Qundef;
    VALUE vcapa = INT2FIX(0);

    VALUE orig, opt;
    int n = rb_scan_args(argc, argv, "01:", &orig, &opt);
    if (n == 0) orig = Qundef;

    if (!NIL_P(opt)) {
        ID keyword_ids[2] = {idEncoding, idCapacity};
        VALUE kwargs[2];
        rb_get_kwargs(opt, keyword_ids, 0, 2, kwargs);
        venc = kwargs[0];
        if (!UNDEF_P(kwargs[1])) {
            vcapa = kwargs[1];
        }
    }

    VALUE str = rb_str_alloc_enc_capa(klass, venc, vcapa);
    str_init(str, orig, venc, vcapa);
    return str;
}

#ifdef NONASCII_MASK
#define is_utf8_lead_byte(c) (((c)&0xC0) != 0x80)

/*
 * UTF-8 leading bytes have either 0xxxxxxx or 11xxxxxx
 * bit representation. (see https://en.wikipedia.org/wiki/UTF-8)
 * Therefore, the following pseudocode can detect UTF-8 leading bytes.
 *
 * if (!(byte & 0x80))
 *   byte |= 0x40;          // turn on bit6
 * return ((byte>>6) & 1);  // bit6 represent whether this byte is leading or not.
 *
 * This function calculates whether a byte is leading or not for all bytes
 * in the argument word by concurrently using the above logic, and then
 * adds up the number of leading bytes in the word.
 */
static inline uintptr_t
count_utf8_lead_bytes_with_word(const uintptr_t *s)
{
    uintptr_t d = *s;

    /* Transform so that bit0 indicates whether we have a UTF-8 leading byte or not. */
    d = (d>>6) | (~d>>7);
    d &= NONASCII_MASK >> 7;

    /* Gather all bytes. */
#if defined(HAVE_BUILTIN___BUILTIN_POPCOUNT) && defined(__POPCNT__)
    /* use only if it can use POPCNT */
    return rb_popcount_intptr(d);
#else
    d += (d>>8);
    d += (d>>16);
# if SIZEOF_VOIDP == 8
    d += (d>>32);
# endif
    return (d&0xF);
#endif
}
#endif

static inline rb_len_t
enc_strlen(const char *p, const char *e, rb_encoding *enc, int cr)
{
    rb_len_t c;
    const char *q;

    if (rb_enc_mbmaxlen(enc) == rb_enc_mbminlen(enc)) {
        rb_len_t diff = (rb_len_t)(e - p);
        return diff / rb_enc_mbminlen(enc) + !!(diff % rb_enc_mbminlen(enc));
    }
#ifdef NONASCII_MASK
    else if (cr == ENC_CODERANGE_VALID && enc == rb_utf8_encoding()) {
        uintptr_t len = 0;
        if ((int)sizeof(uintptr_t) * 2 < e - p) {
            const uintptr_t *s, *t;
            const uintptr_t lowbits = sizeof(uintptr_t) - 1;
            s = (const uintptr_t*)(~lowbits & ((uintptr_t)p + lowbits));
            t = (const uintptr_t*)(~lowbits & (uintptr_t)e);
            while (p < (const char *)s) {
                if (is_utf8_lead_byte(*p)) len++;
                p++;
            }
            while (s < t) {
                len += count_utf8_lead_bytes_with_word(s);
                s++;
            }
            p = (const char *)s;
        }
        while (p < e) {
            if (is_utf8_lead_byte(*p)) len++;
            p++;
        }
        return (rb_len_t)len;
    }
#endif
    else if (rb_enc_asciicompat(enc)) {
        c = 0;
        if (ENC_CODERANGE_CLEAN_P(cr)) {
            while (p < e) {
                q = search_nonascii(p, e);
                if (!q)
                    return c + (e - p);
                c += q - p;
                p = q;
                p += rb_enc_fast_mbclen(p, e, enc);
                c++;
            }
        }
        else {
            while (p < e) {
                q = search_nonascii(p, e);
                if (!q)
                    return c + (e - p);
                c += q - p;
                p = q;
                p += rb_enc_mbclen(p, e, enc);
                c++;
            }
        }
        return c;
    }

    for (c=0; p<e; c++) {
        p += rb_enc_mbclen(p, e, enc);
    }
    return c;
}

rb_len_t
rb_enc_strlen(const char *p, const char *e, rb_encoding *enc)
{
    return enc_strlen(p, e, enc, ENC_CODERANGE_UNKNOWN);
}

/* To get strlen with cr
 * Note that given cr is not used.
 */
rb_len_t
rb_enc_strlen_cr(const char *p, const char *e, rb_encoding *enc, int *cr)
{
    rb_len_t c;
    const char *q;
    int ret;

    *cr = 0;
    if (rb_enc_mbmaxlen(enc) == rb_enc_mbminlen(enc)) {
        rb_len_t diff = (rb_len_t)(e - p);
        return diff / rb_enc_mbminlen(enc) + !!(diff % rb_enc_mbminlen(enc));
    }
    else if (rb_enc_asciicompat(enc)) {
        c = 0;
        while (p < e) {
            q = search_nonascii(p, e);
            if (!q) {
                if (!*cr) *cr = ENC_CODERANGE_7BIT;
                return c + (e - p);
            }
            c += q - p;
            p = q;
            ret = rb_enc_precise_mbclen(p, e, enc);
            if (MBCLEN_CHARFOUND_P(ret)) {
                *cr |= ENC_CODERANGE_VALID;
                p += MBCLEN_CHARFOUND_LEN(ret);
            }
            else {
                *cr = ENC_CODERANGE_BROKEN;
                p++;
            }
            c++;
        }
        if (!*cr) *cr = ENC_CODERANGE_7BIT;
        return c;
    }

    for (c=0; p<e; c++) {
        ret = rb_enc_precise_mbclen(p, e, enc);
        if (MBCLEN_CHARFOUND_P(ret)) {
            *cr |= ENC_CODERANGE_VALID;
            p += MBCLEN_CHARFOUND_LEN(ret);
        }
        else {
            *cr = ENC_CODERANGE_BROKEN;
            if (p + rb_enc_mbminlen(enc) <= e)
                p += rb_enc_mbminlen(enc);
            else
                p = e;
        }
    }
    if (!*cr) *cr = ENC_CODERANGE_VALID;
    return c;
}

/* enc must be str's enc or rb_enc_check(str, str2) */
static rb_len_t
str_strlen(VALUE str, rb_encoding *enc)
{
    const char *p, *e;
    int cr;

    if (single_byte_optimizable(str)) return RSTRING_LEN(str);
    if (!enc) enc = STR_ENC_GET(str);
    p = RSTRING_PTR(str);
    e = RSTRING_END(str);
    cr = ENC_CODERANGE(str);

    if (cr == ENC_CODERANGE_UNKNOWN) {
        rb_len_t n = rb_enc_strlen_cr(p, e, enc, &cr);
        /* enc can be another encoding compatible with str's (rb_enc_check),
         * and the coderange in that one isn't str's. */
        if (cr && enc == STR_ENC_GET(str)) str_memoize_coderange(str, cr);
        return n;
    }
    else {
        return enc_strlen(p, e, enc, cr);
    }
}

rb_len_t
rb_str_strlen(VALUE str)
{
    return str_strlen(str, NULL);
}

/*
 *  call-seq:
 *    length -> integer
 *
 *  Returns the count of characters (not bytes) in +self+:
 *
 *    'foo'.length        # => 3
 *    'こんにちは'.length  # => 5
 *
 *  Contrast with String#bytesize:
 *
 *    'foo'.bytesize        # => 3
 *    'こんにちは'.bytesize  # => 15
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

VALUE
rb_str_length(VALUE str)
{
    return LEN2NUM(str_strlen(str, NULL));
}

/*
 *  call-seq:
 *    bytesize -> integer
 *
 *  Returns the count of bytes in +self+.
 *
 *  Note that the byte count may be different from the character count (returned by #size):
 *
 *    s = 'foo'
 *    s.bytesize # => 3
 *    s.size     # => 3
 *    s = 'こんにちは'
 *    s.bytesize # => 15
 *    s.size     # => 5
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

VALUE
rb_str_bytesize(VALUE str)
{
    return LEN2NUM(RSTRING_LEN(str));
}

/*
 *  call-seq:
 *    empty? -> true or false
 *
 *  Returns whether the length of +self+ is zero:
 *
 *    'hello'.empty? # => false
 *    ' '.empty? # => false
 *    ''.empty? # => true
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_empty(VALUE str)
{
    return RBOOL(RSTRING_LEN(str) == 0);
}

/* The coderange str contributes when its bytes are joined into a string in
 * enc. An empty string contributes nothing, though in an encoding that is
 * not ASCII compatible its own coderange is VALID, not 7BIT. */
static inline int
str_part_coderange(VALUE str, rb_encoding *enc)
{
    if (RSTRING_LEN(str) == 0 && STR_ENC_GET(str) != enc) return ENC_CODERANGE_7BIT;
    return ENC_CODERANGE(str);
}

/*
 *  call-seq:
 *    self + other_string -> new_string
 *
 *  Returns a new string containing +other_string+ concatenated to +self+:
 *
 *    'Hello from ' + self.to_s # => "Hello from main"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

VALUE
rb_str_plus(VALUE str1, VALUE str2)
{
    VALUE str3;
    rb_encoding *enc;
    const char *ptr1, *ptr2;
    char *ptr3;
    rb_len_t len1, len2;
    int termlen;

    StringValue(str2);
    enc = rb_enc_check_str(str1, str2);
    RSTRING_GETMEM(str1, ptr1, len1);
    RSTRING_GETMEM(str2, ptr2, len2);
    termlen = rb_enc_mbminlen(enc);
    if (len1 > RB_LEN_MAX - len2) {
        rb_raise(rb_eArgError, "string size too big");
    }
    str3 = str_enc_new(rb_cString, 0, len1+len2, enc);
    ptr3 = RSTRING_PTR(str3);
    memcpy(ptr3, ptr1, len1);
    memcpy(ptr3+len1, ptr2, len2);
    TERM_FILL(&ptr3[len1+len2], termlen);

    ENCODING_CODERANGE_SET(str3, rb_enc_to_index(enc),
                           ENC_CODERANGE_AND(str_part_coderange(str1, enc),
                                             str_part_coderange(str2, enc)));
    RB_GC_GUARD(str1);
    RB_GC_GUARD(str2);
    return str3;
}

/* A variant of rb_str_plus that does not raise but return Qundef instead. */
VALUE
rb_str_opt_plus(VALUE str1, VALUE str2)
{
    RUBY_ASSERT(RBASIC_CLASS(str1) == rb_cString);
    RUBY_ASSERT(RBASIC_CLASS(str2) == rb_cString);
    rb_len_t len1, len2;
    MAYBE_UNUSED(char) *ptr1, *ptr2;
    RSTRING_GETMEM(str1, ptr1, len1);
    RSTRING_GETMEM(str2, ptr2, len2);
    int enc1 = rb_enc_get_index(str1);
    int enc2 = rb_enc_get_index(str2);

    if (enc1 < 0) {
        return Qundef;
    }
    else if (enc2 < 0) {
        return Qundef;
    }
    else if (enc1 != enc2) {
        return Qundef;
    }
    else if (len1 > RB_LEN_MAX - len2) {
        return Qundef;
    }
    else {
        return rb_str_plus(str1, str2);
    }

}

/*
 *  call-seq:
 *    self * n -> new_string
 *
 *  Returns a new string containing +n+ copies of +self+:
 *
 *    'Ho!' * 3 # => "Ho!Ho!Ho!"
 *    'No!' * 0 # => ""
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

VALUE
rb_str_times(VALUE str, VALUE times)
{
    VALUE str2;
    rb_len_t n, len;
    char *ptr2;
    int termlen;

    if (times == INT2FIX(1)) {
        return str_duplicate(rb_cString, str);
    }
    if (times == INT2FIX(0)) {
        str2 = str_alloc_embed(rb_cString, 0);
        rb_enc_copy(str2, str);
        return str2;
    }
    len = NUM2LEN(times);
    if (len < 0) {
        rb_raise(rb_eArgError, "negative argument");
    }
    if (RSTRING_LEN(str) == 1 && RSTRING_PTR(str)[0] == 0) {
        if (STR_EMBEDDABLE_P(len, 1)) {
            str2 = str_alloc_embed(rb_cString, len + 1);
            memset(RSTRING_PTR(str2), 0, len + 1);
        }
        else {
            str2 = str_alloc_heap(rb_cString);
            RSTRING(str2)->as.heap.aux.capa = len;
            RSTRING(str2)->as.heap.ptr = str_heap_calloc_buffer(len, 1);
        }
        STR_SET_LEN(str2, len);
        rb_enc_copy(str2, str);
        return str2;
    }
    if (len && RB_LEN_MAX/len <  RSTRING_LEN(str)) {
        rb_raise(rb_eArgError, "argument too big");
    }

    len *= RSTRING_LEN(str);
    termlen = TERM_LEN(str);
    str2 = str_enc_new(rb_cString, 0, len, STR_ENC_GET(str));
    ptr2 = RSTRING_PTR(str2);
    if (len) {
        n = RSTRING_LEN(str);
        memcpy(ptr2, RSTRING_PTR(str), n);
        while (n <= len/2) {
            memcpy(ptr2 + n, ptr2, n);
            n *= 2;
        }
        memcpy(ptr2 + n, ptr2, len-n);
    }
    STR_SET_LEN(str2, len);
    TERM_FILL(&ptr2[len], termlen);
    rb_enc_cr_str_copy_for_substr(str2, str);

    return str2;
}

/*
 *  call-seq:
 *    self % object -> new_string
 *
 *  Returns the result of formatting +object+ into the format specifications
 *  contained in +self+
 *  (see {Format Specifications}[rdoc-ref:language/format_specifications.rdoc]):
 *
 *    '%05d' % 123 # => "00123"
 *
 *  If +self+ contains multiple format specifications,
 *  +object+ must be an array or hash containing the objects to be formatted:
 *
 *    '%-5s: %016x' % [ 'ID', self.object_id ]                # => "ID   : 00002b054ec93168"
 *    'foo = %{foo}' % {foo: 'bar'}                           # => "foo = bar"
 *    'foo = %{foo}, baz = %{baz}' % {foo: 'bar', baz: 'bat'} # => "foo = bar, baz = bat"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_format_m(VALUE str, VALUE arg)
{
    VALUE tmp = rb_check_array_type(arg);

    if (!NIL_P(tmp)) {
        VALUE result = rb_str_format_ary(RARRAY_LENINT(tmp), RARRAY_CONST_PTR(tmp), str, tmp);
        RB_GC_GUARD(tmp);
        return result;
    }
    return rb_str_format(1, &arg, str);
}

static inline void
rb_check_lockedtmp(VALUE str)
{
    if (FL_TEST(str, STR_TMPLOCK)) {
        rb_raise(rb_eRuntimeError, "can't modify string; temporarily locked");
    }
}

static inline void
str_modifiable(VALUE str)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    if (RB_UNLIKELY(FL_ANY_RAW(str, STR_UNMODIFIABLE_MASK))) {
        if (CHILLED_STRING_P(str)) {
            CHILLED_STRING_MUTATED(str);
        }
        rb_check_lockedtmp(str);
        rb_check_frozen(str);
    }
}

static inline int
str_dependent_p(VALUE str)
{
    if (STR_EMBED_P(str) || !FL_TEST(str, STR_SHARED|STR_NOFREE)) {
        return FALSE;
    }
    else {
        return TRUE;
    }
}

static inline int
str_independent(VALUE str)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    if (RB_UNLIKELY(FL_ANY_RAW(str, STR_DEPENDANT_MASK))) {
        str_modifiable(str);
        return !str_dependent_p(str);
    }
    return TRUE;
}

static void
str_make_independent_expand(VALUE str, rb_len_t len, rb_len_t expand, const int termlen)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    char *ptr;
    char *oldptr;
    rb_len_t capa = len + expand;

    if (len > capa) len = capa;

    if (!STR_EMBED_P(str) && str_embed_capa(str) >= capa + termlen) {
        RUBY_ASSERT(FL_TEST_RAW(str, STR_SHARED|STR_NOFREE) || !RSTRING(str)->as.heap.ptr);
        ptr = RSTRING(str)->as.heap.ptr;
        STR_SET_EMBED(str);
        memcpy(RSTRING(str)->as.embed.ary, ptr, len);
        TERM_FILL(RSTRING(str)->as.embed.ary + len, termlen);
        STR_SET_LEN(str, len);
        return;
    }

    ptr = str_heap_alloc_buffer(capa, termlen);
    oldptr = RSTRING_PTR(str);
    if (oldptr) {
        memcpy(ptr, oldptr, len);
    }
    if (FL_TEST_RAW(str, STR_NOEMBED|STR_NOFREE|STR_SHARED) == STR_NOEMBED) {
        str_heap_free_ptr(oldptr, STR_HEAP_SIZE(str));
    }
    STR_SET_NOEMBED(str);
    FL_UNSET(str, STR_SHARED|STR_NOFREE);
    TERM_FILL(ptr + len, termlen);
    RSTRING(str)->as.heap.ptr = ptr;
    STR_SET_LEN(str, len);
    RSTRING(str)->as.heap.aux.capa = capa;
}

void
rb_str_modify(VALUE str)
{
    if (!str_independent(str))
        str_make_independent(str);
    ENC_CODERANGE_CLEAR(str);
}

void
rb_str_modify_expand(VALUE str, rb_len_t expand)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    int independent = str_independent(str);
    int termlen = TERM_LEN(str);
    rb_len_t len = RSTRING_LEN(str);

    if (expand < 0) {
        rb_raise(rb_eArgError, "negative expanding string size");
    }
    if (expand > RB_LEN_MAX - termlen - len) {
        rb_raise(rb_eArgError, "string size too big");
    }

    if (!independent) {
        str_make_independent_expand(str, len, expand, termlen);
    }
    else if (expand > 0 && str_capacity(str, termlen) < (size_t)(len + expand)) {
        RESIZE_CAPA_TERM(str, len + expand, termlen);
    }
    ENC_CODERANGE_CLEAR(str);
}

/* As rb_str_modify(), but don't clear coderange */
static void
str_modify_keep_cr(VALUE str)
{
    if (!str_independent(str))
        str_make_independent(str);
    if (ENC_CODERANGE(str) == ENC_CODERANGE_BROKEN)
        /* Force re-scan later */
        ENC_CODERANGE_CLEAR(str);
}

static inline void
str_discard(VALUE str)
{
    str_modifiable(str);
    if (!STR_EMBED_P(str) && !FL_TEST(str, STR_SHARED|STR_NOFREE)) {
        str_heap_free(str);
        RSTRING(str)->as.heap.ptr = 0;
        STR_SET_LEN(str, 0);
    }
}

void
rb_must_asciicompat(VALUE str)
{
    int encindex = rb_enc_get_index(str);

    if (RB_UNLIKELY(encindex == -1)) {
        rb_raise(rb_eTypeError, "not encoding capable object");
    }

    if (RB_LIKELY(rb_str_encindex_fastpath(encindex))) {
        return;
    }

    rb_encoding *enc = rb_enc_from_index(encindex);
    if (!rb_enc_asciicompat(enc)) {
        rb_raise(rb_eEncCompatError, "ASCII incompatible encoding: %s", rb_enc_name(enc));
    }
}

VALUE
rb_string_value(volatile VALUE *ptr)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    VALUE s = *ptr;
    if (!RB_TYPE_P(s, T_STRING)) {
        s = rb_str_to_str(s);
        *ptr = s;
    }
    return s;
}

char *
rb_string_value_ptr(volatile VALUE *ptr)
{
    VALUE str = rb_string_value(ptr);
    return RSTRING_PTR(str);
}

static const char *
str_null_char(const char *s, rb_len_t len, const int minlen, rb_encoding *enc)
{
    const char *e = s + len;

    for (; s + minlen <= e; s += rb_enc_mbclen(s, e, enc)) {
        if (zero_filled(s, minlen)) return s;
    }
    return 0;
}

static char *
str_fill_term(VALUE str, char *s, rb_len_t len, int termlen)
{
    /* This function assumes that (capa + termlen) bytes of memory
     * is allocated, like many other functions in this file.
     */
    if (str_dependent_p(str)) {
        if (!zero_filled(s + len, termlen))
            str_make_independent_expand(str, len, 0L, termlen);
    }
    else {
        TERM_FILL(s + len, termlen);
        return s;
    }
    return RSTRING_PTR(str);
}

void
rb_str_change_terminator_length(VALUE str, const int oldtermlen, const int termlen)
{
    rb_len_t capa = str_capacity(str, oldtermlen) + oldtermlen;
    rb_len_t len = RSTRING_LEN(str);

    RUBY_ASSERT(capa >= len);
    if (capa - len < termlen) {
        rb_check_lockedtmp(str);
        str_make_independent_expand(str, len, 0L, termlen);
    }
    else if (str_dependent_p(str)) {
        if (termlen > oldtermlen)
            str_make_independent_expand(str, len, 0L, termlen);
    }
    else {
        if (!STR_EMBED_P(str)) {
            /* modify capa instead of realloc */
            RUBY_ASSERT(!FL_TEST((str), STR_SHARED));
            RSTRING(str)->as.heap.aux.capa = capa - termlen;
        }
        if (termlen > oldtermlen) {
            TERM_FILL(RSTRING_PTR(str) + len, termlen);
        }
    }

    return;
}

static char *
str_null_check(VALUE str, int *w)
{
    char *s = RSTRING_PTR(str);
    rb_len_t len = RSTRING_LEN(str);
    int minlen = 1;

    if (RB_UNLIKELY(!rb_str_enc_fastpath(str))) {
        rb_encoding *enc = rb_str_enc_get(str);
        minlen = rb_enc_mbminlen(enc);

        if (minlen > 1) {
            *w = 1;
            if (str_null_char(s, len, minlen, enc)) {
                return NULL;
            }
            return str_fill_term(str, s, len, minlen);
        }
    }

    *w = 0;
    if (!s || memchr(s, 0, len)) {
        return NULL;
    }
    if (s[len]) {
        s = str_fill_term(str, s, len, minlen);
    }
    return s;
}

static char *str_to_cstr(VALUE str);

const char *
rb_str_null_check(VALUE str)
{
    RUBY_ASSERT(RB_TYPE_P(str, T_STRING));

    const char *s;
    rb_len_t len;
    RSTRING_GETMEM(str, s, len);

    if (RB_LIKELY(rb_str_enc_fastpath(str))) {
        if (!s || memchr(s, 0, len)) {
            rb_raise(rb_eArgError, "string contains null byte");
        }
    }
    else {
        str_to_cstr(str);
    }

    return s;
}

char *
rb_str_to_cstr(VALUE str)
{
    int w;
    return str_null_check(str, &w);
}

char *
rb_string_value_cstr(volatile VALUE *ptr)
{
    VALUE str = rb_string_value(ptr);
    return str_to_cstr(str);
}

static char *
str_to_cstr(VALUE str)
{
    int w;
    char *s = str_null_check(str, &w);
    if (!s) {
        if (w) {
            rb_raise(rb_eArgError, "string contains null char");
        }
        rb_raise(rb_eArgError, "string contains null byte");
    }
    return s;
}

char *
rb_str_fill_terminator(VALUE str, const int newminlen)
{
    char *s = RSTRING_PTR(str);
    rb_len_t len = RSTRING_LEN(str);
    return str_fill_term(str, s, len, newminlen);
}

VALUE
rb_check_string_type(VALUE str)
{
    str = rb_check_convert_type_with_id(str, T_STRING, "String", idTo_str);
    return str;
}

/*
 *  call-seq:
 *    String.try_convert(object) -> object, new_string, or nil
 *
 *  Attempts to convert the given +object+ to a string.
 *
 *  If +object+ is already a string, returns +object+, unmodified.
 *
 *  Otherwise if +object+ responds to <tt>:to_str</tt>,
 *  calls <tt>object.to_str</tt> and returns the result.
 *
 *  Returns +nil+ if +object+ does not respond to <tt>:to_str</tt>.
 *
 *  Raises an exception unless <tt>object.to_str</tt> returns a string.
 */
static VALUE
rb_str_s_try_convert(VALUE dummy, VALUE str)
{
    return rb_check_string_type(str);
}

static char*
str_nth_len(const char *p, const char *e, rb_len_t *nthp, rb_encoding *enc)
{
    rb_len_t nth = *nthp;
    if (rb_enc_mbmaxlen(enc) == 1) {
        p += nth;
    }
    else if (rb_enc_mbmaxlen(enc) == rb_enc_mbminlen(enc)) {
        int char_sz = rb_enc_mbmaxlen(enc);

        if (nth > (e - p) / char_sz) {
            p = e;
        }
        else {
            p += nth * char_sz;
        }
    }
    else if (rb_enc_asciicompat(enc)) {
        const char *p2, *e2;
        int n;

        while (p < e && 0 < nth) {
            e2 = p + nth;
            if (e < e2) {
                *nthp = nth;
                return (char *)e;
            }
            p2 = search_nonascii(p, e2);
            if (!p2) {
                nth -= e2 - p;
                *nthp = nth;
                return (char *)e2;
            }
            nth -= p2 - p;
            p = p2;
            n = rb_enc_mbclen(p, e, enc);
            p += n;
            nth--;
        }
        *nthp = nth;
        if (nth != 0) {
            return (char *)e;
        }
        return (char *)p;
    }
    else {
        while (p < e && nth--) {
            p += rb_enc_mbclen(p, e, enc);
        }
    }
    if (p > e) p = e;
    *nthp = nth;
    return (char*)p;
}

char*
rb_enc_nth(const char *p, const char *e, rb_len_t nth, rb_encoding *enc)
{
    return str_nth_len(p, e, &nth, enc);
}

static char*
str_nth(const char *p, const char *e, rb_len_t nth, rb_encoding *enc, int singlebyte)
{
    if (singlebyte)
        p += nth;
    else {
        p = str_nth_len(p, e, &nth, enc);
    }
    if (!p) return 0;
    if (p > e) p = e;
    return (char *)p;
}

/* char offset to byte offset */
static rb_len_t
str_offset(const char *p, const char *e, rb_len_t nth, rb_encoding *enc, int singlebyte)
{
    const char *pp = str_nth(p, e, nth, enc, singlebyte);
    if (!pp) return e - p;
    return pp - p;
}

rb_len_t
rb_str_offset(VALUE str, rb_len_t pos)
{
    return str_offset(RSTRING_PTR(str), RSTRING_END(str), pos,
                      STR_ENC_GET(str), single_byte_optimizable(str));
}

#ifdef NONASCII_MASK
static char *
str_utf8_nth(const char *p, const char *e, rb_len_t *nthp)
{
    rb_len_t nth = *nthp;
    if ((int)SIZEOF_VOIDP * 2 < e - p && (int)SIZEOF_VOIDP * 2 < nth) {
        const uintptr_t *s, *t;
        const uintptr_t lowbits = SIZEOF_VOIDP - 1;
        s = (const uintptr_t*)(~lowbits & ((uintptr_t)p + lowbits));
        t = (const uintptr_t*)(~lowbits & (uintptr_t)e);
        while (p < (const char *)s) {
            if (is_utf8_lead_byte(*p)) nth--;
            p++;
        }
        do {
            nth -= count_utf8_lead_bytes_with_word(s);
            s++;
        } while (s < t && (int)SIZEOF_VOIDP <= nth);
        p = (char *)s;
    }
    while (p < e) {
        if (is_utf8_lead_byte(*p)) {
            if (nth == 0) break;
            nth--;
        }
        p++;
    }
    *nthp = nth;
    return (char *)p;
}

static rb_len_t
str_utf8_offset(const char *p, const char *e, rb_len_t nth)
{
    const char *pp = str_utf8_nth(p, e, &nth);
    return pp - p;
}
#endif

/* byte offset to char offset */
rb_len_t
rb_str_sublen(VALUE str, rb_len_t pos)
{
    if (single_byte_optimizable(str) || pos < 0)
        return pos;
    else {
        const char *p = RSTRING_PTR(str);
        return enc_strlen(p, p + pos, STR_ENC_GET(str), ENC_CODERANGE(str));
    }
}

static VALUE
str_subseq(VALUE str, rb_len_t beg, rb_len_t len)
{
    VALUE str2;

    RUBY_ASSERT(beg >= 0);
    RUBY_ASSERT(len >= 0);
    RUBY_ASSERT(beg+len <= RSTRING_LEN(str));

    const int termlen = TERM_LEN(str);
    if (!SHARABLE_SUBSTRING_P(str, beg, len)) {
        str2 = rb_enc_str_new(RSTRING_PTR(str) + beg, len, rb_str_enc_get(str));
        if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT) {
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_7BIT);
        }
        RB_GC_GUARD(str);
        return str2;
    }

    /* Sharing allocates a shared root as well unless str can be one itself, so
     * a copy is worth a larger slot only when it saves that second object. */
    const bool root_available = STR_SHARED_P(str) ||
        RB_FL_TEST_RAW(str, FL_FREEZE | STR_CHILLED) == FL_FREEZE;
    const size_t max_embed_size = root_available ?
        rb_gc_size_slot_size(sizeof(struct RString)) : STR_COPY_MAX_EMBED_SIZE;
    const size_t embed_size = rb_str_embed_size(len, termlen);

    if (embed_size <= max_embed_size && rb_gc_size_allocatable_p(embed_size)) {
        str2 = str_alloc_embed(rb_cString, len + termlen);
        char *ptr2 = RSTRING(str2)->as.embed.ary;
        memcpy(ptr2, RSTRING_PTR(str) + beg, len);
        TERM_FILL(ptr2 + len, termlen);

        STR_SET_LEN(str2, len);
        if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT) {
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_7BIT);
        }

        RB_GC_GUARD(str);
    }
    else {
        str2 = str_alloc_heap(rb_cString);
        str_replace_shared(str2, str);
        RUBY_ASSERT(!STR_EMBED_P(str2));
        if (ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) {
            ENC_CODERANGE_CLEAR(str2);
        }

        RSTRING(str2)->as.heap.ptr += beg;
        if (RSTRING_LEN(str2) > len) {
            STR_SET_LEN(str2, len);
        }
    }

    return str2;
}

VALUE
rb_str_subseq(VALUE str, rb_len_t beg, rb_len_t len)
{
    VALUE str2 = str_subseq(str, beg, len);
    rb_enc_cr_str_copy_for_substr(str2, str);
    return str2;
}

char *
rb_str_subpos(VALUE str, rb_len_t beg, rb_len_t *lenp)
{
    rb_len_t len = *lenp;
    rb_len_t slen = -1L;
    const rb_len_t blen = RSTRING_LEN(str);
    rb_encoding *enc = STR_ENC_GET(str);
    const char *p, *s = RSTRING_PTR(str), *e = s + blen;

    if (len < 0) return 0;
    if (beg == RB_LEN_MIN) return 0;
    if (!blen) {
        len = 0;
    }
    if (single_byte_optimizable(str)) {
        if (beg > blen) return 0;
        if (beg < 0) {
            beg += blen;
            if (beg < 0) return 0;
        }
        if (len > blen - beg)
            len = blen - beg;
        if (len < 0) return 0;
        p = s + beg;
        goto end;
    }
    if (beg < 0) {
        if (len > -beg) len = -beg;
        if ((ENC_CODERANGE(str) == ENC_CODERANGE_VALID) &&
            (-beg < blen / 8 / rb_enc_mbmaxlen(enc))) {
            beg = -beg;
            while (beg-- > len && (e = rb_enc_prev_char(s, e, e, enc)) != 0);
            p = e;
            if (!p) return 0;
            while (len-- > 0 && (p = rb_enc_prev_char(s, p, e, enc)) != 0);
            if (!p) return 0;
            len = e - p;
            goto end;
        }
        else {
            slen = str_strlen(str, enc);
            beg += slen;
            if (beg < 0) return 0;
            p = s + beg;
            if (len == 0) goto end;
        }
    }
    else if (beg > 0 && beg > blen) {
        return 0;
    }
    if (len == 0) {
        if (beg > str_strlen(str, enc)) return 0; /* str's enc */
        p = s + beg;
    }
#ifdef NONASCII_MASK
    else if (ENC_CODERANGE(str) == ENC_CODERANGE_VALID &&
        enc == rb_utf8_encoding()) {
        p = str_utf8_nth(s, e, &beg);
        if (beg > 0) return 0;
        len = str_utf8_offset(p, e, len);
    }
#endif
    else if (rb_enc_mbmaxlen(enc) == rb_enc_mbminlen(enc)) {
        int char_sz = rb_enc_mbmaxlen(enc);

        if (beg > (e - s) / char_sz) {
            return 0;
        }
        p = s + beg * char_sz;
        if (len > (e - p) / char_sz)
            len = e - p;
        else
            len *= char_sz;
    }
    else if ((p = str_nth_len(s, e, &beg, enc)) == e) {
        if (beg > 0) return 0;
        len = 0;
    }
    else {
        len = str_offset(p, e, len, enc, 0);
    }
  end:
    *lenp = len;
    RB_GC_GUARD(str);
    return (char *)p;
}

static VALUE str_substr(VALUE str, rb_len_t beg, rb_len_t len, int empty);

VALUE
rb_str_substr(VALUE str, rb_len_t beg, rb_len_t len)
{
    return str_substr(str, beg, len, TRUE);
}

VALUE
rb_str_substr_two_fixnums(VALUE str, VALUE beg, VALUE len, int empty)
{
    return str_substr(str, NUM2LEN(beg), NUM2LEN(len), empty);
}

static VALUE
str_substr(VALUE str, rb_len_t beg, rb_len_t len, int empty)
{
    const char *p = rb_str_subpos(str, beg, &len);

    if (!p) return Qnil;
    if (!len && !empty) return Qnil;

    beg = p - RSTRING_PTR(str);

    VALUE str2 = str_subseq(str, beg, len);
    rb_enc_cr_str_copy_for_substr(str2, str);
    return str2;
}

/* :nodoc: */
VALUE
rb_str_freeze(VALUE str)
{
    if (CHILLED_STRING_P(str)) {
        FL_UNSET_RAW(str, STR_CHILLED);
    }

    if (OBJ_FROZEN(str)) return str;
    rb_str_resize(str, RSTRING_LEN(str));
    return rb_obj_freeze(str);
}

/*
 * call-seq:
 *   +string -> new_string or self
 *
 * Returns +self+ if +self+ is not frozen and can be mutated
 * without warning issuance.
 *
 * Otherwise returns <tt>self.dup</tt>, which is not frozen.
 *
 * Related: see {Freezing/Unfreezing}[rdoc-ref:String@FreezingUnfreezing].
 */
static VALUE
str_uplus(VALUE str)
{
    if (OBJ_FROZEN(str) || CHILLED_STRING_P(str)) {
        return rb_str_dup(str);
    }
    else {
        return str;
    }
}

/*
 * call-seq:
 *   -self -> frozen_string
 *
 * Returns a frozen string equal to +self+.
 *
 * The returned string is +self+ if and only if all of the following are true:
 *
 * - +self+ is already frozen.
 * - +self+ is an instance of \String (rather than of a subclass of \String)
 * - +self+ has no instance variables set on it.
 *
 * Otherwise, the returned string is a frozen copy of +self+.
 *
 * Returning +self+, when possible, saves duplicating +self+;
 * see {Data deduplication}[https://en.wikipedia.org/wiki/Data_deduplication].
 *
 * It may also save duplicating other, already-existing, strings:
 *
 *   s0 = 'foo'
 *   s1 = 'foo'
 *   s0.object_id == s1.object_id       # => false
 *   (-s0).object_id == (-s1).object_id # => true
 *
 * Note that method #-@ is convenient for defining a constant:
 *
 *    FileName = -'config/database.yml'
 *
 * While its alias #dedup is better suited for chaining:
 *
 *   'foo'.dedup.count('o')
 *
 * Related: see {Freezing/Unfreezing}[rdoc-ref:String@FreezingUnfreezing].
 */
static VALUE
str_uminus(VALUE str)
{
    if (!BARE_STRING_P(str) && !rb_obj_frozen_p(str)) {
        str = rb_str_dup(str);
    }
    return rb_fstring(str);
}

RUBY_ALIAS_FUNCTION(rb_str_dup_frozen(VALUE str), rb_str_new_frozen, (str))
#define rb_str_dup_frozen rb_str_new_frozen

VALUE
rb_str_locktmp(VALUE str)
{
    rb_check_frozen(str);
    if (FL_TEST(str, STR_TMPLOCK)) {
        rb_raise(rb_eRuntimeError, "temporal locking already locked string");
    }
    FL_SET(str, STR_TMPLOCK);
    return str;
}

VALUE
rb_str_unlocktmp(VALUE str)
{
    rb_check_frozen(str);
    if (!FL_TEST(str, STR_TMPLOCK)) {
        rb_raise(rb_eRuntimeError, "temporal unlocking already unlocked string");
    }
    FL_UNSET(str, STR_TMPLOCK);
    return str;
}

VALUE
rb_str_locktmp_ensure(VALUE str, VALUE (*func)(VALUE), VALUE arg)
{
    rb_str_locktmp(str);
    return rb_ensure(func, arg, rb_str_unlocktmp, str);
}

/* Keeps the current heap buffer of str alive even if str is modified. */
static VALUE
str_keep_buffer(VALUE str)
{
    if (STR_EMBED_P(str) || FL_TEST_RAW(str, STR_NOFREE)) return Qfalse;
    if (STR_SHARED_P(str)) {
        const VALUE shared = RSTRING(str)->as.heap.aux.shared;
        if (RBASIC_CLASS(shared) == 0) FL_SET_RAW(shared, STR_BORROWED);
        return shared;
    }
    const VALUE root = heap_str_make_shared(0, str, TERM_LEN(str));
    OBJ_FREEZE(root);
    return root;
}

/* Locks str unless it is frozen.  If str is already locked, its owner may
 * unlock and modify it meanwhile: keep the buffer instead.  Returns Qtrue if
 * this locked str, otherwise the root keeping the buffer or Qfalse. */
VALUE
rb_str_try_locktmp(VALUE str)
{
    if (OBJ_FROZEN_RAW(str)) return Qfalse;
    if (FL_TEST_RAW(str, STR_TMPLOCK)) return str_keep_buffer(str);
    FL_SET_RAW(str, STR_TMPLOCK);
    return Qtrue;
}

void
rb_str_try_unlocktmp(VALUE str, VALUE lock)
{
    if (lock == Qtrue) {
        FL_UNSET_RAW(str, STR_TMPLOCK);
    }
    else if (lock) {
        rb_str_tmp_frozen_release(str, lock);
    }
}

void
rb_str_set_len(VALUE str, rb_len_t len)
{
    RUBY_ASSERT(ruby_thread_has_gvl_p());

    rb_len_t capa;

    str_modifiable(str);
    const int termlen = TERM_LEN(str);
    if (STR_SHARED_P(str)) {
        rb_raise(rb_eRuntimeError, "can't set length of shared string");
    }
    if (len > (capa = (rb_len_t)str_capacity(str, termlen)) || len < 0) {
        rb_bug("probable buffer overflow: %"PRIdLEN" for %"PRIdLEN, len, capa);
    }

    int cr = ENC_CODERANGE(str);
    if (len == 0) {
        if (rb_enc_str_asciicompat(str)) {
            ENC_CODERANGE_SET(str, ENC_CODERANGE_7BIT);
        }
        else {
            ENC_CODERANGE_SET(str, ENC_CODERANGE_VALID);
        }
    }
    else if (cr == ENC_CODERANGE_UNKNOWN) {
        /* Leave unknown. */
    }
    else if (len > RSTRING_LEN(str)) {
        if (ENC_CODERANGE_CLEAN_P(cr)) {
            /* Update the coderange regarding the extended part. */
            const char *const prev_end = RSTRING_END(str);
            const char *const new_end = RSTRING_PTR(str) + len;
            rb_encoding *enc = rb_enc_get(str);
            rb_str_coderange_scan_restartable(prev_end, new_end, enc, &cr);
            ENC_CODERANGE_SET(str, cr);
        }
        else if (cr == ENC_CODERANGE_BROKEN) {
            /* May be valid now, by appended part. */
            ENC_CODERANGE_SET(str, ENC_CODERANGE_UNKNOWN);
        }
    }
    else if (len < RSTRING_LEN(str)) {
        if (cr != ENC_CODERANGE_7BIT) {
            /* ASCII-only string is keeping after truncated.  Valid
             * and broken may be invalid or valid, leave unknown. */
            ENC_CODERANGE_SET(str, ENC_CODERANGE_UNKNOWN);
        }
    }

    STR_SET_LEN(str, len);
    TERM_FILL(&RSTRING_PTR(str)[len], termlen);
}

VALUE
rb_str_resize(VALUE str, rb_len_t len)
{
    if (len < 0) {
        rb_raise(rb_eArgError, "negative string size (or size too big)");
    }

    int independent = str_independent(str);
    rb_len_t slen = RSTRING_LEN(str);
    const int termlen = TERM_LEN(str);
    if (len > RB_LEN_MAX - termlen) {
        rb_raise(rb_eArgError, "string size too big");
    }

    if (slen > len || (termlen != 1 && slen < len)) {
        ENC_CODERANGE_CLEAR(str);
    }

    {
        rb_len_t capa;
        if (STR_EMBED_P(str)) {
            if (len == slen) return str;
            if (str_embed_capa(str) >= len + termlen) {
                STR_SET_LEN(str, len);
                TERM_FILL(RSTRING(str)->as.embed.ary + len, termlen);
                return str;
            }
            str_make_independent_expand(str, slen, len - slen, termlen);
        }
        else if (str_embed_capa(str) >= len + termlen) {
            capa = RSTRING(str)->as.heap.aux.capa;
            char *ptr = STR_HEAP_PTR(str);
            STR_SET_EMBED(str);
            if (slen > len) slen = len;
            if (slen > 0) MEMCPY(RSTRING(str)->as.embed.ary, ptr, char, slen);
            TERM_FILL(RSTRING(str)->as.embed.ary + len, termlen);
            STR_SET_LEN(str, len);
            if (independent) {
                str_heap_free_ptr(ptr, (size_t)capa + termlen);
            }
            return str;
        }
        else if (!independent) {
            if (len == slen) return str;
            str_make_independent_expand(str, slen, len - slen, termlen);
        }
        else if ((capa = RSTRING(str)->as.heap.aux.capa) < len ||
                 (capa - len) > (len < 1024 ? len : 1024)) {
            str_heap_realloc(str, len, termlen);
        }
        else if (len == slen) return str;
        STR_SET_LEN(str, len);
        TERM_FILL(RSTRING(str)->as.heap.ptr + len, termlen); /* sentinel */
    }
    return str;
}

static void
str_ensure_available_capa(VALUE str, rb_len_t len)
{
    str_modify_keep_cr(str);

    const int termlen = TERM_LEN(str);
    rb_len_t olen = RSTRING_LEN(str);

    if (RB_UNLIKELY(olen > RB_LEN_MAX - len)) {
        rb_raise(rb_eArgError, "string sizes too big");
    }

    rb_len_t total = olen + len;
    rb_len_t capa = str_capacity(str, termlen);

    if (capa < total) {
        if (total >= RB_LEN_MAX / 2) {
            capa = total;
        }
        while (total > capa) {
            capa = 2 * capa + termlen; /* == 2*(capa+termlen)-termlen */
        }
        RESIZE_CAPA_TERM(str, capa, termlen);
    }
}

static VALUE
str_buf_cat4(VALUE str, const char *ptr, rb_len_t len, bool keep_cr)
{
    if (keep_cr) {
        str_modify_keep_cr(str);
    }
    else {
        rb_str_modify(str);
    }
    if (len == 0) return 0;

    rb_len_t total, olen, off = -1;
    char *sptr;
    const int termlen = TERM_LEN(str);

    RSTRING_GETMEM(str, sptr, olen);
    if (ptr >= sptr && ptr <= sptr + olen) {
        off = ptr - sptr;
    }

    rb_len_t capa = str_capacity(str, termlen);

    if (olen > RB_LEN_MAX - len) {
        rb_raise(rb_eArgError, "string sizes too big");
    }
    total = olen + len;
    if (capa < total) {
        if (total >= RB_LEN_MAX / 2) {
            capa = total;
        }
        while (total > capa) {
            capa = 2 * capa + termlen; /* == 2*(capa+termlen)-termlen */
        }
        RESIZE_CAPA_TERM(str, capa, termlen);
        sptr = RSTRING_PTR(str);
    }
    if (off != -1) {
        ptr = sptr + off;
    }
    memcpy(sptr + olen, ptr, len);
    STR_SET_LEN(str, total);
    TERM_FILL(sptr + total, termlen); /* sentinel */

    return str;
}

#define str_buf_cat(str, ptr, len) str_buf_cat4((str), (ptr), len, false)
#define str_buf_cat2(str, ptr) str_buf_cat4((str), (ptr), rb_strlen_lit(ptr), false)

VALUE
rb_str_cat(VALUE str, const char *ptr, rb_len_t len)
{
    if (len == 0) return str;
    if (len < 0) {
        rb_raise(rb_eArgError, "negative string size (or size too big)");
    }
    return str_buf_cat(str, ptr, len);
}

VALUE
rb_str_cat_cstr(VALUE str, const char *ptr)
{
    must_not_null(ptr);
    return rb_str_buf_cat(str, ptr, strlen(ptr));
}

static void
rb_str_buf_cat_byte(VALUE str, unsigned char byte)
{
    RUBY_ASSERT(RB_ENCODING_GET_INLINED(str) == ENCINDEX_ASCII_8BIT || RB_ENCODING_GET_INLINED(str) == ENCINDEX_US_ASCII);

    // We can't write directly to shared strings without impacting others, so we must make the string independent.
    if (UNLIKELY(!str_independent(str))) {
        str_make_independent(str);
    }

    rb_len_t string_length = -1;
    const int null_terminator_length = 1;
    char *sptr;
    RSTRING_GETMEM(str, sptr, string_length);

    // Ensure the resulting string wouldn't be too long.
    if (UNLIKELY(string_length > RB_LEN_MAX - 1)) {
        rb_raise(rb_eArgError, "string sizes too big");
    }

    rb_len_t string_capacity = str_capacity(str, null_terminator_length);

    // Get the code range before any modifications since those might clear the code range.
    int cr = ENC_CODERANGE(str);

    // Check if the string has spare string_capacity to write the new byte.
    if (LIKELY(string_capacity >= string_length + 1)) {
        // In fast path we can write the new byte and note the string's new length.
        sptr[string_length] = byte;
        STR_SET_LEN(str, string_length + 1);
        TERM_FILL(sptr + string_length + 1, null_terminator_length);
    }
    else {
        // If there's not enough string_capacity, make a call into the general string concatenation function.
        str_buf_cat(str, (char *)&byte, 1);
    }

    // If the code range is already known, we can derive the resulting code range cheaply by looking at the byte we
    // just appended. If the code range is unknown, but the string was empty, then we can also derive the code range
    // by looking at the byte we just appended. Otherwise, we'd have to scan the bytes to determine the code range so
    // we leave it as unknown. It cannot be broken for binary strings so we don't need to handle that option.
    if (cr == ENC_CODERANGE_7BIT || string_length == 0) {
        if (ISASCII(byte)) {
            ENC_CODERANGE_SET(str, ENC_CODERANGE_7BIT);
        }
        else {
            ENC_CODERANGE_SET(str, ENC_CODERANGE_VALID);

            // Promote a US-ASCII string to ASCII-8BIT when a non-ASCII byte is appended.
            if (UNLIKELY(RB_ENCODING_GET_INLINED(str) == ENCINDEX_US_ASCII)) {
                rb_enc_associate_index(str, ENCINDEX_ASCII_8BIT);
            }
        }
    }
}

RUBY_ALIAS_FUNCTION(rb_str_buf_cat(VALUE str, const char *ptr, rb_len_t len), rb_str_cat, (str, ptr, len))
RUBY_ALIAS_FUNCTION(rb_str_buf_cat2(VALUE str, const char *ptr), rb_str_cat_cstr, (str, ptr))
RUBY_ALIAS_FUNCTION(rb_str_cat2(VALUE str, const char *ptr), rb_str_cat_cstr, (str, ptr))

static VALUE
rb_enc_cr_str_buf_cat(VALUE str, const char *ptr, rb_len_t len,
                      int ptr_encindex, int ptr_cr, int *ptr_cr_ret)
{
    int str_encindex = ENCODING_GET(str);
    int res_encindex;
    int str_cr, res_cr;
    rb_encoding *str_enc, *ptr_enc;

    if (len < 0) {
        rb_raise(rb_eArgError, "negative string size (or size too big)");
    }
    str_cr = RSTRING_LEN(str) ? ENC_CODERANGE(str) : ENC_CODERANGE_7BIT;

    if (str_encindex == ptr_encindex) {
        if (str_cr != ENC_CODERANGE_UNKNOWN && ptr_cr == ENC_CODERANGE_UNKNOWN) {
            ptr_cr = coderange_scan(ptr, len, rb_enc_from_index(ptr_encindex));
        }
    }
    else {
        str_enc = rb_enc_from_index(str_encindex);
        ptr_enc = rb_enc_from_index(ptr_encindex);
        if (!rb_enc_asciicompat(str_enc) || !rb_enc_asciicompat(ptr_enc)) {
            if (len == 0)
                return str;
            if (RSTRING_LEN(str) == 0) {
                rb_str_buf_cat(str, ptr, len);
                rb_str_change_terminator_length(str, rb_enc_mbminlen(str_enc), rb_enc_mbminlen(ptr_enc));
                ENCODING_CODERANGE_SET(str, ptr_encindex, ptr_cr);
                return str;
            }
            goto incompatible;
        }
        if (ptr_cr == ENC_CODERANGE_UNKNOWN) {
            ptr_cr = coderange_scan(ptr, len, ptr_enc);
        }
        if (str_cr == ENC_CODERANGE_UNKNOWN) {
            if (ENCODING_IS_ASCII8BIT(str) || ptr_cr != ENC_CODERANGE_7BIT) {
                str_cr = rb_enc_str_coderange(str);
            }
        }
    }
    if (ptr_cr_ret)
        *ptr_cr_ret = ptr_cr;

    if (str_encindex != ptr_encindex &&
        str_cr != ENC_CODERANGE_7BIT &&
        ptr_cr != ENC_CODERANGE_7BIT) {
        str_enc = rb_enc_from_index(str_encindex);
        ptr_enc = rb_enc_from_index(ptr_encindex);
        goto incompatible;
    }

    if (str_cr == ENC_CODERANGE_UNKNOWN) {
        res_encindex = str_encindex;
        res_cr = ENC_CODERANGE_UNKNOWN;
    }
    else if (str_cr == ENC_CODERANGE_7BIT) {
        if (ptr_cr == ENC_CODERANGE_7BIT) {
            res_encindex = str_encindex;
            res_cr = ENC_CODERANGE_7BIT;
        }
        else {
            res_encindex = ptr_encindex;
            res_cr = ptr_cr;
        }
    }
    else if (str_cr == ENC_CODERANGE_VALID) {
        res_encindex = str_encindex;
        if (ENC_CODERANGE_CLEAN_P(ptr_cr))
            res_cr = str_cr;
        else
            res_cr = ptr_cr;
    }
    else { /* str_cr == ENC_CODERANGE_BROKEN */
        res_encindex = str_encindex;
        res_cr = str_cr;
        if (0 < len) res_cr = ENC_CODERANGE_UNKNOWN;
    }

    str_buf_cat(str, ptr, len);
    ENCODING_CODERANGE_SET(str, res_encindex, res_cr);
    return str;

  incompatible:
    rb_raise(rb_eEncCompatError, "incompatible character encodings: %s and %s",
             rb_enc_inspect_name(str_enc), rb_enc_inspect_name(ptr_enc));
    UNREACHABLE_RETURN(Qundef);
}

VALUE
rb_enc_str_buf_cat(VALUE str, const char *ptr, rb_len_t len, rb_encoding *ptr_enc)
{
    return rb_enc_cr_str_buf_cat(str, ptr, len,
        rb_enc_to_index(ptr_enc), ENC_CODERANGE_UNKNOWN, NULL);
}

VALUE
rb_str_buf_cat_ascii(VALUE str, const char *ptr)
{
    /* ptr must reference NUL terminated ASCII string. */
    int encindex = ENCODING_GET(str);
    rb_encoding *enc = rb_enc_from_index(encindex);
    if (rb_enc_asciicompat(enc)) {
        return rb_enc_cr_str_buf_cat(str, ptr, strlen(ptr),
            encindex, ENC_CODERANGE_7BIT, 0);
    }
    else {
        char *buf = ALLOCA_N(char, rb_enc_mbmaxlen(enc));
        while (*ptr) {
            unsigned int c = (unsigned char)*ptr;
            int len = rb_enc_codelen(c, enc);
            rb_enc_mbcput(c, buf, enc);
            rb_enc_cr_str_buf_cat(str, buf, len,
                encindex, ENC_CODERANGE_VALID, 0);
            ptr++;
        }
        return str;
    }
}

VALUE
rb_str_buf_append(VALUE str, VALUE str2)
{
    str_modify_keep_cr(str);

    int str2_cr = rb_enc_str_coderange(str2);

    if (rb_str_enc_fastpath(str)) {
        switch (str2_cr) {
          case ENC_CODERANGE_7BIT:
            // If RHS is 7bit we can do simple concatenation
            str_buf_cat4(str, RSTRING_PTR(str2), RSTRING_LEN(str2), true);
            RB_GC_GUARD(str2);
            return str;
          case ENC_CODERANGE_VALID:
            // If RHS is valid, we can do simple concatenation if encodings are the same
            if (ENCODING_GET_INLINED(str) == ENCODING_GET_INLINED(str2)) {
                str_buf_cat4(str, RSTRING_PTR(str2), RSTRING_LEN(str2), true);
                int str_cr = ENC_CODERANGE(str);
                if (UNLIKELY(str_cr != ENC_CODERANGE_VALID)) {
                    ENC_CODERANGE_SET(str, RB_ENC_CODERANGE_AND(str_cr, str2_cr));
                }
                RB_GC_GUARD(str2);
                return str;
            }
        }
    }

    // NULL: str2's coderange is already cached
    rb_enc_cr_str_buf_cat(str, RSTRING_PTR(str2), RSTRING_LEN(str2),
        ENCODING_GET(str2), str2_cr, NULL);
    RB_GC_GUARD(str2);

    return str;
}

VALUE
rb_str_append(VALUE str, VALUE str2)
{
    StringValue(str2);
    return rb_str_buf_append(str, str2);
}

VALUE
rb_str_concat_literals(size_t num, const VALUE *strary)
{
    VALUE str;
    size_t i, s = 0;
    rb_ulen_t len = 1;

    if (UNLIKELY(!num)) return rb_str_new(0, 0);
    if (UNLIKELY(num == 1)) return rb_str_resurrect(strary[0]);

    for (i = 0; i < num; ++i) { len += RSTRING_LEN(strary[i]); }
    str = rb_str_buf_new(len);
    rb_enc_associate_index(str, ENCODING_GET(strary[0]));

    for (i = s; i < num; ++i) {
        const VALUE v = strary[i];
        int encidx = ENCODING_GET(v);

        rb_str_buf_append(str, v);
        if (encidx != ENCINDEX_US_ASCII) {
            if (ENCODING_GET_INLINED(str) == ENCINDEX_US_ASCII)
                rb_enc_associate_index(str, encidx);
        }
    }
    return str;
}

/*
 *  call-seq:
 *     concat(*objects) -> string
 *
 *  Concatenates each object in +objects+ to +self+; returns +self+:
 *
 *    'foo'.concat('bar', 'baz') # => "foobarbaz"
 *
 *  For each given object +object+ that is an integer,
 *  the value is considered a codepoint and converted to a character before concatenation:
 *
 *    'foo'.concat(32, 'bar', 32, 'baz') # => "foo bar baz" # Embeds spaces.
 *    'こん'.concat(12395, 12385, 12399)  # => "こんにちは"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */
static VALUE
rb_str_concat_multi(int argc, VALUE *argv, VALUE str)
{
    str_modifiable(str);

    if (argc == 1) {
        return rb_str_concat(str, argv[0]);
    }
    else if (argc > 1) {
        int i;
        VALUE arg_str = rb_str_tmp_new(0);
        rb_enc_copy(arg_str, str);
        for (i = 0; i < argc; i++) {
            rb_str_concat(arg_str, argv[i]);
        }
        rb_str_buf_append(str, arg_str);
    }

    return str;
}

/*
 *  call-seq:
 *    append_as_bytes(*objects) -> self
 *
 *  Concatenates each object in +objects+ into +self+; returns +self+;
 *  performs no encoding validation or conversion:
 *
 *    s = 'foo'
 *    s.append_as_bytes(" \xE2\x82") # => "foo \xE2\x82"
 *    s.valid_encoding?              # => false
 *    s.append_as_bytes("\xAC 12")
 *    s.valid_encoding?              # => true
 *
 *  When a given object is an integer,
 *  the value is considered an 8-bit byte;
 *  if the integer occupies more than one byte (i.e,. is greater than 255),
 *  appends only the low-order byte (similar to String#setbyte):
 *
 *    s = ""
 *    s.append_as_bytes(0, 257) # => "\u0000\u0001"
 *    s.bytesize                # => 2
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

VALUE
rb_str_append_as_bytes(int argc, VALUE *argv, VALUE str)
{
    rb_len_t needed_capacity = 0;
    volatile VALUE t0;

    str_modify_keep_cr(str);

    enum ruby_value_type *types = ALLOCV_N(enum ruby_value_type, t0, argc);

    for (int index = 0; index < argc; index++) {
        VALUE obj = argv[index];
        enum ruby_value_type type = types[index] = rb_type(obj);
        switch (type) {
          case T_FIXNUM:
          case T_BIGNUM:
            needed_capacity++;
            break;
          case T_STRING:
            needed_capacity += RSTRING_LEN(obj);
            break;
          default:
            rb_raise(
                rb_eTypeError,
                "wrong argument type %"PRIsVALUE" (expected String or Integer)",
                rb_obj_class(obj)
            );
            break;
        }
    }

    str_ensure_available_capa(str, needed_capacity);
    char *sptr = RSTRING_END(str);

    for (int index = 0; index < argc; index++) {
        VALUE obj = argv[index];
        enum ruby_value_type type = types[index];
        switch (type) {
          case T_FIXNUM:
          case T_BIGNUM: {
            argv[index] = obj = rb_int_and(obj, INT2FIX(0xff));
            char byte = (char)(NUM2INT(obj) & 0xFF);
            *sptr = byte;
            sptr++;
            break;
          }
          case T_STRING: {
            const char *ptr;
            rb_len_t len;
            RSTRING_GETMEM(obj, ptr, len);
            memcpy(sptr, ptr, len);
            sptr += len;
            break;
          }
          default:
            rb_bug("append_as_bytes arguments should have been validated");
        }
    }

    STR_SET_LEN(str, RSTRING_LEN(str) + needed_capacity);
    TERM_FILL(sptr, TERM_LEN(str)); /* sentinel */

    int cr = ENC_CODERANGE(str);
    switch (cr) {
      case ENC_CODERANGE_7BIT: {
        for (int index = 0; index < argc; index++) {
            VALUE obj = argv[index];
            enum ruby_value_type type = types[index];
            switch (type) {
              case T_FIXNUM:
              case T_BIGNUM: {
                if (!ISASCII(NUM2INT(obj))) {
                    goto clear_cr;
                }
                break;
              }
              case T_STRING: {
                if (ENC_CODERANGE(obj) != ENC_CODERANGE_7BIT) {
                    goto clear_cr;
                }
                break;
              }
              default:
                rb_bug("append_as_bytes arguments should have been validated");
            }
        }
        break;
      }
      case ENC_CODERANGE_VALID:
        if (ENCODING_GET_INLINED(str) == ENCINDEX_ASCII_8BIT) {
            goto keep_cr;
        }
        else {
            goto clear_cr;
        }
        break;
      default:
        goto clear_cr;
        break;
    }

  clear_cr:
    // If no fast path was hit, we clear the coderange.
    // append_as_bytes is predominantly meant to be used in
    // buffering situation, hence it's likely the coderange
    // will never be scanned, so it's not worth spending time
    // precomputing the coderange except for simple and common
    // situations.
    ENC_CODERANGE_CLEAR(str);
  keep_cr:
    ALLOCV_END(t0);
    return str;
}

/*
 *  call-seq:
 *    self << object -> self
 *
 *  Appends a string representation of +object+ to +self+;
 *  returns +self+.
 *
 *  If +object+ is a string, appends it to +self+:
 *
 *    s = 'foo'
 *    s << 'bar' # => "foobar"
 *    s          # => "foobar"
 *
 *  If +object+ is an integer,
 *  its value is considered a codepoint;
 *  converts the value to a character before concatenating:
 *
 *    s = 'foo'
 *    s << 33 # => "foo!"
 *
 *  Additionally, if the codepoint is in range <tt>0..0xff</tt>
 *  and the encoding of +self+ is Encoding::US_ASCII,
 *  changes the encoding to Encoding::ASCII_8BIT:
 *
 *    s = 'foo'.encode(Encoding::US_ASCII)
 *    s.encoding # => #<Encoding:US-ASCII>
 *    s << 0xff  # => "foo\xFF"
 *    s.encoding # => #<Encoding:BINARY (ASCII-8BIT)>
 *
 *  Raises RangeError if that codepoint is not representable in the encoding of +self+:
 *
 *    s = 'foo'
 *    s.encoding              # => #<Encoding:UTF-8>
 *    s << 0x00110000         # 1114112 out of char range (RangeError)
 *    s = 'foo'.encode(Encoding::EUC_JP)
 *    s << 0x00800080         # invalid codepoint 0x800080 in EUC-JP (RangeError)
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */
VALUE
rb_str_concat(VALUE str1, VALUE str2)
{
    unsigned int code;
    rb_encoding *enc;
    int encidx;

    /* For a chilled string this emits the deprecation warning, which may run
     * Ruby code (Warning.warn) that modifies str1.  Do it before reading the
     * encoding, length and coderange used by the codepoint path below. */
    str_modify_keep_cr(str1);
    enc = STR_ENC_GET(str1);

    if (RB_INTEGER_TYPE_P(str2)) {
        if (rb_num_to_uint(str2, &code) == 0) {
        }
        else if (FIXNUM_P(str2)) {
            rb_raise(rb_eRangeError, "%ld out of char range", FIX2LONG(str2));
        }
        else {
            rb_raise(rb_eRangeError, "bignum out of char range");
        }
    }
    else {
        return rb_str_append(str1, str2);
    }

    encidx = rb_ascii8bit_appendable_encoding_index(enc, code);

    if (encidx >= 0) {
        rb_str_buf_cat_byte(str1, (unsigned char)code);
    }
    else {
        rb_len_t pos = RSTRING_LEN(str1);
        int cr = ENC_CODERANGE(str1);
        int len;
        char buf[ONIGENC_CODE_TO_MBC_MAXLEN];

        switch (len = rb_enc_codelen(code, enc)) {
          case ONIGERR_TOO_BIG_WIDE_CHAR_VALUE:
          case 0:
            rb_raise(rb_eRangeError, "%u out of char range", code);
            break;
          default:
            if (len < 0) {
                rb_raise(rb_eRangeError, "invalid codepoint 0x%X in %s", code, rb_enc_name(enc));
            }
            break;
        }
        RUBY_ASSERT(len <= ONIGENC_CODE_TO_MBC_MAXLEN);
        rb_enc_mbcput(code, buf, enc);
        if (rb_enc_precise_mbclen(buf, buf + len, enc) != len) {
            rb_raise(rb_eRangeError, "invalid codepoint 0x%X in %s", code, rb_enc_name(enc));
        }
        rb_str_resize(str1, pos+len);
        memcpy(RSTRING_PTR(str1) + pos, buf, len);
        if (cr == ENC_CODERANGE_7BIT && code > 127) {
            cr = ENC_CODERANGE_VALID;
        }
        else if (cr == ENC_CODERANGE_BROKEN) {
            cr = ENC_CODERANGE_UNKNOWN;
        }
        ENC_CODERANGE_SET(str1, cr);
    }
    return str1;
}

int
rb_ascii8bit_appendable_encoding_index(rb_encoding *enc, unsigned int code)
{
    int encidx = rb_enc_to_index(enc);

    if (encidx == ENCINDEX_ASCII_8BIT || encidx == ENCINDEX_US_ASCII) {
        /* US-ASCII automatically extended to ASCII-8BIT */
        if (code > 0xFF) {
            rb_raise(rb_eRangeError, "%u out of char range", code);
        }
        if (encidx == ENCINDEX_US_ASCII && code > 127) {
            return ENCINDEX_ASCII_8BIT;
        }
        return encidx;
    }
    else {
        return -1;
    }
}

/*
 *  call-seq:
 *    prepend(*other_strings) -> self
 *
 *  Prefixes to +self+ the concatenation of the given +other_strings+; returns +self+:
 *
 *    'baz'.prepend('foo', 'bar') # => "foobarbaz"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */

static VALUE
rb_str_prepend_multi(int argc, VALUE *argv, VALUE str)
{
    str_modifiable(str);

    if (argc == 1) {
        rb_str_update(str, 0L, 0L, argv[0]);
    }
    else if (argc > 1) {
        int i;
        VALUE arg_str = rb_str_tmp_new(0);
        rb_enc_copy(arg_str, str);
        for (i = 0; i < argc; i++) {
            rb_str_append(arg_str, argv[i]);
        }
        rb_str_update(str, 0L, 0L, arg_str);
    }

    return str;
}

st_index_t
rb_str_hash(VALUE str)
{
    if (FL_TEST_RAW(str, STR_PRECOMPUTED_HASH)) {
        st_index_t precomputed_hash = str_precomputed_hash(str);
        RUBY_ASSERT(precomputed_hash == str_do_hash(str));
        return precomputed_hash;
    }

    return str_do_hash(str);
}

int
rb_str_hash_cmp(VALUE str1, VALUE str2)
{
    rb_len_t len1, len2;
    const char *ptr1, *ptr2;
    RSTRING_GETMEM(str1, ptr1, len1);
    RSTRING_GETMEM(str2, ptr2, len2);
    return (len1 != len2 ||
            !rb_str_comparable(str1, str2) ||
            memcmp(ptr1, ptr2, len1) != 0);
}

/*
 * call-seq:
 *   hash -> integer
 *
 * Returns the integer hash value for +self+.
 *
 * Two \String objects that have identical content and compatible encodings
 * also have the same hash value;
 * see Object#hash and {Encodings}[rdoc-ref:encodings.rdoc]:
 *
 *   s = 'foo'
 *   h = s.hash       # => -569050784
 *   h == 'foo'.hash  # => true
 *   h == 'food'.hash # => false
 *   h == 'FOO'.hash  # => false
 *
 *   s0 = "äöü"
 *   s1 = s0.encode(Encoding::ISO_8859_1)
 *   s0.encoding        # => #<Encoding:UTF-8>
 *   s1.encoding        # => #<Encoding:ISO-8859-1>
 *   s0.hash == s1.hash # => false
 *
 * Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_hash_m(VALUE str)
{
    st_index_t hval = rb_str_hash(str);
    return ST2FIX(hval);
}

#define lesser(a,b) (((a)>(b))?(b):(a))

int
rb_str_comparable(VALUE str1, VALUE str2)
{
    int idx1, idx2;
    int rc1, rc2;

    if (RSTRING_LEN(str1) == 0) return TRUE;
    if (RSTRING_LEN(str2) == 0) return TRUE;
    idx1 = ENCODING_GET(str1);
    idx2 = ENCODING_GET(str2);
    if (idx1 == idx2) return TRUE;
    rc1 = rb_enc_str_coderange(str1);
    rc2 = rb_enc_str_coderange(str2);
    if (rc1 == ENC_CODERANGE_7BIT) {
        if (rc2 == ENC_CODERANGE_7BIT) return TRUE;
        if (rb_enc_asciicompat(rb_enc_from_index(idx2)))
            return TRUE;
    }
    if (rc2 == ENC_CODERANGE_7BIT) {
        if (rb_enc_asciicompat(rb_enc_from_index(idx1)))
            return TRUE;
    }
    return FALSE;
}

int
rb_str_cmp(VALUE str1, VALUE str2)
{
    rb_len_t len1, len2;
    const char *ptr1, *ptr2;
    int retval;

    if (str1 == str2) return 0;
    RSTRING_GETMEM(str1, ptr1, len1);
    RSTRING_GETMEM(str2, ptr2, len2);
    if (ptr1 == ptr2 || (retval = memcmp(ptr1, ptr2, lesser(len1, len2))) == 0) {
        if (len1 == len2) {
            if (!rb_str_comparable(str1, str2)) {
                if (ENCODING_GET(str1) > ENCODING_GET(str2))
                    return 1;
                return -1;
            }
            return 0;
        }
        if (len1 > len2) return 1;
        return -1;
    }
    if (retval > 0) return 1;
    return -1;
}

/*
 *  call-seq:
 *    self == other -> true or false
 *
 *  Returns whether +other+ is equal to +self+.
 *
 *  When +other+ is a string, returns whether +other+ has the same length and content as +self+:
 *
 *    s = 'foo'
 *    s == 'foo'  # => true
 *    s == 'food' # => false
 *    s == 'FOO'  # => false
 *
 *  Returns +false+ if the two strings' encodings are not compatible:
 *
 *    "\u{e4 f6 fc}".encode(Encoding::ISO_8859_1) == ("\u{c4 d6 dc}") # => false
 *
 *  When +other+ is not a string:
 *
 *  - If +other+ responds to method <tt>to_str</tt>,
 *    <tt>other == self</tt> is called and its return value is returned.
 *  - If +other+ does not respond to <tt>to_str</tt>,
 *    +false+ is returned.
 *
 *  Related: {Comparing}[rdoc-ref:String@Comparing].
 */

VALUE
rb_str_equal(VALUE str1, VALUE str2)
{
    if (str1 == str2) return Qtrue;
    if (!RB_TYPE_P(str2, T_STRING)) {
        if (!rb_respond_to(str2, idTo_str)) {
            return Qfalse;
        }
        return rb_equal(str2, str1);
    }
    return rb_str_eql_internal(str1, str2);
}

/*
 * call-seq:
 *   eql?(object) -> true or false
 *
 * Returns whether +self+ and +object+ have the same length and content:
 *
 *   s = 'foo'
 *   s.eql?('foo')  # => true
 *   s.eql?('food') # => false
 *   s.eql?('FOO')  # => false
 *
 * Returns +false+ if the two strings' encodings are not compatible:
 *
 *   s0 = "äöü"                           # => "äöü"
 *   s1 = s0.encode(Encoding::ISO_8859_1) # => "\xE4\xF6\xFC"
 *   s0.encoding                          # => #<Encoding:UTF-8>
 *   s1.encoding                          # => #<Encoding:ISO-8859-1>
 *   s0.eql?(s1)                          # => false
 *
 * See {Encodings}[rdoc-ref:encodings.rdoc].
 *
 * Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

VALUE
rb_str_eql(VALUE str1, VALUE str2)
{
    if (str1 == str2) return Qtrue;
    if (!RB_TYPE_P(str2, T_STRING)) return Qfalse;
    return rb_str_eql_internal(str1, str2);
}

/*
 *  call-seq:
 *    self <=> other -> -1, 0, 1, or nil
 *
 *  Compares +self+ and +other+,
 *  evaluating their _contents_, not their _lengths_.
 *
 *  Returns:
 *
 *  - +-1+, if +self+ is smaller.
 *  - +0+, if the two are equal.
 *  - +1+, if +self+ is larger.
 *  - +nil+, if the two are incomparable.
 *
 *  Examples:
 *
 *    'a'  <=> 'b'  # => -1
 *    'a'  <=> 'ab' # => -1
 *    'a'  <=> 'a'  # => 0
 *    'b'  <=> 'a'  # => 1
 *    'ab' <=> 'a'  # => 1
 *    'a'  <=> :a   # => nil
 *
 *  \Class \String includes module Comparable,
 *  each of whose methods uses String#<=> for comparison.
 *
 *  Related: see {Comparing}[rdoc-ref:String@Comparing].
 */

static VALUE
rb_str_cmp_m(VALUE str1, VALUE str2)
{
    int result;
    VALUE s = rb_check_string_type(str2);
    if (NIL_P(s)) {
        return rb_invcmp(str1, str2);
    }
    result = rb_str_cmp(str1, s);
    return INT2FIX(result);
}

static VALUE str_casecmp(VALUE str1, VALUE str2);
static VALUE str_casecmp_p(VALUE str1, VALUE str2, int optc, VALUE *optv);

/*
 *  call-seq:
 *    casecmp(other_string) -> -1, 0, 1, or nil
 *
 *  Ignoring case, compares +self+ and +other_string+; returns:
 *
 *  - -1 if <tt>self.downcase</tt> is smaller than <tt>other_string.downcase</tt>.
 *  - 0 if the two are equal.
 *  - 1 if <tt>self.downcase</tt> is larger than <tt>other_string.downcase</tt>.
 *  - +nil+ if the two are incomparable.
 *
 *  See {Case Mapping}[rdoc-ref:case_mapping.rdoc].
 *
 *  Examples:
 *
 *    'foo'.casecmp('goo')  # => -1
 *    'goo'.casecmp('foo')  # => 1
 *    'foo'.casecmp('food') # => -1
 *    'food'.casecmp('foo') # => 1
 *    'FOO'.casecmp('foo')  # => 0
 *    'foo'.casecmp('FOO')  # => 0
 *    'foo'.casecmp(1)      # => nil
 *
 *  Related: see {Comparing}[rdoc-ref:String@Comparing].
 */

VALUE
rb_str_casecmp(VALUE str1, VALUE str2)
{
    VALUE s = rb_check_string_type(str2);
    if (NIL_P(s)) {
        return Qnil;
    }
    return str_casecmp(str1, s);
}

static VALUE
str_casecmp(VALUE str1, VALUE str2)
{
    rb_len_t len;
    rb_encoding *enc;
    const char *p1, *p1end, *p2, *p2end;

    enc = rb_enc_compatible(str1, str2);
    if (!enc) {
        return Qnil;
    }

    p1 = RSTRING_PTR(str1); p1end = RSTRING_END(str1);
    p2 = RSTRING_PTR(str2); p2end = RSTRING_END(str2);
    if (single_byte_optimizable(str1) && single_byte_optimizable(str2)) {
        while (p1 < p1end && p2 < p2end) {
            if (*p1 != *p2) {
                unsigned int c1 = TOLOWER(*p1 & 0xff);
                unsigned int c2 = TOLOWER(*p2 & 0xff);
                if (c1 != c2)
                    return INT2FIX(c1 < c2 ? -1 : 1);
            }
            p1++;
            p2++;
        }
    }
    else {
        while (p1 < p1end && p2 < p2end) {
            int l1, c1 = rb_enc_ascget(p1, p1end, &l1, enc);
            int l2, c2 = rb_enc_ascget(p2, p2end, &l2, enc);

            if (0 <= c1 && 0 <= c2) {
                c1 = TOLOWER(c1);
                c2 = TOLOWER(c2);
                if (c1 != c2)
                    return INT2FIX(c1 < c2 ? -1 : 1);
            }
            else {
                int r;
                l1 = rb_enc_mbclen(p1, p1end, enc);
                l2 = rb_enc_mbclen(p2, p2end, enc);
                len = l1 < l2 ? l1 : l2;
                r = memcmp(p1, p2, len);
                if (r != 0)
                    return INT2FIX(r < 0 ? -1 : 1);
                if (l1 != l2)
                    return INT2FIX(l1 < l2 ? -1 : 1);
            }
            p1 += l1;
            p2 += l2;
        }
    }
    if (p1 == p1end && p2 == p2end) return INT2FIX(0);
    if (p1 == p1end) return INT2FIX(-1);
    return INT2FIX(1);
}

/*
 *  call-seq:
 *    casecmp?(other_string, *mapping) -> true, false, or nil
 *
 *  Returns +true+ if +self+ and +other_string+ are equal after
 *  Unicode case folding, +false+ if unequal, +nil+ if incomparable.
 *
 *  The case folding is that of String#foldcase with the given +mapping+:
 *
 *    'I'.casecmp?('ı')          # => false
 *    'I'.casecmp?('ı', :turkic) # => true
 *
 *  See {Case Mapping}[rdoc-ref:case_mapping.rdoc].
 *
 *  Examples:
 *
 *    'foo'.casecmp?('goo')  # => false
 *    'goo'.casecmp?('foo')  # => false
 *    'foo'.casecmp?('food') # => false
 *    'food'.casecmp?('foo') # => false
 *    'FOO'.casecmp?('foo')  # => true
 *    'foo'.casecmp?('FOO')  # => true
 *    'foo'.casecmp?(1)      # => nil
 *
 *  Related: see {Comparing}[rdoc-ref:String@Comparing].
 */

static VALUE
rb_str_casecmp_p(int argc, VALUE *argv, VALUE str1)
{
    rb_check_arity(argc, 1, UNLIMITED_ARGUMENTS);
    return str_casecmp_p(str1, rb_check_string_type(argv[0]), argc - 1, argv + 1);
}

static rb_len_t
strseq_core(const char *str_ptr, const char *str_ptr_end, rb_len_t str_len,
            const char *sub_ptr, rb_len_t sub_len, rb_len_t offset, rb_encoding *enc)
{
    const char *search_start = str_ptr;
    rb_len_t pos, search_len = str_len - offset;

    for (;;) {
        const char *t;
        pos = rb_memsearch(sub_ptr, sub_len, search_start, search_len, enc);
        if (pos < 0) return pos;
        t = rb_enc_right_char_head(search_start, search_start+pos, str_ptr_end, enc);
        if (t == search_start + pos) break;
        search_len -= t - search_start;
        if (search_len <= 0) return -1;
        offset += t - search_start;
        search_start = t;
    }
    return pos + offset;
}

/* found index in byte */
#define rb_str_index(str, sub, offset) rb_strseq_index(str, sub, offset, 0)
#define rb_str_byteindex(str, sub, offset) rb_strseq_index(str, sub, offset, 1)

static rb_len_t
rb_strseq_index(VALUE str, VALUE sub, rb_len_t offset, int in_byte)
{
    const char *str_ptr, *str_ptr_end, *sub_ptr;
    rb_len_t str_len, sub_len;
    rb_encoding *enc;

    enc = rb_enc_check(str, sub);
    if (is_broken_string(sub)) return -1;

    str_ptr = RSTRING_PTR(str);
    str_ptr_end = RSTRING_END(str);
    str_len = RSTRING_LEN(str);
    sub_ptr = RSTRING_PTR(sub);
    sub_len = RSTRING_LEN(sub);

    if (str_len < sub_len) return -1;

    if (offset != 0) {
        rb_len_t str_len_char, sub_len_char;
        int single_byte = single_byte_optimizable(str);
        str_len_char = (in_byte || single_byte) ? str_len : str_strlen(str, enc);
        sub_len_char = in_byte ? sub_len : str_strlen(sub, enc);
        if (offset < 0) {
            offset += str_len_char;
            if (offset < 0) return -1;
        }
        if (str_len_char - offset < sub_len_char) return -1;
        if (!in_byte) offset = str_offset(str_ptr, str_ptr_end, offset, enc, single_byte);
        str_ptr += offset;
    }
    if (sub_len == 0) return offset;

    /* need proceed one character at a time */
    return strseq_core(str_ptr, str_ptr_end, str_len, sub_ptr, sub_len, offset, enc);
}


/*
 *  call-seq:
 *    index(pattern, offset = 0) -> integer or nil
 *
 *  Returns the integer position of the first substring that matches the given argument +pattern+,
 *  or +nil+ if none found.
 *
 *  When +pattern+ is a string,
 *  returns the index of the first matching substring in +self+:
 *
 *    'foo'.index('f')         # => 0
 *    'foo'.index('o')         # => 1
 *    'foo'.index('oo')        # => 1
 *    'foo'.index('ooo')       # => nil
 *    'こんにちは'.index('ち')  # => 3
 *
 *  When +pattern+ is a Regexp, returns the index of the first match in +self+:
 *
 *    'foo'.index(/o./) # => 1
 *    'foo'.index(/.o/) # => 0
 *
 *  When +offset+ is non-negative, begins the search at position +offset+;
 *  the returned index is relative to the beginning of +self+:
 *
 *    'bar'.index('r', 0)        # => 2
 *    'bar'.index('r', 1)        # => 2
 *    'bar'.index('r', 2)        # => 2
 *    'bar'.index('r', 3)        # => nil
 *    'bar'.index(/[r-z]/, 0)    # => 2
 *    'こんにちは'.index('ち', 2) # => 3
 *
 *  With negative integer argument +offset+, selects the search position by counting backward
 *  from the end of +self+:
 *
 *    'foo'.index('o', -1)  # => 2
 *    'foo'.index('o', -2)  # => 1
 *    'foo'.index('o', -3)  # => 1
 *    'foo'.index('o', -4)  # => nil
 *    'foo'.index(/o./, -2) # => 1
 *    'foo'.index(/.o/, -2) # => 1
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_index_m(int argc, VALUE *argv, VALUE str)
{
    VALUE sub;
    VALUE initpos;
    rb_encoding *enc = STR_ENC_GET(str);
    rb_len_t pos;

    if (rb_scan_args(argc, argv, "11", &sub, &initpos) == 2) {
        rb_len_t slen = str_strlen(str, enc); /* str's enc */
        pos = NUM2LEN(initpos);
        if (pos < 0 ? (pos += slen) < 0 : pos > slen) {
            if (RB_TYPE_P(sub, T_REGEXP)) {
                rb_backref_set(Qnil);
            }
            return Qnil;
        }
    }
    else {
        pos = 0;
    }

    if (RB_TYPE_P(sub, T_REGEXP)) {
        pos = str_offset(RSTRING_PTR(str), RSTRING_END(str), pos,
                         enc, single_byte_optimizable(str));

        if (rb_reg_search(sub, str, pos, 0) >= 0) {
            VALUE match = rb_backref_get();
            pos = rb_str_sublen(str, RMATCH_BEG(match, 0));
            return LEN2NUM(pos);
        }
    }
    else {
        StringValue(sub);
        pos = rb_str_index(str, sub, pos);
        if (pos >= 0) {
            pos = rb_str_sublen(str, pos);
            return LEN2NUM(pos);
        }
    }
    return Qnil;
}

/* Ensure that the given pos is a valid character boundary.
 * Note that in this function, "character" means a code point
 * (Unicode scalar value), not a grapheme cluster.
 */
static void
str_ensure_byte_pos(VALUE str, rb_len_t pos)
{
    if (!single_byte_optimizable(str)) {
        const char *s = RSTRING_PTR(str);
        const char *e = RSTRING_END(str);
        const char *p = s + pos;
        if (!at_char_boundary(s, p, e, rb_enc_get(str))) {
            rb_raise(rb_eIndexError,
                     "offset %"PRIdLEN" does not land on character boundary", pos);
        }
    }
}

/*
 *  call-seq:
 *    byteindex(object, offset = 0) -> integer or nil
 *
 *  Returns the 0-based integer index of a substring of +self+
 *  specified by +object+ (a string or Regexp) and +offset+,
 *  or +nil+ if there is no such substring;
 *  the returned index is the count of _bytes_ (not characters).
 *
 *  When +object+ is a string,
 *  returns the index of the first found substring equal to +object+:
 *
 *    s = 'foo'          # => "foo"
 *    s.size             # => 3 # Three 1-byte characters.
 *    s.bytesize         # => 3 # Three bytes.
 *    s.byteindex('f')   # => 0
 *    s.byteindex('o')   # => 1
 *    s.byteindex('oo')  # => 1
 *    s.byteindex('ooo') # => nil
 *
 *  When +object+ is a Regexp,
 *  returns the index of the first found substring matching +object+;
 *  updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables]:
 *
 *    s = 'foo'
 *    s.byteindex(/f/)   # => 0
 *    $~                 # => #<MatchData "f">
 *    s.byteindex(/o/)   # => 1
 *    s.byteindex(/oo/)  # => 1
 *    s.byteindex(/ooo/) # => nil
 *    $~                 # => nil
 *
 *  \Integer argument +offset+, if given, specifies the 0-based index
 *  of the byte where searching is to begin.
 *
 *  When +offset+ is non-negative,
 *  searching begins at byte position +offset+:
 *
 *    s = 'foo'
 *    s.byteindex('o', 1) # => 1
 *    s.byteindex('o', 2) # => 2
 *    s.byteindex('o', 3) # => nil
 *
 *  When +offset+ is negative, counts backward from the end of +self+:
 *
 *    s = 'foo'
 *    s.byteindex('o', -1) # => 2
 *    s.byteindex('o', -2) # => 1
 *    s.byteindex('o', -3) # => 1
 *    s.byteindex('o', -4) # => nil
 *
 *  Raises IndexError if the byte at +offset+ is not the first byte of a character:
 *
 *    s = "\uFFFF\uFFFF"       # => "\uFFFF\uFFFF"
 *    s.size                   # => 2 # Two 3-byte characters.
 *    s.bytesize               # => 6 # Six bytes.
 *    s.byteindex("\uFFFF")    # => 0
 *    s.byteindex("\uFFFF", 1) # Raises IndexError
 *    s.byteindex("\uFFFF", 2) # Raises IndexError
 *    s.byteindex("\uFFFF", 3) # => 3
 *    s.byteindex("\uFFFF", 4) # Raises IndexError
 *    s.byteindex("\uFFFF", 5) # Raises IndexError
 *    s.byteindex("\uFFFF", 6) # => nil
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_byteindex_m(int argc, VALUE *argv, VALUE str)
{
    VALUE sub;
    VALUE initpos;
    rb_len_t pos;

    if (rb_scan_args(argc, argv, "11", &sub, &initpos) == 2) {
        pos = NUM2LEN(initpos);
        rb_len_t slen = RSTRING_LEN(str);
        if (pos < 0 ? (pos += slen) < 0 : pos > slen) {
            if (RB_TYPE_P(sub, T_REGEXP)) {
                rb_backref_set(Qnil);
            }
            return Qnil;
        }
    }
    else {
        pos = 0;
    }

    str_ensure_byte_pos(str, pos);

    if (RB_TYPE_P(sub, T_REGEXP)) {
        if (rb_reg_search(sub, str, pos, 0) >= 0) {
            VALUE match = rb_backref_get();
            pos = RMATCH_BEG(match, 0);
            return LEN2NUM(pos);
        }
    }
    else {
        StringValue(sub);
        pos = rb_str_byteindex(str, sub, pos);
        if (pos >= 0) return LEN2NUM(pos);
    }
    return Qnil;
}

static rb_len_t
str_rindex(VALUE str, VALUE sub, const char *s, rb_encoding *enc)
{
    const char *hit, *adjusted, *sbeg, *e, *t;
    int c;
    rb_len_t slen, searchlen;

    sbeg = RSTRING_PTR(str);
    slen = RSTRING_LEN(sub);
    if (slen == 0) return s - sbeg;
    e = RSTRING_END(str);
    t = RSTRING_PTR(sub);
    c = *t & 0xff;
    searchlen = s - sbeg + 1;

    do {
        hit = memrchr(sbeg, c, searchlen);
        if (!hit) break;
        adjusted = rb_enc_left_char_head(sbeg, hit, e, enc);
        if (hit != adjusted) {
            /* hit is inside a character, which could still start a match */
            searchlen = adjusted - sbeg + 1;
            continue;
        }
        if (hit + slen <= e && memcmp(hit, t, slen) == 0)
            return hit - sbeg;
        searchlen = adjusted - sbeg;
    } while (searchlen > 0);

    return -1;
}

/* found index in byte */
static rb_len_t
rb_str_rindex(VALUE str, VALUE sub, rb_len_t pos)
{
    rb_len_t len, slen;
    const char *sbeg, *s;
    rb_encoding *enc;
    int singlebyte;

    enc = rb_enc_check(str, sub);
    if (is_broken_string(sub)) return -1;
    singlebyte = single_byte_optimizable(str);
    len = singlebyte ? RSTRING_LEN(str) : str_strlen(str, enc); /* rb_enc_check */
    slen = str_strlen(sub, enc); /* rb_enc_check */

    /* substring longer than string */
    if (len < slen) return -1;
    /* character counts, so the byte tail can still be shorter than sub */
    if (len - pos < slen) pos = len - slen;
    if (len == 0) return pos;

    sbeg = RSTRING_PTR(str);

    if (pos == 0) {
        if (RSTRING_LEN(sub) <= RSTRING_LEN(str) &&
            memcmp(sbeg, RSTRING_PTR(sub), RSTRING_LEN(sub)) == 0) {
            return 0;
        }
        else {
            return -1;
        }
    }

    s = str_nth(sbeg, RSTRING_END(str), pos, enc, singlebyte);
    return str_rindex(str, sub, s, enc);
}

/*
 *  call-seq:
 *    rindex(pattern, offset = self.length) -> integer or nil
 *
 *  Returns the integer position of the _last_ substring that matches the given argument +pattern+,
 *  or +nil+ if none found.
 *
 *  When +pattern+ is a string, returns the index of the last matching substring in self:
 *
 *    'foo'.rindex('f')       # => 0
 *    'foo'.rindex('o')       # => 2
 *    'foo'.rindex('oo')      # => 1
 *    'foo'.rindex('ooo')     # => nil
 *    'こんにちは'.rindex('ち') # => 3
 *
 *  When +pattern+ is a Regexp, returns the index of the last match in self:
 *
 *    'foo'.rindex(/f/)   # => 0
 *    'foo'.rindex(/o/)   # => 2
 *    'foo'.rindex(/oo/)  # => 1
 *    'foo'.rindex(/ooo/) # => nil
 *
 *  When +offset+ is non-negative, it specifies the maximum starting position in the
 *  string to end the search:
 *
 *    'foo'.rindex('o', 0) # => nil
 *    'foo'.rindex('o', 1) # => 1
 *    'foo'.rindex('o', 2) # => 2
 *    'foo'.rindex('o', 3) # => 2
 *
 *  With negative integer argument +offset+,
 *  selects the search position by counting backward from the end of +self+:
 *
 *    'foo'.rindex('o', -1) # => 2
 *    'foo'.rindex('o', -2) # => 1
 *    'foo'.rindex('o', -3) # => nil
 *    'foo'.rindex('o', -4) # => nil
 *
 *  The last match means starting at the possible last position, not
 *  the last of longest matches:
 *
 *    'foo'.rindex(/o+/) # => 2
 *    $~                 # => #<MatchData "o">
 *
 *  To get the last longest match, combine with negative lookbehind:
 *
 *    'foo'.rindex(/(?<!o)o+/) # => 1
 *    $~                       # => #<MatchData "oo">
 *
 *  Or String#index with negative lookforward.
 *
 *    'foo'.index(/o+(?!.*o)/) # => 1
 *    $~                       # => #<MatchData "oo">
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_rindex_m(int argc, VALUE *argv, VALUE str)
{
    VALUE sub;
    VALUE initpos;
    rb_encoding *enc = STR_ENC_GET(str);
    rb_len_t pos, len = str_strlen(str, enc); /* str's enc */

    if (rb_scan_args(argc, argv, "11", &sub, &initpos) == 2) {
        pos = NUM2LEN(initpos);
        if (pos < 0 && (pos += len) < 0) {
            if (RB_TYPE_P(sub, T_REGEXP)) {
                rb_backref_set(Qnil);
            }
            return Qnil;
        }
        if (pos > len) pos = len;
    }
    else {
        pos = len;
    }

    if (RB_TYPE_P(sub, T_REGEXP)) {
        /* enc = rb_enc_check(str, sub); */
        pos = str_offset(RSTRING_PTR(str), RSTRING_END(str), pos,
                         enc, single_byte_optimizable(str));

        if (rb_reg_search(sub, str, pos, 1) >= 0) {
            VALUE match = rb_backref_get();
            pos = rb_str_sublen(str, RMATCH_BEG(match, 0));
            return LEN2NUM(pos);
        }
    }
    else {
        StringValue(sub);
        pos = rb_str_rindex(str, sub, pos);
        if (pos >= 0) {
            pos = rb_str_sublen(str, pos);
            return LEN2NUM(pos);
        }
    }
    return Qnil;
}

static rb_len_t
rb_str_byterindex(VALUE str, VALUE sub, rb_len_t pos)
{
    rb_len_t len, slen;
    const char *sbeg, *s;
    rb_encoding *enc;

    enc = rb_enc_check(str, sub);
    if (is_broken_string(sub)) return -1;
    len = RSTRING_LEN(str);
    slen = RSTRING_LEN(sub);

    /* substring longer than string */
    if (len < slen) return -1;
    if (len - pos < slen) pos = len - slen;
    if (len == 0) return pos;

    sbeg = RSTRING_PTR(str);

    if (pos == 0) {
        if (memcmp(sbeg, RSTRING_PTR(sub), RSTRING_LEN(sub)) == 0)
            return 0;
        else
            return -1;
    }

    s = sbeg + pos;
    return str_rindex(str, sub, s, enc);
}

/*
 *  call-seq:
 *    byterindex(object, offset = self.bytesize) -> integer or nil
 *
 *  Returns the 0-based integer index of a substring of +self+
 *  that is the _last_ match for the given +object+ (a string or Regexp) and +offset+,
 *  or +nil+ if there is no such substring;
 *  the returned index is the count of _bytes_ (not characters).
 *
 *  When +object+ is a string,
 *  returns the index of the _last_ found substring equal to +object+:
 *
 *    s = 'foo'           # => "foo"
 *    s.size              # => 3 # Three 1-byte characters.
 *    s.bytesize          # => 3 # Three bytes.
 *    s.byterindex('f')   # => 0
 *    s.byterindex('o')   # => 2
 *    s.byterindex('oo')  # => 1
 *    s.byterindex('ooo') # => nil
 *
 *  When +object+ is a Regexp,
 *  returns the index of the last found substring matching +object+;
 *  updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables]:
 *
 *    s = 'foo'
 *    s.byterindex(/f/)   # => 0
 *    $~                  # => #<MatchData "f">
 *    s.byterindex(/o/)   # => 2
 *    s.byterindex(/oo/)  # => 1
 *    s.byterindex(/ooo/) # => nil
 *    $~                  # => nil
 *
 *  The last match means starting at the possible last position,
 *  not the last of the longest matches:
 *
 *    s = 'foo'
 *    s.byterindex(/o+/) # => 2
 *    $~                 #=> #<MatchData "o">
 *
 *  To get the last longest match, use a negative lookbehind:
 *
 *    s = 'foo'
 *    s.byterindex(/(?<!o)o+/) # => 1
 *    $~                       # => #<MatchData "oo">
 *
 *  Or use method #byteindex with negative lookahead:
 *
 *    s = 'foo'
 *    s.byteindex(/o+(?!.*o)/) # => 1
 *    $~                       #=> #<MatchData "oo">
 *
 *  \Integer argument +offset+, if given, specifies the 0-based index
 *  of the byte where searching is to end.
 *
 *  When +offset+ is non-negative,
 *  searching ends at byte position +offset+:
 *
 *    s = 'foo'
 *    s.byterindex('o', 0) # => nil
 *    s.byterindex('o', 1) # => 1
 *    s.byterindex('o', 2) # => 2
 *    s.byterindex('o', 3) # => 2
 *
 *  When +offset+ is negative, counts backward from the end of +self+:
 *
 *    s = 'foo'
 *    s.byterindex('o', -1) # => 2
 *    s.byterindex('o', -2) # => 1
 *    s.byterindex('o', -3) # => nil
 *
 *  Raises IndexError if the byte at +offset+ is not the first byte of a character:
 *
 *    s = "\uFFFF\uFFFF"        # => "\uFFFF\uFFFF"
 *    s.size                    # => 2 # Two 3-byte characters.
 *    s.bytesize                # => 6 # Six bytes.
 *    s.byterindex("\uFFFF")    # => 3
 *    s.byterindex("\uFFFF", 1) # Raises IndexError
 *    s.byterindex("\uFFFF", 2) # Raises IndexError
 *    s.byterindex("\uFFFF", 3) # => 3
 *    s.byterindex("\uFFFF", 4) # Raises IndexError
 *    s.byterindex("\uFFFF", 5) # Raises IndexError
 *    s.byterindex("\uFFFF", 6) # => 3
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_byterindex_m(int argc, VALUE *argv, VALUE str)
{
    VALUE sub;
    VALUE initpos;
    rb_len_t pos;

    if (rb_scan_args(argc, argv, "11", &sub, &initpos) == 2) {
        pos = NUM2LEN(initpos);
        rb_len_t len = RSTRING_LEN(str);
        if (pos < 0 && (pos += len) < 0) {
            if (RB_TYPE_P(sub, T_REGEXP)) {
                rb_backref_set(Qnil);
            }
            return Qnil;
        }
        if (pos > len) pos = len;
    }
    else {
        pos = RSTRING_LEN(str);
    }

    str_ensure_byte_pos(str, pos);

    if (RB_TYPE_P(sub, T_REGEXP)) {
        if (rb_reg_search(sub, str, pos, 1) >= 0) {
            VALUE match = rb_backref_get();
            pos = RMATCH_BEG(match, 0);
            return LEN2NUM(pos);
        }
    }
    else {
        StringValue(sub);
        pos = rb_str_byterindex(str, sub, pos);
        if (pos >= 0) return LEN2NUM(pos);
    }
    return Qnil;
}

/*
 *  call-seq:
 *    self =~ other -> integer or nil
 *
 *  When +other+ is a Regexp:
 *
 *  - Returns the integer index (in characters) of the first match
 *    for +self+ and +other+, or +nil+ if none;
 *  - Updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables].
 *
 *  Examples:
 *
 *    'foo' =~ /f/ # => 0
 *    $~           # => #<MatchData "f">
 *    'foo' =~ /o/ # => 1
 *    $~           # => #<MatchData "o">
 *    'foo' =~ /x/ # => nil
 *    $~           # => nil
 *
 *  Note that <tt>string =~ regexp</tt> is different from <tt>regexp =~ string</tt>
 *  (see Regexp#=~):
 *
 *    number = nil
 *    'no. 9' =~ /(?<number>\d+)/ # => 4
 *    number                      # => nil # Not assigned.
 *    /(?<number>\d+)/ =~ 'no. 9' # => 4
 *    number                      # => "9" # Assigned.
 *
 *  When +other+ is not a Regexp, returns the value
 *  returned by <tt>other =~ self</tt>.
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_match(VALUE x, VALUE y)
{
    switch (OBJ_BUILTIN_TYPE(y)) {
      case T_STRING:
        rb_raise(rb_eTypeError, "type mismatch: String given");

      case T_REGEXP:
        return rb_reg_match(y, x);

      default:
        return rb_funcall(y, idEqTilde, 1, x);
    }
}


static VALUE get_pat(VALUE);


/*
 *  call-seq:
 *    match(pattern, offset = 0) -> matchdata or nil
 *    match(pattern, offset = 0) {|matchdata| ... } -> object
 *
 *  Creates a MatchData object based on +self+ and the given arguments;
 *  updates {Regexp Global Variables}[rdoc-ref:Regexp@Global+Variables].
 *
 *  - Computes +regexp+ by converting +pattern+ (if not already a Regexp).
 *
 *      regexp = Regexp.new(pattern)
 *
 *    Passing untrusted input as a string +pattern+ is generally not recommended;
 *    see {Untrusted Patterns}[rdoc-ref:Regexp@Untrusted+Patterns].
 *
 *  - Calls <tt>regexp.match</tt> with +self+ to compute +matchdata+.
 *    If +offset+ is given, it is also passed (see Regexp#match).
 *
 *  With no block given, returns the computed +matchdata+ or +nil+:
 *
 *    'foo'.match('f')    # => #<MatchData "f">
 *    'foo'.match('o')    # => #<MatchData "o">
 *    'foo'.match('x')    # => nil
 *    'foo'.match('f', 1) # => nil
 *    'foo'.match('o', 1) # => #<MatchData "o">
 *
 *  With a block given and computed +matchdata+ non-nil, calls the block with +matchdata+;
 *  returns the block's return value:
 *
 *    'foo'.match(/o/) {|matchdata| matchdata } # => #<MatchData "o">
 *
 *  With a block given and +nil+ +matchdata+, does not call the block:
 *
 *    'foo'.match(/x/) {|matchdata| fail 'Cannot happen' } # => nil
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_match_m(int argc, VALUE *argv, VALUE str)
{
    VALUE re, result;
    if (argc < 1)
        rb_check_arity(argc, 1, 2);
    re = argv[0];
    argv[0] = str;
    result = rb_funcallv(get_pat(re), rb_intern("match"), argc, argv);
    if (!NIL_P(result) && rb_block_given_p()) {
        return rb_yield(result);
    }
    return result;
}

/*
 *  call-seq:
 *    match?(pattern, offset = 0) -> true or false
 *
 *  Returns whether a match is found for +self+ and the given arguments;
 *  does not update {Regexp Global Variables}[rdoc-ref:Regexp@Global+Variables].
 *
 *  Computes +regexp+ by converting +pattern+ (if not already a Regexp):
 *
 *    regexp = Regexp.new(pattern)
 *
 *  Passing untrusted input as a string +pattern+ is generally not recommended;
 *  see {Untrusted Patterns}[rdoc-ref:Regexp@Untrusted+Patterns].
 *
 *  The search for +regexp+ in +self+ begins at the given character +offset+.
 *  Returns +true+ if a match is found, +false+ otherwise:
 *
 *    'foo'.match?(/o/) # => true
 *    'foo'.match?('o') # => true
 *    'foo'.match?(/x/) # => false
 *    'foo'.match?('f', 1) # => false
 *    'foo'.match?('o', 1) # => true
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_match_m_p(int argc, VALUE *argv, VALUE str)
{
    VALUE re;
    rb_check_arity(argc, 1, 2);
    re = get_pat(argv[0]);
    return rb_reg_match_p(re, str, argc > 1 ? NUM2LEN(argv[1]) : 0);
}

enum neighbor_char {
    NEIGHBOR_NOT_CHAR,
    NEIGHBOR_FOUND,
    NEIGHBOR_WRAPPED
};

static enum neighbor_char
enc_succ_char(char *p, rb_len_t len, rb_encoding *enc)
{
    rb_len_t i;
    int l;

    if (rb_enc_mbminlen(enc) > 1) {
        /* wchar, trivial case */
        int r = rb_enc_precise_mbclen(p, p + len, enc), c;
        if (!MBCLEN_CHARFOUND_P(r)) {
            return NEIGHBOR_NOT_CHAR;
        }
        c = rb_enc_mbc_to_codepoint(p, p + len, enc) + 1;
        l = rb_enc_code_to_mbclen(c, enc);
        if (!l) return NEIGHBOR_NOT_CHAR;
        if (l != len) return NEIGHBOR_WRAPPED;
        rb_enc_mbcput(c, p, enc);
        r = rb_enc_precise_mbclen(p, p + len, enc);
        if (!MBCLEN_CHARFOUND_P(r)) {
            return NEIGHBOR_NOT_CHAR;
        }
        return NEIGHBOR_FOUND;
    }
    while (1) {
        for (i = len-1; 0 <= i && (unsigned char)p[i] == 0xff; i--)
            p[i] = '\0';
        if (i < 0)
            return NEIGHBOR_WRAPPED;
        ++((unsigned char*)p)[i];
        l = rb_enc_precise_mbclen(p, p+len, enc);
        if (MBCLEN_CHARFOUND_P(l)) {
            l = MBCLEN_CHARFOUND_LEN(l);
            if (l == len) {
                return NEIGHBOR_FOUND;
            }
            else {
                memset(p+l, 0xff, len-l);
            }
        }
        if (MBCLEN_INVALID_P(l) && i < len-1) {
            rb_len_t len2;
            int l2;
            for (len2 = len-1; 0 < len2; len2--) {
                l2 = rb_enc_precise_mbclen(p, p+len2, enc);
                if (!MBCLEN_INVALID_P(l2))
                    break;
            }
            memset(p+len2+1, 0xff, len-(len2+1));
        }
    }
}

static enum neighbor_char
enc_pred_char(char *p, rb_len_t len, rb_encoding *enc)
{
    rb_len_t i;
    int l;
    if (rb_enc_mbminlen(enc) > 1) {
        /* wchar, trivial case */
        int r = rb_enc_precise_mbclen(p, p + len, enc), c;
        if (!MBCLEN_CHARFOUND_P(r)) {
            return NEIGHBOR_NOT_CHAR;
        }
        c = rb_enc_mbc_to_codepoint(p, p + len, enc);
        if (!c) return NEIGHBOR_NOT_CHAR;
        --c;
        l = rb_enc_code_to_mbclen(c, enc);
        if (!l) return NEIGHBOR_NOT_CHAR;
        if (l != len) return NEIGHBOR_WRAPPED;
        rb_enc_mbcput(c, p, enc);
        r = rb_enc_precise_mbclen(p, p + len, enc);
        if (!MBCLEN_CHARFOUND_P(r)) {
            return NEIGHBOR_NOT_CHAR;
        }
        return NEIGHBOR_FOUND;
    }
    while (1) {
        for (i = len-1; 0 <= i && (unsigned char)p[i] == 0; i--)
            p[i] = '\xff';
        if (i < 0)
            return NEIGHBOR_WRAPPED;
        --((unsigned char*)p)[i];
        l = rb_enc_precise_mbclen(p, p+len, enc);
        if (MBCLEN_CHARFOUND_P(l)) {
            l = MBCLEN_CHARFOUND_LEN(l);
            if (l == len) {
                return NEIGHBOR_FOUND;
            }
            else {
                memset(p+l, 0, len-l);
            }
        }
        if (MBCLEN_INVALID_P(l) && i < len-1) {
            rb_len_t len2;
            int l2;
            for (len2 = len-1; 0 < len2; len2--) {
                l2 = rb_enc_precise_mbclen(p, p+len2, enc);
                if (!MBCLEN_INVALID_P(l2))
                    break;
            }
            memset(p+len2+1, 0, len-(len2+1));
        }
    }
}

/*
  overwrite +p+ by succeeding letter in +enc+ and returns
  NEIGHBOR_FOUND or NEIGHBOR_WRAPPED.
  When NEIGHBOR_WRAPPED, carried-out letter is stored into carry.
  assuming each ranges are successive, and mbclen
  never change in each ranges.
  NEIGHBOR_NOT_CHAR is returned if invalid character or the range has only one
  character.
 */
static enum neighbor_char
enc_succ_alnum_char(char *p, rb_len_t len, rb_encoding *enc, char *carry)
{
    enum neighbor_char ret;
    unsigned int c;
    int ctype;
    int range;
    char save[ONIGENC_CODE_TO_MBC_MAXLEN];

    /* skip 03A2, invalid char between GREEK CAPITAL LETTERS */
    int try;
    const int max_gaps = 1;

    c = rb_enc_mbc_to_codepoint(p, p+len, enc);
    if (rb_enc_isctype(c, ONIGENC_CTYPE_DIGIT, enc))
        ctype = ONIGENC_CTYPE_DIGIT;
    else if (rb_enc_isctype(c, ONIGENC_CTYPE_ALPHA, enc))
        ctype = ONIGENC_CTYPE_ALPHA;
    else
        return NEIGHBOR_NOT_CHAR;

    MEMCPY(save, p, char, len);
    for (try = 0; try <= max_gaps; ++try) {
        ret = enc_succ_char(p, len, enc);
        if (ret == NEIGHBOR_FOUND) {
            c = rb_enc_mbc_to_codepoint(p, p+len, enc);
            if (rb_enc_isctype(c, ctype, enc))
                return NEIGHBOR_FOUND;
        }
    }
    MEMCPY(p, save, char, len);
    range = 1;
    while (1) {
        MEMCPY(save, p, char, len);
        ret = enc_pred_char(p, len, enc);
        if (ret == NEIGHBOR_FOUND) {
            c = rb_enc_mbc_to_codepoint(p, p+len, enc);
            if (!rb_enc_isctype(c, ctype, enc)) {
                MEMCPY(p, save, char, len);
                break;
            }
        }
        else {
            MEMCPY(p, save, char, len);
            break;
        }
        range++;
    }
    if (range == 1) {
        return NEIGHBOR_NOT_CHAR;
    }

    if (ctype != ONIGENC_CTYPE_DIGIT) {
        MEMCPY(carry, p, char, len);
        return NEIGHBOR_WRAPPED;
    }

    MEMCPY(carry, p, char, len);
    enc_succ_char(carry, len, enc);
    return NEIGHBOR_WRAPPED;
}


static VALUE str_succ(VALUE str);

/*
 *  call-seq:
 *    succ -> new_str
 *
 *  Returns the successor to +self+. The successor is calculated by
 *  incrementing characters.
 *
 *  The first character to be incremented is the rightmost alphanumeric:
 *  or, if no alphanumerics, the rightmost character:
 *
 *    'THX1138'.succ   # => "THX1139"
 *    '<<koala>>'.succ # => "<<koalb>>"
 *    '***'.succ       # => '**+'
 *    'こんにちは'.succ  # => "こんにちば"
 *
 *  The successor to a digit is another digit, "carrying" to the next-left
 *  character for a "rollover" from 9 to 0, and prepending another digit
 *  if necessary:
 *
 *    '00'.succ # => "01"
 *    '09'.succ # => "10"
 *    '99'.succ # => "100"
 *
 *  The successor to a letter is another letter of the same case,
 *  carrying to the next-left character for a rollover,
 *  and prepending another same-case letter if necessary:
 *
 *    'aa'.succ # => "ab"
 *    'az'.succ # => "ba"
 *    'zz'.succ # => "aaa"
 *    'AA'.succ # => "AB"
 *    'AZ'.succ # => "BA"
 *    'ZZ'.succ # => "AAA"
 *
 *  The successor to a non-alphanumeric character is the next character
 *  in the underlying character set's collating sequence,
 *  carrying to the next-left character for a rollover,
 *  and prepending another character if necessary:
 *
 *    s = 0.chr * 3   # => "\x00\x00\x00"
 *    s.succ        # => "\x00\x00\x01"
 *    s = 255.chr * 3 # => "\xFF\xFF\xFF"
 *    s.succ        # => "\x01\x00\x00\x00"
 *
 *  Carrying can occur between and among mixtures of alphanumeric characters:
 *
 *    s = 'zz99zz99' # => "zz99zz99"
 *    s.succ         # => "aaa00aa00"
 *    s = '99zz99zz' # => "99zz99zz"
 *    s.succ         # => "100aa00aa"
 *
 *  The successor to an empty +String+ is a new empty +String+:
 *
 *    ''.succ # => ""
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

VALUE
rb_str_succ(VALUE orig)
{
    VALUE str;
    str = str_enc_new(rb_cString, RSTRING_PTR(orig), RSTRING_LEN(orig), STR_ENC_GET(orig));
    rb_enc_cr_str_copy_for_substr(str, orig);
    return str_succ(str);
}

static VALUE
str_succ(VALUE str)
{
    rb_encoding *enc;
    char *sbeg, *s, *e, *last_alnum = 0;
    int found_alnum = 0;
    rb_len_t l, slen;
    char carry[ONIGENC_CODE_TO_MBC_MAXLEN] = "\1";
    rb_len_t carry_pos = 0, carry_len = 1;
    enum neighbor_char neighbor = NEIGHBOR_FOUND;

    slen = RSTRING_LEN(str);
    if (slen == 0) return str;

    enc = STR_ENC_GET(str);
    sbeg = RSTRING_PTR(str);
    s = e = sbeg + slen;

    while ((s = rb_enc_prev_char(sbeg, s, e, enc)) != 0) {
        if (neighbor == NEIGHBOR_NOT_CHAR && last_alnum) {
            if (ISALPHA(*last_alnum) ? ISDIGIT(*s) :
                ISDIGIT(*last_alnum) ? ISALPHA(*s) : 0) {
                break;
            }
        }
        l = rb_enc_precise_mbclen(s, e, enc);
        if (!ONIGENC_MBCLEN_CHARFOUND_P(l)) continue;
        l = ONIGENC_MBCLEN_CHARFOUND_LEN(l);
        neighbor = enc_succ_alnum_char(s, l, enc, carry);
        switch (neighbor) {
          case NEIGHBOR_NOT_CHAR:
            continue;
          case NEIGHBOR_FOUND:
            return str;
          case NEIGHBOR_WRAPPED:
            last_alnum = s;
            break;
        }
        found_alnum = 1;
        carry_pos = s - sbeg;
        carry_len = l;
    }
    if (!found_alnum) {		/* str contains no alnum */
        s = e;
        while ((s = rb_enc_prev_char(sbeg, s, e, enc)) != 0) {
            enum neighbor_char neighbor;
            char tmp[ONIGENC_CODE_TO_MBC_MAXLEN];
            l = rb_enc_precise_mbclen(s, e, enc);
            if (!ONIGENC_MBCLEN_CHARFOUND_P(l)) continue;
            l = ONIGENC_MBCLEN_CHARFOUND_LEN(l);
            MEMCPY(tmp, s, char, l);
            neighbor = enc_succ_char(tmp, l, enc);
            switch (neighbor) {
              case NEIGHBOR_FOUND:
                MEMCPY(s, tmp, char, l);
                /* "\x7F" becomes "\x80", so the copied 7BIT is stale. */
                ENC_CODERANGE_CLEAR(str);
                return str;
              case NEIGHBOR_WRAPPED:
                MEMCPY(s, tmp, char, l);
                break;
              case NEIGHBOR_NOT_CHAR:
                break;
            }
            if (rb_enc_precise_mbclen(s, s+l, enc) != l) {
                /* wrapped to \0...\0.  search next valid char. */
                enc_succ_char(s, l, enc);
            }
            if (!rb_enc_asciicompat(enc)) {
                MEMCPY(carry, s, char, l);
                carry_len = l;
            }
            carry_pos = s - sbeg;
        }
        ENC_CODERANGE_SET(str, ENC_CODERANGE_UNKNOWN);
    }
    RESIZE_CAPA(str, slen + carry_len);
    sbeg = RSTRING_PTR(str);
    s = sbeg + carry_pos;
    memmove(s + carry_len, s, slen - carry_pos);
    memmove(s, carry, carry_len);
    slen += carry_len;
    STR_SET_LEN(str, slen);
    TERM_FILL(&sbeg[slen], rb_enc_mbminlen(enc));
    rb_enc_str_coderange(str);
    return str;
}


/*
 *  call-seq:
 *    succ! -> self
 *
 *  Like String#succ, but modifies +self+ in place; returns +self+.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_succ_bang(VALUE str)
{
    rb_str_modify(str);
    str_succ(str);
    return str;
}

static int
all_digits_p(const char *s, rb_len_t len)
{
    while (len-- > 0) {
        if (!ISDIGIT(*s)) return 0;
        s++;
    }
    return 1;
}

static int
str_upto_i(VALUE str, VALUE arg)
{
    rb_yield(str);
    return 0;
}

/*
 *  call-seq:
 *    upto(other_string, exclusive = false) {|string| ... } -> self
 *    upto(other_string, exclusive = false) -> new_enumerator
 *
 *  With a block given, calls the block with each +String+ value
 *  returned by successive calls to String#succ;
 *  the first value is +self+, the next is <tt>self.succ</tt>, and so on;
 *  the sequence terminates when value +other_string+ is reached;
 *  returns +self+:
 *
 *    a = []
 *    'a'.upto('f') {|c| a.push(c) }
 *    a # => ["a", "b", "c", "d", "e", "f"]
 *
 *    a = []
 *    'Ж'.upto('П') {|c| a.push(c) }
 *    a # => ["Ж", "З", "И", "Й", "К", "Л", "М", "Н", "О", "П"]
 *
 *    a = []
 *    'よ'.upto('ろ') {|c| a.push(c) }
 *    a # => ["よ", "ら", "り", "る", "れ", "ろ"]
 *
 *    a = []
 *    'a8'.upto('b6') {|c| a.push(c) }
 *    a # => ["a8", "a9", "b0", "b1", "b2", "b3", "b4", "b5", "b6"]
 *
 *  If argument +exclusive+ is given as a truthy object, the last value is omitted:
 *
 *    a = []
 *    'a'.upto('f', true) {|c| a.push(c) }
 *    a # => ["a", "b", "c", "d", "e"]
 *
 *  If +other_string+ would not be reached, does not call the block:
 *
 *    '25'.upto('5') {|s| fail s }
 *    'aa'.upto('a') {|s| fail s }
 *
 *  With no block given, returns a new Enumerator:
 *
 *    'a8'.upto('b6') # => #<Enumerator: "a8":upto("b6")>
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_upto(int argc, VALUE *argv, VALUE beg)
{
    VALUE end, exclusive;

    rb_scan_args(argc, argv, "11", &end, &exclusive);
    RETURN_ENUMERATOR(beg, argc, argv);
    return rb_str_upto_each(beg, end, RTEST(exclusive), str_upto_i, Qnil);
}

VALUE
rb_str_upto_each(VALUE beg, VALUE end, int excl, int (*each)(VALUE, VALUE), VALUE arg)
{
    VALUE current, after_end;
    ID succ;
    int n, ascii;
    rb_encoding *enc;

    CONST_ID(succ, "succ");
    StringValue(end);
    enc = rb_enc_check(beg, end);
    ascii = (is_ascii_string(beg) && is_ascii_string(end));
    /* single character */
    if (RSTRING_LEN(beg) == 1 && RSTRING_LEN(end) == 1 && ascii) {
        char c = RSTRING_PTR(beg)[0];
        char e = RSTRING_PTR(end)[0];

        if (c > e || (excl && c == e)) return beg;
        for (;;) {
            VALUE str = rb_enc_str_new(&c, 1, enc);
            ENC_CODERANGE_SET(str, RUBY_ENC_CODERANGE_7BIT);
            if ((*each)(str, arg)) break;
            if (!excl && c == e) break;
            c++;
            if (excl && c == e) break;
        }
        return beg;
    }
    /* both edges are all digits */
    if (ascii && ISDIGIT(RSTRING_PTR(beg)[0]) && ISDIGIT(RSTRING_PTR(end)[0]) &&
        all_digits_p(RSTRING_PTR(beg), RSTRING_LEN(beg)) &&
        all_digits_p(RSTRING_PTR(end), RSTRING_LEN(end))) {
        VALUE b, e;
        int width;

        width = RSTRING_LENINT(beg);
        b = rb_str_to_inum(beg, 10, FALSE);
        e = rb_str_to_inum(end, 10, FALSE);
        if (FIXNUM_P(b) && FIXNUM_P(e)) {
            long bi = FIX2LONG(b);
            long ei = FIX2LONG(e);
            rb_encoding *usascii = rb_usascii_encoding();

            while (bi <= ei) {
                if (excl && bi == ei) break;
                if ((*each)(rb_enc_sprintf(usascii, "%.*ld", width, bi), arg)) break;
                bi++;
            }
        }
        else {
            ID op = excl ? '<' : idLE;
            VALUE args[2], fmt = rb_fstring_lit("%.*d");

            args[0] = INT2FIX(width);
            while (rb_funcall(b, op, 1, e)) {
                args[1] = b;
                if ((*each)(rb_str_format(numberof(args), args, fmt), arg)) break;
                b = rb_funcallv(b, succ, 0, 0);
            }
        }
        return beg;
    }
    /* normal case */
    n = rb_str_cmp(beg, end);
    if (n > 0 || (excl && n == 0)) return beg;

    after_end = rb_funcallv(end, succ, 0, 0);
    current = str_duplicate(rb_cString, beg);
    while (!rb_str_equal(current, after_end)) {
        VALUE next = Qnil;
        if (excl || !rb_str_equal(current, end))
            next = rb_funcallv(current, succ, 0, 0);
        if ((*each)(current, arg)) break;
        if (NIL_P(next)) break;
        current = next;
        StringValue(current);
        if (excl && rb_str_equal(current, end)) break;
        if (RSTRING_LEN(current) > RSTRING_LEN(end) || RSTRING_LEN(current) == 0)
            break;
    }

    return beg;
}

VALUE
rb_str_upto_endless_each(VALUE beg, int (*each)(VALUE, VALUE), VALUE arg)
{
    VALUE current;
    ID succ;

    CONST_ID(succ, "succ");
    /* both edges are all digits */
    if (is_ascii_string(beg) && ISDIGIT(RSTRING_PTR(beg)[0]) &&
        all_digits_p(RSTRING_PTR(beg), RSTRING_LEN(beg))) {
        VALUE b, args[2], fmt = rb_fstring_lit("%.*d");
        int width = RSTRING_LENINT(beg);
        b = rb_str_to_inum(beg, 10, FALSE);
        if (FIXNUM_P(b)) {
            long bi = FIX2LONG(b);
            rb_encoding *usascii = rb_usascii_encoding();

            while (FIXABLE(bi)) {
                if ((*each)(rb_enc_sprintf(usascii, "%.*ld", width, bi), arg)) break;
                bi++;
            }
            b = LONG2NUM(bi);
        }
        args[0] = INT2FIX(width);
        while (1) {
            args[1] = b;
            if ((*each)(rb_str_format(numberof(args), args, fmt), arg)) break;
            b = rb_funcallv(b, succ, 0, 0);
        }
    }
    /* normal case */
    current = str_duplicate(rb_cString, beg);
    while (1) {
        VALUE next = rb_funcallv(current, succ, 0, 0);
        if ((*each)(current, arg)) break;
        current = next;
        StringValue(current);
        if (RSTRING_LEN(current) == 0)
            break;
    }

    return beg;
}

static int
include_range_i(VALUE str, VALUE arg)
{
    VALUE *argp = (VALUE *)arg;
    if (!rb_equal(str, *argp)) return 0;
    *argp = Qnil;
    return 1;
}

VALUE
rb_str_include_range_p(VALUE beg, VALUE end, VALUE val, VALUE exclusive)
{
    beg = rb_str_new_frozen(beg);
    StringValue(end);
    end = rb_str_new_frozen(end);
    if (NIL_P(val)) return Qfalse;
    val = rb_check_string_type(val);
    if (NIL_P(val)) return Qfalse;
    if (rb_enc_asciicompat(STR_ENC_GET(beg)) &&
        rb_enc_asciicompat(STR_ENC_GET(end)) &&
        rb_enc_asciicompat(STR_ENC_GET(val))) {
        const char *bp = RSTRING_PTR(beg);
        const char *ep = RSTRING_PTR(end);
        const char *vp = RSTRING_PTR(val);
        if (RSTRING_LEN(beg) == 1 && RSTRING_LEN(end) == 1) {
            if (RSTRING_LEN(val) == 0 || RSTRING_LEN(val) > 1)
                return Qfalse;
            else {
                char b = *bp;
                char e = *ep;
                char v = *vp;

                if (ISASCII(b) && ISASCII(e) && ISASCII(v)) {
                    if (b <= v && v < e) return Qtrue;
                    return RBOOL(!RTEST(exclusive) && b <= v && v == e);
                }
            }
        }
#if 0
        /* both edges are all digits */
        if (ISDIGIT(*bp) && ISDIGIT(*ep) &&
            all_digits_p(bp, RSTRING_LEN(beg)) &&
            all_digits_p(ep, RSTRING_LEN(end))) {
            /* TODO */
        }
#endif
    }
    rb_str_upto_each(beg, end, RTEST(exclusive), include_range_i, (VALUE)&val);

    return RBOOL(NIL_P(val));
}

static VALUE
rb_str_subpat(VALUE str, VALUE re, VALUE backref)
{
    if (rb_reg_search(re, str, 0, 0) >= 0) {
        VALUE match = rb_backref_get();
        int nth = rb_reg_backref_number(match, backref);
        return rb_reg_nth_match(nth, match);
    }
    return Qnil;
}

static VALUE
rb_str_aref(VALUE str, VALUE indx)
{
    rb_len_t idx;

    if (FIXNUM_P(indx)) {
        idx = FIX2LONG(indx);
    }
    else if (RB_TYPE_P(indx, T_REGEXP)) {
        return rb_str_subpat(str, indx, INT2FIX(0));
    }
    else if (RB_TYPE_P(indx, T_STRING)) {
        if (rb_str_index(str, indx, 0) != -1)
            return str_duplicate(rb_cString, indx);
        return Qnil;
    }
    else {
        /* check if indx is Range */
        rb_len_t beg, len = str_strlen(str, NULL);
        switch (rb_range_beg_len(indx, &beg, &len, len, 0)) {
          case Qfalse:
            break;
          case Qnil:
            return Qnil;
          default:
            return rb_str_substr(str, beg, len);
        }
        idx = NUM2LEN(indx);
    }

    return str_substr(str, idx, 1, FALSE);
}


/*
 *  call-seq:
 *    self[offset] -> new_string or nil
 *    self[offset, size] -> new_string or nil
 *    self[range] -> new_string or nil
 *    self[regexp, capture = 0] -> new_string or nil
 *    self[substring] -> new_string or nil
 *
 *  Returns the substring of +self+ specified by the arguments.
 *
 *  <b>Form <tt>self[offset]</tt></b>
 *
 *  With non-negative integer argument +offset+ given,
 *  returns the 1-character substring found in self at character offset +offset+:
 *
 *    'hello'[0]    # => "h"
 *    'hello'[4]    # => "o"
 *    'hello'[5]    # => nil
 *    'こんにちは'[4] # => "は"
 *
 *  With negative integer argument +offset+ given,
 *  counts backward from the end of +self+:
 *
 *    'hello'[-1] # => "o"
 *    'hello'[-5] # => "h"
 *    'hello'[-6] # => nil
 *
 *  <b>Form <tt>self[offset, size]</tt></b>
 *
 *  With integer arguments +offset+ and +size+ given,
 *  returns a substring of size +size+ characters (as available)
 *  beginning at character offset specified by +offset+.
 *
 *  If argument +offset+ is non-negative,
 *  the offset is +offset+:
 *
 *    'hello'[0, 1]  # => "h"
 *    'hello'[0, 5]  # => "hello"
 *    'hello'[0, 6]  # => "hello"
 *    'hello'[2, 3]  # => "llo"
 *    'hello'[2, 0]  # => ""
 *    'hello'[2, -1] # => nil
 *
 *  If argument +offset+ is negative,
 *  counts backward from the end of +self+:
 *
 *    'hello'[-1, 1] # => "o"
 *    'hello'[-5, 5] # => "hello"
 *    'hello'[-1, 0] # => ""
 *    'hello'[-6, 5] # => nil
 *
 *  Special case: if +offset+ equals the size of +self+,
 *  returns a new empty string:
 *
 *    'hello'[5, 3]  # => ""
 *
 *  <b>Form <tt>self[range]</tt></b>
 *
 *  With Range argument +range+ given,
 *  forms substring <tt>self[range.start, range.size]</tt>:
 *
 *    'hello'[0..2]  # => "hel"
 *    'hello'[0, 3]  # => "hel"
 *
 *    'hello'[0...2] # => "he"
 *    'hello'[0, 2]  # => "he"
 *
 *    'hello'[0, 0]  # => ""
 *    'hello'[0...0] # => ""
 *
 *  <b>Form <tt>self[regexp, capture = 0]</tt></b>
 *
 *  With Regexp argument +regexp+ given and +capture+ as zero,
 *  searches for a matching substring in +self+;
 *  updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables]:
 *
 *    'hello'[/ell/]     # => "ell"
 *    'hello'[/l+/]      # => "ll"
 *    'hello'[//]        # => ""
 *    'hello'[/nosuch/]  # => nil
 *
 *  With +capture+ as a positive integer +n+,
 *  returns the +n+th matched group:
 *
 *    'hello'[/(h)(e)(l+)(o)/]    # => "hello"
 *    'hello'[/(h)(e)(l+)(o)/, 1] # => "h"
 *    $1                          # => "h"
 *    'hello'[/(h)(e)(l+)(o)/, 2] # => "e"
 *    $2                          # => "e"
 *    'hello'[/(h)(e)(l+)(o)/, 3] # => "ll"
 *    'hello'[/(h)(e)(l+)(o)/, 4] # => "o"
 *    'hello'[/(h)(e)(l+)(o)/, 5] # => nil
 *
 *  <b>Form <tt>self[substring]</tt></b>
 *
 *  With string argument +substring+ given,
 *  returns the matching substring of +self+, if found:
 *
 *    'hello'['ell']      # => "ell"
 *    'hello'['']         # => ""
 *    'hello'['nosuch']   # => nil
 *    'こんにちは'['んにち'] # => "んにち"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_aref_m(int argc, VALUE *argv, VALUE str)
{
    if (argc == 2) {
        if (RB_TYPE_P(argv[0], T_REGEXP)) {
            return rb_str_subpat(str, argv[0], argv[1]);
        }
        else {
            return rb_str_substr_two_fixnums(str, argv[0], argv[1], TRUE);
        }
    }
    rb_check_arity(argc, 1, 2);
    return rb_str_aref(str, argv[0]);
}

VALUE
rb_str_drop_bytes(VALUE str, rb_len_t len)
{
    str_modifiable(str);

    char *ptr;
    rb_len_t olen;
    RSTRING_GETMEM(str, ptr, olen);
    if (len > olen) len = olen;
    rb_len_t nlen = olen - len;
    if (str_embed_capa(str) >= nlen + TERM_LEN(str)) {
        char *oldptr = ptr;
        size_t old_capa = RSTRING(str)->as.heap.aux.capa + TERM_LEN(str);
        int fl = (int)(RBASIC(str)->flags & (STR_NOEMBED|STR_SHARED|STR_NOFREE));
        STR_SET_EMBED(str);
        ptr = RSTRING(str)->as.embed.ary;
        memmove(ptr, oldptr + len, nlen);
        if (fl == STR_NOEMBED) {
            str_heap_free_ptr(oldptr, old_capa);
        }
    }
    else {
        if (!STR_SHARED_P(str)) {
            VALUE shared = heap_str_make_shared(rb_obj_class(str), str, TERM_LEN(str));
            rb_enc_cr_str_exact_copy(shared, str);
            OBJ_FREEZE(shared);
        }
        ptr = RSTRING(str)->as.heap.ptr += len;
    }
    STR_SET_LEN(str, nlen);

    if (!SHARABLE_MIDDLE_SUBSTRING) {
        TERM_FILL(ptr + nlen, TERM_LEN(str));
    }
    ENC_CODERANGE_CLEAR(str);
    return str;
}

static void
rb_str_update_1(VALUE str, rb_len_t beg, rb_len_t len, VALUE val, rb_len_t vbeg, rb_len_t vlen)
{
    char *sptr;
    rb_len_t slen;
    int cr;

    if (beg == 0 && vlen == 0) {
        rb_str_drop_bytes(str, len);
        return;
    }

    str_modify_keep_cr(str);
    RSTRING_GETMEM(str, sptr, slen);
    if (len < vlen) {
        if (RB_UNLIKELY(slen > RB_LEN_MAX - (vlen - len))) {
            rb_raise(rb_eArgError, "string sizes too big");
        }
        if ((rb_len_t)str_capacity(str, TERM_LEN(str)) < slen + vlen - len) {
            /* expand string */
            RESIZE_CAPA(str, slen + vlen - len);
            sptr = RSTRING_PTR(str);
        }
    }

    if (ENC_CODERANGE(str) != ENC_CODERANGE_7BIT)
        cr = ENC_CODERANGE_UNKNOWN;
    else if (vlen == 0)
        cr = ENC_CODERANGE_7BIT;
    else if (vlen == RSTRING_LEN(val) || ENC_CODERANGE(val) == ENC_CODERANGE_7BIT)
        cr = rb_enc_str_coderange(val);
    else
        cr = coderange_scan(RSTRING_PTR(val) + vbeg, vlen, get_encoding(val));
    /* broken bytes may form a valid character with the following bytes */
    if (cr == ENC_CODERANGE_BROKEN)
        cr = ENC_CODERANGE_UNKNOWN;

    if (vlen != len) {
        memmove(sptr + beg + vlen,
                sptr + beg + len,
                slen - (beg + len));
    }
    if (vlen < beg && len < 0) {
        MEMZERO(sptr + slen, char, -len);
    }
    if (vlen > 0) {
        memmove(sptr + beg, RSTRING_PTR(val) + vbeg, vlen);
    }
    slen += vlen - len;
    STR_SET_LEN(str, slen);
    TERM_FILL(&sptr[slen], TERM_LEN(str));
    ENC_CODERANGE_SET(str, cr);
}

static inline void
rb_str_update_0(VALUE str, rb_len_t beg, rb_len_t len, VALUE val)
{
    rb_str_update_1(str, beg, len, val, 0, RSTRING_LEN(val));
}

void
rb_str_update(VALUE str, rb_len_t beg, rb_len_t len, VALUE val)
{
    str_modifiable(str);

    rb_len_t slen;
    char *p, *e;
    rb_encoding *enc;
    int singlebyte = single_byte_optimizable(str);

    if (len < 0) rb_raise(rb_eIndexError, "negative length %"PRIdLEN, len);

    StringValue(val);
    enc = rb_enc_check(str, val);
    slen = str_strlen(str, enc); /* rb_enc_check */

    if ((slen < beg) || ((beg < 0) && (beg + slen < 0))) {
        rb_raise(rb_eIndexError, "index %"PRIdLEN" out of string", beg);
    }
    if (beg < 0) {
        beg += slen;
    }
    RUBY_ASSERT(beg >= 0);
    RUBY_ASSERT(beg <= slen);

    if (len > slen - beg) {
        len = slen - beg;
    }
    p = str_nth(RSTRING_PTR(str), RSTRING_END(str), beg, enc, singlebyte);
    if (!p) p = RSTRING_END(str);
    e = str_nth(p, RSTRING_END(str), len, enc, singlebyte);
    if (!e) e = RSTRING_END(str);
    /* error check */
    beg = p - RSTRING_PTR(str);	/* physical position */
    len = e - p;		/* physical length */
    rb_str_update_0(str, beg, len, val);
    rb_enc_associate(str, enc);
}

static void
rb_str_subpat_set(VALUE str, VALUE re, VALUE backref, VALUE val)
{
    int nth;
    VALUE match;
    rb_len_t start, end, len;
    rb_encoding *enc;

    if (rb_reg_search(re, str, 0, 0) < 0) {
        rb_raise(rb_eIndexError, "regexp not matched");
    }
    match = rb_backref_get();
    nth = rb_reg_backref_number(match, backref);
    int num_regs = RMATCH_NREGS(match); /* 1 <= num_regs <= ONIG_MAX_CAPTURE_GROUP_NUM (= 32767) */
    if (nth >= num_regs || nth + num_regs <= 0) {
        rb_raise(rb_eIndexError, "index %d out of regexp", nth);
    }
    if (nth < 0) {
        nth += num_regs;
    }

    start = RMATCH_BEG(match, nth);
    if (start == -1) {
        rb_raise(rb_eIndexError, "regexp group %d not matched", nth);
    }
    end = RMATCH_END(match, nth);
    len = end - start;

    StringValue(val);
    if (start + len > RSTRING_LEN(str)) {
        rb_raise(rb_eRuntimeError, "string modified");
    }

    enc = rb_enc_check_str(str, val);
    rb_str_update_0(str, start, len, val);
    rb_enc_associate(str, enc);
}

static VALUE
rb_str_aset(VALUE str, VALUE indx, VALUE val)
{
    rb_len_t idx, beg;

    switch (TYPE(indx)) {
      case T_REGEXP:
        rb_str_subpat_set(str, indx, INT2FIX(0), val);
        return val;

      case T_STRING:
        beg = rb_str_index(str, indx, 0);
        if (beg < 0) {
            rb_raise(rb_eIndexError, "string not matched");
        }
        beg = rb_str_sublen(str, beg);
        rb_str_update(str, beg, str_strlen(indx, NULL), val);
        return val;

      default:
        /* check if indx is Range */
        {
            rb_len_t beg, len;
            if (rb_range_beg_len(indx, &beg, &len, str_strlen(str, NULL), 2)) {
                rb_str_update(str, beg, len, val);
                return val;
            }
        }
        /* FALLTHROUGH */

      case T_FIXNUM:
        idx = NUM2LEN(indx);
        rb_str_update(str, idx, 1, val);
        return val;
    }
}

/*
 *  call-seq:
 *    self[index] = other_string -> new_string
 *    self[start, length] = other_string -> new_string
 *    self[range] = other_string -> new_string
 *    self[regexp, capture = 0] = other_string -> new_string
 *    self[substring] = other_string -> new_string
 *
 *  Returns +self+ with all, a substring, or none of its contents replaced;
 *  returns the argument +other_string+.
 *
 *  <b>Form <tt>self[index] = other_string</tt></b>
 *
 *  With non-negative integer argument +index+ given,
 *  searches for the 1-character substring found in self at character offset index:
 *
 *    s = 'hello'
 *    s[0] = 'foo' # => "foo"
 *    s            # => "fooello"
 *
 *    s = 'hello'
 *    s[4] = 'foo' # => "foo"
 *    s            # => "hellfoo"
 *
 *    s = 'hello'
 *    s[5] = 'foo' # => "foo"
 *    s            # => "hellofoo"
 *
 *    s = 'hello'
 *    s[6] = 'foo' # Raises IndexError: index 6 out of string.
 *
 *  With negative integer argument +index+ given,
 *  counts backward from the end of +self+:
 *
 *    s = 'hello'
 *    s[-1] = 'foo'  # => "foo"
 *    s              # => "hellfoo"
 *
 *    s = 'hello'
 *    s[-5] = 'foo'  # => "foo"
 *    s              # => "fooello"
 *
 *    s = 'hello'
 *    s[-6] = 'foo'  # Raises IndexError: index -6 out of string.
 *
 *  <b>Form <tt>self[start, length] = other_string</tt></b>
 *
 *  With integer arguments +start+ and +length+ given,
 *  searches for a substring of size +length+ characters (as available)
 *  beginning at character offset specified by +start+.
 *
 *  If argument +start+ is non-negative,
 *  the offset is +start+:
 *
 *    s = 'hello'
 *    s[0, 1] = 'foo'  # => "foo"
 *    s                # => "fooello"
 *
 *    s = 'hello'
 *    s[0, 5] = 'foo'  # => "foo"
 *    s                # => "foo"
 *
 *    s = 'hello'
 *    s[0, 9] = 'foo'  # => "foo"
 *    s                # => "foo"
 *
 *    s = 'hello'
 *    s[2, 0] = 'foo'  # => "foo"
 *    s                # => "hefoollo"
 *
 *    s = 'hello'
 *    s[2, -1] = 'foo' # Raises IndexError: negative length -1.
 *
 *  If argument +start+ is negative,
 *  counts backward from the end of +self+:
 *
 *    s = 'hello'
 *    s[-1, 1] = 'foo' # => "foo"
 *    s                # => "hellfoo"
 *
 *    s = 'hello'
 *    s[-1, 9] = 'foo' # => "foo"
 *    s                # => "hellfoo"
 *
 *    s = 'hello'
 *    s[-5, 2] = 'foo' # => "foo"
 *    s                # => "foollo"
 *
 *    s = 'hello'
 *    s[-3, 0] = 'foo' # => "foo"
 *    s                # => "hefoollo"
 *
 *    s = 'hello'
 *    s[-6, 2] = 'foo' # Raises IndexError: index -6 out of string.
 *
 *  Special case: if +start+ equals the length of +self+,
 *  the argument is appended to +self+:
 *
 *    s = 'hello'
 *    s[5, 3] = 'foo' # => "foo"
 *    s               # => "hellofoo"
 *
 *  <b>Form <tt>self[range] = other_string</tt></b>
 *
 *  With Range argument +range+ given,
 *  equivalent to <tt>self[range.start, range.size] = other_string</tt>:
 *
 *    s0 = 'hello'
 *    s1 = 'hello'
 *    s0[0..2] = 'foo' # => "foo"
 *    s1[0, 3] = 'foo' # => "foo"
 *    s0               # => "foolo"
 *    s1               # => "foolo"
 *
 *    s = 'hello'
 *    s[0...2] = 'foo' # => "foo"
 *    s                # => "foollo"
 *
 *    s = 'hello'
 *    s[0...0] = 'foo' # => "foo"
 *    s                # => "foohello"
 *
 *    s = 'hello'
 *    s[9..10] = 'foo' # Raises RangeError: 9..10 out of range
 *
 *  <b>Form <tt>self[regexp, capture = 0] = other_string</tt></b>
 *
 *  With Regexp argument +regexp+ given and +capture+ as zero,
 *  searches for a matching substring in +self+;
 *  updates {Regexp-related global variables}[rdoc-ref:Regexp@Global+Variables]:
 *
 *    s = 'hello'
 *    s[/l/] = 'L'       # => "L"
 *    [$`, $&, $']       # => ["he", "l", "lo"]
 *    s[/eLlo/] = 'owdy' # => "owdy"
 *    [$`, $&, $']       # => ["h", "eLlo", ""]
 *    s[/eLlo/] = 'owdy' # Raises IndexError: regexp not matched.
 *    [$`, $&, $']       # => [nil, nil, nil]
 *
 *  With +capture+ as a positive integer +n+,
 *  searches for the +n+th matched group:
 *
 *    s = 'hello'
 *    s[/(h)(e)(l+)(o)/] = 'foo'    # => "foo"
 *    [$`, $&, $']                  # => ["", "hello", ""]
 *
 *    s = 'hello'
 *    s[/(h)(e)(l+)(o)/, 1] = 'foo' # => "foo"
 *    s                             # => "fooello"
 *    [$`, $&, $']                  # => ["", "hello", ""]
 *
 *    s = 'hello'
 *    s[/(h)(e)(l+)(o)/, 2] = 'foo' # => "foo"
 *    s                             # => "hfoollo"
 *    [$`, $&, $']                  # => ["", "hello", ""]
 *
 *    s = 'hello'
 *    s[/(h)(e)(l+)(o)/, 4] = 'foo' # => "foo"
 *    s                             # => "hellfoo"
 *    [$`, $&, $']                  # => ["", "hello", ""]
 *
 *    s = 'hello'
 *    # => "hello"
 *    s[/(h)(e)(l+)(o)/, 5] = 'foo' # Raises IndexError: index 5 out of regexp.
 *
 *    s = 'hello'
 *    s[/nosuch/] = 'foo'           # Raises IndexError: regexp not matched.
 *
 *  <b>Form <tt>self[substring] = other_string</tt></b>
 *
 *  With string argument +substring+ given:
 *
 *    s = 'hello'
 *    s['l'] = 'foo'  # => "foo"
 *    s  # => "hefoolo"
 *
 *    s = 'hello'
 *    s['ll'] = 'foo'  # => "foo"
 *    s  # => "hefooo"
 *
 *    s = 'こんにちは'
 *    s['んにち'] = 'foo'  # => "foo"
 *    s  # => "こfooは"
 *
 *    s['nosuch'] = 'foo' # Raises IndexError: string not matched.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */

static VALUE
rb_str_aset_m(int argc, VALUE *argv, VALUE str)
{
    if (argc == 3) {
        if (RB_TYPE_P(argv[0], T_REGEXP)) {
            rb_str_subpat_set(str, argv[0], argv[1], argv[2]);
        }
        else {
            rb_str_update(str, NUM2LEN(argv[0]), NUM2LEN(argv[1]), argv[2]);
        }
        return argv[2];
    }
    rb_check_arity(argc, 2, 3);
    return rb_str_aset(str, argv[0], argv[1]);
}

/*
 *  call-seq:
 *    insert(offset, other_string) -> self
 *
 *  Inserts the given +other_string+ into +self+; returns +self+.
 *
 *  If the given +index+ is non-negative, inserts +other_string+ at offset +index+:
 *
 *    'foo'.insert(0, 'bar')       # => "barfoo"
 *    'foo'.insert(1, 'bar')       # => "fbaroo"
 *    'foo'.insert(3, 'bar')       # => "foobar"
 *    'こんにちは'.insert(2, 'bar') # => "こんbarにちは"
 *
 *  If the +index+ is negative, counts backward from the end of +self+
 *  and inserts +other_string+ _after_ the offset:
 *
 *    'foo'.insert(-2, 'bar') # => "fobaro"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */

static VALUE
rb_str_insert(VALUE str, VALUE idx, VALUE str2)
{
    rb_len_t pos = NUM2LEN(idx);

    if (pos == -1) {
        return rb_str_append(str, str2);
    }
    else if (pos < 0) {
        pos++;
    }
    rb_str_update(str, pos, 0, str2);
    return str;
}


/*
 *  call-seq:
 *    slice!(index)               -> new_string or nil
 *    slice!(start, length)       -> new_string or nil
 *    slice!(range)               -> new_string or nil
 *    slice!(regexp, capture = 0) -> new_string or nil
 *    slice!(substring)           -> new_string or nil
 *
 *  Like String#[] (and its alias String#slice), except that:
 *
 *  - Performs substitutions in +self+ (not in a copy of +self+).
 *  - Returns the removed substring if any modifications were made, +nil+ otherwise.
 *
 *  A few examples:
 *
 *    s = 'hello'
 *    s.slice!('e') # => "e"
 *    s             # => "hllo"
 *    s.slice!('e') # => nil
 *    s             # => "hllo"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_slice_bang(int argc, VALUE *argv, VALUE str)
{
    VALUE result = Qnil;
    VALUE indx;
    rb_len_t beg, len = 1;
    char *p;

    rb_check_arity(argc, 1, 2);
    str_modify_keep_cr(str);
    indx = argv[0];
    if (RB_TYPE_P(indx, T_REGEXP)) {
        if (rb_reg_search(indx, str, 0, 0) < 0) return Qnil;
        VALUE match = rb_backref_get();
        int num_regs = RMATCH_NREGS(match);
        int nth = 0;
        if (argc > 1 && (nth = rb_reg_backref_number(match, argv[1])) < 0) {
            if ((nth += num_regs) <= 0) return Qnil;
        }
        else if (nth >= num_regs) return Qnil;
        beg = RMATCH_BEG(match, nth);
        len = RMATCH_END(match, nth) - beg;
        /* Converting the backref may have modified the string. */
        if (beg > RSTRING_LEN(str)) return Qnil;
        if (len > RSTRING_LEN(str) - beg) len = RSTRING_LEN(str) - beg;
        goto subseq;
    }
    else if (argc == 2) {
        beg = NUM2LEN(indx);
        len = NUM2LEN(argv[1]);
        goto num_index;
    }
    else if (FIXNUM_P(indx)) {
        beg = FIX2LONG(indx);
        if (!(p = rb_str_subpos(str, beg, &len))) return Qnil;
        if (!len) return Qnil;
        beg = p - RSTRING_PTR(str);
        goto subseq;
    }
    else if (RB_TYPE_P(indx, T_STRING)) {
        beg = rb_str_index(str, indx, 0);
        if (beg == -1) return Qnil;
        len = RSTRING_LEN(indx);
        result = str_duplicate(rb_cString, indx);
        goto squash;
    }
    else {
        switch (rb_range_beg_len(indx, &beg, &len, str_strlen(str, NULL), 0)) {
          case Qnil:
            return Qnil;
          case Qfalse:
            beg = NUM2LEN(indx);
            if (!(p = rb_str_subpos(str, beg, &len))) return Qnil;
            if (!len) return Qnil;
            beg = p - RSTRING_PTR(str);
            goto subseq;
          default:
            goto num_index;
        }
    }

  num_index:
    if (!(p = rb_str_subpos(str, beg, &len))) return Qnil;
    beg = p - RSTRING_PTR(str);

  subseq:
    result = str_enc_new(rb_cString, RSTRING_PTR(str)+beg, len, STR_ENC_GET(str));
    rb_enc_cr_str_copy_for_substr(result, str);

  squash:
    if (len > 0) {
        /* converting the index can freeze str */
        str_modify_keep_cr(str);
        if (beg == 0) {
            rb_str_drop_bytes(str, len);
        }
        else {
            char *sptr = RSTRING_PTR(str);
            rb_len_t slen = RSTRING_LEN(str);
            if (beg + len > slen) /* pathological check */
                len = slen - beg;
            memmove(sptr + beg,
                    sptr + beg + len,
                    slen - (beg + len));
            slen -= len;
            STR_SET_LEN(str, slen);
            TERM_FILL(&sptr[slen], TERM_LEN(str));
            ENC_CODERANGE_CLEAR(str);
        }
    }
    return result;
}

static VALUE
get_pat(VALUE pat)
{
    VALUE val;

    switch (OBJ_BUILTIN_TYPE(pat)) {
      case T_REGEXP:
        return pat;

      case T_STRING:
        break;

      default:
        val = rb_check_string_type(pat);
        if (NIL_P(val)) {
            Check_Type(pat, T_REGEXP);
        }
        pat = val;
    }

    return rb_reg_regcomp(pat);
}

static VALUE
get_pat_quoted(VALUE pat, int check)
{
    VALUE val;

    switch (OBJ_BUILTIN_TYPE(pat)) {
      case T_REGEXP:
        return pat;

      case T_STRING:
        break;

      default:
        val = rb_check_string_type(pat);
        if (NIL_P(val)) {
            Check_Type(pat, T_REGEXP);
        }
        pat = val;
    }
    if (check && is_broken_string(pat)) {
        rb_exc_raise(rb_reg_check_preprocess(pat));
    }
    return pat;
}

static rb_len_t
rb_pat_search0(VALUE pat, VALUE str, rb_len_t pos, int set_backref_str, VALUE *match)
{
    if (BUILTIN_TYPE(pat) == T_STRING) {
        pos = rb_str_byteindex(str, pat, pos);
        if (set_backref_str) {
            if (pos >= 0) {
                str = rb_str_new_frozen_String(str);
                VALUE match_data = rb_backref_set_string(str, pos, RSTRING_LEN(pat));
                if (match) {
                    *match = match_data;
                }
            }
            else {
                rb_backref_set(Qnil);
            }
        }
        return pos;
    }
    else {
        return rb_reg_search0(pat, str, pos, 0, set_backref_str, match);
    }
}

static rb_len_t
rb_pat_search(VALUE pat, VALUE str, rb_len_t pos, int set_backref_str)
{
    return rb_pat_search0(pat, str, pos, set_backref_str, NULL);
}

/* Where the successive searches of a pattern go on. */
struct pat_successive {
    /* Where the caller searches a string pattern next, or anything first. */
    rb_len_t start;
#ifdef USE_NARAKU
    struct rb_reg_successive_matches reg;
    struct rb_reg_match_series series;
#endif
};

#ifdef USE_NARAKU
static VALUE
pat_successive_destroy(VALUE succ)
{
    rb_reg_match_series_destroy(&((struct pat_successive *)succ)->series);
    return Qnil;
}
#endif

/* Runs body with args for the successive searches of pat with succ, where pat is a Regexp if body searches one. */
static VALUE
pat_successive_run(VALUE pat, VALUE (*body)(VALUE), void *args, struct pat_successive *succ)
{
#ifdef USE_NARAKU
    rb_reg_match_series_init(&succ->series);
    /* The successive matches of a regexp may be left by a non-local exit of the block or of an error. */
    if (RB_TYPE_P(pat, T_REGEXP)) {
        return rb_ensure(body, (VALUE)args, pat_successive_destroy, (VALUE)succ);
    }
#endif
    return body((VALUE)args);
}

static void
pat_successive_init(struct pat_successive *succ, rb_len_t start)
{
    succ->start = start;
#ifdef USE_NARAKU
    rb_reg_successive_matches_init(&succ->reg, start);
#endif
}

/* Tells the successive searches with succ that they search str from now on, whose bytes were at ptr. */
static inline void
pat_successive_moved(struct pat_successive *succ, const char *ptr, VALUE str)
{
#ifdef USE_NARAKU
    if (RSTRING_PTR(str) != ptr) rb_reg_match_series_restart(&succ->series);
#endif
}

#ifdef USE_NARAKU
/* Naraku takes the successive matches of a regexp by its rules, which ignore succ->start after the first. */
# define PAT_START_BY_CALLER(pat) (BUILTIN_TYPE(pat) == T_STRING)
#else
# define PAT_START_BY_CALLER(pat) 1
#endif

static rb_len_t
rb_pat_search_next(VALUE pat, VALUE str, struct pat_successive *succ, int set_backref_str, VALUE *match)
{
#ifdef USE_NARAKU
    if (!PAT_START_BY_CALLER(pat)) {
        return rb_reg_search_next(pat, str, &succ->reg, &succ->series, set_backref_str, match);
    }
#endif
    return rb_pat_search0(pat, str, succ->start, set_backref_str, match);
}

/* Sets $~ to the last of the successive matches, searching for it again from last for a string or with Onigmo. */
static void
pat_set_last_match(VALUE pat, VALUE str, struct pat_successive *succ, rb_len_t last, VALUE *match)
{
#ifdef USE_NARAKU
    if (!PAT_START_BY_CALLER(pat)) {
        rb_reg_set_last_match(pat, str, &succ->series, match);
        return;
    }
#endif
    rb_pat_search0(pat, str, last, 1, match);
}


/*
 *  call-seq:
 *    sub!(pattern, replacement)   -> self or nil
 *    sub!(pattern) {|match| ... } -> self or nil
 *
 *  Like String#sub, except that:
 *
 *  - Changes are made to +self+, not to copy of +self+.
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_sub_bang(int argc, VALUE *argv, VALUE str)
{
    VALUE pat, repl, hash = Qnil;
    int iter = 0;
    rb_len_t plen;
    int min_arity = rb_block_given_p() ? 1 : 2;
    rb_len_t beg;

    rb_check_arity(argc, min_arity, 2);
    if (argc == 1) {
        iter = 1;
    }
    else {
        repl = argv[1];
        if (!RB_TYPE_P(repl, T_STRING)) {
            hash = rb_check_hash_type(repl);
            if (NIL_P(hash)) {
                StringValue(repl);
            }
        }
    }

    pat = get_pat_quoted(argv[0], 1);

    str_modifiable(str);
    beg = rb_pat_search(pat, str, 0, 1);
    if (beg >= 0) {
        rb_encoding *enc;
        int cr = ENC_CODERANGE(str);
        rb_len_t beg0, end0;
        VALUE match, match0 = Qnil;
        char *p, *rp;
        rb_len_t len, rlen;

        match = rb_backref_get();
        if (RB_TYPE_P(pat, T_STRING)) {
            beg0 = beg;
            end0 = beg0 + RSTRING_LEN(pat);
            match0 = pat;
        }
        else {
            beg0 = RMATCH_BEG(match, 0);
            end0 = RMATCH_END(match, 0);
            if (iter) match0 = rb_reg_nth_match(0, match);
        }

        if (iter || !NIL_P(hash)) {
            p = RSTRING_PTR(str); len = RSTRING_LEN(str);

            if (iter) {
                repl = rb_obj_as_string(rb_yield(match0));
            }
            else {
                repl = rb_hash_aref(hash, rb_str_subseq(str, beg0, end0 - beg0));
                repl = rb_obj_as_string(repl);
            }
            str_mod_check(str, p, len);
            rb_check_frozen(str);
        }
        else {
            repl = rb_reg_regsub_match(repl, str, match);
        }

        enc = rb_enc_compatible(str, repl);
        if (!enc) {
            rb_encoding *str_enc = STR_ENC_GET(str);
            p = RSTRING_PTR(str); len = RSTRING_LEN(str);
            if (coderange_scan(p, beg0, str_enc) != ENC_CODERANGE_7BIT ||
                coderange_scan(p+end0, len-end0, str_enc) != ENC_CODERANGE_7BIT) {
                rb_raise(rb_eEncCompatError, "incompatible character encodings: %s and %s",
                         rb_enc_inspect_name(str_enc),
                         rb_enc_inspect_name(STR_ENC_GET(repl)));
            }
            enc = STR_ENC_GET(repl);
        }
        rb_str_modify(str);
        rb_enc_associate(str, enc);
        if (ENC_CODERANGE_UNKNOWN < cr && cr < ENC_CODERANGE_BROKEN) {
            int cr2 = ENC_CODERANGE(repl);
            if (cr2 == ENC_CODERANGE_BROKEN ||
                (cr == ENC_CODERANGE_VALID && cr2 == ENC_CODERANGE_7BIT))
                cr = ENC_CODERANGE_UNKNOWN;
            else
                cr = cr2;
        }
        plen = end0 - beg0;
        rlen = RSTRING_LEN(repl);
        len = RSTRING_LEN(str);
        if (rlen > plen) {
            RESIZE_CAPA(str, len + rlen - plen);
        }
        p = RSTRING_PTR(str);
        if (rlen != plen) {
            memmove(p + beg0 + rlen, p + beg0 + plen, len - beg0 - plen);
        }
        rp = RSTRING_PTR(repl);
        memmove(p + beg0, rp, rlen);
        len += rlen - plen;
        STR_SET_LEN(str, len);
        TERM_FILL(&RSTRING_PTR(str)[len], TERM_LEN(str));
        ENC_CODERANGE_SET(str, cr);

        RB_GC_GUARD(match);

        return str;
    }
    return Qnil;
}


/*
 *  call-seq:
 *    sub(pattern, replacement)   -> new_string
 *    sub(pattern) {|match| ... } -> new_string
 *
 *  Returns a copy of self, possibly with a substring replaced.
 *
 *  Argument +pattern+ may be a string or a Regexp;
 *  argument +replacement+ may be a string or a Hash.
 *
 *  Varying types for the argument values makes this method very versatile.
 *
 *  Below are some simple examples; for many more examples,
 *  see {Substitution Methods}[rdoc-ref:String@Substitution+Methods].
 *
 *  With arguments +pattern+ and string +replacement+ given,
 *  replaces the first matching substring with the given replacement string:
 *
 *    s = 'abracadabra'       # => "abracadabra"
 *    s.sub('bra', 'xyzzy')   # => "axyzzycadabra"
 *    s.sub(/bra/, 'xyzzy')   # => "axyzzycadabra"
 *    s.sub('nope', 'xyzzy')  # => "abracadabra"
 *
 *  With arguments +pattern+ and hash +replacement+ given,
 *  replaces the first matching substring with a value from the given replacement hash, or removes it:
 *
 *    h = {'a' => 'A', 'b' => 'B', 'c' => 'C'}
 *    s.sub('b', h)  # => "aBracadabra"
 *    s.sub(/b/, h)  # => "aBracadabra"
 *    s.sub(/d/, h)  # => "abracaabra"  # 'd' removed.
 *
 *  With argument +pattern+ and a block given,
 *  calls the block with each matching substring;
 *  replaces that substring with the block’s return value:
 *
 *    s.sub('b') {|match| match.upcase } # => "aBracadabra"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_sub(int argc, VALUE *argv, VALUE str)
{
    str = str_duplicate(rb_cString, str);
    rb_str_sub_bang(argc, argv, str);
    return str;
}

struct str_gsub_args {
    int argc;
    VALUE *argv;
    VALUE str;
    int bang;
    struct pat_successive *succ;
};

static VALUE
str_gsub_body(VALUE args)
{
    int argc = ((struct str_gsub_args *)args)->argc;
    VALUE *argv = ((struct str_gsub_args *)args)->argv;
    VALUE str = ((struct str_gsub_args *)args)->str;
    int bang = ((struct str_gsub_args *)args)->bang;
    struct pat_successive *succ = ((struct str_gsub_args *)args)->succ;
    VALUE pat, val = Qnil, repl, match0 = Qnil, dest, hash = Qnil, match = Qnil;
    const rb_callable_method_entry_t *eql_cme = NULL;
    rb_len_t beg, beg0, end0;
    rb_len_t offset, blen, slen, len, last;
    enum {STR, ITER, FAST_MAP, MAP} mode = STR;
    char *sp, *cp;
    int need_backref_str = -1;
    rb_encoding *str_enc;

    switch (argc) {
      case 1:
        RETURN_ENUMERATOR(str, argc, argv);
        mode = ITER;
        break;
      case 2:
        repl = argv[1];
        if (!RB_TYPE_P(repl, T_STRING)) {
            hash = rb_check_hash_type(repl);
            if (NIL_P(hash)) {
                StringValue(repl);
            }
            else if (rb_hash_default_unredefined(hash) && !FL_TEST_RAW(hash, RHASH_PROC_DEFAULT) &&
                     (eql_cme = rb_callable_method_entry(rb_cString, idEqlP)) && METHOD_ENTRY_BASIC(eql_cme)) {
                mode = FAST_MAP;
            }
            else {
                mode = MAP;
            }
        }
        break;
      default:
        rb_error_arity(argc, 1, 2);
    }

    pat = get_pat_quoted(argv[0], 1);
    pat_successive_init(succ, 0);
    beg = rb_pat_search_next(pat, str, succ, need_backref_str, &match);

    if (beg < 0) {
        if (bang) return Qnil;	/* no match, no substitution */
        return str_duplicate(rb_cString, str);
    }
    if (bang) {
        sp = RSTRING_PTR(str);
        str_modify_keep_cr(str);
        pat_successive_moved(succ, sp, str);
    }

    offset = 0;
    blen = RSTRING_LEN(str) + 30; /* len + margin */
    dest = rb_str_buf_new(blen);
    sp = RSTRING_PTR(str);
    slen = RSTRING_LEN(str);
    cp = sp;
    str_enc = STR_ENC_GET(str);
    rb_enc_associate(dest, str_enc);
    ENC_CODERANGE_SET(dest, rb_enc_asciicompat(str_enc) ? ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID);

    do {
        if (RB_TYPE_P(pat, T_STRING)) {
            beg0 = beg;
            end0 = beg0 + RSTRING_LEN(pat);
            match0 = pat;
        }
        else {
            beg0 = RMATCH_BEG(match, 0);
            end0 = RMATCH_END(match, 0);
            if (mode == ITER) match0 = rb_reg_nth_match(0, match);
        }

        if (mode != STR) {
            if (mode == ITER) {
                val = rb_obj_as_string(rb_yield(match0));
            }
            else {
                struct RString fake_str = {RBASIC_INIT};
                VALUE key;
                if (mode == FAST_MAP) {
                    if (UNLIKELY(!rb_hash_default_unredefined(hash) || FL_TEST_RAW(hash, RHASH_PROC_DEFAULT) ||
                                 METHOD_ENTRY_INVALIDATED(eql_cme))) {
                        mode = MAP;
                    }
                }
                if (mode == FAST_MAP) {
                    // It is safe to use a fake_str here because it is only used for `rb_hash_aref`
                    // and the hash doesn't have a default proc.
                    key = setup_fake_str(&fake_str, sp + beg0, end0 - beg0, ENCODING_GET_INLINED(str));
                }
                else {
                    key = rb_str_subseq(str, beg0, end0 - beg0);
                }
                val = rb_hash_aref(hash, key);
                if (mode == FAST_MAP && !RB_TYPE_P(val, T_STRING)) {
                    mode = MAP;
                }
                val = rb_obj_as_string(val);
            }
            str_mod_check(str, sp, slen);
            if (val == dest) { 	/* paranoid check [ruby-dev:24827] */
                rb_raise(rb_eRuntimeError, "block should not cheat");
            }
        }
        else if (need_backref_str) {
            val = rb_reg_regsub_match(repl, str, match);
            if (need_backref_str < 0) {
                need_backref_str = val != repl;
            }
        }
        else {
            val = repl;
        }

        len = beg0 - offset;	/* copy pre-match substr */
        if (len) {
            rb_enc_str_buf_cat(dest, cp, len, str_enc);
        }

        rb_str_buf_append(dest, val);

        last = offset;
        offset = end0;
        if (beg0 == end0 && PAT_START_BY_CALLER(pat)) {
            /*
             * Always consume at least one character of the input string
             * in order to prevent infinite loops.
             */
            if (RSTRING_LEN(str) <= end0) break;
            len = rb_enc_fast_mbclen(RSTRING_PTR(str)+end0, RSTRING_END(str), str_enc);
            rb_enc_str_buf_cat(dest, RSTRING_PTR(str)+end0, len, str_enc);
            offset = end0 + len;
        }
        cp = RSTRING_PTR(str) + offset;
        if (offset > RSTRING_LEN(str)) break;

        // In FAST_MAP and STR mode the backref can't escape so we can re-use the MatchData safely.
        if (mode != FAST_MAP && mode != STR) {
            match = Qnil;
        }
        succ->start = offset;
        beg = rb_pat_search_next(pat, str, succ, need_backref_str, &match);

        RB_GC_GUARD(match);
    } while (beg >= 0);

    if (RSTRING_LEN(str) > offset) {
        rb_enc_str_buf_cat(dest, cp, RSTRING_LEN(str) - offset, str_enc);
    }
    pat_set_last_match(pat, str, succ, last, &match);
    if (bang) {
        str_shared_replace(str, dest);
    }
    else {
        str = dest;
    }

    return str;
}

static VALUE
str_gsub(int argc, VALUE *argv, VALUE str, int bang)
{
    struct pat_successive succ;
    struct str_gsub_args args = {argc, argv, str, bang, &succ};
    return pat_successive_run(argc > 0 ? argv[0] : Qnil, str_gsub_body, &args, &succ);
}


/*
 *  call-seq:
 *     gsub!(pattern, replacement)   -> self or nil
 *     gsub!(pattern) {|match| ... } -> self or nil
 *     gsub!(pattern)                -> an_enumerator
 *
 *  Like String#gsub, except that:
 *
 *  - Performs substitutions in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any substitutions were performed, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_gsub_bang(int argc, VALUE *argv, VALUE str)
{
    str_modifiable(str);
    return str_gsub(argc, argv, str, 1);
}


/*
 *  call-seq:
 *     gsub(pattern, replacement)   -> new_string
 *     gsub(pattern) {|match| ... } -> new_string
 *     gsub(pattern)                -> enumerator
 *
 *  Returns a copy of +self+ with zero or more substrings replaced.
 *
 *  Argument +pattern+ may be a string or a Regexp;
 *  argument +replacement+ may be a string or a Hash.
 *  Varying types for the argument values makes this method very versatile.
 *
 *  Below are some simple examples;
 *  for many more examples, see {Substitution Methods}[rdoc-ref:String@Substitution+Methods].
 *
 *  With arguments +pattern+ and string +replacement+ given,
 *  replaces each matching substring with the given +replacement+ string:
 *
 *    s = 'abracadabra'
 *    s.gsub('ab', 'AB')   # => "ABracadABra"
 *    s.gsub(/[a-c]/, 'X') # => "XXrXXXdXXrX"
 *
 *  With arguments +pattern+ and hash +replacement+ given,
 *  replaces each matching substring with a value from the given +replacement+ hash,
 *  or removes it:
 *
 *    h = {'a' => 'A', 'b' => 'B', 'c' => 'C'}
 *    s.gsub(/[a-c]/, h) # => "ABrACAdABrA"  # 'a', 'b', 'c' replaced.
 *    s.gsub(/[a-d]/, h) # => "ABrACAABrA"   # 'd' removed.
 *
 *  With argument +pattern+ and a block given,
 *  calls the block with each matching substring;
 *  replaces that substring with the block's return value:
 *
 *    s.gsub(/[a-d]/) {|substring| substring.upcase }
 *    # => "ABrACADABrA"
 *
 *  With argument +pattern+ and no block given,
 *  returns a new Enumerator.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_gsub(int argc, VALUE *argv, VALUE str)
{
    return str_gsub(argc, argv, str, 0);
}


/*
 *  call-seq:
 *    replace(other_string) -> self
 *
 *  Replaces the contents of +self+ with the contents of +other_string+;
 *  returns +self+:
 *
 *    s = 'foo'        # => "foo"
 *    s.replace('bar') # => "bar"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

VALUE
rb_str_replace(VALUE str, VALUE str2)
{
    str_modifiable(str);
    if (str == str2) return str;

    StringValue(str2);
    str_discard(str);
    return str_replace(str, str2);
}

/*
 *  call-seq:
 *    clear -> self
 *
 *  Removes the contents of +self+:
 *
 *    s = 'foo'
 *    s.clear # => ""
 *    s       # => ""
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_clear(VALUE str)
{
    str_discard(str);
    STR_SET_EMBED(str);
    STR_SET_LEN(str, 0);
    RSTRING_PTR(str)[0] = 0;
    if (rb_enc_asciicompat(STR_ENC_GET(str)))
        ENC_CODERANGE_SET(str, ENC_CODERANGE_7BIT);
    else
        ENC_CODERANGE_SET(str, ENC_CODERANGE_VALID);
    return str;
}

/*
 *  call-seq:
 *    chr -> string
 *
 *  Returns a string containing the first character of +self+:
 *
 *    'hello'.chr     # => "h"
 *    'こんにちは'.chr # => "こ"
 *    ''.chr          # => ""
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_chr(VALUE str)
{
    return rb_str_substr(str, 0, 1);
}

/*
 *  call-seq:
 *    getbyte(index) -> integer or nil
 *
 *  Returns the byte at zero-based +index+ as an integer:
 *
 *    s = 'foo'
 *    s.getbyte(0)    # => 102
 *    s.getbyte(1)    # => 111
 *    s.getbyte(2)    # => 111
 *
 *  Counts backward from the end if +index+ is negative:
 *
 *    s.getbyte(-3) # => 102
 *
 *  Returns +nil+ if +index+ is out of range:
 *
 *    s.getbyte(3)  # => nil
 *    s.getbyte(-4) # => nil
 *
 *  More examples:
 *
 *    s = 'こんにちは'
 *    s.bytes      # => [227, 129, 147, 227, 130, 147, 227, 129, 171, 227, 129, 161, 227, 129, 175]
 *    s.getbyte(2) # => 147
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */
VALUE
rb_str_getbyte(VALUE str, VALUE index)
{
    rb_len_t pos = NUM2LEN(index);

    if (pos < 0)
        pos += RSTRING_LEN(str);
    if (pos < 0 ||  RSTRING_LEN(str) <= pos)
        return Qnil;

    return INT2FIX((unsigned char)RSTRING_PTR(str)[pos]);
}

/*
 *  call-seq:
 *    setbyte(index, integer) -> integer
 *
 *  Sets the byte at zero-based offset +index+ to the value of the given +integer+;
 *  returns +integer+:
 *
 *    s = 'xyzzy'
 *    s.setbyte(2, 129) # => 129
 *    s                 # => "xy\x81zy"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */
VALUE
rb_str_setbyte(VALUE str, VALUE index, VALUE value)
{
    rb_len_t pos = NUM2LEN(index);
    char *ptr, *head, *left = 0;
    rb_encoding *enc;
    int cr = ENC_CODERANGE_UNKNOWN, width, nlen;

    VALUE v = rb_to_int(value);
    VALUE w = rb_int_and(v, INT2FIX(0xff));
    char byte = (char)(NUM2INT(w) & 0xFF);

    if (!str_independent(str))
        str_make_independent(str);

    rb_len_t len = RSTRING_LEN(str);
    if (pos < -len || len <= pos)
        rb_raise(rb_eIndexError, "index %"PRIdLEN" out of string", pos);
    if (pos < 0)
        pos += len;

    enc = STR_ENC_GET(str);
    head = RSTRING_PTR(str);
    ptr = &head[pos];
    if (!STR_EMBED_P(str)) {
        cr = ENC_CODERANGE(str);
        switch (cr) {
          case ENC_CODERANGE_7BIT:
            left = ptr;
            *ptr = byte;
            if (ISASCII(byte)) goto end;
            nlen = rb_enc_precise_mbclen(left, head+len, enc);
            if (!MBCLEN_CHARFOUND_P(nlen))
                ENC_CODERANGE_SET(str, ENC_CODERANGE_BROKEN);
            else
                ENC_CODERANGE_SET(str, ENC_CODERANGE_VALID);
            goto end;
          case ENC_CODERANGE_VALID:
            left = rb_enc_left_char_head(head, ptr, head+len, enc);
            width = rb_enc_precise_mbclen(left, head+len, enc);
            *ptr = byte;
            nlen = rb_enc_precise_mbclen(left, head+len, enc);
            if (!MBCLEN_CHARFOUND_P(nlen))
                ENC_CODERANGE_SET(str, ENC_CODERANGE_BROKEN);
            else if (MBCLEN_CHARFOUND_LEN(nlen) != width || ISASCII(byte))
                ENC_CODERANGE_CLEAR(str);
            goto end;
        }
    }
    ENC_CODERANGE_CLEAR(str);
    *ptr = byte;

  end:
    return value;
}

static inline bool
str_bit_offset_out_of_range(rb_len_t byte_len, uint64_t bit_offset)
{
    /* Compare byte indexes to avoid overflowing byte_len * CHAR_BIT. */
    return bit_offset / CHAR_BIT >= (uint64_t)byte_len;
}

/*
 * Keep both the full bit offset and its rb_len_t representation.  Most calls
 * use a Fixnum-sized offset and can stay on the rb_len_t fast path; only large
 * Bignum offsets need the uint64_t path below.  This matters on platforms where
 * rb_len_t is 32 bits.
 */
struct str_bit_offset {
    uint64_t value;
    rb_len_t index_value;
    bool fits_index;
};

/*
 * Whether a message can show an endpoint of a bit Range.  The endpoint may
 * not have passed str_bit_offset_convert yet, so this accepts only what is
 * short to inspect: nil, a Fixnum, or a Bignum in the uint64_t range.
 */
static bool
str_bit_range_endpoint_shown_p(VALUE endpoint)
{
    if (NIL_P(endpoint) || FIXNUM_P(endpoint)) return true;
    if (!RB_TYPE_P(endpoint, T_BIGNUM) || rb_int_negative_p(endpoint)) return false;
    return rb_cmpint(rb_int_cmp(endpoint, ULL2NUM(UINT64_MAX)), endpoint, ULL2NUM(UINT64_MAX)) <= 0;
}

NORETURN(static void str_bit_range_out_of_string(VALUE range));

static void
str_bit_range_out_of_string(VALUE range)
{
    VALUE beg, end;
    int excl;

    rb_range_values(range, &beg, &end, &excl);
    if (str_bit_range_endpoint_shown_p(beg) && str_bit_range_endpoint_shown_p(end)) {
        rb_raise(rb_eIndexError, "bit range %+"PRIsVALUE" out of string", range);
    }
    rb_raise(rb_eIndexError, "bit range out of string");
}

/*
 * range is the Range that holds index as an endpoint, or Qundef for a plain
 * offset.  A message names what the caller gave: the Range or the offset.
 */
static inline struct str_bit_offset
str_bit_offset_convert(VALUE index, VALUE range)
{
    VALUE integer = rb_to_int(index);
    const char *what = UNDEF_P(range) ? "offset" : "range";
    struct str_bit_offset offset;

    /*
     * FIXNUM_P only decides whether the common rb_len_t path is immediately
     * usable.  This covers practically all offsets on LP64 platforms; Bignum
     * offsets are still accepted below when they fit in uint64_t, mainly for
     * platforms with 32-bit rb_len_t where large strings can have Bignum bit
     * offsets.
     */
    if (FIXNUM_P(integer)) {
        offset.index_value = FIX2LONG(integer);
        if (offset.index_value < 0) {
            if (!UNDEF_P(range)) str_bit_range_out_of_string(range);
            rb_raise(rb_eIndexError, "bit offset %"PRIdLEN" out of string", offset.index_value);
        }
        offset.value = (uint64_t)offset.index_value;
        offset.fits_index = true;
        return offset;
    }

    /* As Integer#chr does, do not expand a Bignum that is out of the uint64_t range into the message. */
    RUBY_ASSERT(RB_TYPE_P(integer, T_BIGNUM));
    if (rb_int_negative_p(integer)) {
        rb_raise(rb_eIndexError, "bit %s out of string", what);
    }
    if (rb_cmpint(rb_int_cmp(integer, ULL2NUM(UINT64_MAX)), integer, ULL2NUM(UINT64_MAX)) > 0) {
        rb_raise(rb_eArgError, "bit %s out of representable range", what);
    }

    offset.value = (uint64_t)NUM2ULL(integer);
    if (offset.value <= (uint64_t)RB_LEN_MAX) {
        offset.index_value = (rb_len_t)offset.value;
        offset.fits_index = true;
    }
    else {
        offset.index_value = 0;
        offset.fits_index = false;
    }
    return offset;
}

static inline struct str_bit_offset
str_bit_offset_from_index(VALUE index)
{
    return str_bit_offset_convert(index, Qundef);
}

/*
 * Bit lengths share the offset's representable range.
 * A negative length is an ArgumentError rather than an IndexError.
 */
static uint64_t
str_bit_length_from_index(VALUE index)
{
    VALUE integer = rb_to_int(index);

    if (FIXNUM_P(integer)) {
        rb_len_t value = FIX2LONG(integer);
        if (value < 0) {
            rb_raise(rb_eArgError, "negative bit length %"PRIdLEN, value);
        }
        return (uint64_t)value;
    }

    RUBY_ASSERT(RB_TYPE_P(integer, T_BIGNUM));
    if (rb_int_negative_p(integer)) {
        rb_raise(rb_eArgError, "negative bit length");
    }
    if (rb_cmpint(rb_int_cmp(integer, ULL2NUM(UINT64_MAX)), integer, ULL2NUM(UINT64_MAX)) > 0) {
        rb_raise(rb_eArgError, "bit length out of representable range");
    }
    return (uint64_t)NUM2ULL(integer);
}

static inline uint64_t
str_bit_size(rb_len_t byte_len)
{
    /*
     * byte_len * CHAR_BIT overflows uint64_t only for byte_len >= 2**61 which cannot
     * be allocated. Saturate so that unreachable cases cannot wrap.
     */
    if ((uint64_t)byte_len > UINT64_MAX / CHAR_BIT) return UINT64_MAX;
    return (uint64_t)byte_len * CHAR_BIT;
}

struct str_bit_range {
    uint64_t beg;
    uint64_t end_exclusive;  /* meaningful only when end_open is false */
    bool end_open;           /* a nil end: the region runs to the end of self */
};

/*
 * Coerce a bit Range's endpoints to bit offsets. This may run arbitrary Ruby
 * (Integer#to_int on the endpoints), so it does NOT read the string's length:
 * The caller must resolve the length only after this returns, otherwise
 * to_int that reallocates self would leave a stale size.
 */
static void
str_bit_range_to_offsets(VALUE range, struct str_bit_range *out)
{
    VALUE beg_v, end_v;
    int excl;

    /*
     * We don't use rb_range_beg_len: it counts negative endpoints from the end,
     * which is an IndexError for bit positions, and it is limited to long instead
     * of uint64_t.
     */
    rb_range_values(range, &beg_v, &end_v, &excl);

    out->beg = NIL_P(beg_v) ? 0 : str_bit_offset_convert(beg_v, range).value;
    if (NIL_P(end_v)) {
        out->end_open = true;
        out->end_exclusive = 0;
    }
    else {
        uint64_t end = str_bit_offset_convert(end_v, range).value;
        out->end_open = false;
        /*
         * The saturation loses one position only for an inclusive end of
         * 2**64-1, which lies beyond any real string either way.
         */
        out->end_exclusive = (excl || end == UINT64_MAX) ? end : end + 1;
    }
}

/*
 * Turn a coerced Range into (beg, len) against the now-current total bit size.
 * The length is deliberately not clamped to the bits available, so a reading
 * caller can clamp while a writing caller detects the overrun and raises.
 */
static bool
str_bit_range_resolve(const struct str_bit_range *range, uint64_t total_bits, uint64_t *begp, uint64_t *lenp)
{
    uint64_t beg = range->beg;
    if (beg > total_bits) return false;

    uint64_t end_exclusive = range->end_open ? total_bits : range->end_exclusive;
    if (end_exclusive < beg) end_exclusive = beg;

    *begp = beg;
    *lenp = end_exclusive - beg;
    return true;
}

static bool
str_lsb_first_from_opts(VALUE opts)
{
    static ID keywords[1];
    VALUE vlsb_first;

    if (!keywords[0]) {
        keywords[0] = rb_intern_const("lsb_first");
    }

    rb_get_kwargs(opts, keywords, 0, 1, &vlsb_first);
    if (vlsb_first == Qundef) {
        return true;
    }
    return rb_bool_expected(vlsb_first, "lsb_first", TRUE);
}

static bool
str_lsb_first(int argc, VALUE *argv, VALUE *index)
{
    VALUE opts;

    rb_scan_args(argc, argv, "1:", index, &opts);
    return str_lsb_first_from_opts(opts);
}

static inline uint64_t
str_logical_to_physical_bit64(uint64_t logical, bool lsb_first)
{
    return lsb_first ? logical : ((logical & ~(uint64_t)7) | (7 - (logical & 7)));
}

static inline rb_len_t
str_logical_to_physical_bit(rb_len_t logical, bool lsb_first)
{
    return lsb_first ? logical : ((logical & ~7L) | (7 - (logical & 7L)));
}

struct str_bit_location {
    rb_len_t byte_index;
    unsigned int bit_offset;
};

static inline struct str_bit_location
str_bit_location_from_offset(uint64_t logical, bool lsb_first)
{
    /*
     * When rb_len_t is 32-bit, a bit offset for a large string can be a Bignum
     * while the byte index still fits in rb_len_t, which is RSTRING_LEN's type.
     */
    uint64_t physical = str_logical_to_physical_bit64(logical, lsb_first);
    struct str_bit_location location;
    location.byte_index = (rb_len_t)(physical / CHAR_BIT);
    location.bit_offset = (unsigned int)(physical % CHAR_BIT);
    return location;
}

static inline int
str_get_bit(const char *ptr, rb_len_t bit_index)
{
    return (((unsigned char)ptr[bit_index / CHAR_BIT]) >> (bit_index % CHAR_BIT)) & 1;
}

static inline int
str_get_bit_location(const char *ptr, struct str_bit_location location)
{
    return (((unsigned char)ptr[location.byte_index]) >> location.bit_offset) & 1;
}

/* The bit at a coerced offset, or -1 beyond the end of str. */
static int
str_bit_get_at(VALUE str, struct str_bit_offset offset, bool lsb_first)
{
    if (str_bit_offset_out_of_range(RSTRING_LEN(str), offset.value)) {
        return -1;
    }

    if (offset.fits_index) {
        return str_get_bit(RSTRING_PTR(str), str_logical_to_physical_bit(offset.index_value, lsb_first));
    }
    else {
        return str_get_bit_location(RSTRING_PTR(str), str_bit_location_from_offset(offset.value, lsb_first));
    }
}

static int
str_bit_get(int argc, VALUE *argv, VALUE str)
{
    VALUE index;
    bool lsb_first = str_lsb_first(argc, argv, &index);
    return str_bit_get_at(str, str_bit_offset_from_index(index), lsb_first);
}

/*
 * Read the logical bits [beg, beg+len) of ptr as an unsigned Integer.
 *
 * With lsb_first, the first bit of the region is the least significant bit
 * of the result, so a byte-aligned region reads as a little-endian number.
 * With MSB-first numbering, the first bit of the region is the most
 * significant bit of the result, which is the wire order of RFC bit
 * diagrams and of MSB-first packed formats.
 *
 * The bits are gathered one byte at a time into a little-endian buffer:
 * a uint64_t for regions up to 64 bits, a heap buffer for larger ones.
 */
static VALUE
str_bit_region_read(const unsigned char *ptr, uint64_t beg, uint64_t len, bool lsb_first)
{
    uint64_t end = beg + len;
    uint64_t pos = beg;
    uint64_t word = 0;
    VALUE tmp = 0;
    unsigned char *buf = NULL;
    size_t buf_len = 0;

    if (len > 64) {
        buf_len = (size_t)((len + CHAR_BIT - 1) / CHAR_BIT);
        buf = ALLOCV_N(unsigned char, tmp, buf_len);
        memset(buf, 0, buf_len);
    }

    while (pos < end) {
        rb_len_t byte_index = (rb_len_t)(pos / CHAR_BIT);
        unsigned int lo = (unsigned int)(pos % CHAR_BIT);
        unsigned int hi = ((end - 1) / CHAR_BIT == (uint64_t)byte_index) ? (unsigned int)((end - 1) % CHAR_BIT) : 7;
        unsigned int n = hi - lo + 1;
        unsigned int chunk;
        uint64_t shift;

        /*
         * Extract the n logical bits lo..hi of this byte as a number whose
         * least significant bit is the least significant logical position
         * of the region.  Under MSB-first numbering, that is logical hi,
         * which sits at physical 7-hi.
         */
        if (lsb_first) {
            chunk = (ptr[byte_index] >> lo) & ((1u << n) - 1);
            shift = pos - beg;
        }
        else {
            chunk = (ptr[byte_index] >> (7 - hi)) & ((1u << n) - 1);
            shift = (end - 1) - (pos + n - 1);
        }

        if (buf) {
            size_t i = (size_t)(shift / CHAR_BIT);
            unsigned int off = (unsigned int)(shift % CHAR_BIT);
            buf[i] |= (unsigned char)(chunk << off);
            if (off + n > CHAR_BIT) buf[i + 1] |= (unsigned char)(chunk >> (CHAR_BIT - off));
        }
        else {
            word |= (uint64_t)chunk << shift;
        }
        pos += n;
    }

    if (!buf) return ULL2NUM(word);

    VALUE result = rb_integer_unpack(buf, buf_len, 1, 0, INTEGER_PACK_LSWORD_FIRST | INTEGER_PACK_NATIVE_BYTE_ORDER);
    ALLOCV_END(tmp);
    return result;
}

/*
 *  call-seq:
 *    bit_get(offset, lsb_first: true) -> 0, 1, or nil
 *    bit_get(offset, length, lsb_first: true) -> integer or nil
 *    bit_get(range, lsb_first: true) -> integer or nil
 *
 *  Returns +0+ or +1+ for the bit at zero-based bit +offset+:
 *
 *    s = "\xAA" # 0b10101010
 *    s.bit_get(0) # => 0
 *    s.bit_get(1) # => 1
 *
 *  Returns +nil+ if +offset+ is beyond the end of +self+:
 *
 *    s.bit_get(8) # => nil
 *
 *  With +offset+ and +length+, returns the +length+ bits beginning at +offset+ as
 *  a non-negative Integer; with a Range, returns the bits covered by +range+.
 *  This is the same extension that Integer#[] has for the bits of an Integer.
 *  By default, the first bit of the region is the least significant bit of the
 *  result, so a byte-aligned region reads as a little-endian number:
 *
 *    data = "\xF0\xAA"
 *    data.bit_get(0, 8)  # => 240
 *    data.bit_get(8, 8)  # => 170
 *    data.bit_get(0, 4)  # => 0
 *    data.bit_get(4, 4)  # => 15
 *    data.bit_get(4, 8)  # => 175
 *    data.bit_get(0..7)  # => 240
 *    data.bit_get(0, 16) # => 43760
 *
 *  A negative Range endpoint does not count from the end of +self+. Use an
 *  endless Range to read to the end:
 *
 *    data.bit_get(8..)   # => 170
 *    data.bit_get(8..-1) # Raises IndexError
 *
 *  A region that extends beyond the end of +self+ is not clamped, because a
 *  truncated value would be wrong; the method returns +nil+ instead. An empty
 *  region returns +0+, unless it begins beyond the end of +self+:
 *
 *    data.bit_get(8, 9)  # => nil
 *    data.bit_get(16, 1) # => nil
 *    data.bit_get(8, 0)  # => 0
 *    data.bit_get(5..2)  # => 0
 *    data.bit_get(16, 0) # => 0
 *    data.bit_get(17, 0) # => nil
 *
 *  The result has no width limit; a region wider than 64 bits returns a Bignum.
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    s.bit_get(0, lsb_first: false) # => 1
 *    s.bit_get(1, lsb_first: false) # => 0
 *
 *  For a region, +lsb_first: false+ also makes the first bit of the region the
 *  most significant bit of the result. This is the order of RFC bit diagrams and
 *  of other MSB-first packed formats:
 *
 *    "\xAC".bit_get(0, 4, lsb_first: false) # => 10
 *    hdr = "\x12\x34\x81\x80"               # a DNS header
 *    hdr.bit_get(0, 16, lsb_first: false)   # => 0x1234
 *    hdr.bit_get(16, 16, lsb_first: false)  # => 0x8180
 *    hdr.bit_get(4, 12, lsb_first: false)   # => 0x234
 *
 *  The value is read from the bytes of +self+ and is independent of string
 *  encoding.
 *  Raises +IndexError+ if +offset+ or a Range endpoint is negative.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *
 */
static VALUE
rb_str_bit_get(int argc, VALUE *argv, VALUE str)
{
    VALUE v0, v1, opts;
    uint64_t beg = 0, len = 0;

    int nargs = rb_scan_args(argc, argv, "11:", &v0, &v1, &opts);
    bool lsb_first = str_lsb_first_from_opts(opts);

    bool is_range = rb_obj_is_kind_of(v0, rb_cRange);
    if (!is_range && nargs == 1) {
        /* The one-bit form. */
        int bit = str_bit_get_at(str, str_bit_offset_from_index(v0), lsb_first);
        return bit < 0 ? Qnil : INT2FIX(bit);
    }

    /* The region form.  Coerce before the length is read: to_int may resize self. */
    struct str_bit_range range = {0};
    if (is_range) {
        if (nargs == 2) {
            rb_raise(rb_eArgError, "bit length not allowed with a Range");
        }
        str_bit_range_to_offsets(v0, &range);
    }
    else {
        beg = str_bit_offset_from_index(v0).value;
        len = str_bit_length_from_index(v1);
    }

    uint64_t total_bits = str_bit_size(RSTRING_LEN(str));
    if (is_range) {
        if (!str_bit_range_resolve(&range, total_bits, &beg, &len)) {
            return Qnil;
        }
    }
    else if (beg > total_bits) {
        return Qnil;
    }

    /*
     * Unlike bit_count, a region read does not clamp: a truncated value would
     * be silently wrong.  A region that does not fit reads as nil, like one
     * bit beyond the end.
     */
    if (len > total_bits - beg) return Qnil;
    if (len == 0) return INT2FIX(0);
    return str_bit_region_read((const unsigned char *)RSTRING_PTR(str), beg, len, lsb_first);
}

/*
 *  call-seq:
 *    bit_set?(offset, lsb_first: true) -> true, false, or nil
 *
 *  Returns +true+ or +false+ for whether the bit at zero-based bit +offset+ is set:
 *
 *    s = "\xAA" # 0b10101010
 *    s.bit_set?(0) # => false
 *    s.bit_set?(1) # => true
 *
 *  Returns +nil+ if +offset+ is beyond the end of +self+:
 *
 *    s.bit_set?(8) # => nil
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    s.bit_set?(0, lsb_first: false) # => true
 *    s.bit_set?(1, lsb_first: false) # => false
 *
 *  Raises +IndexError+ if +offset+ is negative.
 *  Raises +ArgumentError+ if +offset+ is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *
 */
static VALUE
rb_str_bit_set_p(int argc, VALUE *argv, VALUE str)
{
    int bit = str_bit_get(argc, argv, str);
    return bit < 0 ? Qnil : RBOOL(bit);
}

enum str_bit_mutation {
    STR_BIT_SET,
    STR_BIT_CLEAR,
    STR_BIT_FLIP
};

/*
 * Mask for the logical in-byte positions lo..hi (0 <= lo <= hi <= 7) of one
 * byte.  A contiguous logical run stays contiguous within a byte under both
 * numbering conventions; MSB-first only mirrors it.
 */
static inline unsigned char
str_bit_region_byte_mask(unsigned int lo, unsigned int hi, bool lsb_first)
{
    if (lsb_first) {
        return (unsigned char)((0xFFu >> (7 - hi)) & (0xFFu << lo));
    }
    else {
        return (unsigned char)((0xFFu >> lo) & (0xFFu << (7 - hi)));
    }
}

static inline void
str_apply_bit_mask(unsigned char *byte, unsigned char mask, enum str_bit_mutation mutation)
{
    switch (mutation) {
      case STR_BIT_SET:
        *byte |= mask;
        break;
      case STR_BIT_CLEAR:
        *byte &= (unsigned char)~mask;
        break;
      case STR_BIT_FLIP:
        *byte ^= mask;
        break;
    }
}

/* The caller has bounds-checked [beg, beg+len) and called rb_str_modify. */
static void
str_mutate_bit_region(unsigned char *ptr, uint64_t beg, uint64_t len, bool lsb_first, enum str_bit_mutation mutation)
{
    uint64_t first_bit = beg;
    uint64_t last_bit = beg + len - 1;
    rb_len_t first_byte = (rb_len_t)(first_bit / CHAR_BIT);
    rb_len_t last_byte = (rb_len_t)(last_bit / CHAR_BIT);
    unsigned int first_off = (unsigned int)(first_bit % CHAR_BIT);
    unsigned int last_off = (unsigned int)(last_bit % CHAR_BIT);

    if (first_byte == last_byte) {
        str_apply_bit_mask(ptr + first_byte, str_bit_region_byte_mask(first_off, last_off, lsb_first), mutation);
        return;
    }

    str_apply_bit_mask(ptr + first_byte, str_bit_region_byte_mask(first_off, 7, lsb_first), mutation);
    rb_len_t middle_len = last_byte - first_byte - 1;
    if (middle_len > 0) {
        unsigned char *middle = ptr + first_byte + 1;
        switch (mutation) {
          case STR_BIT_SET:
            memset(middle, 0xFF, middle_len);
            break;
          case STR_BIT_CLEAR:
            memset(middle, 0, middle_len);
            break;
          case STR_BIT_FLIP:
            /*
             * Byte loop on purpose: the compiler auto-vectorizes it (verified on gcc 13.3
             * and clang 18.1 with x86_64), and being read-modify-write, the flip is memory-bound,
             * so a manual word-at-a-time XOR loop was measured to be no faster.
             */
            for (rb_len_t i = 0; i < middle_len; i++) {
                middle[i] ^= 0xFF;
            }
            break;
        }
    }
    str_apply_bit_mask(ptr + last_byte, str_bit_region_byte_mask(0, last_off, lsb_first), mutation);
}

static VALUE
str_mutate_single_bit(VALUE str, VALUE index, bool lsb_first, enum str_bit_mutation mutation)
{
    struct str_bit_offset offset = str_bit_offset_from_index(index);
    struct str_bit_location location;
    rb_len_t bit_index;
    unsigned char *ptr;
    unsigned char mask;

    rb_check_frozen(str);

    if (str_bit_offset_out_of_range(RSTRING_LEN(str), offset.value)) {
        rb_raise(rb_eIndexError, "bit offset %"PRIu64" out of string", offset.value);
    }

    rb_str_modify(str);
    ptr = (unsigned char *)RSTRING_PTR(str);
    if (offset.fits_index) {
        bit_index = str_logical_to_physical_bit(offset.index_value, lsb_first);
        mask = (unsigned char)(1u << (bit_index % CHAR_BIT));
        location.byte_index = bit_index / CHAR_BIT;
    }
    else {
        location = str_bit_location_from_offset(offset.value, lsb_first);
        mask = (unsigned char)(1u << location.bit_offset);
    }

    str_apply_bit_mask(ptr + location.byte_index, mask, mutation);
    return str;
}

static VALUE
str_mutate_bit(int argc, VALUE *argv, VALUE str, enum str_bit_mutation mutation)
{
    VALUE target, length_v, opts;
    uint64_t beg = 0, len = 0;

    /* Count positional arguments so that an explicit nil is not mistaken for an omitted one. */
    int nargs = rb_scan_args(argc, argv, "11:", &target, &length_v, &opts);
    bool lsb_first = str_lsb_first_from_opts(opts);

    bool is_range = rb_obj_is_kind_of(target, rb_cRange);
    if (nargs == 1 && !is_range) {
        return str_mutate_single_bit(str, target, lsb_first, mutation);
    }

    struct str_bit_range range = {0};
    struct str_bit_offset offset;
    if (is_range) {
        if (nargs == 2) {
            rb_raise(rb_eArgError, "bit length not allowed with a Range");
        }
        str_bit_range_to_offsets(target, &range);
    }
    else {
        offset = str_bit_offset_from_index(target);
        len = str_bit_length_from_index(length_v);
    }

    /* Even a zero-length write requires a mutable receiver. */
    rb_check_frozen(str);

    /*
     * A region that begins past the end is out of range even when it is
     * empty, and one that runs past the end is not allowed to silently
     * shrink: both are errors for a mutation, unlike the clamping reads.
     * An empty region whose start is within 0..bitsize writes nothing.
     */
    uint64_t total_bits = str_bit_size(RSTRING_LEN(str));
    if (is_range) {
        if (!str_bit_range_resolve(&range, total_bits, &beg, &len) || len > total_bits - beg) {
            str_bit_range_out_of_string(target);
        }
    }
    else {
        beg = offset.value;
        if (beg > total_bits) {
            rb_raise(rb_eIndexError, "bit offset %"PRIu64" out of string", beg);
        }
        if (len > total_bits - beg) {
            rb_raise(rb_eIndexError, "bit offset %"PRIu64" with length %"PRIu64" out of string", beg, len);
        }
    }

    if (len == 0) return str;

    rb_str_modify(str);
    str_mutate_bit_region((unsigned char *)RSTRING_PTR(str), beg, len, lsb_first, mutation);
    return str;
}

/*
 *  call-seq:
 *    bit_set(offset, lsb_first: true) -> self
 *    bit_set(offset, length, lsb_first: true) -> self
 *    bit_set(range, lsb_first: true) -> self
 *
 *  Sets the bit at zero-based bit +offset+ to 1; returns +self+:
 *
 *    s = "\x00"
 *    s.bit_set(1) # => "\x02"
 *    s            # => "\x02"
 *
 *  With +length+, sets the +length+ consecutive bits beginning at +offset+;
 *  with a Range, sets the bits covered by +range+:
 *
 *    s = "\x00\x00"
 *    s.bit_set(4, 8)  # => "\xF0\x0F"
 *    s = "\x00\x00"
 *    s.bit_set(4..11) # => "\xF0\x0F"
 *
 *  The entire region must lie within +self+; a region that extends beyond the
 *  end raises +IndexError+ rather than being clamped. Writing zero bits is a
 *  no-op, but even an empty region raises +IndexError+ when it begins beyond
 *  the end of +self+.
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    s = "\x00"
 *    s.bit_set(1, lsb_first: false) # => "\x40"
 *    s = "\x00\x00"
 *    s.bit_set(4, 8, lsb_first: false) # => "\x0F\xF0"
 *
 *  Raises +IndexError+ if +offset+ is out of range, or if any part of the
 *  region lies outside +self+.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *  Raises +FrozenError+ if +self+ is frozen, even when writing zero bits.
 *
 */
static VALUE
rb_str_bit_set(int argc, VALUE *argv, VALUE str)
{
    return str_mutate_bit(argc, argv, str, STR_BIT_SET);
}

/*
 *  call-seq:
 *    bit_clear(offset, lsb_first: true) -> self
 *    bit_clear(offset, length, lsb_first: true) -> self
 *    bit_clear(range, lsb_first: true) -> self
 *
 *  Sets the bit at zero-based bit +offset+ to 0; returns +self+:
 *
 *    s = "\xFF"
 *    s.bit_clear(1) # => "\xFD"
 *    s              # => "\xFD"
 *
 *  With +length+, clears the +length+ consecutive bits beginning at +offset+;
 *  with a Range, clears the bits covered by +range+:
 *
 *    s = "\xFF\xFF"
 *    s.bit_clear(4, 8)  # => "\x0F\xF0"
 *    s = "\xFF\xFF"
 *    s.bit_clear(4..11) # => "\x0F\xF0"
 *
 *  The entire region must lie within +self+; a region that extends beyond the
 *  end raises +IndexError+ rather than being clamped. Writing zero bits is a
 *  no-op, but even an empty region raises +IndexError+ when it begins beyond
 *  the end of +self+.
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    s = "\xFF"
 *    s.bit_clear(1, lsb_first: false)     # => "\xBF"
 *    s = "\xFF\xFF"
 *    s.bit_clear(4, 8, lsb_first: false)  # => "\xF0\x0F"
 *
 *  Raises +IndexError+ if +offset+ is out of range, or if any part of the
 *  region lies outside +self+.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *  Raises +FrozenError+ if +self+ is frozen, even when writing zero bits.
 *
 */
static VALUE
rb_str_bit_clear(int argc, VALUE *argv, VALUE str)
{
    return str_mutate_bit(argc, argv, str, STR_BIT_CLEAR);
}

/*
 *  call-seq:
 *    bit_flip(offset, lsb_first: true) -> self
 *    bit_flip(offset, length, lsb_first: true) -> self
 *    bit_flip(range, lsb_first: true) -> self
 *
 *  Flips the bit at zero-based bit +offset+; returns +self+:
 *
 *    s = "\x00"
 *    s.bit_flip(1) # => "\x02"
 *    s.bit_flip(1) # => "\x00"
 *
 *  With +length+, flips the +length+ consecutive bits beginning at +offset+;
 *  with a Range, flips the bits covered by +range+:
 *
 *    s = "\x00\xFF"
 *    s.bit_flip(4, 8)  # => "\xF0\xF0"
 *    s = "\x00\xFF"
 *    s.bit_flip(4..11) # => "\xF0\xF0"
 *
 *  The entire region must lie within +self+; a region that extends beyond the
 *  end raises +IndexError+ rather than being clamped. Writing zero bits is a
 *  no-op, but even an empty region raises +IndexError+ when it begins beyond
 *  the end of +self+.
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    s = "\x00"
 *    s.bit_flip(1, lsb_first: false)     # => "\x40"
 *    s = "\x00\xFF"
 *    s.bit_flip(4, 8, lsb_first: false)  # => "\x0F\x0F"
 *
 *  Raises +IndexError+ if +offset+ is out of range, or if any part of the
 *  region lies outside +self+.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *  Raises +FrozenError+ if +self+ is frozen, even when writing zero bits.
 *
 */
static VALUE
rb_str_bit_flip(int argc, VALUE *argv, VALUE str)
{
    return str_mutate_bit(argc, argv, str, STR_BIT_FLIP);
}

/*
 * Write the low len bits of the little-endian byte buffer buf into the
 * logical bits [beg, beg+len) of ptr.  This is the inverse of
 * str_bit_region_read: with lsb_first, the least significant bit of the
 * value goes to the first bit of the region; with MSB-first numbering, the
 * most significant of the len bits goes there.
 *
 * The caller has bounds-checked [beg, beg+len) and called rb_str_modify.
 */
static void
str_bit_region_write(unsigned char *ptr, uint64_t beg, uint64_t len, bool lsb_first, const unsigned char *buf)
{
    uint64_t end = beg + len;
    uint64_t pos = beg;

    while (pos < end) {
        rb_len_t byte_index = (rb_len_t)(pos / CHAR_BIT);
        unsigned int lo = (unsigned int)(pos % CHAR_BIT);
        unsigned int hi = ((end - 1) / CHAR_BIT == (uint64_t)byte_index) ? (unsigned int)((end - 1) % CHAR_BIT) : 7;
        unsigned int n = hi - lo + 1;
        unsigned int field = (1u << n) - 1;
        /* The position in the value of the n bits for this byte, as in str_bit_region_read. */
        uint64_t shift = lsb_first ? pos - beg : (end - 1) - (pos + n - 1);
        size_t i = (size_t)(shift / CHAR_BIT);
        unsigned int off = (unsigned int)(shift % CHAR_BIT);
        unsigned int chunk = (unsigned int)buf[i] >> off;
        /* The physical position of the least significant bit of the chunk. */
        unsigned int phys = lsb_first ? lo : 7 - hi;

        if (off + n > CHAR_BIT) chunk |= (unsigned int)buf[i + 1] << (CHAR_BIT - off);
        chunk &= field;
        ptr[byte_index] = (unsigned char)((ptr[byte_index] & ~(field << phys)) | (chunk << phys));
        pos += n;
    }
}

NORETURN(static void str_bit_value_out_of_range(VALUE value, uint64_t len));

static void
str_bit_value_out_of_range(VALUE value, uint64_t len)
{
    /* As Integer#chr does, do not expand a Bignum into the message. */
    if (FIXNUM_P(value)) {
        rb_raise(rb_eRangeError, "%ld out of %"PRIu64"-bit range", FIX2LONG(value), len);
    }
    else {
        rb_raise(rb_eRangeError, "bignum out of %"PRIu64"-bit range", len);
    }
}

/*
 *  call-seq:
 *    bit_put(offset, value, lsb_first: true) -> self
 *    bit_put(offset, length, value, lsb_first: true) -> self
 *    bit_put(range, value, lsb_first: true) -> self
 *
 *  Writes +value+, which must be +0+ or +1+, to the bit at zero-based bit
 *  +offset+; returns +self+:
 *
 *    s = "\x00"
 *    s.bit_put(1, 1) # => "\x02"
 *    s.bit_put(1, 0) # => "\x00"
 *
 *  With +offset+ and +length+, writes the non-negative Integer +value+ into
 *  the +length+ bits beginning at +offset+; with a Range, writes it into the
 *  bits covered by +range+. The arguments before +value+ are those of
 *  String#bit_get, which reads the same value back:
 *
 *    data = "\x00\x00"
 *    data.bit_put(4, 8, 0xAF) # => "\xF0\x0A"
 *    data.bit_get(4, 8)       # => 175
 *    data = "\x00\x00"
 *    data.bit_put(8.., 0xAA)  # => "\x00\xAA"
 *
 *  A negative Range endpoint does not count from the end of +self+. Use an
 *  endless Range to write to the end:
 *
 *    data.bit_put(8..-1, 0xAA) # Raises IndexError
 *
 *  The bits outside the region do not change:
 *
 *    data = "\xFF\xFF"
 *    data.bit_put(4, 8, 0) # => "\x0F\xF0"
 *
 *  The value must fit in the region. A value that needs more than +length+
 *  bits raises +RangeError+ rather than being truncated, and so does a
 *  negative value; +self+ does not change. Mask the value to write only its
 *  low bits, or to write a negative value as two's complement:
 *
 *    data = "\x00"
 *    data.bit_put(0, 4, 0x1F)       # Raises RangeError
 *    data.bit_put(0, 4, 0x1F & 0xF) # => "\x0F"
 *    data.bit_put(4, 4, -1 & 0xF)   # => "\xFF"
 *
 *  The entire region must lie within +self+; a region that extends beyond the
 *  end raises +IndexError+ rather than being clamped, and +self+ is never
 *  extended. An empty region accepts only the value +0+ and writes nothing,
 *  but even an empty region raises +IndexError+ when it begins beyond the end
 *  of +self+.
 *
 *  The value has no width limit; a region wider than 64 bits takes a Bignum.
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant, and the least significant bit of +value+ goes to the
 *  first bit of the region. If +lsb_first+ is +false+, byte order is unchanged
 *  but bits within each byte are numbered from most-significant to
 *  least-significant, and the first bit of the region takes the most
 *  significant of the +length+ bits of +value+. This is the order of RFC bit
 *  diagrams and of other MSB-first packed formats:
 *
 *    s = "\x00"
 *    s.bit_put(1, 1, lsb_first: false)             # => "\x40"
 *    hdr = "\x00\x00\x00\x00"                      # a DNS header
 *    hdr.bit_put(0, 16, 0x1234, lsb_first: false)  # => "\x12\x34\x00\x00"
 *    hdr.bit_put(16, 16, 0x8180, lsb_first: false) # => "\x12\x34\x81\x80"
 *
 *  The value is written to the bytes of +self+ and is independent of string
 *  encoding.
 *  Raises +RangeError+ if +value+ is negative or does not fit in the region.
 *  Raises +IndexError+ if +offset+ is out of range, or if any part of the
 *  region lies outside +self+.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *  Raises +FrozenError+ if +self+ is frozen, even when writing zero bits.
 *
 */
static VALUE
rb_str_bit_put(int argc, VALUE *argv, VALUE str)
{
    VALUE target, arg1, arg2, opts;
    uint64_t beg = 0, len = 1;

    /* Count positional arguments so that an explicit nil is not mistaken for an omitted one. */
    int nargs = rb_scan_args(argc, argv, "21:", &target, &arg1, &arg2, &opts);
    bool lsb_first = str_lsb_first_from_opts(opts);
    VALUE value = (nargs == 3) ? arg2 : arg1;

    /* Coerce everything before the length is read: to_int may resize self. */
    bool is_range = rb_obj_is_kind_of(target, rb_cRange);
    bool is_single = (nargs == 2 && !is_range);
    struct str_bit_range range = {0};
    if (is_range) {
        if (nargs == 3) {
            rb_raise(rb_eArgError, "bit length not allowed with a Range");
        }
        str_bit_range_to_offsets(target, &range);
    }
    else {
        beg = str_bit_offset_from_index(target).value;
        if (nargs == 3) len = str_bit_length_from_index(arg1);
    }
    value = rb_to_int(value);

    /* Even a zero-length write requires a mutable receiver. */
    rb_check_frozen(str);

    /* The region rules of bit_set: no clamping, and never extend self. */
    uint64_t total_bits = str_bit_size(RSTRING_LEN(str));
    if (is_range) {
        if (!str_bit_range_resolve(&range, total_bits, &beg, &len) || len > total_bits - beg) {
            str_bit_range_out_of_string(target);
        }
    }
    else if (beg > total_bits || (is_single && beg == total_bits)) {
        rb_raise(rb_eIndexError, "bit offset %"PRIu64" out of string", beg);
    }
    else if (len > total_bits - beg) {
        rb_raise(rb_eIndexError, "bit offset %"PRIu64" with length %"PRIu64" out of string", beg, len);
    }

    if (len == 0) {
        if (value != INT2FIX(0)) str_bit_value_out_of_range(value, len);
        return str;
    }

    /*
     * Unpack the value into little-endian bytes.  Reject a value that does
     * not fit before anything is written.
     */
    unsigned char word_buf[sizeof(uint64_t)];
    VALUE tmp = 0;
    size_t buf_len = (size_t)((len + CHAR_BIT - 1) / CHAR_BIT);
    unsigned char *buf = buf_len <= sizeof(word_buf) ? word_buf : ALLOCV_N(unsigned char, tmp, buf_len);
    int sign = rb_integer_pack(value, buf, buf_len, 1, 0, INTEGER_PACK_LSWORD_FIRST | INTEGER_PACK_NATIVE_BYTE_ORDER);
    unsigned int top_bits = (unsigned int)(len % CHAR_BIT);
    /* rb_integer_pack returns a negative sign for a negative value and +2 on overflow. */
    if (sign < 0 || sign > 1 || (top_bits && (buf[buf_len - 1] >> top_bits))) {
        str_bit_value_out_of_range(value, len);
    }

    rb_str_modify(str);
    str_bit_region_write((unsigned char *)RSTRING_PTR(str), beg, len, lsb_first, buf);
    ALLOCV_END(tmp);
    return str;
}

static uint64_t
str_count_bits(const unsigned char *ptr, rb_len_t len)
{
    uint64_t count = 0;
    rb_len_t off = 0;
    rb_len_t unrolled_end = len & ~31L;
    rb_len_t aligned_end = len & ~7L;

    // 32 bytes (256 bits) at a time
    for (; off < unrolled_end; off += 32) {
        uint64_t w0, w1, w2, w3;
        memcpy(&w0, ptr + off, 8);
        memcpy(&w1, ptr + off + 8, 8);
        memcpy(&w2, ptr + off + 16, 8);
        memcpy(&w3, ptr + off + 24, 8);
        count += rb_popcount64(w0);
        count += rb_popcount64(w1);
        count += rb_popcount64(w2);
        count += rb_popcount64(w3);
    }

    // 8 bytes (64 bits) at a time
    for (; off < aligned_end; off += 8) {
        uint64_t word;
        memcpy(&word, ptr + off, 8);
        count += rb_popcount64(word);
    }

    // remaining bytes
    if (off < len) {
        uint64_t word = 0;
        int shift = 0;
        for (; off < len; off++, shift += CHAR_BIT) {
            word |= (uint64_t)ptr[off] << shift;
        }
        count += rb_popcount64(word);
    }

    return count;
}

static uint64_t
str_count_bits_region(const unsigned char *ptr, uint64_t beg, uint64_t len, bool lsb_first)
{
    uint64_t first_bit = beg;
    uint64_t last_bit = beg + len - 1;
    rb_len_t first_byte = (rb_len_t)(first_bit / CHAR_BIT);
    rb_len_t last_byte = (rb_len_t)(last_bit / CHAR_BIT);
    unsigned int first_off = (unsigned int)(first_bit % CHAR_BIT);
    unsigned int last_off = (unsigned int)(last_bit % CHAR_BIT);

    if (first_byte == last_byte) {
        return rb_popcount32((uint32_t)(ptr[first_byte] & str_bit_region_byte_mask(first_off, last_off, lsb_first)));
    }

    uint64_t count = rb_popcount32((uint32_t)(ptr[first_byte] & str_bit_region_byte_mask(first_off, 7, lsb_first)));
    count += str_count_bits(ptr + first_byte + 1, last_byte - first_byte - 1);
    count += rb_popcount32((uint32_t)(ptr[last_byte] & str_bit_region_byte_mask(0, last_off, lsb_first)));
    return count;
}

/*
 *  call-seq:
 *    bit_count -> integer
 *    bit_count(offset, length, lsb_first: true) -> integer
 *    bit_count(range, lsb_first: true) -> integer
 *
 *  Returns the number of set bits in +self+.
 *
 *  With no arguments, counts over all bytes of +self+:
 *
 *    "\x00".bit_count # => 0
 *    "\xFF".bit_count # => 8
 *    "\xAA".bit_count # => 4
 *
 *  With +offset+ and +length+, counts only the +length+ bits beginning at
 *  zero-based bit +offset+; with a Range, counts the bits covered by +range+:
 *
 *    data = "\xFF\x00\xF0"
 *    data.bit_count(0, 8)   # => 8
 *    data.bit_count(8, 8)   # => 0
 *    data.bit_count(0..7)   # => 8
 *    data.bit_count(8...16) # => 0
 *    data.bit_count(16..)   # => 4
 *
 *  A region that extends beyond the end of +self+ is clamped to the bits that
 *  exist; a region that begins at or beyond the end counts zero:
 *
 *    data.bit_count(16, 100) # => 4
 *    data.bit_count(100, 8)  # => 0
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant.
 *  The numbering matters only when the region is not byte-aligned; the
 *  no-argument form is independent of it:
 *
 *    "\xF0".bit_count(0, 4)                   # => 0
 *    "\xF0".bit_count(0, 4, lsb_first: false) # => 4
 *
 *  The count is over the bytes of +self+ and is independent of string encoding.
 *  Raises +IndexError+ if +offset+ or a Range endpoint is negative.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if a bit position is too large to be represented.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *
 */
static VALUE
rb_str_bit_count(int argc, VALUE *argv, VALUE str)
{
    VALUE v0, v1, opts;
    uint64_t beg = 0, len = 0;

    /* Count positional arguments so that an explicit nil is not mistaken for an omitted one. */
    int nargs = rb_scan_args(argc, argv, "02:", &v0, &v1, &opts);
    /*
     * A whole-string popcount is independent of bit numbering.
     * no-(offset|range)-argument form only validates lsb_first.
     */
    bool lsb_first = str_lsb_first_from_opts(opts);

    if (nargs == 0) {
        return ULL2NUM(str_count_bits((const unsigned char *)RSTRING_PTR(str), RSTRING_LEN(str)));
    }

    bool is_range = rb_obj_is_kind_of(v0, rb_cRange);
    struct str_bit_range range = {0};
    if (is_range) {
        if (nargs == 2) {
            rb_raise(rb_eArgError, "bit length not allowed with a Range");
        }
        str_bit_range_to_offsets(v0, &range);
    }
    else if (nargs == 1) {
        rb_raise(rb_eArgError, "no bit length given");
    }
    else {
        beg = str_bit_offset_from_index(v0).value;
        len = str_bit_length_from_index(v1);
    }

    const unsigned char *ptr = (const unsigned char *)RSTRING_PTR(str);
    uint64_t total_bits = str_bit_size(RSTRING_LEN(str));
    if (is_range) {
        if (!str_bit_range_resolve(&range, total_bits, &beg, &len)) {
            return INT2FIX(0);
        }
    }
    else if (beg >= total_bits) {
        return INT2FIX(0);
    }

    /* Reads clamp: only the part of the region that exists is counted. */
    if (len > total_bits - beg) len = total_bits - beg;
    if (len == 0) return INT2FIX(0);
    return ULL2NUM(str_count_bits_region(ptr, beg, len, lsb_first));
}

/* The bit argument of bit_index: 0 or 1. */
static int
str_bit_arg(VALUE bit)
{
    VALUE integer = rb_to_int(bit);
    if (integer == INT2FIX(0)) return 0;
    if (integer == INT2FIX(1)) return 1;
    /* As the offsets do, do not expand a Bignum into the message. */
    if (!FIXNUM_P(integer)) {
        rb_raise(rb_eArgError, "expected 0 or 1 as bit");
    }
    rb_raise(rb_eArgError, "expected 0 or 1 as bit: %ld", FIX2LONG(integer));
    UNREACHABLE_RETURN(0);
}

/*
 * The logical offset of the first bit of [beg, end) that equals bit, or
 * UINT64_MAX when no bit of the window matches.  The caller keeps end
 * within the string and beg below end.
 */
static uint64_t
str_bit_index(const unsigned char *ptr, uint64_t beg, uint64_t end, int bit, bool lsb_first)
{
    unsigned char invert = bit ? 0 : 0xFF;
    rb_len_t byte_index = (rb_len_t)(beg / CHAR_BIT);
    rb_len_t last_byte = (rb_len_t)((end - 1) / CHAR_BIT);
    unsigned int lo = (unsigned int)(beg % CHAR_BIT);
    const uint64_t no_match = bit ? 0 : UINT64_MAX;

    for (; byte_index <= last_byte; byte_index++, lo = 0) {
        /*
         * Skip the words that hold no matching bit.  All the bytes before
         * last_byte are full bytes of the window.
         */
        while (lo == 0 && last_byte - byte_index >= (rb_len_t)sizeof(uint64_t)) {
            uint64_t word;
            memcpy(&word, ptr + byte_index, sizeof(word));
            if (word != no_match) break;
            byte_index += (rb_len_t)sizeof(word);
        }
        unsigned int hi = byte_index == last_byte ? (unsigned int)((end - 1) % CHAR_BIT) : 7;
        unsigned char mask = str_bit_region_byte_mask(lo, hi, lsb_first);
        unsigned int matching = (unsigned int)((ptr[byte_index] ^ invert) & mask);
        if (matching == 0) continue;

        /* lsb_first: the lowest physical bit is the lowest logical one.
         * MSB-first: the highest physical bit is the lowest logical one. */
        unsigned int logical = lsb_first ? (unsigned int)ntz_int32(matching)
                                         : 7 - (31 - nlz_int32(matching));
        return (uint64_t)byte_index * CHAR_BIT + logical;
    }
    return UINT64_MAX;
}

/*
 *  call-seq:
 *    bit_index(bit, offset = 0, lsb_first: true) -> integer or nil
 *    bit_index(bit, offset, length, lsb_first: true) -> integer or nil
 *    bit_index(bit, range, lsb_first: true) -> integer or nil
 *
 *  Returns the zero-based bit offset of the first bit in +self+ that is equal
 *  to +bit+, or +nil+ if there is no such bit.
 *
 *  +bit+ is +0+ or +1+:
 *
 *    data = "\xF0"
 *    data.bit_index(1)     # => 4
 *    data.bit_index(0)     # => 0
 *    "\x00".bit_index(1)   # => nil
 *
 *  With +offset+, the search begins at zero-based bit +offset+.
 *  The returned offset is still counted from the start of +self+:
 *
 *    data.bit_index(1, 5)  # => 5
 *    data.bit_index(0, 4)  # => nil
 *    data.bit_index(1, 8)  # => nil
 *
 *  With +length+ or +range+, the search is limited to a window of bits, given as
 *  for #bit_count. The search stops at the end of the window or at the end of
 *  +self+, whichever comes first:
 *
 *    data.bit_index(1, 0, 4)   # => nil
 *    data.bit_index(1, 0...4)  # => nil
 *    data.bit_index(1, 4..)    # => 4
 *    data.bit_index(1, 7, 100) # => 7
 *
 *  By default, bits within each byte are numbered from least-significant to
 *  most-significant. If +lsb_first+ is +false+, byte order is unchanged but bits
 *  within each byte are numbered from most-significant to least-significant:
 *
 *    "\xF0".bit_index(1, lsb_first: false) # => 0
 *    "\xF0".bit_index(0, lsb_first: false) # => 4
 *
 *  The search is over the bytes of +self+ and is independent of string encoding.
 *  Raises +IndexError+ if +offset+ or an endpoint of +range+ is negative.
 *  Raises +ArgumentError+ if +length+ is negative.
 *  Raises +ArgumentError+ if +offset+ or +length+ is too large to be represented.
 *  Raises +ArgumentError+ if +bit+ is an Integer other than +0+ or +1+.
 *  Raises +TypeError+ if +bit+ is not an Integer, such as +true+ or +false+.
 *  Raises +ArgumentError+ if +lsb_first+ is neither +true+ nor +false+.
 *
 */
static VALUE
rb_str_bit_index(int argc, VALUE *argv, VALUE str)
{
    VALUE bit_v, index, length, opts;
    uint64_t beg = 0, len = 0;

    int nargs = rb_scan_args(argc, argv, "12:", &bit_v, &index, &length, &opts);
    bool lsb_first = str_lsb_first_from_opts(opts);
    int bit = str_bit_arg(bit_v);

    /* Coerce before the length is read: to_int may resize self. */
    bool is_range = nargs >= 2 && rb_obj_is_kind_of(index, rb_cRange);
    struct str_bit_range range = {0};
    if (is_range) {
        if (nargs == 3) {
            rb_raise(rb_eArgError, "bit length not allowed with a Range");
        }
        str_bit_range_to_offsets(index, &range);
    }
    else if (nargs >= 2) {
        beg = str_bit_offset_from_index(index).value;
        if (nargs == 3) len = str_bit_length_from_index(length);
    }

    uint64_t total_bits = str_bit_size(RSTRING_LEN(str));
    if (is_range) {
        if (!str_bit_range_resolve(&range, total_bits, &beg, &len)) return Qnil;
    }
    else {
        if (beg >= total_bits) return Qnil;
        if (nargs < 3) len = total_bits - beg;
    }
    /* Reads clamp: only the part of the window that exists is searched. */
    if (len > total_bits - beg) len = total_bits - beg;
    if (len == 0) return Qnil;

    uint64_t found = str_bit_index((const unsigned char *)RSTRING_PTR(str), beg, beg + len, bit, lsb_first);
    return found == UINT64_MAX ? Qnil : ULL2NUM(found);
}

static void
str_check_bitwise_length(VALUE str, VALUE other)
{
    if (RSTRING_LEN(str) != RSTRING_LEN(other)) {
        rb_raise(rb_eArgError, "operands must have the same length (%"PRIdLEN" vs %"PRIdLEN")",
                 RSTRING_LEN(str), RSTRING_LEN(other));
    }
}

static VALUE
str_bitwise_result(VALUE str)
{
    rb_len_t len = RSTRING_LEN(str);
    VALUE result = rb_str_buf_new(len);
    rb_str_resize(result, len);
    rb_enc_associate(result, rb_ascii8bit_encoding());
    ENC_CODERANGE_CLEAR(result);
    return result;
}

#define STR_DEFINE_UNARY_BITWISE_KERNEL(name, expr_word, expr_byte)         \
    static void                                                             \
    name(unsigned char *dst, const unsigned char *src, rb_len_t len)        \
    {                                                                       \
        rb_len_t off = 0;                                                   \
        rb_len_t unrolled_end = len & ~31L;                                 \
        rb_len_t aligned_end = len & ~7L;                                   \
        for (; off < unrolled_end; off += 32) {                             \
            uint64_t s0, s1, s2, s3;                                        \
            memcpy(&s0, src + off, 8);                                      \
            memcpy(&s1, src + off + 8, 8);                                  \
            memcpy(&s2, src + off + 16, 8);                                 \
            memcpy(&s3, src + off + 24, 8);                                 \
            s0 = (expr_word(s0));                                           \
            s1 = (expr_word(s1));                                           \
            s2 = (expr_word(s2));                                           \
            s3 = (expr_word(s3));                                           \
            memcpy(dst + off, &s0, 8);                                      \
            memcpy(dst + off + 8, &s1, 8);                                  \
            memcpy(dst + off + 16, &s2, 8);                                 \
            memcpy(dst + off + 24, &s3, 8);                                 \
        }                                                                   \
        for (; off < aligned_end; off += 8) {                               \
            uint64_t word;                                                  \
            memcpy(&word, src + off, 8);                                    \
            word = (expr_word(word));                                       \
            memcpy(dst + off, &word, 8);                                    \
        }                                                                   \
        for (; off < len; off++) dst[off] = (expr_byte(src[off]));          \
    }

#define STR_DEFINE_BINARY_BITWISE_KERNEL(name, expr_word, expr_byte)        \
    static void                                                             \
    name(unsigned char *dst, const unsigned char *lhs,                      \
         const unsigned char *rhs, rb_len_t len)                            \
    {                                                                       \
        rb_len_t off = 0;                                                   \
        rb_len_t unrolled_end = len & ~31L;                                 \
        rb_len_t aligned_end = len & ~7L;                                   \
        for (; off < unrolled_end; off += 32) {                             \
            uint64_t l0, l1, l2, l3, r0, r1, r2, r3;                        \
            memcpy(&l0, lhs + off, 8); memcpy(&r0, rhs + off, 8);           \
            memcpy(&l1, lhs + off + 8, 8); memcpy(&r1, rhs + off + 8, 8);   \
            memcpy(&l2, lhs + off + 16, 8); memcpy(&r2, rhs + off + 16, 8); \
            memcpy(&l3, lhs + off + 24, 8); memcpy(&r3, rhs + off + 24, 8); \
            l0 = expr_word(l0, r0);                                         \
            l1 = expr_word(l1, r1);                                         \
            l2 = expr_word(l2, r2);                                         \
            l3 = expr_word(l3, r3);                                         \
            memcpy(dst + off, &l0, 8);                                      \
            memcpy(dst + off + 8, &l1, 8);                                  \
            memcpy(dst + off + 16, &l2, 8);                                 \
            memcpy(dst + off + 24, &l3, 8);                                 \
        }                                                                   \
        for (; off < aligned_end; off += 8) {                               \
            uint64_t lhs_word, rhs_word;                                    \
            memcpy(&lhs_word, lhs + off, 8);                                \
            memcpy(&rhs_word, rhs + off, 8);                                \
            lhs_word = expr_word(lhs_word, rhs_word);                       \
            memcpy(dst + off, &lhs_word, 8);                                \
        }                                                                   \
        for (; off < len; off++) dst[off] = expr_byte(lhs[off], rhs[off]);  \
    }

#define STR_BITWISE_NOT_WORD(x)    (~(x))
#define STR_BITWISE_NOT_BYTE(x)    ((unsigned char)~(x))
#define STR_BITWISE_AND_WORD(x, y) ((x) & (y))
#define STR_BITWISE_AND_BYTE(x, y) ((unsigned char)((x) & (y)))
#define STR_BITWISE_OR_WORD(x, y)  ((x) | (y))
#define STR_BITWISE_OR_BYTE(x, y)  ((unsigned char)((x) | (y)))
#define STR_BITWISE_XOR_WORD(x, y) ((x) ^ (y))
#define STR_BITWISE_XOR_BYTE(x, y) ((unsigned char)((x) ^ (y)))

STR_DEFINE_UNARY_BITWISE_KERNEL(str_bitwise_not, STR_BITWISE_NOT_WORD, STR_BITWISE_NOT_BYTE)
STR_DEFINE_BINARY_BITWISE_KERNEL(str_bitwise_and, STR_BITWISE_AND_WORD, STR_BITWISE_AND_BYTE)
STR_DEFINE_BINARY_BITWISE_KERNEL(str_bitwise_or,  STR_BITWISE_OR_WORD,  STR_BITWISE_OR_BYTE)
STR_DEFINE_BINARY_BITWISE_KERNEL(str_bitwise_xor, STR_BITWISE_XOR_WORD, STR_BITWISE_XOR_BYTE)

/*
 *  call-seq:
 *    bitwise_not -> string
 *
 *  Returns a new string whose bytes are the bitwise complement of +self+:
 *
 *    "\x00\xAA".bitwise_not # => "\xFF\x55"
 *
 *  The returned string has BINARY encoding.
 *
 */
static VALUE
rb_str_bitwise_not(VALUE str)
{
    rb_len_t len = RSTRING_LEN(str);
    VALUE result = str_bitwise_result(str);
    str_bitwise_not((unsigned char *)RSTRING_PTR(result),
                    (const unsigned char *)RSTRING_PTR(str), len);
    return result;
}

/*
 *  call-seq:
 *    bitwise_not! -> self
 *
 *  Replaces each byte in +self+ with its bitwise complement; returns +self+:
 *
 *    s = "\x00\xAA"
 *    s.bitwise_not! # => "\xFF\x55"
 *    s              # => "\xFF\x55"
 *
 *  The encoding of +self+ is not changed.
 *
 */
static VALUE
rb_str_bitwise_not_bang(VALUE str)
{
    rb_len_t len;
    unsigned char *ptr;

    rb_str_modify(str);
    len = RSTRING_LEN(str);
    ptr = (unsigned char *)RSTRING_PTR(str);
    str_bitwise_not(ptr, ptr, len);
    return str;
}

/*
 * Document-method: String#bitwise_and
 *
 * call-seq:
 *   bitwise_and -> new_string
 *
 *  Returns a new string whose bytes are the bitwise AND of +self+ and +other+:
 *
 *    "\xF0".bitwise_and("\xCC") # => "\xC0"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The returned string has BINARY encoding.
 *
 */

/*
 * Document-method: String#bitwise_and!
 *
 * call-seq:
 *   bitwise_and! -> self
 *
 *  Replaces each byte in +self+ with the bitwise AND of that byte and the
 *  corresponding byte in +other+; returns +self+:
 *
 *    s = "\xF0"
 *    s.bitwise_and!("\xCC") # => "\xC0"
 *    s                      # => "\xC0"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The encoding of +self+ is not changed.
 *
 */

/*
 * Document-method: String#bitwise_or
 *
 * call-seq:
 *   bitwise_or -> new_string
 *
 *  Returns a new string whose bytes are the bitwise OR of +self+ and +other+:
 *
 *    "\xF0".bitwise_or("\x0C") # => "\xFC"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The returned string has BINARY encoding.
 *
 */

/*
 * Document-method: String#bitwise_or!
 *
 * call-seq:
 *   bitwise_or! -> self
 *
 *  Replaces each byte in +self+ with the bitwise OR of that byte and the
 *  corresponding byte in +other+; returns +self+:
 *
 *    s = "\xF0"
 *    s.bitwise_or!("\x0C") # => "\xFC"
 *    s                     # => "\xFC"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The encoding of +self+ is not changed.
 *
 */

/*
 * Document-method: String#bitwise_xor
 *
 * call-seq:
 *   bitwise_xor -> new_string
 *
 *  Returns a new string whose bytes are the bitwise XOR of +self+ and +other+:
 *
 *    "\xF0".bitwise_xor("\xCC") # => "\x3C"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The returned string has BINARY encoding.
 *
 */

/*
 * Document-method: String#bitwise_xor!
 *
 * call-seq:
 *   bitwise_xor! -> self
 *
 *  Replaces each byte in +self+ with the bitwise XOR of that byte and the
 *  corresponding byte in +other+; returns +self+:
 *
 *    s = "\xF0"
 *    s.bitwise_xor!("\xCC") # => "\x3C"
 *    s                      # => "\x3C"
 *
 *  +other+ is converted to a string using +to_str+.
 *  Raises +ArgumentError+ if the two strings have different byte sizes.
 *  The encoding of +self+ is not changed.
 *
 */

#define STR_DEFINE_BINARY_BITWISE_METHOD(name)                              \
    static VALUE                                                            \
    rb_str_bitwise_##name(VALUE str, VALUE other)                           \
    {                                                                       \
        rb_len_t len;                                                       \
        VALUE result;                                                       \
        StringValue(other);                                                 \
        str_check_bitwise_length(str, other);                               \
        len = RSTRING_LEN(str);                                             \
        result = str_bitwise_result(str);                                   \
        str_bitwise_##name((unsigned char *)RSTRING_PTR(result),            \
                           (const unsigned char *)RSTRING_PTR(str),         \
                           (const unsigned char *)RSTRING_PTR(other), len); \
        return result;                                                      \
    }                                                                       \
    static VALUE                                                            \
    rb_str_bitwise_##name##_bang(VALUE str, VALUE other)                    \
    {                                                                       \
        rb_len_t len;                                                       \
        unsigned char *ptr;                                                 \
        StringValue(other);                                                 \
        rb_str_modify(str);                                                 \
        str_check_bitwise_length(str, other);                               \
        len = RSTRING_LEN(str);                                             \
        ptr = (unsigned char *)RSTRING_PTR(str);                            \
        str_bitwise_##name(ptr, ptr,                                        \
                           (const unsigned char *)RSTRING_PTR(other), len); \
        return str;                                                         \
    }

STR_DEFINE_BINARY_BITWISE_METHOD(and)
STR_DEFINE_BINARY_BITWISE_METHOD(or)
STR_DEFINE_BINARY_BITWISE_METHOD(xor)

static VALUE
str_byte_substr(VALUE str, rb_len_t beg, rb_len_t len, int empty)
{
    rb_len_t n = RSTRING_LEN(str);

    if (beg > n || len < 0) return Qnil;
    if (beg < 0) {
        beg += n;
        if (beg < 0) return Qnil;
    }
    if (len > n - beg)
        len = n - beg;
    if (len <= 0) {
        if (!empty) return Qnil;
        len = 0;
    }

    VALUE str2 = str_subseq(str, beg, len);

    str_enc_copy_direct(str2, str);

    if (RSTRING_LEN(str2) == 0) {
        if (!rb_enc_asciicompat(STR_ENC_GET(str)))
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_VALID);
        else
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_7BIT);
    }
    else {
        switch (ENC_CODERANGE(str)) {
          case ENC_CODERANGE_7BIT:
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_7BIT);
            break;
          default:
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_UNKNOWN);
            break;
        }
    }

    return str2;
}

VALUE
rb_str_byte_substr(VALUE str, VALUE beg, VALUE len)
{
    return str_byte_substr(str, NUM2LEN(beg), NUM2LEN(len), TRUE);
}

static VALUE
str_byte_aref(VALUE str, VALUE indx)
{
    rb_len_t idx;
    if (FIXNUM_P(indx)) {
        idx = FIX2LONG(indx);
    }
    else {
        /* check if indx is Range */
        rb_len_t beg, len = RSTRING_LEN(str);

        switch (rb_range_beg_len(indx, &beg, &len, len, 0)) {
          case Qfalse:
            break;
          case Qnil:
            return Qnil;
          default:
            return str_byte_substr(str, beg, len, TRUE);
        }

        idx = NUM2LEN(indx);
    }
    return str_byte_substr(str, idx, 1, FALSE);
}

/*
 *  call-seq:
 *    byteslice(offset, length = 1) -> string or nil
 *    byteslice(range) -> string or nil
 *
 *  Returns a substring of +self+, or +nil+ if the substring cannot be constructed.
 *
 *  With integer arguments +offset+ and +length+ given,
 *  returns the substring beginning at the given +offset+
 *  and of the given +length+ (as available):
 *
 *    s = '0123456789'   # => "0123456789"
 *    s.byteslice(2)     # => "2"
 *    s.byteslice(200)   # => nil
 *    s.byteslice(4, 3)  # => "456"
 *    s.byteslice(4, 30) # => "456789"
 *
 *  Returns +nil+ if +length+ is negative or +offset+ falls outside of +self+:
 *
 *    s.byteslice(4, -1) # => nil
 *    s.byteslice(40, 2) # => nil
 *
 *  Counts backwards from the end of +self+
 *  if +offset+ is negative:
 *
 *    s = '0123456789'   # => "0123456789"
 *    s.byteslice(-4)    # => "6"
 *    s.byteslice(-4, 3) # => "678"
 *
 *  With Range argument +range+ given, returns
 *  <tt>byteslice(range.begin, range.size)</tt>:
 *
 *    s = '0123456789'    # => "0123456789"
 *    s.byteslice(4..6)   # => "456"
 *    s.byteslice(-6..-4) # => "456"
 *    s.byteslice(5..2)   # => "" # range.size is zero.
 *    s.byteslice(40..42) # => nil
 *
 *  The starting and ending offsets need not be on character boundaries:
 *
 *    s = 'こんにちは'
 *    s.byteslice(0, 3) # => "こ"
 *    s.byteslice(1, 3) # => "\x81\x93\xE3"
 *
 *  The encodings of +self+ and the returned substring
 *  are always the same:
 *
 *    s.encoding                 # => #<Encoding:UTF-8>
 *    s.byteslice(0, 3).encoding # => #<Encoding:UTF-8>
 *    s.byteslice(1, 3).encoding # => #<Encoding:UTF-8>
 *
 *  But, depending on the character boundaries,
 *  the encoding of the returned substring may not be valid:
 *
 *    s.valid_encoding?                 # => true
 *    s.byteslice(0, 3).valid_encoding? # => true
 *    s.byteslice(1, 3).valid_encoding? # => false
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_byteslice(int argc, VALUE *argv, VALUE str)
{
    if (argc == 2) {
        rb_len_t beg = NUM2LEN(argv[0]);
        rb_len_t len = NUM2LEN(argv[1]);
        return str_byte_substr(str, beg, len, TRUE);
    }
    rb_check_arity(argc, 1, 2);
    return str_byte_aref(str, argv[0]);
}

static void
str_check_beg_len(VALUE str, rb_len_t *beg, rb_len_t *len)
{
    rb_len_t end, slen = RSTRING_LEN(str);

    if (*len < 0) rb_raise(rb_eIndexError, "negative length %"PRIdLEN, *len);
    if ((slen < *beg) || ((*beg < 0) && (*beg + slen < 0))) {
        rb_raise(rb_eIndexError, "index %"PRIdLEN" out of string", *beg);
    }
    if (*beg < 0) {
        *beg += slen;
    }
    RUBY_ASSERT(*beg >= 0);
    RUBY_ASSERT(*beg <= slen);

    if (*len > slen - *beg) {
        *len = slen - *beg;
    }
    end = *beg + *len;
    str_ensure_byte_pos(str, *beg);
    str_ensure_byte_pos(str, end);
}

/*
 *  call-seq:
 *    bytesplice(offset, length, str) -> self
 *    bytesplice(offset, length, str, str_offset, str_length) -> self
 *    bytesplice(range, str) -> self
 *    bytesplice(range, str, str_range) -> self
 *
 *  Replaces <i>target bytes</i> in +self+ with <i>source bytes</i> from the given string +str+;
 *  returns +self+.
 *
 *  In the first form, arguments +offset+ and +length+ determine the target bytes,
 *  and the source bytes are all of the given +str+:
 *
 *    '0123456789'.bytesplice(0, 3, 'abc')  # => "abc3456789"
 *    '0123456789'.bytesplice(3, 3, 'abc')  # => "012abc6789"
 *    '0123456789'.bytesplice(0, 50, 'abc') # => "abc"
 *    '0123456789'.bytesplice(50, 3, 'abc') # Raises IndexError.
 *
 *  The counts of the target bytes and source source bytes may be different:
 *
 *    '0123456789'.bytesplice(0, 6, 'abc') # => "abc6789"      # Shorter source.
 *    '0123456789'.bytesplice(0, 1, 'abc') # => "abc123456789" # Shorter target.
 *
 *  And either count may be zero (i.e., specifying an empty string):
 *
 *    '0123456789'.bytesplice(0, 3, '')    # => "3456789"       # Empty source.
 *    '0123456789'.bytesplice(0, 0, 'abc') # => "abc0123456789" # Empty target.
 *
 *  In the second form, just as in the first,
 *  arguments +offset+ and +length+ determine the target bytes;
 *  argument +str+ _contains_ the source bytes,
 *  and the additional arguments +str_offset+ and +str_length+
 *  determine the actual source bytes:
 *
 *    '0123456789'.bytesplice(0, 3, 'abc', 0, 3) # => "abc3456789"
 *    '0123456789'.bytesplice(0, 3, 'abc', 1, 1) # => "b3456789"      # Shorter source.
 *    '0123456789'.bytesplice(0, 1, 'abc', 0, 3) # => "abc123456789"  # Shorter target.
 *    '0123456789'.bytesplice(0, 3, 'abc', 1, 0) # => "3456789"       # Empty source.
 *    '0123456789'.bytesplice(0, 0, 'abc', 0, 3) # => "abc0123456789" # Empty target.
 *
 *  In the third form, argument +range+ determines the target bytes
 *  and the source bytes are all of the given +str+:
 *
 *    '0123456789'.bytesplice(0..2, 'abc')  # => "abc3456789"
 *    '0123456789'.bytesplice(3..5, 'abc')  # => "012abc6789"
 *    '0123456789'.bytesplice(0..5, 'abc')  # => "abc6789"       # Shorter source.
 *    '0123456789'.bytesplice(0..0, 'abc')  # => "abc123456789"  # Shorter target.
 *    '0123456789'.bytesplice(0..2, '')     # => "3456789"       # Empty source.
 *    '0123456789'.bytesplice(0...0, 'abc') # => "abc0123456789" # Empty target.
 *
 *  In the fourth form, just as in the third,
 *  argument +range+ determines the target bytes;
 *  argument +str+ _contains_ the source bytes,
 *  and the additional argument +str_range+
 *  determines the actual source bytes:
 *
 *    '0123456789'.bytesplice(0..2, 'abc', 0..2)  # => "abc3456789"
 *    '0123456789'.bytesplice(3..5, 'abc', 0..2)  # => "012abc6789"
 *    '0123456789'.bytesplice(0..2, 'abc', 0..1)  # => "ab3456789"     # Shorter source.
 *    '0123456789'.bytesplice(0..1, 'abc', 0..2)  # => "abc23456789"   # Shorter target.
 *    '0123456789'.bytesplice(0..2, 'abc', 0...0) # => "3456789"       # Empty source.
 *    '0123456789'.bytesplice(0...0, 'abc', 0..2) # => "abc0123456789" # Empty target.
 *
 *  In any of the forms, the beginnings and endings of both source and target
 *  must be on character boundaries.
 *
 *  In these examples, +self+ has five 3-byte characters,
 *  and so has character boundaries at offsets 0, 3, 6, 9, 12, and 15.
 *
 *    'こんにちは'.bytesplice(0, 3, 'abc') # => "abcんにちは"
 *    'こんにちは'.bytesplice(1, 3, 'abc') # Raises IndexError.
 *    'こんにちは'.bytesplice(0, 2, 'abc') # Raises IndexError.
 */

static VALUE
rb_str_bytesplice(int argc, VALUE *argv, VALUE str)
{
    rb_len_t beg, len, vbeg, vlen;
    VALUE val;

    str_modifiable(str);

    rb_check_arity(argc, 2, 5);
    if (!(argc == 2 || argc == 3 || argc == 5)) {
        rb_raise(rb_eArgError, "wrong number of arguments (given %d, expected 2, 3, or 5)", argc);
    }
    if (argc == 2 || (argc == 3 && !RB_INTEGER_TYPE_P(argv[0]))) {
        if (!rb_range_beg_len(argv[0], &beg, &len, RSTRING_LEN(str), 2)) {
            rb_raise(rb_eTypeError, "wrong argument type %s (expected Range)",
                     rb_builtin_class_name(argv[0]));
        }
        val = argv[1];
        StringValue(val);
        if (argc == 2) {
            /* bytesplice(range, str) */
            vbeg = 0;
            vlen = RSTRING_LEN(val);
        }
        else {
            /* bytesplice(range, str, str_range) */
            if (!rb_range_beg_len(argv[2], &vbeg, &vlen, RSTRING_LEN(val), 2)) {
                rb_raise(rb_eTypeError, "wrong argument type %s (expected Range)",
                         rb_builtin_class_name(argv[2]));
            }
        }
    }
    else {
        beg = NUM2LEN(argv[0]);
        len = NUM2LEN(argv[1]);
        val = argv[2];
        StringValue(val);
        if (argc == 3) {
            /* bytesplice(index, length, str) */
            vbeg = 0;
            vlen = RSTRING_LEN(val);
        }
        else {
            /* bytesplice(index, length, str, str_index, str_length) */
            vbeg = NUM2LEN(argv[3]);
            vlen = NUM2LEN(argv[4]);
        }
    }
    str_check_beg_len(str, &beg, &len);
    str_check_beg_len(val, &vbeg, &vlen);
    if (val == str && len != vlen) {
        /* rb_str_update_1 moves the tail of str before reading val */
        val = rb_enc_str_new(RSTRING_PTR(str) + vbeg, vlen, get_encoding(str));
        vbeg = 0;
    }
    str_modify_keep_cr(str);

    if (RB_UNLIKELY(ENCODING_GET_INLINED(str) != ENCODING_GET_INLINED(val))) {
        rb_enc_associate(str, rb_enc_check(str, val));
    }

    rb_str_update_1(str, beg, len, val, vbeg, vlen);
    return str;
}

/*
 *  call-seq:
 *    reverse -> new_string
 *
 *  Returns a new string with the characters from +self+ in reverse order.
 *
 *    'drawer'.reverse       # => "reward"
 *    'reviled'.reverse      # => "deliver"
 *    'stressed'.reverse     # => "desserts"
 *    'semordnilaps'.reverse # => "spalindromes"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_reverse(VALUE str)
{
    rb_encoding *enc;
    VALUE rev;
    char *s, *e, *p;
    int cr;

    if (RSTRING_LEN(str) <= 1) return str_duplicate(rb_cString, str);
    enc = STR_ENC_GET(str);
    rev = str_enc_new(rb_cString, 0, RSTRING_LEN(str), enc);
    s = RSTRING_PTR(str); e = RSTRING_END(str);
    p = RSTRING_END(rev);
    cr = ENC_CODERANGE(str);

    if (RSTRING_LEN(str) > 1) {
        if (single_byte_optimizable(str)) {
            while (s < e) {
                *--p = *s++;
            }
        }
        else if (cr == ENC_CODERANGE_VALID) {
            while (s < e) {
                int clen = rb_enc_fast_mbclen(s, e, enc);

                p -= clen;
                memcpy(p, s, clen);
                s += clen;
            }
        }
        else {
            cr = rb_enc_asciicompat(enc) ?
                ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID;
            while (s < e) {
                int clen = rb_enc_mbclen(s, e, enc);

                if (clen > 1 || (*s & 0x80)) cr = ENC_CODERANGE_UNKNOWN;
                p -= clen;
                memcpy(p, s, clen);
                s += clen;
            }
        }
    }
    STR_SET_LEN(rev, RSTRING_LEN(str));
    ENC_CODERANGE_SET(rev, cr);

    return rev;
}


/*
 *  call-seq:
 *    reverse! -> self
 *
 *  Returns +self+ with its characters reversed:
 *
 *    'drawer'.reverse!       # => "reward"
 *    'reviled'.reverse!      # => "deliver"
 *    'stressed'.reverse!     # => "desserts"
 *    'semordnilaps'.reverse! # => "spalindromes"
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_reverse_bang(VALUE str)
{
    if (RSTRING_LEN(str) > 1) {
        if (single_byte_optimizable(str)) {
            char *s, *e, c;

            str_modify_keep_cr(str);
            s = RSTRING_PTR(str);
            e = RSTRING_END(str) - 1;
            while (s < e) {
                c = *s;
                *s++ = *e;
                *e-- = c;
            }
        }
        else {
            str_shared_replace(str, rb_str_reverse(str));
        }
    }
    else {
        str_modify_keep_cr(str);
    }
    return str;
}


/*
 *  call-seq:
 *    include?(other_string) -> true or false
 *
 *  Returns whether +self+ contains +other_string+:
 *
 *    s = 'bar'
 *    s.include?('ba')  # => true
 *    s.include?('ar')  # => true
 *    s.include?('bar') # => true
 *    s.include?('a')   # => true
 *    s.include?('')    # => true
 *    s.include?('foo') # => false
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

VALUE
rb_str_include(VALUE str, VALUE arg)
{
    rb_len_t i;

    StringValue(arg);
    i = rb_str_index(str, arg, 0);

    return RBOOL(i != -1);
}


/*
 *  call-seq:
 *    to_i(base = 10) -> integer
 *
 *  Returns the result of interpreting leading characters in +self+
 *  as an integer in the given +base+;
 *  +base+ must be either +0+ or in range <tt>(2..36)</tt>:
 *
 *    '123456'.to_i     # => 123456
 *    '123def'.to_i(16) # => 1195503
 *
 *  With +base+ zero given, string +object+ may contain leading characters
 *  to specify the actual base:
 *
 *    '123def'.to_i(0)   # => 123
 *    '0123def'.to_i(0)  # => 83
 *    '0b123def'.to_i(0) # => 1
 *    '0o123def'.to_i(0) # => 83
 *    '0d123def'.to_i(0) # => 123
 *    '0x123def'.to_i(0) # => 1195503
 *
 *  Characters past a leading valid number (in the given +base+) are ignored:
 *
 *    '12.345'.to_i   # => 12
 *    '12345'.to_i(2) # => 1
 *
 *  Returns zero if there is no leading valid number:
 *
 *    'abcdef'.to_i # => 0
 *    '2'.to_i(2)   # => 0
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 */

static VALUE
rb_str_to_i(int argc, VALUE *argv, VALUE str)
{
    int base = 10;

    if (rb_check_arity(argc, 0, 1) && (base = NUM2INT(argv[0])) < 0) {
        rb_raise(rb_eArgError, "invalid radix %d", base);
    }
    return rb_str_to_inum(str, base, FALSE);
}


/*
 *  call-seq:
 *    to_f -> float
 *
 *  Returns the result of interpreting leading characters in +self+ as a Float:
 *
 *    '3.14159'.to_f  # => 3.14159
 *    '1.234e-2'.to_f # => 0.01234
 *
 *  Characters past a leading valid number are ignored:
 *
 *    '3.14 (pi to two places)'.to_f # => 3.14
 *
 *  Returns zero if there is no leading valid number:
 *
 *    'abcdef'.to_f # => 0.0
 *
 * See {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 */

static VALUE
rb_str_to_f(VALUE str)
{
    return DBL2NUM(rb_str_to_dbl(str, FALSE));
}


/*
 *  call-seq:
 *    to_s -> self or new_string
 *
 *  Returns +self+ if +self+ is a +String+,
 *  or +self+ converted to a +String+ if +self+ is a subclass of +String+.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_to_s(VALUE str)
{
    if (rb_obj_class(str) != rb_cString) {
        return str_duplicate(rb_cString, str);
    }
    return str;
}

#if 0
static void
str_cat_char(VALUE str, unsigned int c, rb_encoding *enc)
{
    char s[RUBY_MAX_CHAR_LEN];
    int n = rb_enc_codelen(c, enc);

    rb_enc_mbcput(c, s, enc);
    rb_enc_str_buf_cat(str, s, n, enc);
}
#endif

#define CHAR_ESC_LEN 13 /* sizeof(\x{ hex of 32bit unsigned int } \0) */

int
rb_str_buf_cat_escaped_char(VALUE result, unsigned int c, int unicode_p)
{
    char buf[CHAR_ESC_LEN + 1];
    int l;

#if SIZEOF_INT > 4
    c &= 0xffffffff;
#endif
    if (unicode_p) {
        if (c < 0x7F && ISPRINT(c)) {
            snprintf(buf, CHAR_ESC_LEN, "%c", c);
        }
        else if (c < 0x10000) {
            snprintf(buf, CHAR_ESC_LEN, "\\u%04X", c);
        }
        else {
            snprintf(buf, CHAR_ESC_LEN, "\\u{%X}", c);
        }
    }
    else {
        if (c < 0x100) {
            snprintf(buf, CHAR_ESC_LEN, "\\x%02X", c);
        }
        else {
            snprintf(buf, CHAR_ESC_LEN, "\\x{%X}", c);
        }
    }
    l = (int)strlen(buf);	/* CHAR_ESC_LEN cannot exceed INT_MAX */
    rb_str_buf_cat(result, buf, l);
    return l;
}

const char *
ruby_escaped_char(int c)
{
    switch (c) {
      case '\0': return "\\0";
      case '\n': return "\\n";
      case '\r': return "\\r";
      case '\t': return "\\t";
      case '\f': return "\\f";
      case '\013': return "\\v";
      case '\010': return "\\b";
      case '\007': return "\\a";
      case '\033': return "\\e";
      case '\x7f': return "\\c?";
    }
    return NULL;
}

VALUE
rb_str_escape(VALUE str)
{
    int encidx = ENCODING_GET(str);
    rb_encoding *enc = rb_enc_from_index(encidx);
    const char *p = RSTRING_PTR(str);
    const char *pend = RSTRING_END(str);
    const char *prev = p;
    char buf[CHAR_ESC_LEN + 1];
    VALUE result = rb_str_buf_new(0);
    int unicode_p = rb_enc_unicode_p(enc);
    int asciicompat = rb_enc_asciicompat(enc);

    while (p < pend) {
        unsigned int c;
        const char *cc;
        int n = rb_enc_precise_mbclen(p, pend, enc);
        if (!MBCLEN_CHARFOUND_P(n)) {
            if (p > prev) str_buf_cat(result, prev, p - prev);
            n = rb_enc_mbminlen(enc);
            if (pend < p + n)
                n = (int)(pend - p);
            while (n--) {
                snprintf(buf, CHAR_ESC_LEN, "\\x%02X", *p & 0377);
                str_buf_cat(result, buf, strlen(buf));
                prev = ++p;
            }
            continue;
        }
        n = MBCLEN_CHARFOUND_LEN(n);
        c = rb_enc_mbc_to_codepoint(p, pend, enc);
        p += n;
        cc = ruby_escaped_char(c);
        if (cc) {
            if (p - n > prev) str_buf_cat(result, prev, p - n - prev);
            str_buf_cat(result, cc, strlen(cc));
            prev = p;
        }
        else if (asciicompat && rb_enc_isascii(c, enc) && ISPRINT(c)) {
        }
        else {
            if (p - n > prev) str_buf_cat(result, prev, p - n - prev);
            rb_str_buf_cat_escaped_char(result, c, unicode_p);
            prev = p;
        }
    }
    if (p > prev) str_buf_cat(result, prev, p - prev);
    ENCODING_CODERANGE_SET(result, rb_usascii_encindex(), ENC_CODERANGE_7BIT);

    return result;
}

/* Lookup table for the inspect fast path. 1 marks bytes that need
 * no escaping. 0 marks bytes that need escape inspection: 0x00-0x1F
 * (control), 0x22 ("), 0x23 (#), 0x5C (\), 0x7F (DEL), 0x80-0xFF
 * (non-ASCII). */
static const bool inspect_no_escape[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 0x00-0x0F */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, /* 0x10-0x1F */
    1, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 0x20-0x2F */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 0x30-0x3F */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 0x40-0x4F */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, /* 0x50-0x5F */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, /* 0x60-0x6F */
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, /* 0x70-0x7F */
};

/*
 *  call-seq:
 *    inspect -> string
 *
 *  Returns a printable version of +self+, enclosed in double-quotes.
 *
 *  Most printable characters are rendered simply as themselves:
 *
 *    'abc'.inspect        # => "\"abc\""
 *    '012'.inspect        # => "\"012\""
 *    ''.inspect           # => "\"\""
 *    "\u000012".inspect   # => "\"\\u000012\""
 *    'こんにちは'.inspect  # => "\"こんにちは\""
 *
 *  But printable characters double-quote (<tt>'"'</tt>) and backslash (<tt>'\\'</tt>) are escaped:
 *
 *    '"'.inspect  # => "\"\\\"\""
 *    '\\'.inspect # => "\"\\\\\""
 *
 *  Unprintable characters are the {ASCII characters}[https://en.wikipedia.org/wiki/ASCII]
 *  whose values are in range <tt>0..31</tt>,
 *  along with the character whose value is +127+.
 *
 *  Most of these characters are rendered thus:
 *
 *    0.chr.inspect # => "\"\\x00\""
 *    1.chr.inspect # => "\"\\x01\""
 *    2.chr.inspect # => "\"\\x02\""
 *    # ...
 *
 *  A few, however, have special renderings:
 *
 *    7.chr.inspect  # => "\"\\a\""  # BEL
 *    8.chr.inspect  # => "\"\\b\""  # BS
 *    9.chr.inspect  # => "\"\\t\""  # TAB
 *    10.chr.inspect # => "\"\\n\""  # LF
 *    11.chr.inspect # => "\"\\v\""  # VT
 *    12.chr.inspect # => "\"\\f\""  # FF
 *    13.chr.inspect # => "\"\\r\""  # CR
 *    27.chr.inspect # => "\"\\e\""  # ESC
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

VALUE
rb_str_inspect(VALUE str)
{
    int encidx = ENCODING_GET(str);
    rb_encoding *enc = rb_enc_from_index(encidx);
    const char *p, *pend, *prev;
    char buf[CHAR_ESC_LEN + 1];
    VALUE result = rb_str_buf_new(RSTRING_LEN(str) + 2); /* string content + surrounding quotes */
    rb_encoding *resenc = rb_default_internal_encoding();
    int unicode_p = rb_enc_unicode_p(enc);
    int asciicompat = rb_enc_asciicompat(enc);
    int cr = rb_enc_str_coderange(str);

    if (resenc == NULL) resenc = rb_default_external_encoding();
    if (!rb_enc_asciicompat(resenc)) resenc = rb_usascii_encoding();
    rb_enc_associate(result, resenc);
    str_buf_cat2(result, "\"");

    p = RSTRING_PTR(str); pend = RSTRING_END(str);
    prev = p;
    while (p < pend) {
        unsigned int c, cc;
        int n;

        /* Fast path: bulk-skip runs of safe ASCII bytes via a lookup table.
         * Only well-formed strings (CR=7BIT for any encoding, or UTF-8 VALID)
         * are eligible. */
        if (cr == ENC_CODERANGE_7BIT ||
            (encidx == ENCINDEX_UTF_8 && cr == ENC_CODERANGE_VALID)) {
            while (p < pend && inspect_no_escape[(unsigned char)*p]) p++;
            if (p >= pend) break;
        }

        n = rb_enc_precise_mbclen(p, pend, enc);
        if (!MBCLEN_CHARFOUND_P(n)) {
            if (p > prev) str_buf_cat(result, prev, p - prev);
            n = rb_enc_mbminlen(enc);
            if (pend < p + n)
                n = (int)(pend - p);
            while (n--) {
                snprintf(buf, CHAR_ESC_LEN, "\\x%02X", *p & 0377);
                str_buf_cat(result, buf, strlen(buf));
                prev = ++p;
            }
            continue;
        }
        n = MBCLEN_CHARFOUND_LEN(n);
        c = rb_enc_mbc_to_codepoint(p, pend, enc);
        p += n;
        if ((asciicompat || unicode_p) &&
          (c == '"'|| c == '\\' ||
            (c == '#' &&
             p < pend &&
             MBCLEN_CHARFOUND_P(rb_enc_precise_mbclen(p,pend,enc)) &&
             (cc = rb_enc_codepoint(p,pend,enc),
              (cc == '$' || cc == '@' || cc == '{'))))) {
            if (p - n > prev) str_buf_cat(result, prev, p - n - prev);
            str_buf_cat2(result, "\\");
            if (asciicompat || enc == resenc) {
                prev = p - n;
                continue;
            }
        }
        switch (c) {
          case '\n': cc = 'n'; break;
          case '\r': cc = 'r'; break;
          case '\t': cc = 't'; break;
          case '\f': cc = 'f'; break;
          case '\013': cc = 'v'; break;
          case '\010': cc = 'b'; break;
          case '\007': cc = 'a'; break;
          case 033: cc = 'e'; break;
          default: cc = 0; break;
        }
        if (cc) {
            if (p - n > prev) str_buf_cat(result, prev, p - n - prev);
            buf[0] = '\\';
            buf[1] = (char)cc;
            str_buf_cat(result, buf, 2);
            prev = p;
            continue;
        }
        /* The special casing of 0x85 (NEXT_LINE) here is because
         * Oniguruma historically treats it as printable, but it
         * doesn't match the print POSIX bracket class or character
         * property in regexps.
         *
         * See Ruby Bug #16842 for details:
         * https://bugs.ruby-lang.org/issues/16842
         */
        if ((enc == resenc && rb_enc_isprint(c, enc) && c != 0x85) ||
            (asciicompat && rb_enc_isascii(c, enc) && ISPRINT(c))) {
            continue;
        }
        else {
            if (p - n > prev) str_buf_cat(result, prev, p - n - prev);
            rb_str_buf_cat_escaped_char(result, c, unicode_p);
            prev = p;
            continue;
        }
    }
    if (p > prev) str_buf_cat(result, prev, p - prev);
    str_buf_cat2(result, "\"");

    return result;
}

#define IS_EVSTR(p,e) ((p) < (e) && (*(p) == '$' || *(p) == '@' || *(p) == '{'))

/*
 *  call-seq:
 *    dump -> new_string
 *
 *  For an ordinary string, this method, +String#dump+,
 *  returns a printable ASCII-only version of +self+, enclosed in double-quotes.
 *
 *  For a dumped string, method String#undump is the inverse of +String#dump+;
 *  it returns a "restored" version of +self+,
 *  where all the dumping changes have been undone.
 *
 *  In the simplest case, the dumped string contains the original string,
 *  enclosed in double-quotes;
 *  this example is done in +irb+ (interactive Ruby), which uses method `inspect` to render the results:
 *
 *    s = 'hello'   # => "hello"
 *    s.dump        # => "\"hello\""
 *    s.dump.undump # => "hello"
 *
 *  Keep in mind that in the second line above:
 *
 *  - The outer double-quotes are put on by +inspect+,
 *    and _are_ _not_ part of the output of #dump.
 *  - The inner double-quotes _are_ part of the output of +dump+,
 *    and are escaped by +inspect+ because they are within the outer double-quotes.
 *
 *  To avoid confusion, we'll use this helper method to omit the outer double-quotes:
 *
 *    def dump(s)
 *      print "String:   ", s, "\n"
 *      print "Dumped:   ", s.dump, "\n"
 *      print "Undumped: ", s.dump.undump, "\n"
 *    end
 *
 *  So that for string <tt>'hello'</tt>, we'll see:
 *
 *    String:    hello
 *    Dumped:    "hello"
 *    Undumped:  hello
 *
 *  In a dump, certain special characters are escaped:
 *
 *    String:    "
 *    Dumped:    "\""
 *    Undumped:  "
 *
 *    String:    \
 *    Dumped:    "\\"
 *    Undumped:  \
 *
 *  In a dump, unprintable characters are replaced by printable ones;
 *  the unprintable characters are the whitespace characters (other than space itself);
 *  here we see the ordinals for those characters, together with explanatory text:
 *
 *    h = {
 *       7 => 'Alert (BEL)',
 *       8 => 'Backspace (BS)',
 *       9 => 'Horizontal tab (HT)',
 *      10 => 'Linefeed (LF)',
 *      11 => 'Vertical tab (VT)',
 *      12 => 'Formfeed (FF)',
 *      13 => 'Carriage return (CR)'
 *    }
 *
 *  In this example, the dumped output is printed by method #inspect,
 *  and so contains both outer double-quotes and escaped inner double-quotes:
 *
 *    s = ''
 *    h.keys.each {|i| s << i } # => [7, 8, 9, 10, 11, 12, 13]
 *    s                         # => "\a\b\t\n\v\f\r"
 *    s.dump                    # => "\"\\a\\b\\t\\n\\v\\f\\r\""
 *
 *  If +self+ is encoded in UTF-8 and contains Unicode characters,
 *  each Unicode character is dumped as a Unicode escape sequence:
 *
 *    String:    こんにちは
 *    Dumped:    "\u3053\u3093\u306B\u3061\u306F"
 *    Undumped:  こんにちは
 *
 *  If the encoding of +self+ is not ASCII-compatible
 *  (i.e., if <tt>self.encoding.ascii_compatible?</tt> returns +false+),
 *  each ASCII-compatible byte is dumped as an ASCII character,
 *  and all other bytes are dumped as hexadecimal;
 *  also appends <tt>.dup.force_encoding(\"encoding\")</tt>,
 *  where <tt><encoding></tt> is <tt>self.encoding.name</tt>:
 *
 *    String:    hello
 *    Dumped:    "\xFE\xFF\x00h\x00e\x00l\x00l\x00o".dup.force_encoding("UTF-16")
 *    Undumped:  hello
 *
 *    String:    こんにちは
 *    Dumped:    "\xFE\xFF0S0\x930k0a0o".dup.force_encoding("UTF-16")
 *    Undumped:  こんにちは
 *
 */

VALUE
rb_str_dump(VALUE str)
{
    int encidx = rb_enc_get_index(str);
    rb_encoding *enc = rb_enc_from_index(encidx);
    rb_len_t len;
    const char *p, *pend;
    char *q, *qend;
    VALUE result;
    int u8 = (encidx == rb_utf8_encindex());
    static const char nonascii_suffix[] = ".dup.force_encoding(\"%s\")";

    len = 2;			/* "" */
    if (!rb_enc_asciicompat(enc)) {
        len += strlen(nonascii_suffix) - rb_strlen_lit("%s");
        len += strlen(enc->name);
    }

    p = RSTRING_PTR(str); pend = p + RSTRING_LEN(str);
    while (p < pend) {
        int clen;
        unsigned char c = *p++;

        switch (c) {
          case '"':  case '\\':
          case '\n': case '\r':
          case '\t': case '\f':
          case '\013': case '\010': case '\007': case '\033':
            clen = 2;
            break;

          case '#':
            clen = IS_EVSTR(p, pend) ? 2 : 1;
            break;

          default:
            if (ISPRINT(c)) {
                clen = 1;
            }
            else {
                if (u8 && c > 0x7F) {	/* \u notation */
                    int n = rb_enc_precise_mbclen(p-1, pend, enc);
                    if (MBCLEN_CHARFOUND_P(n)) {
                        unsigned int cc = rb_enc_mbc_to_codepoint(p-1, pend, enc);
                        if (cc <= 0xFFFF)
                            clen = 6;  /* \uXXXX */
                        else if (cc <= 0xFFFFF)
                            clen = 9;  /* \u{XXXXX} */
                        else
                            clen = 10; /* \u{XXXXXX} */
                        p += MBCLEN_CHARFOUND_LEN(n)-1;
                        break;
                    }
                }
                clen = 4;	/* \xNN */
            }
            break;
        }

        if (clen > RB_LEN_MAX - len) {
            rb_raise(rb_eRuntimeError, "string size too big");
        }
        len += clen;
    }

    result = rb_str_new(0, len);
    p = RSTRING_PTR(str); pend = p + RSTRING_LEN(str);
    q = RSTRING_PTR(result); qend = q + len + 1;

    *q++ = '"';
    while (p < pend) {
        unsigned char c = *p++;

        if (c == '"' || c == '\\') {
            *q++ = '\\';
            *q++ = c;
        }
        else if (c == '#') {
            if (IS_EVSTR(p, pend)) *q++ = '\\';
            *q++ = '#';
        }
        else if (c == '\n') {
            *q++ = '\\';
            *q++ = 'n';
        }
        else if (c == '\r') {
            *q++ = '\\';
            *q++ = 'r';
        }
        else if (c == '\t') {
            *q++ = '\\';
            *q++ = 't';
        }
        else if (c == '\f') {
            *q++ = '\\';
            *q++ = 'f';
        }
        else if (c == '\013') {
            *q++ = '\\';
            *q++ = 'v';
        }
        else if (c == '\010') {
            *q++ = '\\';
            *q++ = 'b';
        }
        else if (c == '\007') {
            *q++ = '\\';
            *q++ = 'a';
        }
        else if (c == '\033') {
            *q++ = '\\';
            *q++ = 'e';
        }
        else if (ISPRINT(c)) {
            *q++ = c;
        }
        else {
            *q++ = '\\';
            if (u8) {
                int n = rb_enc_precise_mbclen(p-1, pend, enc) - 1;
                if (MBCLEN_CHARFOUND_P(n)) {
                    int cc = rb_enc_mbc_to_codepoint(p-1, pend, enc);
                    p += n;
                    if (cc <= 0xFFFF)
                        snprintf(q, qend-q, "u%04X", cc);    /* \uXXXX */
                    else
                        snprintf(q, qend-q, "u{%X}", cc);  /* \u{XXXXX} or \u{XXXXXX} */
                    q += strlen(q);
                    continue;
                }
            }
            snprintf(q, qend-q, "x%02X", c);
            q += 3;
        }
    }
    *q++ = '"';
    *q = '\0';
    if (!rb_enc_asciicompat(enc)) {
        snprintf(q, qend-q, nonascii_suffix, enc->name);
        encidx = rb_ascii8bit_encindex();
    }
    /* result from dump is ASCII */
    rb_enc_associate_index(result, encidx);
    ENC_CODERANGE_SET(result, ENC_CODERANGE_7BIT);
    return result;
}

static int
unescape_ascii(unsigned int c)
{
    switch (c) {
      case 'n':
        return '\n';
      case 'r':
        return '\r';
      case 't':
        return '\t';
      case 'f':
        return '\f';
      case 'v':
        return '\13';
      case 'b':
        return '\010';
      case 'a':
        return '\007';
      case 'e':
        return 033;
    }
    UNREACHABLE_RETURN(-1);
}

static void
undump_after_backslash(VALUE undumped, const char **ss, const char *s_end, rb_encoding **penc, bool *utf8, bool *binary)
{
    const char *s = *ss;
    unsigned int c;
    int codelen;
    size_t hexlen;
    unsigned char buf[6];
    static rb_encoding *enc_utf8 = NULL;

    switch (*s) {
      case '\\':
      case '"':
      case '#':
        rb_str_cat(undumped, s, 1); /* cat itself */
        s++;
        break;
      case 'n':
      case 'r':
      case 't':
      case 'f':
      case 'v':
      case 'b':
      case 'a':
      case 'e':
        *buf = unescape_ascii(*s);
        rb_str_cat(undumped, (char *)buf, 1);
        s++;
        break;
      case 'u':
        if (*binary) {
            rb_raise(rb_eRuntimeError, "hex escape and Unicode escape are mixed");
        }
        *utf8 = true;
        if (++s >= s_end) {
            rb_raise(rb_eRuntimeError, "invalid Unicode escape");
        }
        if (enc_utf8 == NULL) enc_utf8 = rb_utf8_encoding();
        if (*penc != enc_utf8) {
            *penc = enc_utf8;
            rb_enc_associate(undumped, enc_utf8);
        }
        if (*s == '{') { /* handle \u{...} form */
            s++;
            for (;;) {
                if (s >= s_end) {
                    rb_raise(rb_eRuntimeError, "unterminated Unicode escape");
                }
                if (*s == '}') {
                    s++;
                    break;
                }
                if (ISSPACE(*s)) {
                    s++;
                    continue;
                }
                c = scan_hex(s, s_end-s, &hexlen);
                if (hexlen == 0 || hexlen > 6) {
                    rb_raise(rb_eRuntimeError, "invalid Unicode escape");
                }
                if (c > 0x10ffff) {
                    rb_raise(rb_eRuntimeError, "invalid Unicode codepoint (too large)");
                }
                if (0xd800 <= c && c <= 0xdfff) {
                    rb_raise(rb_eRuntimeError, "invalid Unicode codepoint");
                }
                codelen = rb_enc_mbcput(c, (char *)buf, *penc);
                rb_str_cat(undumped, (char *)buf, codelen);
                s += hexlen;
            }
        }
        else { /* handle \uXXXX form */
            c = scan_hex(s, 4, &hexlen);
            if (hexlen != 4) {
                rb_raise(rb_eRuntimeError, "invalid Unicode escape");
            }
            if (0xd800 <= c && c <= 0xdfff) {
                rb_raise(rb_eRuntimeError, "invalid Unicode codepoint");
            }
            codelen = rb_enc_mbcput(c, (char *)buf, *penc);
            rb_str_cat(undumped, (char *)buf, codelen);
            s += hexlen;
        }
        break;
      case 'x':
        if (++s >= s_end) {
            rb_raise(rb_eRuntimeError, "invalid hex escape");
        }
        *buf = scan_hex(s, 2, &hexlen);
        if (hexlen != 2) {
            rb_raise(rb_eRuntimeError, "invalid hex escape");
        }
        if (!ISASCII(*buf)) {
            if (*utf8) {
                rb_raise(rb_eRuntimeError, "hex escape and Unicode escape are mixed");
            }
            *binary = true;
        }
        rb_str_cat(undumped, (char *)buf, 1);
        s += hexlen;
        break;
      default:
        rb_str_cat(undumped, s-1, 2);
        s++;
    }

    *ss = s;
}

static VALUE rb_str_is_ascii_only_p(VALUE str);

/*
 *  call-seq:
 *    undump -> new_string
 *
 *  Inverse of String#dump; returns a copy of +self+ with changes of the kinds made by String#dump "undone."
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
str_undump(VALUE str)
{
    const char *s = RSTRING_PTR(str);
    const char *s_end = RSTRING_END(str);
    rb_encoding *enc = rb_enc_get(str);
    VALUE undumped = rb_enc_str_new(s, 0L, enc);
    bool utf8 = false;
    bool binary = false;
    int w;

    rb_must_asciicompat(str);
    if (rb_str_is_ascii_only_p(str) == Qfalse) {
        rb_raise(rb_eRuntimeError, "non-ASCII character detected");
    }
    if (!str_null_check(str, &w)) {
        rb_raise(rb_eRuntimeError, "string contains null byte");
    }
    if (RSTRING_LEN(str) < 2) goto invalid_format;
    if (*s != '"') goto invalid_format;

    /* strip '"' at the start */
    s++;

    for (;;) {
        if (s >= s_end) {
            rb_raise(rb_eRuntimeError, "unterminated dumped string");
        }

        if (*s == '"') {
            /* epilogue */
            s++;
            if (s == s_end) {
                /* ascii compatible dumped string */
                break;
            }
            else {
                static const char force_encoding_suffix[] = ".force_encoding(\""; /* "\")" */
                static const char dup_suffix[] = ".dup";
                const char *encname;
                int encidx;
                ptrdiff_t size;

                /* check separately for strings dumped by older versions */
                size = sizeof(dup_suffix) - 1;
                if (s_end - s > size && memcmp(s, dup_suffix, size) == 0) s += size;

                size = sizeof(force_encoding_suffix) - 1;
                if (s_end - s <= size) goto invalid_format;
                if (memcmp(s, force_encoding_suffix, size) != 0) goto invalid_format;
                s += size;

                if (utf8) {
                    rb_raise(rb_eRuntimeError, "dumped string contained Unicode escape but used force_encoding");
                }

                encname = s;
                s = memchr(s, '"', s_end-s);
                if (!s) goto invalid_format;
                size = s - encname;
                if (s_end - s != 2) goto invalid_format;
                if (s[0] != '"' || s[1] != ')') goto invalid_format;

                encidx = rb_enc_find_index2(encname, (rb_len_t)size);
                if (encidx < 0) {
                    rb_raise(rb_eRuntimeError, "dumped string has unknown encoding name");
                }
                rb_enc_associate_index(undumped, encidx);
            }
            break;
        }

        if (*s == '\\') {
            s++;
            if (s >= s_end) {
                rb_raise(rb_eRuntimeError, "invalid escape");
            }
            undump_after_backslash(undumped, &s, s_end, &enc, &utf8, &binary);
        }
        else {
            rb_str_cat(undumped, s++, 1);
        }
    }

    RB_GC_GUARD(str);

    return undumped;
invalid_format:
    rb_raise(rb_eRuntimeError, "invalid dumped string; not wrapped with '\"' nor '\"...\".force_encoding(\"...\")' form");
}

static void
rb_str_check_dummy_enc(rb_encoding *enc)
{
    if (rb_enc_dummy_p(enc)) {
        rb_raise(rb_eEncCompatError, "incompatible encoding with this operation: %s",
                 rb_enc_name(enc));
    }
}

static rb_encoding *
str_true_enc(VALUE str)
{
    rb_encoding *enc = STR_ENC_GET(str);
    rb_str_check_dummy_enc(enc);
    return enc;
}

/* The operation of a case mapping. */
enum str_case_operation {
    STR_CASE_UPCASE,
    STR_CASE_DOWNCASE,
    STR_CASE_CAPITALIZE,
    STR_CASE_SWAPCASE,
    STR_CASE_FOLD /* foldcase, downcase(:fold) */
};

/* The tailoring of a case mapping. */
enum str_case_tailoring {
    STR_CASE_TAILORING_NONE,
    STR_CASE_TAILORING_ASCII,     /* :ascii */
    STR_CASE_TAILORING_TURKIC,    /* :turkic */
    STR_CASE_TAILORING_LITHUANIAN /* :lithuanian */
};

#ifdef USE_NARAKU
/* Whether unicode_consistent changes the results in `enc`: false in the Unicode encodings. */
static inline bool
str_enc_unicode_consistent_matters_p(rb_encoding *enc)
{
    const nk_encoding_t *nk = enc->naraku_encoding;
    return nk && nk->compat_charset != nk->consistent_charset;
}
#endif

/* Whether the magic comment regexp_feature_set of the file of the caller turns on unicode_consistent, looked up only when it matters in `enc`. */
static bool
str_caller_unicode_consistent_p(rb_encoding *enc)
{
#ifdef USE_NARAKU
    return str_enc_unicode_consistent_matters_p(enc) &&
           (rb_caller_regexp_feature_set() & RB_REG_FEATURE_UNICODE_CONSISTENT) != 0;
#else
    return false;
#endif
}

/* The options of String#upcase, #downcase, #capitalize and #swapcase. */
struct str_case_options {
    enum str_case_operation operation;
    enum str_case_tailoring tailoring;
    bool unicode_consistent; /* :unicode_consistent, which Onigmo ignores */
};

/* Writes to `out` rather than returns, as GCC builds a returned struct with narrow stores and loads it whole, which fails the store forwarding. */
NOINLINE(static void check_case_options_given(int argc, VALUE *argv, enum str_case_operation operation, struct str_case_options *out));
static void
check_case_options_given(int argc, VALUE *argv, enum str_case_operation operation, struct str_case_options *out)
{
    struct str_case_options opts = {operation, STR_CASE_TAILORING_NONE, false};

    for (int i = 0; i < argc; i++) {
        VALUE option = argv[i];
        if (option==sym_ascii)
            opts.tailoring = STR_CASE_TAILORING_ASCII;
        else if (option==sym_turkic)
            opts.tailoring = STR_CASE_TAILORING_TURKIC;
        else if (option==sym_lithuanian)
            opts.tailoring = STR_CASE_TAILORING_LITHUANIAN;
        else if (option==sym_fold) {
            if (operation != STR_CASE_DOWNCASE)
                rb_raise(rb_eArgError, "option :fold only allowed for downcasing");
            opts.operation = STR_CASE_FOLD;
        }
        else if (option==sym_unicode_consistent)
            opts.unicode_consistent = true;
        else
            rb_raise(rb_eArgError, "invalid option");
    }
    /* The category, off by default, is tested first because rb_warn_deprecated looks up $VERBOSE of the Ractor before it. */
    if (operation == STR_CASE_DOWNCASE && opts.operation == STR_CASE_FOLD &&
        rb_warning_category_enabled_p(RB_WARN_CATEGORY_DEPRECATED))
        rb_warn_deprecated("downcase(:fold)", "foldcase");
    *out = opts;
}

static inline struct str_case_options
check_case_options(int argc, VALUE *argv, enum str_case_operation operation)
{
    struct str_case_options opts = {operation, STR_CASE_TAILORING_NONE, false};
    if (argc > 0) check_case_options_given(argc, argv, operation, &opts);
    return opts;
}

#ifndef USE_NARAKU
/* The flags of the case mapping of Onigmo for `opts`. */
static OnigCaseFoldType
case_options_onig_flags(const struct str_case_options *opts)
{
    static const OnigCaseFoldType operations[] = {
        [STR_CASE_UPCASE] = ONIGENC_CASE_UPCASE,
        [STR_CASE_DOWNCASE] = ONIGENC_CASE_DOWNCASE,
        [STR_CASE_CAPITALIZE] = ONIGENC_CASE_UPCASE | ONIGENC_CASE_TITLECASE,
        [STR_CASE_SWAPCASE] = ONIGENC_CASE_UPCASE | ONIGENC_CASE_DOWNCASE,
        [STR_CASE_FOLD] = ONIGENC_CASE_FOLD,
    };
    static const OnigCaseFoldType tailorings[] = {
        [STR_CASE_TAILORING_NONE] = 0,
        [STR_CASE_TAILORING_ASCII] = ONIGENC_CASE_ASCII_ONLY,
        [STR_CASE_TAILORING_TURKIC] = ONIGENC_CASE_FOLD_TURKISH_AZERI,
        [STR_CASE_TAILORING_LITHUANIAN] = ONIGENC_CASE_FOLD_LITHUANIAN,
    };
    return operations[opts->operation] | tailorings[opts->tailoring];
}
#endif

static inline bool
case_option_single_p(const struct str_case_options *opts, rb_encoding *enc, VALUE str)
{
    if (opts->tailoring == STR_CASE_TAILORING_ASCII && (enc==rb_utf8_encoding() || rb_enc_mbmaxlen(enc) == 1))
        return true;
    return opts->tailoring != STR_CASE_TAILORING_TURKIC &&
           (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT || rb_is_ascii8bit_enc(enc));
}

/* 16 should be long enough to absorb any kind of single character length increase */
#define CASE_MAPPING_ADDITIONAL_LENGTH 20
#ifndef CASEMAP_DEBUG
# define CASEMAP_DEBUG 0
#endif

#ifdef USE_NARAKU
/*
 * Maps the case of `source` into a new string. Sets `*modified` (unless NULL)
 * whether some character was changed.
 */
static VALUE
rb_str_casemap(VALUE source, const struct str_case_options *opts, bool *modified, rb_encoding *enc)
{
    static const nk_case_map_op_t operations[] = {
        [STR_CASE_UPCASE] = NK_CASE_MAP_UPCASE,
        [STR_CASE_DOWNCASE] = NK_CASE_MAP_DOWNCASE,
        [STR_CASE_CAPITALIZE] = NK_CASE_MAP_CAPITALIZE,
        [STR_CASE_SWAPCASE] = NK_CASE_MAP_SWAPCASE,
        [STR_CASE_FOLD] = NK_CASE_MAP_FOLD,
    };
    static const nk_case_map_locale_t locales[] = {
        [STR_CASE_TAILORING_NONE] = NK_CASE_MAP_LOCALE_NONE,
        [STR_CASE_TAILORING_ASCII] = NK_CASE_MAP_LOCALE_ASCII,
        [STR_CASE_TAILORING_TURKIC] = NK_CASE_MAP_LOCALE_TURKIC,
        [STR_CASE_TAILORING_LITHUANIAN] = NK_CASE_MAP_LOCALE_LITHUANIAN,
    };
    const nk_encoding_t *nk = enc->naraku_encoding;
    nk_case_map_op_t op = operations[opts->operation];
    nk_case_map_locale_t locale = locales[opts->tailoring];
    nk_charset_mode_t mode = opts->unicode_consistent || str_caller_unicode_consistent_p(enc) ? NK_CHARSET_CONSISTENT : NK_CHARSET_COMPAT;
    nk_case_map_state_t state = NK_CASE_MAP_STATE_INIT;
    size_t length = (size_t)RSTRING_LEN(source), read = 0, written = 0, capa, buffer_count = 1;
    bool changed = false;
    VALUE target;

    if (modified) *modified = false;
    if (length == 0) return str_duplicate(rb_cString, source);
    if (length > INT_MAX - CASE_MAPPING_ADDITIONAL_LENGTH)
        rb_raise(rb_eArgError, "string size too big");

    target = str_enc_new(rb_cString, 0, length + CASE_MAPPING_ADDITIONAL_LENGTH, enc);
    for (;;) {
        /* The pointers are taken again after an expansion, which may run GC. */
        nk_case_map_t r = nk_encoding_case_map(nk, mode, op, locale, &state,
                                               (const uint8_t *)RSTRING_PTR(source) + read, length - read,
                                               (uint8_t *)RSTRING_PTR(target) + written,
                                               (size_t)rb_str_capacity(target) - written);
        read += r.read;
        written += r.written;
        changed |= r.modified;
        if (r.error != NK_SUCCESS) rb_raise(rb_eArgError, "input string invalid");
        if (read == length) break;
        /* Expand by the rest times the number of the buffers, to converge quickly (as below). */
        rb_str_set_len(target, (rb_len_t)written);
        if (length - read > (size_t)(INT_MAX - CASE_MAPPING_ADDITIONAL_LENGTH) / ++buffer_count)
            capa = INT_MAX;
        else
            capa = (length - read) * buffer_count + CASE_MAPPING_ADDITIONAL_LENGTH;
        rb_str_modify_expand(target, (rb_len_t)capa);
    }
    rb_str_set_len(target, (rb_len_t)written);
    if (modified) *modified = changed;
    return target;
}

/*
 * Maps the case of the ASCII characters of `source` into `target` of the same
 * length (or `source` itself), and returns whether some character was changed.
 */
static bool
rb_str_ascii_casemap(VALUE source, VALUE target, const struct str_case_options *opts, rb_encoding *enc)
{
    bool modified;
    VALUE mapped = rb_str_casemap(source, opts, &modified, enc);

    RUBY_ASSERT(RSTRING_LEN(mapped) == RSTRING_LEN(target));
    memcpy(RSTRING_PTR(target), RSTRING_PTR(mapped), RSTRING_LEN(mapped));
    rb_enc_associate_index(target, ENCODING_GET(source));
    return modified;
}
#else
struct mapping_buffer;
typedef struct mapping_buffer {
    size_t capa;
    size_t used;
    struct mapping_buffer *next;
    OnigUChar space[FLEX_ARY_LEN];
} mapping_buffer;

static void
mapping_buffer_free(void *p)
{
    mapping_buffer *previous_buffer;
    mapping_buffer *current_buffer = p;
    while (current_buffer) {
        previous_buffer = current_buffer;
        current_buffer  = current_buffer->next;
        ruby_xfree_sized(previous_buffer, offsetof(mapping_buffer, space) + previous_buffer->capa);
    }
}

static const rb_data_type_t mapping_buffer_type = {
    "mapping_buffer",
    {0, mapping_buffer_free,},
    0, 0, RUBY_TYPED_THREAD_SAFE_FREE | RUBY_TYPED_WB_PROTECTED
};

/*
 * Maps the case of `source` into a new string. Sets `*modified` (unless NULL)
 * whether some character was changed.
 */
static VALUE
rb_str_casemap(VALUE source, const struct str_case_options *opts, bool *modified, rb_encoding *enc)
{
    VALUE target;
    OnigCaseFoldType flags = case_options_onig_flags(opts);

    const OnigUChar *source_current, *source_end;
    rb_len_t target_length = 0;
    VALUE buffer_anchor;
    mapping_buffer *current_buffer = 0;
    mapping_buffer **pre_buffer;
    size_t buffer_count = 0;
    int buffer_length_or_invalid;

    if (modified) *modified = false;
    if (RSTRING_LEN(source) == 0) return str_duplicate(rb_cString, source);
    if (RSTRING_LEN(source) > INT_MAX - CASE_MAPPING_ADDITIONAL_LENGTH)
        rb_raise(rb_eArgError, "string size too big");

    source_current = (OnigUChar*)RSTRING_PTR(source);
    source_end = (OnigUChar*)RSTRING_END(source);

    buffer_anchor = TypedData_Wrap_Struct(0, &mapping_buffer_type, 0);
    pre_buffer = (mapping_buffer **)&DATA_PTR(buffer_anchor);
    while (source_current < source_end) {
        /* increase multiplier using buffer count to converge quickly */
        size_t capa = (size_t)(source_end-source_current);
        if (capa > (INT_MAX - CASE_MAPPING_ADDITIONAL_LENGTH) / ++buffer_count)
            capa = INT_MAX;
        else
            capa = capa * buffer_count + CASE_MAPPING_ADDITIONAL_LENGTH;
        if (CASEMAP_DEBUG) {
            fprintf(stderr, "Buffer allocation, capa is %"PRIuSIZE"\n", capa); /* for tuning */
        }
        current_buffer = xmalloc(offsetof(mapping_buffer, space) + capa);
        *pre_buffer = current_buffer;
        pre_buffer = &current_buffer->next;
        current_buffer->next = NULL;
        current_buffer->capa = capa;
        buffer_length_or_invalid = enc->case_map(&flags,
                                   &source_current, source_end,
                                   current_buffer->space,
                                   current_buffer->space+current_buffer->capa,
                                   enc);
        if (buffer_length_or_invalid < 0 || buffer_length_or_invalid > RB_LEN_MAX - target_length) {
            current_buffer = DATA_PTR(buffer_anchor);
            DATA_PTR(buffer_anchor) = 0;
            mapping_buffer_free(current_buffer);
            if (buffer_length_or_invalid < 0)
                rb_raise(rb_eArgError, "input string invalid");
            rb_raise(rb_eArgError, "string size too big");
        }
        target_length  += current_buffer->used = buffer_length_or_invalid;
    }
    if (CASEMAP_DEBUG) {
        fprintf(stderr, "Buffer count is %"PRIuSIZE"\n", buffer_count); /* for tuning */
    }

    if (buffer_count==1) {
        target = str_enc_new(rb_cString, (const char*)current_buffer->space, target_length, enc);
    }
    else {
        char *target_current;

        target = str_enc_new(rb_cString, 0, target_length, enc);
        target_current = RSTRING_PTR(target);
        current_buffer = DATA_PTR(buffer_anchor);
        while (current_buffer) {
            memcpy(target_current, current_buffer->space, current_buffer->used);
            target_current += current_buffer->used;
            current_buffer  = current_buffer->next;
        }
    }
    current_buffer = DATA_PTR(buffer_anchor);
    DATA_PTR(buffer_anchor) = 0;
    mapping_buffer_free(current_buffer);

    RB_GC_GUARD(buffer_anchor);

    /*ENC_CODERANGE_SET(mapped, cr);*/

    if (modified) *modified = (flags & ONIGENC_CASE_MODIFIED) != 0;
    return target;
}

/*
 * Maps the case of the ASCII characters of `source` into `target` of the same
 * length (or `source` itself), and returns whether some character was changed.
 */
static bool
rb_str_ascii_casemap(VALUE source, VALUE target, const struct str_case_options *opts, rb_encoding *enc)
{
    const OnigUChar *source_current, *source_end;
    OnigUChar *target_current, *target_end;
    rb_len_t old_length = RSTRING_LEN(source);
    int length_or_invalid;
    OnigCaseFoldType flags = case_options_onig_flags(opts);

    if (old_length == 0) return false;

    source_current = (OnigUChar*)RSTRING_PTR(source);
    source_end = (OnigUChar*)RSTRING_END(source);
    if (source == target) {
        target_current = (OnigUChar*)source_current;
        target_end = (OnigUChar*)source_end;
    }
    else {
        target_current = (OnigUChar*)RSTRING_PTR(target);
        target_end = (OnigUChar*)RSTRING_END(target);
    }

    length_or_invalid = onigenc_ascii_only_case_map(&flags,
                               &source_current, source_end,
                               target_current, target_end, enc);
    /* length_or_invalid cannot tell an overflowed length from an invalid
       character, so check whether the whole source has been consumed */
    if (source_current < source_end)
        rb_raise(rb_eArgError, "input string invalid");
    if (CASEMAP_DEBUG && length_or_invalid != old_length) {
        fprintf(stderr, "problem with rb_str_ascii_casemap"
                "; old_length=%"PRIdLEN", new_length=%d\n", old_length, length_or_invalid);
        rb_raise(rb_eArgError, "internal problem with rb_str_ascii_casemap"
                 "; old_length=%"PRIdLEN", new_length=%d\n", old_length, length_or_invalid);
    }

    rb_enc_associate_index(target, ENCODING_GET(source));

    return (flags & ONIGENC_CASE_MODIFIED) != 0;
}
#endif

static bool
upcase_single(VALUE str)
{
    char *s = RSTRING_PTR(str), *send = RSTRING_END(str);
    bool modified = false;

    while (s < send) {
        unsigned int c = *(unsigned char*)s;

        if ('a' <= c && c <= 'z') {
            *s = 'A' + (c - 'a');
            modified = true;
        }
        s++;
    }
    return modified;
}

/*
 *  call-seq:
 *    upcase!(mapping) -> self or nil
 *
 *  Like String#upcase, except that:
 *
 *  - Changes character casings in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: See {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_upcase_bang(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_UPCASE);
    bool modified;

    str_modify_keep_cr(str);
    enc = str_true_enc(str);
    if (case_option_single_p(&opts, enc, str))
        modified = upcase_single(str);
    else if (opts.tailoring == STR_CASE_TAILORING_ASCII)
        modified = rb_str_ascii_casemap(str, str, &opts, enc);
    else
        str_shared_replace(str, rb_str_casemap(str, &opts, &modified, enc));

    if (modified) return str;
    return Qnil;
}


/*
 *  call-seq:
 *    upcase(mapping) -> new_string
 *
 *  Returns a new string containing the upcased characters in +self+:
 *
 *    'hello'.upcase        # => "HELLO"
 *    'straße'.upcase       # => "STRASSE"
 *    'привет'.upcase       # => "ПРИВЕТ"
 *    'RubyGems.org'.upcase # => "RUBYGEMS.ORG"
 *
 *  The sizes of +self+ and the upcased result may differ:
 *
 *     s = 'Straße'
 *     s.size        # => 6
 *     s.upcase      # => "STRASSE"
 *     s.upcase.size # => 7
 *
 *  Some characters (and some character sets) do not have upcase and downcase versions;
 *  see {Case Mapping}[rdoc-ref:case_mapping.rdoc]:
 *
 *     s = '1, 2, 3, ...'
 *     s.upcase == s # => true
 *     s = 'こんにちは'
 *     s.upcase == s # => true
 *
 *  The casing is affected by the given +mapping+,
 *  which may be +:ascii+, +:fold+, or +:turkic+;
 *  see {Case Mappings}[rdoc-ref:case_mapping.rdoc@Case+Mappings].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_upcase(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_UPCASE);
    VALUE ret;

    enc = str_true_enc(str);
    if (case_option_single_p(&opts, enc, str)) {
        ret = rb_str_new(RSTRING_PTR(str), RSTRING_LEN(str));
        str_enc_copy_direct(ret, str);
        upcase_single(ret);
    }
    else if (opts.tailoring == STR_CASE_TAILORING_ASCII) {
        ret = rb_str_new(0, RSTRING_LEN(str));
        rb_str_ascii_casemap(str, ret, &opts, enc);
    }
    else {
        ret = rb_str_casemap(str, &opts, NULL, enc);
    }

    return ret;
}

static bool
downcase_single(VALUE str)
{
    char *s = RSTRING_PTR(str), *send = RSTRING_END(str);
    bool modified = false;

    while (s < send) {
        unsigned int c = *(unsigned char*)s;

        if ('A' <= c && c <= 'Z') {
            *s = 'a' + (c - 'A');
            modified = true;
        }
        s++;
    }

    return modified;
}

/* `operation` is STR_CASE_DOWNCASE for String#downcase! or STR_CASE_FOLD for String#foldcase!. */
static VALUE
str_downcase_bang(int argc, VALUE *argv, VALUE str, enum str_case_operation operation)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, operation);
    bool modified;

    str_modify_keep_cr(str);
    enc = str_true_enc(str);
    if (case_option_single_p(&opts, enc, str))
        modified = downcase_single(str);
    else if (opts.tailoring == STR_CASE_TAILORING_ASCII)
        modified = rb_str_ascii_casemap(str, str, &opts, enc);
    else
        str_shared_replace(str, rb_str_casemap(str, &opts, &modified, enc));

    if (modified) return str;
    return Qnil;
}

/* String#downcase or String#foldcase by `opts->operation`. */
ALWAYS_INLINE(static VALUE str_downcase_with_options(VALUE str, const struct str_case_options *opts));
static VALUE
str_downcase_with_options(VALUE str, const struct str_case_options *opts)
{
    rb_encoding *enc;
    VALUE ret;

    enc = str_true_enc(str);
    if (case_option_single_p(opts, enc, str)) {
        ret = rb_str_new(RSTRING_PTR(str), RSTRING_LEN(str));
        str_enc_copy_direct(ret, str);
        downcase_single(ret);
    }
    else if (opts->tailoring == STR_CASE_TAILORING_ASCII) {
        ret = rb_str_new(0, RSTRING_LEN(str));
        rb_str_ascii_casemap(str, ret, opts, enc);
    }
    else {
        ret = rb_str_casemap(str, opts, NULL, enc);
    }

    return ret;
}

/* `operation` is STR_CASE_DOWNCASE for String#downcase or STR_CASE_FOLD for String#foldcase. */
static VALUE
str_downcase(int argc, VALUE *argv, VALUE str, enum str_case_operation operation)
{
    struct str_case_options opts = check_case_options(argc, argv, operation);
    return str_downcase_with_options(str, &opts);
}

/*
 *  call-seq:
 *    downcase!(mapping) -> self or nil
 *
 *  Like String#downcase, except that:
 *
 *  - Changes character casings in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: See {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_downcase_bang(int argc, VALUE *argv, VALUE str)
{
    return str_downcase_bang(argc, argv, str, STR_CASE_DOWNCASE);
}


/*
 *  call-seq:
 *    downcase(mapping) -> new_string
 *
 *  Returns a new string containing the downcased characters in +self+:
 *
 *    'HELLO'.downcase        # => "hello"
 *    'STRAẞE'.downcase       # => "straße"
 *    'ПРИВЕТ'.downcase       # => "привет"
 *    'RubyGems.org'.downcase # => "rubygems.org"
 *
 *  Some characters (and some character sets) do not have upcase and downcase versions;
 *  see {Case Mapping}[rdoc-ref:case_mapping.rdoc]:
 *
 *    s = '1, 2, 3, ...'
 *    s.downcase == s # => true
 *    s = 'こんにちは'
 *    s.downcase == s # => true
 *
 *  The casing is affected by the given +mapping+,
 *  which may be +:ascii+, +:fold+ (deprecated; use String#foldcase), or +:turkic+;
 *  see {Case Mappings}[rdoc-ref:case_mapping.rdoc@Case+Mappings].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_downcase(int argc, VALUE *argv, VALUE str)
{
    return str_downcase(argc, argv, str, STR_CASE_DOWNCASE);
}

/*
 *  call-seq:
 *    foldcase!(mapping) -> self or nil
 *
 *  Like String#foldcase, except that:
 *
 *  - Changes character casings in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: See {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_foldcase_bang(int argc, VALUE *argv, VALUE str)
{
    return str_downcase_bang(argc, argv, str, STR_CASE_FOLD);
}

/*
 *  call-seq:
 *    foldcase(mapping) -> new_string
 *
 *  Returns a new string containing the case-folded characters in +self+,
 *  for comparing strings without regard to case:
 *
 *    'HELLO'.foldcase  # => "hello"
 *    'Straße'.foldcase # => "strasse"
 *    'ꭰ'.foldcase      # => "Ꭰ"       # Cherokee folds to uppercase.
 *
 *  The case folding is affected by the given +mapping+,
 *  which may be +:ascii+, +:turkic+, +:lithuanian+, or +:unicode_consistent+;
 *  see {Case Mappings}[rdoc-ref:case_mapping.rdoc@Case+Mappings].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_foldcase(int argc, VALUE *argv, VALUE str)
{
    return str_downcase(argc, argv, str, STR_CASE_FOLD);
}

/* String#casecmp? with the options `optv[0..optc)` of foldcase; nil for `str2` nil. */
static VALUE
str_casecmp_p(VALUE str1, VALUE str2, int optc, VALUE *optv)
{
    struct str_case_options opts = check_case_options(optc, optv, STR_CASE_FOLD);

    if (NIL_P(str2) || !rb_enc_compatible(str1, str2)) {
        return Qnil;
    }

    /* The Turkic case folding changes I to a letter that is not ASCII. */
    if (opts.tailoring != STR_CASE_TAILORING_TURKIC && is_ascii_string(str1) && is_ascii_string(str2)) {
        if (RSTRING_LEN(str1) != RSTRING_LEN(str2)) return Qfalse;
        const char *p1 = RSTRING_PTR(str1), *p1end = RSTRING_END(str1);
        const char *p2 = RSTRING_PTR(str2);
        while (p1 < p1end) {
            if (*p1 != *p2 && TOLOWER((unsigned char)*p1) != TOLOWER((unsigned char)*p2)) {
                return Qfalse;
            }
            p1++;
            p2++;
        }
        return Qtrue;
    }

    return rb_str_eql(str_downcase_with_options(str1, &opts), str_downcase_with_options(str2, &opts));
}

static bool
capitalize_single(VALUE str)
{
    char *s = RSTRING_PTR(str), *send = RSTRING_END(str);
    bool modified = false;

    if (s < send) {
        unsigned int c = (unsigned char)*s;

        if ('a' <= c && c <= 'z') {
            *s = 'A' + (c - 'a');
            modified = true;
        }
        s++;
    }
    while (s < send) {
        unsigned int c = (unsigned char)*s;

        if ('A' <= c && c <= 'Z') {
            *s = 'a' + (c - 'A');
            modified = true;
        }
        s++;
    }

    return modified;
}

/*
 *  call-seq:
 *    capitalize!(mapping) -> self or nil
 *
 *  Like String#capitalize, except that:
 *
 *  - Changes character casings in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: See {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_capitalize_bang(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_CAPITALIZE);
    bool modified;

    str_modify_keep_cr(str);
    enc = str_true_enc(str);
    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) return Qnil;
    if (case_option_single_p(&opts, enc, str))
        modified = capitalize_single(str);
    else if (opts.tailoring == STR_CASE_TAILORING_ASCII)
        modified = rb_str_ascii_casemap(str, str, &opts, enc);
    else
        str_shared_replace(str, rb_str_casemap(str, &opts, &modified, enc));

    if (modified) return str;
    return Qnil;
}


/*
 *  call-seq:
 *    capitalize(mapping) -> new_string
 *
 *  Returns a string containing the characters in +self+,
 *  each with possibly changed case:
 *
 *  - The first character made uppercase.
 *  - All other characters are made lowercase.
 *
 *  Examples:
 *
 *    'hello'.capitalize  # => "Hello"
 *    'HELLO'.capitalize  # => "Hello"
 *    'straße'.capitalize # => "Straße"  # Lowercase 'ß' not changed.
 *    'STRAẞE'.capitalize # => "Straße"  # Uppercase 'ẞ' downcased to 'ß'.
 *
 *  Some characters (and some character sets) do not have upcase and downcase versions;
 *  see {Case Mapping}[rdoc-ref:case_mapping.rdoc]:
 *
 *    s = '1, 2, 3, ...'
 *    s.capitalize == s # => true
 *    s = 'こんにちは'
 *    s.capitalize == s # => true
 *
 *  The casing is affected by the given +mapping+,
 *  which may be +:ascii+, +:fold+, or +:turkic+;
 *  see {Case Mappings}[rdoc-ref:case_mapping.rdoc@Case+Mappings].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_capitalize(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_CAPITALIZE);
    VALUE ret;

    enc = str_true_enc(str);
    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) return str;
    if (case_option_single_p(&opts, enc, str)) {
        ret = rb_str_new(RSTRING_PTR(str), RSTRING_LEN(str));
        str_enc_copy_direct(ret, str);
        capitalize_single(ret);
    }
    else if (opts.tailoring == STR_CASE_TAILORING_ASCII) {
        ret = rb_str_new(0, RSTRING_LEN(str));
        rb_str_ascii_casemap(str, ret, &opts, enc);
    }
    else {
        ret = rb_str_casemap(str, &opts, NULL, enc);
    }
    return ret;
}


/*
 *  call-seq:
 *    swapcase!(mapping) -> self or nil
 *
 *  Like String#swapcase, except that:
 *
 *  - Changes are made to +self+, not to copy of +self+.
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_swapcase_bang(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_SWAPCASE);
    bool modified;

    str_modify_keep_cr(str);
    enc = str_true_enc(str);
    if (opts.tailoring == STR_CASE_TAILORING_ASCII)
        modified = rb_str_ascii_casemap(str, str, &opts, enc);
    else
        str_shared_replace(str, rb_str_casemap(str, &opts, &modified, enc));

    if (modified) return str;
    return Qnil;
}


/*
 *  call-seq:
 *    swapcase(mapping) -> new_string
 *
 *  Returns a string containing the characters in +self+, with cases reversed:
 *
 *  - Each uppercase character is downcased.
 *  - Each lowercase character is upcased.
 *
 *  Examples:
 *
 *    'Hello'.swapcase        # => "hELLO"
 *    'Straße'.swapcase       # => "sTRASSE"
 *    'RubyGems.org'.swapcase # => "rUBYgEMS.ORG"
 *
 *  The sizes of +self+ and the upcased result may differ:
 *
 *    s = 'Straße'
 *    s.size          # => 6
 *    s.swapcase      # => "sTRASSE"
 *    s.swapcase.size # => 7
 *
 *  Some characters (and some character sets) do not have upcase and downcase versions;
 *  see {Case Mapping}[rdoc-ref:case_mapping.rdoc]:
 *
 *    s = '1, 2, 3, ...'
 *    s.swapcase == s # => true
 *    s = 'こんにちは'
 *    s.swapcase == s # => true
 *
 *  The casing is affected by the given +mapping+,
 *  which may be +:ascii+, +:fold+, or +:turkic+;
 *  see {Case Mappings}[rdoc-ref:case_mapping.rdoc@Case+Mappings].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_swapcase(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    struct str_case_options opts = check_case_options(argc, argv, STR_CASE_SWAPCASE);
    VALUE ret;

    enc = str_true_enc(str);
    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) return str_duplicate(rb_cString, str);
    if (opts.tailoring == STR_CASE_TAILORING_ASCII) {
        ret = rb_str_new(0, RSTRING_LEN(str));
        rb_str_ascii_casemap(str, ret, &opts, enc);
    }
    else {
        ret = rb_str_casemap(str, &opts, NULL, enc);
    }
    return ret;
}

typedef unsigned char *USTR;

struct tr {
    int gen;
    unsigned int now, max;
    const char *p, *pend;
};

static unsigned int
trnext(struct tr *t, rb_encoding *enc)
{
    int n;

    for (;;) {
      nextpart:
        if (!t->gen) {
            if (t->p == t->pend) return -1;
            if (rb_enc_ascget(t->p, t->pend, &n, enc) == '\\' && t->p + n < t->pend) {
                t->p += n;
            }
            t->now = rb_enc_codepoint_len(t->p, t->pend, &n, enc);
            t->p += n;
            if (rb_enc_ascget(t->p, t->pend, &n, enc) == '-' && t->p + n < t->pend) {
                t->p += n;
                if (t->p < t->pend) {
                    unsigned int c = rb_enc_codepoint_len(t->p, t->pend, &n, enc);
                    t->p += n;
                    if (t->now > c) {
                        if (t->now < 0x80 && c < 0x80) {
                            rb_raise(rb_eArgError,
                                     "invalid range \"%c-%c\" in string transliteration",
                                     t->now, c);
                        }
                        else {
                            rb_raise(rb_eArgError, "invalid range in string transliteration");
                        }
                        continue; /* not reached */
                    }
                    else if (t->now < c) {
                        t->gen = 1;
                        t->max = c;
                    }
                }
            }
            return t->now;
        }
        else {
#ifdef USE_NARAKU
            while (rb_enc_code_to_mbclen(++t->now, enc) <= 0) {
#else
            while (ONIGENC_CODE_TO_MBCLEN(enc, ++t->now) <= 0) {
#endif
                if (t->now == t->max) {
                    t->gen = 0;
                    goto nextpart;
                }
            }
            if (t->now < t->max) {
                return t->now;
            }
            else {
                t->gen = 0;
                return t->max;
            }
        }
    }
}

static VALUE rb_str_delete_bang(int,VALUE*,VALUE);

static VALUE
tr_trans(VALUE str, VALUE src, VALUE repl, int sflag)
{
    const unsigned int errc = -1;
    unsigned int trans[256];
    rb_encoding *enc, *e1, *e2;
    struct tr trsrc, trrepl;
    int cflag = 0;
    unsigned int c, c0, last = 0;
    int modify = 0, i, l;
    unsigned char *s, *send;
    VALUE hash = 0;
    int singlebyte;
    int termlen;
    int cr;

#define CHECK_IF_ASCII(c) \
    (void)((cr == ENC_CODERANGE_7BIT && !rb_isascii(c)) ? \
           (cr = ENC_CODERANGE_VALID) : 0)

    StringValue(src);
    StringValue(repl);
    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) return Qnil;
    if (RSTRING_LEN(repl) == 0) {
        return rb_str_delete_bang(1, &src, str);
    }

    singlebyte = single_byte_optimizable(str);
    cr = ENC_CODERANGE(str);
    e1 = rb_enc_check(str, src);
    e2 = rb_enc_check(str, repl);
    if (e1 == e2) {
        enc = e1;
    }
    else {
        enc = rb_enc_check(src, repl);
    }
    trsrc.p = RSTRING_PTR(src); trsrc.pend = trsrc.p + RSTRING_LEN(src);
    if (RSTRING_LEN(src) > 1 &&
        rb_enc_ascget(trsrc.p, trsrc.pend, &l, enc) == '^' &&
        trsrc.p + l < trsrc.pend) {
        cflag = 1;
        trsrc.p += l;
    }
    trrepl.p = RSTRING_PTR(repl);
    trrepl.pend = trrepl.p + RSTRING_LEN(repl);
    trsrc.gen = trrepl.gen = 0;
    trsrc.now = trrepl.now = 0;
    trsrc.max = trrepl.max = 0;

    if (cflag) {
        for (i=0; i<256; i++) {
            trans[i] = 1;
        }
        while ((c = trnext(&trsrc, enc)) != errc) {
            if (c < 256) {
                trans[c] = errc;
            }
            else {
                if (!hash) hash = rb_hash_new();
                rb_hash_aset(hash, UINT2NUM(c), Qtrue);
            }
        }
        while ((c = trnext(&trrepl, enc)) != errc)
            /* retrieve last replacer */;
        last = trrepl.now;
        if (rb_enc_codelen(last, enc) != 1) singlebyte = 0;
        for (i=0; i<256; i++) {
            if (trans[i] != errc) {
                trans[i] = last;
            }
        }
    }
    else {
        unsigned int r;

        for (i=0; i<256; i++) {
            trans[i] = errc;
        }
        while ((c = trnext(&trsrc, enc)) != errc) {
            r = trnext(&trrepl, enc);
            if (r == errc) r = trrepl.now;
            if (c < 256) {
                trans[c] = r;
                if (rb_enc_codelen(r, enc) != 1) singlebyte = 0;
            }
            else {
                if (!hash) hash = rb_hash_new();
                rb_hash_aset(hash, UINT2NUM(c), UINT2NUM(r));
            }
        }
    }

    if (cr == ENC_CODERANGE_VALID && rb_enc_asciicompat(e1))
        cr = ENC_CODERANGE_7BIT;
    str_modify_keep_cr(str);
    s = (unsigned char *)RSTRING_PTR(str); send = (unsigned char *)RSTRING_END(str);
    termlen = rb_enc_mbminlen(enc);
    if (sflag) {
        int clen, tlen;
        rb_len_t offset, max = RSTRING_LEN(str);
        unsigned int save = -1;
        unsigned char *buf = (unsigned char *)str_heap_alloc_buffer(max, termlen), *t = buf;

        while (s < send) {
            int may_modify = 0;

            int r = rb_enc_precise_mbclen((char *)s, (char *)send, e1);
            if (!MBCLEN_CHARFOUND_P(r)) {
                str_heap_free_ptr(buf, (size_t)max + termlen);
                rb_raise(rb_eArgError, "invalid byte sequence in %s", rb_enc_name(e1));
            }
            clen = MBCLEN_CHARFOUND_LEN(r);
            c0 = c = rb_enc_mbc_to_codepoint((char *)s, (char *)send, e1);

            tlen = enc == e1 ? clen : rb_enc_codelen(c, enc);

            s += clen;
            if (c < 256) {
                c = trans[c];
            }
            else if (hash) {
                VALUE tmp = rb_hash_lookup(hash, UINT2NUM(c));
                if (NIL_P(tmp)) {
                    if (cflag) c = last;
                    else c = errc;
                }
                else if (cflag) c = errc;
                else c = NUM2INT(tmp);
            }
            else {
                c = errc;
            }
            if (c != (unsigned int)-1) {
                if (save == c) {
                    CHECK_IF_ASCII(c);
                    continue;
                }
                save = c;
                tlen = rb_enc_codelen(c, enc);
                modify = 1;
            }
            else {
                save = -1;
                c = c0;
                if (enc != e1) may_modify = 1;
            }
            if (tlen <= 0) {
                /* c is not a character of enc */
                str_heap_free_ptr(buf, (size_t)max + termlen);
                rb_raise(rb_eArgError, "invalid character in %s", rb_enc_name(enc));
            }
            if ((offset = t - buf) + tlen > max) {
                size_t MAYBE_UNUSED(old) = max + termlen;
                max = offset + tlen + (send - s);
                buf = str_heap_realloc_ptr(buf, (size_t)max + termlen, old);
                t = buf + offset;
            }
            rb_enc_mbcput(c, t, enc);
            if (may_modify && memcmp(s, t, tlen) != 0) {
                modify = 1;
            }
            CHECK_IF_ASCII(c);
            t += tlen;
        }
        if (!STR_EMBED_P(str)) {
            str_heap_free(str);
        }
        TERM_FILL((char *)t, termlen);
        RSTRING(str)->as.heap.ptr = (char *)buf;
        STR_SET_LEN(str, t - buf);
        STR_SET_NOEMBED(str);
        RSTRING(str)->as.heap.aux.capa = max;
    }
    else if (rb_enc_mbmaxlen(enc) == 1 || (singlebyte && !hash)) {
        while (s < send) {
            c = (unsigned char)*s;
            if (trans[c] != errc) {
                if (!cflag) {
                    c = trans[c];
                    *s = c;
                    modify = 1;
                }
                else {
                    *s = c = last;
                    modify = 1;
                }
            }
            CHECK_IF_ASCII(c);
            s++;
        }
    }
    else {
        int clen, tlen;
        rb_len_t offset, max = (rb_len_t)((send - s) * 1.2);
        unsigned char *buf = (unsigned char *)str_heap_alloc_buffer(max, termlen), *t = buf;

        while (s < send) {
            int may_modify = 0;

            int r = rb_enc_precise_mbclen((char *)s, (char *)send, e1);
            if (!MBCLEN_CHARFOUND_P(r)) {
                str_heap_free_ptr(buf, (size_t)max + termlen);
                rb_raise(rb_eArgError, "invalid byte sequence in %s", rb_enc_name(e1));
            }
            clen = MBCLEN_CHARFOUND_LEN(r);
            c0 = c = rb_enc_mbc_to_codepoint((char *)s, (char *)send, e1);

            tlen = enc == e1 ? clen : rb_enc_codelen(c, enc);

            if (c < 256) {
                c = trans[c];
            }
            else if (hash) {
                VALUE tmp = rb_hash_lookup(hash, UINT2NUM(c));
                if (NIL_P(tmp)) {
                    if (cflag) c = last;
                    else c = errc;
                }
                else if (cflag) c = errc;
                else c = NUM2INT(tmp);
            }
            else {
                c = cflag ? last : errc;
            }
            if (c != errc) {
                tlen = rb_enc_codelen(c, enc);
                modify = 1;
            }
            else {
                c = c0;
                if (enc != e1) may_modify = 1;
            }
            if (tlen <= 0) {
                /* c is not a character of enc */
                str_heap_free_ptr(buf, (size_t)max + termlen);
                rb_raise(rb_eArgError, "invalid character in %s", rb_enc_name(enc));
            }
            if ((offset = t - buf) + tlen > max) {
                size_t MAYBE_UNUSED(old) = max + termlen;
                max = offset + tlen + (rb_len_t)((send - s) * 1.2);
                buf = str_heap_realloc_ptr(buf, (size_t)max + termlen, old);
                t = buf + offset;
            }

            rb_enc_mbcput(c, t, enc);
            if (may_modify && memcmp(s, t, tlen) != 0) {
                modify = 1;
            }
            CHECK_IF_ASCII(c);
            s += clen;
            t += tlen;
        }
        if (!STR_EMBED_P(str)) {
            str_heap_free(str);
        }
        TERM_FILL((char *)t, termlen);
        RSTRING(str)->as.heap.ptr = (char *)buf;
        STR_SET_LEN(str, t - buf);
        STR_SET_NOEMBED(str);
        RSTRING(str)->as.heap.aux.capa = max;
    }

    if (modify) {
        if (cr != ENC_CODERANGE_BROKEN)
            ENC_CODERANGE_SET(str, cr);
        rb_enc_associate(str, enc);
        return str;
    }
    return Qnil;
}

struct tr_buffer {
    unsigned char *buf;
    unsigned char *ptr;
    size_t capa;
    size_t initial_capa;
};

static inline void
tr_buffer_init(struct tr_buffer *buffer, size_t initial_capa)
{
    if (initial_capa < 32) {
        initial_capa = 32;
    }
    *buffer = (struct tr_buffer){ .initial_capa = initial_capa };
}

static inline void
tr_buffer_ensure_capa(struct tr_buffer *buffer, size_t extra_capa)
{
    size_t offset = buffer->ptr - buffer->buf;
    size_t required_capa = offset + extra_capa;
    if (UNLIKELY(buffer->capa < required_capa)) {
        size_t new_capa = buffer->capa ? buffer->capa : buffer->initial_capa;
        RUBY_ASSERT(new_capa >= 32); // Lower would cause infinite loop
        while (new_capa < required_capa) {
            new_capa = (size_t)(new_capa * 1.2);
        }
        buffer->buf = str_heap_realloc_ptr(buffer->buf, new_capa, buffer->capa);
        buffer->ptr = buffer->buf + offset;
        buffer->capa = new_capa;
    }
}

static inline void
tr_buffer_append(struct tr_buffer *buffer, const unsigned char *ptr, size_t len)
{
    if (len) {
        tr_buffer_ensure_capa(buffer, len);
        memcpy(buffer->ptr, ptr, len);
        buffer->ptr += len;
    }
}

static inline void
tr_buffer_append_str(struct tr_buffer *buffer, VALUE str)
{
    tr_buffer_append(buffer, (unsigned char *)RSTRING_PTR(str), RSTRING_LEN(str));
}

static inline void
tr_buffer_mbcput(struct tr_buffer *buffer, int codepoint, rb_encoding *enc)
{
    tr_buffer_ensure_capa(buffer, rb_enc_mbmaxlen(enc));
    buffer->ptr += rb_enc_mbcput(codepoint, buffer->ptr, enc);
}

static inline void
tr_buffer_free(struct tr_buffer *buffer)
{
    if (buffer->buf) {
        str_heap_free_ptr(buffer->buf, buffer->capa);
    }
}

struct tr_pair {
    VALUE search;
    VALUE replace;
};

struct tr_trans_pairs_coerce_args {
    struct tr_pair *pairs;
    size_t index;
};

static int
tr_trans_pairs_coerce_i(st_data_t key, st_data_t value, st_data_t _args)
{
    struct tr_trans_pairs_coerce_args *args = (struct tr_trans_pairs_coerce_args *)_args;
    struct tr_pair *pair = &args->pairs[args->index];
    args->index++;

    VALUE search = (VALUE)key;
    VALUE replace = (VALUE)value;
    StringValue(search);
    StringValue(replace);

    pair->search = search;
    pair->replace = replace;
    return ST_CONTINUE;
}

#define TR_TRANS_PAIRS_SIMD_MAX_NEEDLES 16

struct tr_trans_pairs_search {
    const unsigned char *s;
    const unsigned char *send;

#ifdef HAVE_SIMD
    unsigned int needles_count;
#ifdef HAVE_SIMD_NEON
    uint64_t matches_bitmap;
    uint8x16_t needle_masks[TR_TRANS_PAIRS_SIMD_MAX_NEEDLES];
#endif
#ifdef HAVE_SIMD_SSE2
    int matches_bitmap;
    __m128i needle_masks[TR_TRANS_PAIRS_SIMD_MAX_NEEDLES];
#endif
#endif

    VALUE trans_table[256];
};

static inline VALUE
tr_trans_pairs_search_basic(struct tr_trans_pairs_search *search)
{
    while (search->s < search->send) {
        VALUE repl = search->trans_table[*search->s];
        if (UNLIKELY(repl)) {
            return repl;
        }

        search->s++;
    }

    return 0;
}

#ifdef HAVE_SIMD_SSE2
static inline VALUE
tr_trans_pairs_next_match_sse2(struct tr_trans_pairs_search *search)
{
    RUBY_ASSERT(search->matches_bitmap > 0);
    size_t trailing_zeros = (size_t)ntz_int32(search->matches_bitmap);

    RUBY_ASSERT(trailing_zeros < (sizeof(search->matches_bitmap) * CHAR_BIT));
    search->matches_bitmap >>= trailing_zeros;
    search->s += trailing_zeros;

    RUBY_ASSERT(search->s <= search->send);
    return search->trans_table[*search->s];
}

static inline VALUE
tr_trans_pairs_search_sse2(struct tr_trans_pairs_search *search)
{
    const unsigned int needles_count = search->needles_count;
    if (needles_count) {
        RBIMPL_ASSERT_OR_ASSUME(needles_count <= TR_TRANS_PAIRS_SIMD_MAX_NEEDLES);

        if (search->matches_bitmap) {
            return tr_trans_pairs_next_match_sse2(search);
        }

        if ((size_t)(search->send - search->s) >= sizeof(__m128i)) {
            unsigned int i;

            do {
                const __m128i bytes = _mm_loadu_si128((__m128i const *)search->s);

                __m128i matches[TR_TRANS_PAIRS_SIMD_MAX_NEEDLES];
                for (i = 0; i < needles_count; i++) {
                    matches[i] = _mm_cmpeq_epi8(bytes, search->needle_masks[i]);
                }

                for (i = 1; i < needles_count; i++) {
                    matches[0] = _mm_or_si128(matches[0], matches[i]);
                }

                const int bitmap = _mm_movemask_epi8(matches[0]);

                if (bitmap) {
                    search->matches_bitmap = bitmap;
                    return tr_trans_pairs_next_match_sse2(search);
                }
                search->s += sizeof(__m128i);
            } while ((size_t)(search->send - search->s) >= sizeof(__m128i));
        }
    }
    return tr_trans_pairs_search_basic(search);
}

#define tr_trans_pairs_search_impl tr_trans_pairs_search_sse2
#endif

#ifdef HAVE_SIMD_NEON
static inline VALUE
tr_trans_pairs_next_match_neon(struct tr_trans_pairs_search *search)
{
    RUBY_ASSERT(search->matches_bitmap > 0);
    size_t trailing_zeros = (size_t)ntz_int64(search->matches_bitmap);

    // uint64_t >>= 64 would be undefined behaviour
    RUBY_ASSERT(trailing_zeros < (sizeof(search->matches_bitmap) * CHAR_BIT));
    search->matches_bitmap >>= trailing_zeros;
    search->s += trailing_zeros / 4;

    RUBY_ASSERT(search->s <= search->send);
    return search->trans_table[*search->s];
}

static inline VALUE
tr_trans_pairs_search_neon(struct tr_trans_pairs_search *search)
{
    const unsigned int needles_count = search->needles_count;
    if (needles_count) {
        RBIMPL_ASSERT_OR_ASSUME(needles_count <= TR_TRANS_PAIRS_SIMD_MAX_NEEDLES);

        if (search->matches_bitmap) {
            return tr_trans_pairs_next_match_neon(search);
        }

        if ((size_t)(search->send - search->s) >= sizeof(uint8x16_t)) {
            unsigned int i;

            do {
                const uint8x16_t bytes = vld1q_u8(search->s);

                uint8x16_t matches[TR_TRANS_PAIRS_SIMD_MAX_NEEDLES];
                for (i = 0; i < needles_count; i++) {
                    matches[i] = vceqq_u8(bytes, search->needle_masks[i]);
                }

                for (i = 1; i < needles_count; i++) {
                    matches[0] = vorrq_u8(matches[0], matches[i]);
                }

                const uint8x8_t res = vshrn_n_u16(vreinterpretq_u16_u8(matches[0]), 4);
                const uint64_t bitmap = vget_lane_u64(vreinterpret_u64_u8(res), 0);

                if (bitmap) {
                    search->matches_bitmap = bitmap & 0x8888888888888888ull;
                    return tr_trans_pairs_next_match_neon(search);
                }
                search->s += sizeof(uint8x16_t);
            } while ((size_t)(search->send - search->s) >= sizeof(uint8x16_t));
        }
    }
    return tr_trans_pairs_search_basic(search);
}

#define tr_trans_pairs_search_impl tr_trans_pairs_search_neon
#endif

#ifndef tr_trans_pairs_search_impl
#define tr_trans_pairs_search_impl tr_trans_pairs_search_basic
#endif

static inline void
tr_trans_pairs_consume_match(struct tr_trans_pairs_search *search)
{
    search->s++;
#ifdef HAVE_SIMD
    search->matches_bitmap >>= 1;
#endif
}

static VALUE
tr_trans_pairs_search_prepare(struct tr_trans_pairs_search *search, size_t pairs_count, struct tr_pair *pairs, rb_encoding *enc)
{
    VALUE hash = 0;
    for (size_t index = 0; index < pairs_count; index++) {
        struct tr_pair *pair = &pairs[index];

        char *ptr = RSTRING_PTR(pair->search);
        unsigned int codepoint = rb_enc_mbc_to_codepoint(ptr, RSTRING_END(pair->search), enc);

        const unsigned char first_byte = (unsigned char)*ptr;

#ifdef HAVE_SIMD
        if (pairs_count <= TR_TRANS_PAIRS_SIMD_MAX_NEEDLES) {
#ifdef HAVE_SIMD_NEON
            search->needle_masks[index] = vdupq_n_u8(first_byte);
#endif
#ifdef HAVE_SIMD_SSE2
            search->needle_masks[index] = _mm_set1_epi8(first_byte);
#endif
            search->needles_count++;
        }
#endif

        if (rb_enc_codelen(codepoint, enc) == 1) {
            search->trans_table[first_byte] = pair->replace;
        }
        else {
            search->trans_table[first_byte] = Qundef;
            if (!hash) {
                hash = rb_obj_hide(rb_hash_new_capa(pairs_count));
            }
            rb_hash_aset(hash, UINT2NUM(codepoint), pair->replace);
        }
    }
    return hash;
}

static VALUE
tr_trans_pairs(VALUE str, VALUE pairs_val)
{
    Check_Type(pairs_val, T_HASH);
    size_t pairs_count = RHASH_SIZE(pairs_val);
    mustnot_broken(str);
    str_modifiable(str);

    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str) || pairs_count == 0) return Qnil;

    VALUE pairs_handle;
    struct tr_pair *pairs = ALLOCV_N(struct tr_pair, pairs_handle, pairs_count);

    struct tr_trans_pairs_coerce_args coerce_args = {
        .pairs = pairs,
    };
    rb_hash_foreach(pairs_val, tr_trans_pairs_coerce_i, (VALUE)&coerce_args);

    /* Keys could be deleted from pairs_val during rb_hash_foreach when coercing
     * the keys/values, so we need to update pairs_count to the number of pairs we
     * were actually able to extract from pairs_val. */
    pairs_count = coerce_args.index;

    mustnot_broken(str);
    rb_str_modify(str);

    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) {
        ALLOCV_END(pairs_handle);
        return Qnil;
    }

    int cr = rb_enc_str_coderange(str);
    rb_encoding *enc = rb_str_enc_get(str);

    rb_encoding *e1 = enc;
    int pairs_cr = cr;
    bool has_non_ascii_key = false;
    for (size_t index = 0; index < pairs_count; index++) {
        struct tr_pair *pair = &pairs[index];

        mustnot_broken(pair->search);
        mustnot_broken(pair->replace);

        if (RSTRING_LEN(pair->search) != 1 && str_strlen(pair->search, NULL) != 1) {
            rb_raise(rb_eArgError, "keys must be of size 1"); // TODO: better error message
        }

        if (rb_enc_str_coderange(pair->search) != ENC_CODERANGE_7BIT) {
            has_non_ascii_key = true;
        }

        e1 = rb_enc_check_multi_str(e1, &pairs_cr, pair->search);
        e1 = rb_enc_check_multi_str(e1, &pairs_cr, pair->replace);
    }

    if (cr == ENC_CODERANGE_VALID && has_non_ascii_key && rb_enc_asciicompat(e1)) {
        cr = ENC_CODERANGE_UNKNOWN;
    }

    VALUE hash = 0;

    const unsigned char *sstart = (unsigned char *)RSTRING_PTR(str);
    rb_len_t str_len = RSTRING_LEN(str);
    int termlen = rb_enc_mbminlen(e1);

    struct tr_buffer buffer;
    tr_buffer_init(&buffer, str_len);
    bool modify = false;

    if (RB_LIKELY(rb_str_encindex_fastpath(rb_enc_to_index(e1)))) {

        struct tr_trans_pairs_search search = {
            .s = sstart,
            .send = sstart + str_len,
        };

        hash = tr_trans_pairs_search_prepare(&search, pairs_count, pairs, e1);

        const unsigned char *checkpoint = search.s;
        VALUE repl;
        while ((repl = tr_trans_pairs_search_impl(&search))) {
            int clen = 1;

            if (UNLIKELY(repl == Qundef)) {
                unsigned int c = rb_enc_mbc_to_codepoint((char *)search.s, (char *)search.send, e1);
                clen = rb_enc_codelen(c, e1);
                repl = rb_hash_lookup2(hash, UINT2NUM(c), 0);
                if (!repl) {
                    tr_trans_pairs_consume_match(&search);
                    continue;
                }
            }
            RUBY_ASSERT(RB_TYPE_P(repl, T_STRING));

            modify = true;

            if (checkpoint < search.s) {
                tr_buffer_append(&buffer, checkpoint, search.s - checkpoint);
            }
            tr_buffer_append_str(&buffer, repl);
            checkpoint = search.s + clen;
            tr_trans_pairs_consume_match(&search);

            if (cr != ENC_CODERANGE_VALID && RSTRING_LEN(repl) > 0 &&
                rb_enc_str_coderange(repl) != ENC_CODERANGE_7BIT) {
                cr = ENC_CODERANGE_VALID;
            }
        }

        if (modify && checkpoint < search.s) {
            tr_buffer_append(&buffer, checkpoint, search.s - checkpoint);
        }
    }
    else {
        const unsigned char *s = sstart;
        const unsigned char *send = sstart + str_len;

        hash = rb_obj_hide(rb_hash_new_capa(pairs_count));

        for (size_t index = 0; index < pairs_count; index++) {
            struct tr_pair *pair = &pairs[index];

            unsigned int codepoint = rb_enc_mbc_to_codepoint(RSTRING_PTR(pair->search), RSTRING_END(pair->search), e1);
            rb_hash_aset(hash, UINT2NUM(codepoint), pair->replace);
        }

        while (s < send) {
            bool may_modify = false;

            int r = rb_enc_precise_mbclen((char *)s, (char *)send, e1);
            if (!MBCLEN_CHARFOUND_P(r)) {
                tr_buffer_free(&buffer);
                rb_raise(rb_eArgError, "invalid byte sequence in %s", rb_enc_name(e1));
            }
            int clen = MBCLEN_CHARFOUND_LEN(r);
            unsigned int c = rb_enc_mbc_to_codepoint((char *)s, (char *)send, e1);
            unsigned int c0 = c;

            rb_len_t tlen = enc == e1 ? clen : rb_enc_codelen(c, e1);

            VALUE replacement = rb_hash_lookup(hash, UINT2NUM(c));
            if (NIL_P(replacement)) {
                tlen = enc == e1 ? clen : rb_enc_codelen(c, enc);
                c = c0;
                if (enc != e1) may_modify = true;
            }
            else {
                tlen = RSTRING_LEN(replacement);
                modify = true;
            }

            if (NIL_P(replacement)) {
                tr_buffer_mbcput(&buffer, c, enc);
            }
            else {
                tr_buffer_append_str(&buffer, replacement);
            }

            if (may_modify && memcmp(s, buffer.ptr - tlen, tlen) != 0) {
                modify = true;
            }

            if (cr != ENC_CODERANGE_VALID && !NIL_P(replacement) &&
                RSTRING_LEN(replacement) > 0 &&
                rb_enc_str_coderange(replacement) != ENC_CODERANGE_7BIT) {
                cr = ENC_CODERANGE_VALID;
            }

            s += clen;
        }
    }

    ALLOCV_END(pairs_handle);

    if (!modify) {
        tr_buffer_free(&buffer);
        return Qnil;
    }

    if (!STR_EMBED_P(str)) {
        str_heap_free(str);
    }
    tr_buffer_ensure_capa(&buffer, termlen);
    TERM_FILL((char *)buffer.ptr, termlen);
    RSTRING(str)->as.heap.ptr = (char *)buffer.buf;
    STR_SET_LEN(str, buffer.ptr - buffer.buf);
    STR_SET_NOEMBED(str);
    RSTRING(str)->as.heap.aux.capa = buffer.capa - termlen;

    RB_GC_GUARD(hash);

    if (cr != ENC_CODERANGE_BROKEN)
        ENC_CODERANGE_SET(str, cr);
    rb_enc_associate(str, e1);
    return str;
}

/*
 *  call-seq:
 *    tr!(selector, replacements) -> self or nil
 *    tr!(pairs) -> self or nil
 *
 *  Like String#tr, except:
 *
 *  - Performs substitutions in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any modifications were made, +nil+ otherwise.
 *
 *  Related: {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_tr_bang(int argc, VALUE *argv, VALUE str)
{
    rb_check_arity(argc, 1, 2);

    if (argc == 1) {
        VALUE pairs = argv[0];
        return tr_trans_pairs(str, pairs);
    }

    VALUE src = argv[0], repl = argv[1];
    return tr_trans(str, src, repl, 0);
}


/*
 *  call-seq:
 *    tr(pairs) -> new_string
 *    tr(selector, replacements) -> new_string
 *
 *  With hash argument +pairs+ given,
 *  returns a copy of +self+ with some codepoints replaced:
 *
 *  - Each key in +pairs+ is a string contains a single codepoint.
 *  - Each value in +pairs+ is a string of any length (even length zero).
 *
 *  Each codepoint in +self+ is examined;
 *  when the codepoint in +self+ matches a key codepoint in +pairs+,
 *  the string value for that key replaces the codepoint in +self+.
 *
 *  Examples:
 *
 *    h = {'h' => 'H', 'e' => 'er', 'l' => '', 'o' => 'o!'}
 *    'hello'.tr(h)           # => "Hero!"
 *
 *  With string arguments +selector+ and +replacements+ given,
 *  returns a copy of +self+
 *  with each character specified by string +selector+ translated to the
 *  corresponding character in string +replacements+.
 *  The correspondence is _positional_:
 *
 *  - Each occurrence of the first character specified by +selector+
 *    is translated to the first character in +replacements+.
 *  - Each occurrence of the second character specified by +selector+
 *    is translated to the second character in +replacements+.
 *  - And so on.
 *
 *  Example:
 *
 *    'hello'.tr('el', 'ip') #=> "hippo"
 *
 *  If +replacements+ is shorter than +selector+,
 *  it is implicitly padded with its own last character:
 *
 *    'hello'.tr('aeiou', '-')   # => "h-ll-"
 *    'hello'.tr('aeiou', 'AA-') # => "hAll-"
 *
 *  Arguments +selector+ and +replacements+ must be valid character selectors
 *  (see {Character Selectors}[rdoc-ref:character_selectors.rdoc]),
 *  and may use any of its valid forms, including negation, ranges, and escapes:
 *
 *    'hello'.tr('^aeiou', '-')       # => "-e--o"     # Negation.
 *    'ibm'.tr('b-z', 'a-z')          # => "hal"       # Range.
 *    'hel^lo'.tr('\^aeiou', '-')     # => "h-l-l-"    # Escaped leading caret.
 *    'i-b-m'.tr('b\-z', 'a-z')       # => "ibabm"     # Escaped embedded hyphen.
 *    'foo\\bar'.tr('ab\\', 'XYZ')    # => "fooZYXr"   # Escaped backslash.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_tr(int argc, VALUE *argv, VALUE str)
{
    rb_check_arity(argc, 1, 2);

    str = str_duplicate(rb_cString, str);

    if (argc == 1) {
        VALUE pairs = argv[0];
        VALUE result = tr_trans_pairs(str, pairs);
        if (NIL_P(result)) result = str;
        return str;
    }

    VALUE src = argv[0], repl = argv[1];
    tr_trans(str, src, repl, 0);
    return str;
}

#define TR_TABLE_MAX (UCHAR_MAX+1)
#define TR_TABLE_SIZE (TR_TABLE_MAX+1)
static void
tr_setup_table(VALUE str, char stable[TR_TABLE_SIZE], int first,
               VALUE *tablep, VALUE *ctablep, rb_encoding *enc)
{
    const unsigned int errc = -1;
    char buf[TR_TABLE_MAX];
    struct tr tr;
    unsigned int c;
    VALUE table = 0, ptable = 0;
    int i, l, cflag = 0;

    tr.p = RSTRING_PTR(str); tr.pend = tr.p + RSTRING_LEN(str);
    tr.gen = tr.now = tr.max = 0;

    if (RSTRING_LEN(str) > 1 &&
        rb_enc_ascget(tr.p, tr.pend, &l, enc) == '^' &&
        tr.p + l < tr.pend) {
        cflag = 1;
        tr.p += l;
    }
    if (first) {
        for (i=0; i<TR_TABLE_MAX; i++) {
            stable[i] = 1;
        }
        stable[TR_TABLE_MAX] = cflag;
    }
    else if (stable[TR_TABLE_MAX] && !cflag) {
        stable[TR_TABLE_MAX] = 0;
    }
    for (i=0; i<TR_TABLE_MAX; i++) {
        buf[i] = cflag;
    }

    while ((c = trnext(&tr, enc)) != errc) {
        if (c < TR_TABLE_MAX) {
            buf[(unsigned char)c] = !cflag;
        }
        else {
            VALUE key = UINT2NUM(c);

            if (!table && (first || *tablep || stable[TR_TABLE_MAX])) {
                if (cflag) {
                    ptable = *ctablep;
                    table = ptable ? ptable : rb_hash_new();
                    *ctablep = table;
                }
                else {
                    table = rb_hash_new();
                    ptable = *tablep;
                    *tablep = table;
                }
            }
            if (table && (!ptable || (cflag ^ !NIL_P(rb_hash_aref(ptable, key))))) {
                rb_hash_aset(table, key, Qtrue);
            }
        }
    }
    for (i=0; i<TR_TABLE_MAX; i++) {
        stable[i] = stable[i] && buf[i];
    }
    if (!table && !cflag) {
        *tablep = 0;
    }
}


static int
tr_find(unsigned int c, const char table[TR_TABLE_SIZE], VALUE del, VALUE nodel)
{
    if (c < TR_TABLE_MAX) {
        return table[c] != 0;
    }
    else {
        VALUE v = UINT2NUM(c);

        if (del) {
            if (!NIL_P(rb_hash_lookup(del, v)) &&
                    (!nodel || NIL_P(rb_hash_lookup(nodel, v)))) {
                return TRUE;
            }
        }
        else if (nodel && !NIL_P(rb_hash_lookup(nodel, v))) {
            return FALSE;
        }
        return table[TR_TABLE_MAX] ? TRUE : FALSE;
    }
}

/*
 *  call-seq:
 *    delete!(*selectors) -> self or nil
 *
 *  Like String#delete, but modifies +self+ in place;
 *  returns +self+ if any characters were deleted, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_delete_bang(int argc, VALUE *argv, VALUE str)
{
    char squeez[TR_TABLE_SIZE];
    rb_encoding *enc = 0;
    char *s, *send, *t;
    VALUE del = 0, nodel = 0;
    int modify = 0;
    int i, ascompat, cr;

    if (RSTRING_LEN(str) == 0 || !RSTRING_PTR(str)) return Qnil;
    rb_check_arity(argc, 1, UNLIMITED_ARGUMENTS);
    for (i=0; i<argc; i++) {
        VALUE s = argv[i];

        StringValue(s);
        enc = rb_enc_check(str, s);
        tr_setup_table(s, squeez, i==0, &del, &nodel, enc);
    }

    str_modify_keep_cr(str);
    ascompat = rb_enc_asciicompat(enc);
    s = t = RSTRING_PTR(str);
    send = RSTRING_END(str);
    cr = ascompat ? ENC_CODERANGE_7BIT : ENC_CODERANGE_VALID;
    while (s < send) {
        unsigned int c;
        int clen;

        if (ascompat && (c = *(unsigned char*)s) < 0x80) {
            if (squeez[c]) {
                modify = 1;
            }
            else {
                if (t != s) *t = c;
                t++;
            }
            s++;
        }
        else {
            c = rb_enc_codepoint_len(s, send, &clen, enc);

            if (tr_find(c, squeez, del, nodel)) {
                modify = 1;
            }
            else {
                if (t != s) rb_enc_mbcput(c, t, enc);
                t += clen;
                if (cr == ENC_CODERANGE_7BIT) cr = ENC_CODERANGE_VALID;
            }
            s += clen;
        }
    }
    TERM_FILL(t, TERM_LEN(str));
    STR_SET_LEN(str, t - RSTRING_PTR(str));
    ENC_CODERANGE_SET(str, cr);

    if (modify) return str;
    return Qnil;
}


/*
 *  call-seq:
 *    delete(*selectors) -> new_string
 *
 *  Returns a new string that is a copy of +self+ with certain characters removed;
 *  the removed characters are all instances of those specified by the given string +selectors+.
 *
 *  For one 1-character selector,
 *  removes all instances of that character:
 *
 *    s = 'abracadabra'
 *    s.delete('a') # => "brcdbr"
 *    s.delete('b') # => "aracadara"
 *    s.delete('x') # => "abracadabra"
 *    s.delete('')  # => "abracadabra"
 *
 *    s = 'よろしくお願いします'
 *    s.delete('よ') # => "ろしくお願いします"
 *    s.delete('し') # => "よろくお願います"
 *
 *  For one multi-character selector,
 *  removes all instances of the specified characters:
 *
 *    s = 'abracadabra'
 *    s.delete('ab')     # => "rcdr"
 *    s.delete('abc')    # => "rdr"
 *    s.delete('abcd')   # => "rr"
 *    s.delete('abcdr')  # => ""
 *    s.delete('abcdrx') # => ""
 *
 *  Order and repetition do not matter:
 *
 *    s.delete('ba')   == s.delete('ab') # => true
 *    s.delete('baab') == s.delete('ab') # => true
 *
 *  For multiple selectors,
 *  forms a single selector that is the intersection of characters in all selectors
 *  and removes all instances of characters specified by that selector:
 *
 *    s = 'abcdefg'
 *    s.delete('abcde', 'dcbfg') == s.delete('bcd') # => true
 *    s.delete('abc', 'def')     == s.delete('')    # => true
 *
 *  In a character selector, three characters get special treatment:
 *
 *  - A caret (<tt>'^'</tt>) functions as a _negation_ operator
 *    for the immediately following characters:
 *
 *      s = 'abracadabra'
 *      s.delete('^bc') # => "bcb"  # Deletes all except 'b' and 'c'.
 *
 *  - A hyphen (<tt>'-'</tt>) between two other characters defines a _range_ of characters:
 *
 *      s = 'abracadabra'
 *      s.delete('a-c') # => "rdr"  # Deletes all 'a', 'b', and 'c'.
 *
 *  - A backslash (<tt>'\'</tt>) acts as an escape for a caret, a hyphen,
 *    or another backslash:
 *
 *      s = 'abracadabra'
 *      s.delete('\^bc')           # => "araadara"   # Deletes all '^', 'b', and 'c'.
 *      s.delete('a\-c')           # => "brdbr"      # Deletes all 'a', '-', and 'c'.
 *      'foo\bar\baz'.delete('\\') # => "foobarbaz"  # Deletes all '\'.
 *
 *  These usages may be mixed:
 *
 *    s = 'abracadabra'
 *    s.delete('a-cq-t') # => "d"         # Multiple ranges.
 *    s.delete('ac-d')   # => "brbr"      # Range mixed with plain characters.
 *    s.delete('^a-c')   # => "abacaaba"  # Range mixed with negation.
 *
 *  For multiple selectors, all forms may be used, including negations, ranges, and escapes.
 *
 *    s = 'abracadabra'
 *    s.delete('^abc', '^def') == s.delete('^abcdef') # => true
 *    s.delete('a-e', 'c-g')   == s.delete('cde')     # => true
 *    s.delete('^abc', 'c-g')  == s.delete('defg')    # => true
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_delete(int argc, VALUE *argv, VALUE str)
{
    str = str_duplicate(rb_cString, str);
    rb_str_delete_bang(argc, argv, str);
    return str;
}


/*
 *  call-seq:
 *    squeeze!(*selectors) -> self or nil
 *
 *  Like String#squeeze, except that:
 *
 *  - Characters are squeezed in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any changes are made, +nil+ otherwise.
 *
 *  Related: See {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_squeeze_bang(int argc, VALUE *argv, VALUE str)
{
    char squeez[TR_TABLE_SIZE];
    rb_encoding *enc = 0;
    VALUE del = 0, nodel = 0;
    unsigned char *s, *send, *t;
    int i, modify = 0;
    int ascompat, singlebyte = single_byte_optimizable(str);
    unsigned int save;

    if (argc == 0) {
        enc = STR_ENC_GET(str);
    }
    else {
        for (i=0; i<argc; i++) {
            VALUE s = argv[i];

            StringValue(s);
            enc = rb_enc_check(str, s);
            if (singlebyte && !single_byte_optimizable(s))
                singlebyte = 0;
            tr_setup_table(s, squeez, i==0, &del, &nodel, enc);
        }
    }

    str_modify_keep_cr(str);
    s = t = (unsigned char *)RSTRING_PTR(str);
    if (!s || RSTRING_LEN(str) == 0) return Qnil;
    send = (unsigned char *)RSTRING_END(str);
    save = -1;
    ascompat = rb_enc_asciicompat(enc);

    if (singlebyte) {
        while (s < send) {
            unsigned int c = *s++;
            if (c != save || (argc > 0 && !squeez[c])) {
                *t++ = save = c;
            }
        }
    }
    else {
        while (s < send) {
            unsigned int c;
            int clen;

            if (ascompat && (c = *s) < 0x80) {
                if (c != save || (argc > 0 && !squeez[c])) {
                    *t++ = save = c;
                }
                s++;
            }
            else {
                c = rb_enc_codepoint_len((char *)s, (char *)send, &clen, enc);

                if (c != save || (argc > 0 && !tr_find(c, squeez, del, nodel))) {
                    if (t != s) rb_enc_mbcput(c, t, enc);
                    save = c;
                    t += clen;
                }
                s += clen;
            }
        }
    }

    TERM_FILL((char *)t, TERM_LEN(str));
    if ((char *)t - RSTRING_PTR(str) != RSTRING_LEN(str)) {
        STR_SET_LEN(str, (char *)t - RSTRING_PTR(str));
        modify = 1;
    }

    if (modify) return str;
    return Qnil;
}


/*
 *  call-seq:
 *    squeeze(*selectors) -> new_string
 *
 *  Returns a copy of +self+ with each tuple (doubling, tripling, etc.) of specified characters
 *  "squeezed" down to a single character.
 *
 *  The tuples to be squeezed are specified by arguments +selectors+,
 *  each of which is a string;
 *  see {Character Selectors}[rdoc-ref:character_selectors.rdoc@Character+Selectors].
 *
 *  A single argument may be a single character:
 *
 *    'Noooooo!'.squeeze('o')      # => "No!"
 *    'foo  bar  baz'.squeeze(' ') # => "foo bar baz"
 *    'Mississippi'.squeeze('s')   # => "Misisippi"
 *    'Mississippi'.squeeze('p')   # => "Mississipi"
 *    'Mississippi'.squeeze('x')   # => "Mississippi"  # Unused selector character is ignored.
 *    'бессонница'.squeeze('с')    # => "бесонница"
 *    'бессонница'.squeeze('н')    # => "бессоница"
 *
 *  A single argument may be a string of characters:
 *
 *    'Mississippi'.squeeze('sp')       # => "Misisipi"
 *    'Mississippi'.squeeze('ps')       # => "Misisipi"   # Order doesn't matter.
 *    'Mississippi'.squeeze('nonsense') # => "Misisippi"  # Unused selector characters are ignored.
 *
 *  A single argument may be a range of characters:
 *
 *    'Mississippi'.squeeze('a-p') # => "Mississipi"
 *    'Mississippi'.squeeze('q-z') # => "Misisippi"
 *    'Mississippi'.squeeze('a-z') # => "Misisipi"
 *
 *  Multiple arguments are allowed;
 *  see {Multiple Character Selectors}[rdoc-ref:character_selectors.rdoc@Multiple+Character+Selectors].
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_squeeze(int argc, VALUE *argv, VALUE str)
{
    str = str_duplicate(rb_cString, str);
    rb_str_squeeze_bang(argc, argv, str);
    return str;
}


/*
 *  call-seq:
 *    tr_s!(selector, replacements) -> self or nil
 *
 *  Like String#tr_s, except:
 *
 *  - Modifies +self+ in place (not a copy of +self+).
 *  - Returns +self+ if any changes were made, +nil+ otherwise.
 *
 *  Related: {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_tr_s_bang(VALUE str, VALUE src, VALUE repl)
{
    return tr_trans(str, src, repl, 1);
}


/*
 *  call-seq:
 *    tr_s(selector, replacements) -> new_string
 *
 *  Like String#tr, except:
 *
 *  - Also squeezes the modified portions of the translated string;
 *    see String#squeeze.
 *  - Returns the translated and squeezed string.
 *
 *  Examples:
 *
 *    'hello'.tr_s('l', 'r')   #=> "hero"
 *    'hello'.tr_s('el', '-')  #=> "h-o"
 *    'hello'.tr_s('el', 'hx') #=> "hhxo"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_tr_s(VALUE str, VALUE src, VALUE repl)
{
    str = str_duplicate(rb_cString, str);
    tr_trans(str, src, repl, 1);
    return str;
}


/*
 *  call-seq:
 *    count(*selectors) -> integer
 *
 *  Returns the total number of characters in +self+ that are specified by the given selectors.
 *
 *  For one 1-character selector,
 *  returns the count of instances of that character:
 *
 *    s = 'abracadabra'
 *    s.count('a') # => 5
 *    s.count('b') # => 2
 *    s.count('x') # => 0
 *    s.count('')  # => 0
 *
 *    s = 'よろしくお願いします'
 *    s.count('よ')  # => 1
 *    s.count('し')  # => 2
 *
 *  For one multi-character selector,
 *  returns the count of instances for all specified characters:
 *
 *    s = 'abracadabra'
 *    s.count('ab')     # => 7
 *    s.count('abc')    # => 8
 *    s.count('abcd')   # => 9
 *    s.count('abcdr')  # => 11
 *    s.count('abcdrx') # => 11
 *
 *  Order and repetition do not matter:
 *
 *    s.count('ba')   == s.count('ab') # => true
 *    s.count('baab') == s.count('ab') # => true
 *
 *  For multiple selectors,
 *  forms a single selector that is the intersection of characters in all selectors
 *  and returns the count of instances for that selector:
 *
 *    s = 'abcdefg'
 *    s.count('abcde', 'dcbfg') == s.count('bcd') # => true
 *    s.count('abc', 'def')     == s.count('')    # => true
 *
 *  In a character selector, three characters get special treatment:
 *
 *  - A caret (<tt>'^'</tt>) functions as a _negation_ operator
 *    for the immediately following characters:
 *
 *      s = 'abracadabra'
 *      s.count('^bc') # => 8  # Count of all except 'b' and 'c'.
 *
 *  - A hyphen (<tt>'-'</tt>) between two other characters defines a _range_ of characters:
 *
 *      s = 'abracadabra'
 *      s.count('a-c') # => 8  # Count of all 'a', 'b', and 'c'.
 *
 *  - A backslash (<tt>'\'</tt>) acts as an escape for a caret, a hyphen,
 *    or another backslash:
 *
 *      s = 'abracadabra'
 *      s.count('\^bc')           # => 3  # Count of '^', 'b', and 'c'.
 *      s.count('a\-c')           # => 6  # Count of 'a', '-', and 'c'.
 *      'foo\bar\baz'.count('\\') # => 2  # Count of '\'.
 *
 *  These usages may be mixed:
 *
 *    s = 'abracadabra'
 *    s.count('a-cq-t') # => 10  # Multiple ranges.
 *    s.count('ac-d')   # => 7   # Range mixed with plain characters.
 *    s.count('^a-c')   # => 3   # Range mixed with negation.
 *
 *  For multiple selectors, all forms may be used, including negations, ranges, and escapes.
 *
 *    s = 'abracadabra'
 *    s.count('^abc', '^def') == s.count('^abcdef') # => true
 *    s.count('a-e', 'c-g')   == s.count('cde')     # => true
 *    s.count('^abc', 'c-g')  == s.count('defg')    # => true
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */

static VALUE
rb_str_count(int argc, VALUE *argv, VALUE str)
{
    char table[TR_TABLE_SIZE];
    rb_encoding *enc = 0;
    VALUE del = 0, nodel = 0, tstr;
    const char *s, *send;
    int i;
    int ascompat;
    size_t n = 0;

    rb_check_arity(argc, 1, UNLIMITED_ARGUMENTS);

    tstr = argv[0];
    StringValue(tstr);
    enc = rb_enc_check(str, tstr);
    if (argc == 1) {
        const char *ptstr;
        if (RSTRING_LEN(tstr) == 1 && rb_enc_asciicompat(enc) &&
            (ptstr = RSTRING_PTR(tstr),
#ifdef USE_NARAKU
             enc_allowed_reverse_match_p(enc, (unsigned char)*ptstr)) &&
#else
             ONIGENC_IS_ALLOWED_REVERSE_MATCH(enc, (const unsigned char *)ptstr, (const unsigned char *)ptstr+1)) &&
#endif
            !is_broken_string(str)) {
            int clen;
            unsigned char c = rb_enc_codepoint_len(ptstr, ptstr+1, &clen, enc);

            s = RSTRING_PTR(str);
            if (!s || RSTRING_LEN(str) == 0) return INT2FIX(0);
            send = RSTRING_END(str);
            while (s < send) {
                if (*(unsigned char*)s++ == c) n++;
            }
            return SIZET2NUM(n);
        }
    }

    tr_setup_table(tstr, table, TRUE, &del, &nodel, enc);
    for (i=1; i<argc; i++) {
        tstr = argv[i];
        StringValue(tstr);
        enc = rb_enc_check(str, tstr);
        tr_setup_table(tstr, table, FALSE, &del, &nodel, enc);
    }

    s = RSTRING_PTR(str);
    if (!s || RSTRING_LEN(str) == 0) return INT2FIX(0);
    send = RSTRING_END(str);
    ascompat = rb_enc_asciicompat(enc);
    while (s < send) {
        unsigned int c;

        if (ascompat && (c = *(unsigned char*)s) < 0x80) {
            if (table[c]) {
                n++;
            }
            s++;
        }
        else {
            int clen;
            c = rb_enc_codepoint_len(s, send, &clen, enc);
            if (tr_find(c, table, del, nodel)) {
                n++;
            }
            s += clen;
        }
    }

    return SIZET2NUM(n);
}

static VALUE
rb_fs_check(VALUE val)
{
    if (!NIL_P(val) && !RB_TYPE_P(val, T_STRING) && !RB_TYPE_P(val, T_REGEXP)) {
        val = rb_check_string_type(val);
        if (NIL_P(val)) return 0;
    }
    return val;
}

static const char isspacetable[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

#define ascii_isspace(c) isspacetable[(unsigned char)(c)]

static rb_len_t
split_string(VALUE result, VALUE str, rb_len_t beg, rb_len_t len, rb_len_t empty_count)
{
    if (empty_count >= 0 && len == 0) {
        return empty_count + 1;
    }
    if (empty_count > 0) {
        /* make different substrings */
        if (result) {
            do {
                rb_ary_push(result, str_new_empty_String(str));
            } while (--empty_count > 0);
        }
        else {
            do {
                rb_yield(str_new_empty_String(str));
            } while (--empty_count > 0);
        }
    }
    str = rb_str_subseq(str, beg, len);
    if (result) {
        rb_ary_push(result, str);
    }
    else {
        rb_yield(str);
    }
    return empty_count;
}

typedef enum {
    SPLIT_TYPE_AWK, SPLIT_TYPE_STRING, SPLIT_TYPE_REGEXP, SPLIT_TYPE_CHARS
} split_type_t;

static split_type_t
literal_split_pattern(VALUE spat, split_type_t default_type)
{
    rb_encoding *enc = STR_ENC_GET(spat);
    const char *ptr;
    rb_len_t len;
    RSTRING_GETMEM(spat, ptr, len);
    if (len == 0) {
        /* Special case - split into chars */
        return SPLIT_TYPE_CHARS;
    }
    else if (rb_enc_asciicompat(enc)) {
        if (len == 1 && ptr[0] == ' ') {
            return SPLIT_TYPE_AWK;
        }
    }
    else {
        int l;
        if (rb_enc_ascget(ptr, ptr + len, &l, enc) == ' ' && len == l) {
            return SPLIT_TYPE_AWK;
        }
    }
    return default_type;
}

struct str_split_args {
    VALUE str;
    VALUE spat;
    VALUE limit;
    VALUE result;
    rb_encoding *enc;
    split_type_t split_type;
    int lim;
    rb_len_t i;
    rb_len_t empty_count;
    struct pat_successive *succ;
};

static VALUE str_split_body(VALUE args);

/*
 *  call-seq:
 *    split(field_sep = $;, limit = 0) -> array_of_substrings
 *    split(field_sep = $;, limit = 0) {|substring| ... } -> self
 *
 *  Creates an array of substrings by splitting +self+
 *  at each occurrence of the given field separator +field_sep+.
 *
 *  With no arguments given,
 *  splits using the field separator <tt>$;</tt>,
 *  whose default value is +nil+.
 *
 *  With no block given, returns the array of substrings:
 *
 *    'abracadabra'.split('a') # => ["", "br", "c", "d", "br"]
 *
 *  When +field_sep+ is +nil+ or <tt>' '</tt> (a single space),
 *  splits at each sequence of whitespace:
 *
 *    'foo bar baz'.split(nil)          # => ["foo", "bar", "baz"]
 *    'foo bar baz'.split(' ')          # => ["foo", "bar", "baz"]
 *    "foo \n\tbar\t\n  baz".split(' ') # => ["foo", "bar", "baz"]
 *    'foo  bar   baz'.split(' ')       # => ["foo", "bar", "baz"]
 *    ''.split(' ')                     # => []
 *
 *  When +field_sep+ is an empty string,
 *  splits at every character:
 *
 *    'abracadabra'.split('') # => ["a", "b", "r", "a", "c", "a", "d", "a", "b", "r", "a"]
 *    ''.split('')            # => []
 *    'こんにちは'.split('')   # => ["こ", "ん", "に", "ち", "は"]
 *
 *  When +field_sep+ is a non-empty string and different from <tt>' '</tt> (a single space),
 *  uses that string as the separator:
 *
 *    'abracadabra'.split('a')  # => ["", "br", "c", "d", "br"]
 *    'abracadabra'.split('ab') # => ["", "racad", "ra"]
 *    ''.split('a')             # => []
 *    'こんにちは'.split('に')    # => ["こん", "ちは"]
 *
 *  When +field_sep+ is a Regexp,
 *  splits at each occurrence of a matching substring:
 *
 *    'abracadabra'.split(/ab/) # => ["", "racad", "ra"]
 *    '1 + 1 == 2'.split(/\W+/) # => ["1", "1", "2"]
 *    'abracadabra'.split(//)   # => ["a", "b", "r", "a", "c", "a", "d", "a", "b", "r", "a"]
 *
 *  If the \Regexp contains groups, their matches are included
 *  in the returned array:
 *
 *    '1:2:3'.split(/(:)()()/, 2) # => ["1", ":", "", "", "2:3"]
 *
 *  Argument +limit+ sets a limit on the size of the returned array;
 *  it also determines whether trailing empty strings are included in the returned array.
 *
 *  When +limit+ is zero,
 *  there is no limit on the size of the array,
 *  but trailing empty strings are omitted:
 *
 *    'abracadabra'.split('', 0)  # => ["a", "b", "r", "a", "c", "a", "d", "a", "b", "r", "a"]
 *    'abracadabra'.split('a', 0) # => ["", "br", "c", "d", "br"]  # Empty string after last 'a' omitted.
 *
 *  When +limit+ is a positive integer,
 *  there is a limit on the size of the array (no more than <tt>n - 1</tt> splits occur),
 *  and trailing empty strings are included:
 *
 *    'abracadabra'.split('', 3)   # => ["a", "b", "racadabra"]
 *    'abracadabra'.split('a', 3)  # => ["", "br", "cadabra"]
 *    'abracadabra'.split('', 30)  # => ["a", "b", "r", "a", "c", "a", "d", "a", "b", "r", "a", ""]
 *    'abracadabra'.split('a', 30) # => ["", "br", "c", "d", "br", ""]
 *    'abracadabra'.split('', 1)   # => ["abracadabra"]
 *    'abracadabra'.split('a', 1)  # => ["abracadabra"]
 *
 *  When +limit+ is negative,
 *  there is no limit on the size of the array,
 *  and trailing empty strings are included:
 *
 *    'abracadabra'.split('', -1)  # => ["a", "b", "r", "a", "c", "a", "d", "a", "b", "r", "a", ""]
 *    'abracadabra'.split('a', -1) # => ["", "br", "c", "d", "br", ""]
 *
 *  If a block is given, it is called with each substring and returns +self+:
 *
 *    'foo bar baz'.split(' ') {|substring| p substring }
 *
 *  Output :
 *
 *    "foo"
 *    "bar"
 *    "baz"
 *
 *  Note that the above example is functionally equivalent to:
 *
 *     'foo bar baz'.split(' ').each {|substring| p substring }
 *
 *  Output :
 *
 *    "foo"
 *    "bar"
 *    "baz"
 *
 *  But the latter:
 *
 *  - Has poorer performance because it creates an intermediate array.
 *  - Returns an array (instead of +self+).
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_split_m(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    VALUE spat;
    VALUE limit;
    split_type_t split_type;
    rb_len_t i = 0, empty_count = -1;
    int lim = 0;
    VALUE result, tmp;

    result = rb_block_given_p() ? Qfalse : Qnil;
    if (rb_scan_args(argc, argv, "02", &spat, &limit) == 2) {
        lim = NUM2INT(limit);
        if (lim <= 0) limit = Qnil;
        else if (lim == 1) {
            if (RSTRING_LEN(str) == 0)
                return result ? rb_ary_new2(0) : str;
            tmp = str_duplicate(rb_cString, str);
            if (!result) {
                rb_yield(tmp);
                return str;
            }
            return rb_ary_new3(1, tmp);
        }
        i = 1;
    }
    if (NIL_P(limit) && !lim) empty_count = 0;

    enc = STR_ENC_GET(str);
    split_type = SPLIT_TYPE_REGEXP;
    if (!NIL_P(spat)) {
        spat = get_pat_quoted(spat, 0);
    }
    else if (NIL_P(spat = rb_fs)) {
        split_type = SPLIT_TYPE_AWK;
    }
    else if (!(spat = rb_fs_check(spat))) {
        rb_raise(rb_eTypeError, "value of $; must be String or Regexp");
    }
    else {
        rb_category_warn(RB_WARN_CATEGORY_DEPRECATED, "$; is set to non-nil value");
    }
    if (split_type != SPLIT_TYPE_AWK) {
        switch (BUILTIN_TYPE(spat)) {
          case T_REGEXP:
            rb_reg_options(spat); /* check if uninitialized */
            tmp = RREGEXP_SRC(spat);
            split_type = literal_split_pattern(tmp, SPLIT_TYPE_REGEXP);
            if (split_type == SPLIT_TYPE_AWK) {
                spat = tmp;
                split_type = SPLIT_TYPE_STRING;
            }
            break;

          case T_STRING:
            mustnot_broken(spat);
            split_type = literal_split_pattern(spat, SPLIT_TYPE_STRING);
            break;

          default:
            UNREACHABLE_RETURN(Qnil);
        }
    }

    struct pat_successive succ;
    struct str_split_args args = {str, spat, limit, result, enc, split_type, lim, i, empty_count, &succ};
    return pat_successive_run(spat, str_split_body, &args, &succ);
}

static VALUE
str_split_body(VALUE args)
{
    VALUE str = ((struct str_split_args *)args)->str;
    VALUE spat = ((struct str_split_args *)args)->spat;
    VALUE limit = ((struct str_split_args *)args)->limit;
    VALUE result = ((struct str_split_args *)args)->result;
    rb_encoding *enc = ((struct str_split_args *)args)->enc;
    split_type_t split_type = ((struct str_split_args *)args)->split_type;
    int lim = ((struct str_split_args *)args)->lim;
    rb_len_t i = ((struct str_split_args *)args)->i;
    rb_len_t empty_count = ((struct str_split_args *)args)->empty_count;
#ifdef USE_NARAKU
    struct pat_successive *succ = ((struct str_split_args *)args)->succ;
#endif
    rb_len_t beg, end;

#define SPLIT_STR(beg, len) ( \
        empty_count = split_string(result, str, beg, len, empty_count), \
        str_mod_check(str, str_start, str_len))

    beg = 0;
    const char *ptr = RSTRING_PTR(str);
    const char *const str_start = ptr;
    const rb_len_t str_len = RSTRING_LEN(str);
    const char *const eptr = str_start + str_len;
    if (split_type == SPLIT_TYPE_AWK) {
        const char *bptr = ptr;
        int skip = 1;
        unsigned int c;

        if (result) result = rb_ary_new();
        end = beg;
        if (is_ascii_string(str)) {
            while (ptr < eptr) {
                c = (unsigned char)*ptr++;
                if (skip) {
                    if (ascii_isspace(c)) {
                        beg = ptr - bptr;
                    }
                    else {
                        end = ptr - bptr;
                        skip = 0;
                        if (!NIL_P(limit) && lim <= i) break;
                    }
                }
                else if (ascii_isspace(c)) {
                    SPLIT_STR(beg, end-beg);
                    skip = 1;
                    beg = ptr - bptr;
                    if (!NIL_P(limit)) ++i;
                }
                else {
                    end = ptr - bptr;
                }
            }
        }
        else {
            while (ptr < eptr) {
                int n;

                c = rb_enc_codepoint_len(ptr, eptr, &n, enc);
                ptr += n;
                if (skip) {
                    if (rb_isspace(c)) {
                        beg = ptr - bptr;
                    }
                    else {
                        end = ptr - bptr;
                        skip = 0;
                        if (!NIL_P(limit) && lim <= i) break;
                    }
                }
                else if (rb_isspace(c)) {
                    SPLIT_STR(beg, end-beg);
                    skip = 1;
                    beg = ptr - bptr;
                    if (!NIL_P(limit)) ++i;
                }
                else {
                    end = ptr - bptr;
                }
            }
        }
    }
    else if (split_type == SPLIT_TYPE_STRING) {
        const char *substr_start = ptr;
        const char *sptr = RSTRING_PTR(spat);
        rb_len_t slen = RSTRING_LEN(spat);

        if (result) result = rb_ary_new();
        mustnot_broken(str);
        enc = rb_enc_check(str, spat);
        while (ptr < eptr &&
               (end = rb_memsearch(sptr, slen, ptr, eptr - ptr, enc)) >= 0) {
            /* Check we are at the start of a char */
            const char *t = rb_enc_right_char_head(ptr, ptr + end, eptr, enc);
            if (t != ptr + end) {
                ptr = t;
                continue;
            }
            SPLIT_STR(substr_start - str_start, (ptr+end) - substr_start);
            str_mod_check(spat, sptr, slen);
            ptr += end + slen;
            substr_start = ptr;
            if (!NIL_P(limit) && lim <= ++i) break;
        }
        beg = substr_start - str_start;
    }
    else if (split_type == SPLIT_TYPE_CHARS) {
        int n;

        if (result) {
            rb_len_t capa = RSTRING_LEN(str);
            if (!NIL_P(limit) && lim < capa) capa = lim;
            result = rb_ary_new_capa(capa);
        }
        mustnot_broken(str);
        enc = rb_enc_get(str);
        while (ptr < eptr &&
               (n = rb_enc_precise_mbclen(ptr, eptr, enc)) > 0) {
            SPLIT_STR(ptr - str_start, n);
            ptr += n;
            if (!NIL_P(limit) && lim <= ++i) break;
        }
        beg = ptr - str_start;
    }
    else {
        if (result) result = rb_ary_new();
        int idx;
        VALUE match = 0;
        /* Search the frozen copy made by the first match, so that every
         * following match does not copy an embedded str again. */
        VALUE search = str;

#ifdef USE_NARAKU
        struct rb_reg_successive_matches matches;
        rb_reg_successive_matches_init(&matches, beg);
        for (; rb_reg_search_next(spat, search, &matches, &succ->series, 1, NULL) >= 0;
             (match ? (rb_match_unbusy(match), rb_backref_set(match)) : (void)0)) {
            match = rb_backref_get();
            if (search != RMATCH(match)->str) {
                pat_successive_moved(succ, RSTRING_PTR(search), RMATCH(match)->str);
                search = RMATCH(match)->str;
            }
            if (!result) rb_match_busy(match);
            end = RMATCH_BEG(match, 0);
            /* An empty match where the last field ends splits nothing. */
            if (end == beg && end == RMATCH_END(match, 0)) continue;
            SPLIT_STR(beg, end-beg);
            beg = RMATCH_END(match, 0);

            for (idx = 1; idx < RMATCH_NREGS(match); idx++) {
                if (RMATCH_BEG(match, idx) == -1) continue;
                SPLIT_STR(RMATCH_BEG(match, idx), RMATCH_END(match, idx) - RMATCH_BEG(match, idx));
            }
            if (!NIL_P(limit) && lim <= ++i) break;
        }
#else
        rb_len_t len = RSTRING_LEN(str);
        rb_len_t start = beg;
        int last_null = 0;

        for (; rb_reg_search(spat, search, start, 0) >= 0;
             (match ? (rb_match_unbusy(match), rb_backref_set(match)) : (void)0)) {
            match = rb_backref_get();
            search = RMATCH(match)->str;
            if (!result) rb_match_busy(match);
            end = RMATCH_BEG(match, 0);
            if (start == end && RMATCH_BEG(match, 0) == RMATCH_END(match, 0)) {
                if (!ptr) {
                    SPLIT_STR(0, 0);
                    break;
                }
                else if (last_null == 1) {
                    SPLIT_STR(beg, rb_enc_fast_mbclen(ptr+beg, eptr, enc));
                    beg = start;
                }
                else {
                    if (start == len)
                        start++;
                    else
                        start += rb_enc_fast_mbclen(ptr+start,eptr,enc);
                    last_null = 1;
                    continue;
                }
            }
            else {
                SPLIT_STR(beg, end-beg);
                beg = start = RMATCH_END(match, 0);
            }
            last_null = 0;

            for (idx = 1; idx < RMATCH_NREGS(match); idx++) {
                if (RMATCH_BEG(match, idx) == -1) continue;
                SPLIT_STR(RMATCH_BEG(match, idx), RMATCH_END(match, idx) - RMATCH_BEG(match, idx));
            }
            if (!NIL_P(limit) && lim <= ++i) break;
        }
#endif
        if (match) rb_match_unbusy(match);
    }
    if (RSTRING_LEN(str) > 0 && (!NIL_P(limit) || RSTRING_LEN(str) > beg || lim < 0)) {
        SPLIT_STR(beg, RSTRING_LEN(str)-beg);
    }

    return result ? result : str;
}

VALUE
rb_str_split(VALUE str, const char *sep0)
{
    VALUE sep;

    StringValue(str);
    sep = rb_str_new_cstr(sep0);
    return rb_str_split_m(1, &sep, str);
}

#define WANTARRAY(m, size) (!rb_block_given_p() ? rb_ary_new_capa(size) : 0)

static inline int
enumerator_element(VALUE ary, VALUE e)
{
    if (ary) {
        rb_ary_push(ary, e);
        return 0;
    }
    else {
        rb_yield(e);
        return 1;
    }
}

#define ENUM_ELEM(ary, e) enumerator_element(ary, e)

static const char *
chomp_newline(const char *p, const char *e, rb_encoding *enc)
{
    const char *prev = rb_enc_prev_char(p, e, e, enc);
    if (rb_enc_is_newline(prev, e, enc)) {
        e = prev;
        prev = rb_enc_prev_char(p, e, e, enc);
        if (prev && rb_enc_ascget(prev, e, NULL, enc) == '\r')
            e = prev;
    }
    return e;
}

static VALUE
get_rs(void)
{
    VALUE rs = rb_rs;
    if (!NIL_P(rs) &&
        (!RB_TYPE_P(rs, T_STRING) ||
         RSTRING_LEN(rs) != 1 ||
         RSTRING_PTR(rs)[0] != '\n')) {
        rb_category_warn(RB_WARN_CATEGORY_DEPRECATED, "$/ is set to non-default value");
    }
    return rs;
}

#define rb_rs get_rs()

static VALUE
rb_str_enumerate_lines(int argc, VALUE *argv, VALUE str, VALUE ary)
{
    rb_encoding *enc;
    VALUE line, rs, orig = str, opts = Qnil, chomp = Qfalse;
    const char *pend, *subptr, *subend, *rsptr, *hit, *adjusted, *search;
    rb_len_t pos, rslen;
    int rsnewline = 0;

    if (rb_scan_args(argc, argv, "01:", &rs, &opts) == 0)
        rs = rb_rs;
    if (!NIL_P(opts)) {
        static ID keywords[1];
        if (!keywords[0]) {
            keywords[0] = rb_intern_const("chomp");
        }
        rb_get_kwargs(opts, keywords, 0, 1, &chomp);
        chomp = (!UNDEF_P(chomp) && RTEST(chomp));
    }

    if (NIL_P(rs)) {
        if (!ENUM_ELEM(ary, str)) {
            return ary;
        }
        else {
            return orig;
        }
    }

    if (!RSTRING_LEN(str)) goto end;
    str = rb_str_new_frozen(str);
    const char *const ptr = subptr = RSTRING_PTR(str);
    const rb_len_t len = RSTRING_LEN(str);
    pend = RSTRING_END(str);
    StringValue(rs);
    rslen = RSTRING_LEN(rs);

    if (rs == rb_default_rs)
        enc = rb_enc_get(str);
    else
        enc = rb_enc_check(str, rs);

    if (rslen == 0) {
        /* paragraph mode */
        int n;
        const char *eol = NULL;
        subend = subptr;
        while (subend < pend) {
            rb_len_t chomp_rslen = 0;
            do {
                if (rb_enc_ascget(subend, pend, &n, enc) != '\r')
                    n = 0;
                rslen = n + rb_enc_mbclen(subend + n, pend, enc);
                if (rb_enc_is_newline(subend + n, pend, enc)) {
                    if (eol == subend) break;
                    subend += rslen;
                    if (subptr) {
                        eol = subend;
                        chomp_rslen = -rslen;
                    }
                }
                else {
                    if (!subptr) subptr = subend;
                    subend += rslen;
                }
                rslen = 0;
            } while (subend < pend);
            if (!subptr) break;
            if (rslen == 0) chomp_rslen = 0;
            line = rb_str_subseq(str, subptr - ptr,
                                 subend - subptr + (chomp ? chomp_rslen : rslen));
            if (ENUM_ELEM(ary, line)) {
                str_mod_check(str, ptr, len);
            }
            subptr = eol = NULL;
        }
        goto end;
    }
    else {
        rsptr = RSTRING_PTR(rs);
        if (RSTRING_LEN(rs) == rb_enc_mbminlen(enc) &&
            rb_enc_is_newline(rsptr, rsptr + RSTRING_LEN(rs), enc)) {
            rsnewline = 1;
        }
    }

    if ((rs == rb_default_rs) && !rb_enc_asciicompat(enc)) {
        rs = rb_str_new(rsptr, rslen);
        rs = rb_str_encode(rs, rb_enc_from_encoding(enc), 0, Qnil);
        rsptr = RSTRING_PTR(rs);
        rslen = RSTRING_LEN(rs);
    }

    search = subptr;
    while (search < pend) {
        pos = rb_memsearch(rsptr, rslen, search, pend - search, enc);
        if (pos < 0) break;
        hit = search + pos;
        adjusted = rb_enc_right_char_head(search, hit, pend, enc);
        if (hit != adjusted) {
            /* false hit inside a character: resume the search, keep the line start */
            search = adjusted;
            continue;
        }
        subend = hit += rslen;
        if (chomp) {
            if (rsnewline) {
                subend = chomp_newline(subptr, subend, enc);
            }
            else {
                subend -= rslen;
            }
        }
        line = rb_str_subseq(str, subptr - ptr, subend - subptr);
        if (ENUM_ELEM(ary, line)) {
            str_mod_check(str, ptr, len);
            str_mod_check(rs, rsptr, rslen);
        }
        subptr = search = hit;
    }

    if (subptr < pend) {
        if (chomp) {
            if (rsnewline) {
                pend = chomp_newline(subptr, pend, enc);
            }
            else if (pend - subptr >= rslen &&
                     memcmp(pend - rslen, rsptr, rslen) == 0 &&
                     at_char_boundary(subptr, pend - rslen, pend, enc)) {
                pend -= rslen;
            }
        }
        line = rb_str_subseq(str, subptr - ptr, pend - subptr);
        ENUM_ELEM(ary, line);
        RB_GC_GUARD(str);
    }

  end:
    if (ary)
        return ary;
    else
        return orig;
}

/*
 *  call-seq:
 *    each_line(record_separator = $/, chomp: false) {|substring| ... } -> self
 *    each_line(record_separator = $/, chomp: false)                    -> enumerator
 *
 *  With a block given, forms the substrings (lines)
 *  that are the result of splitting +self+
 *  at each occurrence of the given +record_separator+;
 *  passes each line to the block;
 *  returns +self+.
 *
 *  With the default +record_separator+:
 *
 *    $/ # => "\n"
 *    s = <<~EOT
 *    This is the first line.
 *    This is line two.
 *
 *    This is line four.
 *    This is line five.
 *    EOT
 *    s.each_line {|line| p line }
 *
 *  Output:
 *
 *    "This is the first line.\n"
 *    "This is line two.\n"
 *    "\n"
 *    "This is line four.\n"
 *    "This is line five.\n"
 *
 *  With a different +record_separator+:
 *
 *    record_separator = ' is '
 *    s.each_line(record_separator) {|line| p line }
 *
 *  Output:
 *
 *    "This is "
 *    "the first line.\nThis is "
 *    "line two.\n\nThis is "
 *    "line four.\nThis is "
 *    "line five.\n"
 *
 *  With +chomp+ as +true+, removes the trailing +record_separator+ from each line:
 *
 *    s.each_line(chomp: true) {|line| p line }
 *
 *  Output:
 *
 *    "This is the first line."
 *    "This is line two."
 *    ""
 *    "This is line four."
 *    "This is line five."
 *
 *  With an empty string as +record_separator+,
 *  forms and passes "paragraphs" by splitting at each occurrence
 *  of two or more newlines:
 *
 *    record_separator = ''
 *    s.each_line(record_separator) {|line| p line }
 *
 *  Output:
 *
 *    "This is the first line.\nThis is line two.\n\n"
 *    "This is line four.\nThis is line five.\n"
 *
 *  With no block given, returns an enumerator.
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_each_line(int argc, VALUE *argv, VALUE str)
{
    RETURN_SIZED_ENUMERATOR(str, argc, argv, 0);
    return rb_str_enumerate_lines(argc, argv, str, 0);
}

/*
 *  call-seq:
 *    lines(record_separator = $/, chomp: false) -> array_of_strings
 *
 *  Returns substrings ("lines") of +self+
 *  according to the given arguments:
 *
 *    s = <<~EOT
 *    This is the first line.
 *    This is line two.
 *
 *    This is line four.
 *    This is line five.
 *    EOT
 *
 *  With the default argument values:
 *
 *    $/ # => "\n"
 *    s.lines
 *    # =>
 *    ["This is the first line.\n",
 *     "This is line two.\n",
 *     "\n",
 *     "This is line four.\n",
 *     "This is line five.\n"]
 *
 *  With a different +record_separator+:
 *
 *    record_separator = ' is '
 *    s.lines(record_separator)
 *    # =>
 *    ["This is ",
 *     "the first line.\nThis is ",
 *     "line two.\n\nThis is ",
 *     "line four.\nThis is ",
 *     "line five.\n"]
 *
 *  With keyword argument +chomp+ as +true+,
 *  removes the trailing newline from each line:
 *
 *    s.lines(chomp: true)
 *    # =>
 *    ["This is the first line.",
 *     "This is line two.",
 *     "",
 *     "This is line four.",
 *     "This is line five."]
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 */

static VALUE
rb_str_lines(int argc, VALUE *argv, VALUE str)
{
    VALUE ary = WANTARRAY("lines", 0);
    return rb_str_enumerate_lines(argc, argv, str, ary);
}

static VALUE
rb_str_each_byte_size(VALUE str, VALUE args, VALUE eobj)
{
    return LEN2NUM(RSTRING_LEN(str));
}

static VALUE
rb_str_enumerate_bytes(VALUE str, VALUE ary)
{
    rb_len_t i;

    for (i=0; i<RSTRING_LEN(str); i++) {
        ENUM_ELEM(ary, INT2FIX((unsigned char)RSTRING_PTR(str)[i]));
    }
    if (ary)
        return ary;
    else
        return str;
}

/*
 *  call-seq:
 *    each_byte {|byte| ... } -> self
 *    each_byte               -> enumerator
 *
 *  With a block given, calls the block with each successive byte from +self+;
 *  returns +self+:
 *
 *    a = []
 *    'hello'.each_byte {|byte| a.push(byte) }     # Five 1-byte characters.
 *    a # => [104, 101, 108, 108, 111]
 *    a = []
 *    'こんにちは'.each_byte {|byte| a.push(byte) }  # Five 3-byte characters.
 *    a # => [227, 129, 147, 227, 130, 147, 227, 129, 171, 227, 129, 161, 227, 129, 175]
 *
 *  With no block given, returns an enumerator.
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_each_byte(VALUE str)
{
    RETURN_SIZED_ENUMERATOR(str, 0, 0, rb_str_each_byte_size);
    return rb_str_enumerate_bytes(str, 0);
}

/*
 *  call-seq:
 *    bytes -> array_of_bytes
 *
 *  Returns an array of the bytes in +self+:
 *
 *    'hello'.bytes  # => [104, 101, 108, 108, 111]
 *    'こんにちは'.bytes
 *    # => [227, 129, 147, 227, 130, 147, 227, 129, 171, 227, 129, 161, 227, 129, 175]
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_bytes(VALUE str)
{
    VALUE ary = WANTARRAY("bytes", RSTRING_LEN(str));
    return rb_str_enumerate_bytes(str, ary);
}

static VALUE
rb_str_each_char_size(VALUE str, VALUE args, VALUE eobj)
{
    return rb_str_length(str);
}

static VALUE
rb_str_enumerate_chars(VALUE str, VALUE ary)
{
    VALUE orig = str;
    rb_len_t i, len, n;
    const char *ptr;
    rb_encoding *enc;

    str = rb_str_new_frozen(str);
    ptr = RSTRING_PTR(str);
    len = RSTRING_LEN(str);
    enc = rb_enc_get(str);

    if (ENC_CODERANGE_CLEAN_P(ENC_CODERANGE(str))) {
        for (i = 0; i < len; i += n) {
            n = rb_enc_fast_mbclen(ptr + i, ptr + len, enc);
            ENUM_ELEM(ary, rb_str_subseq(str, i, n));
        }
    }
    else {
        for (i = 0; i < len; i += n) {
            n = rb_enc_mbclen(ptr + i, ptr + len, enc);
            ENUM_ELEM(ary, rb_str_subseq(str, i, n));
        }
    }
    RB_GC_GUARD(str);
    if (ary)
        return ary;
    else
        return orig;
}

/*
 *  call-seq:
 *    each_char {|char| ... } -> self
 *    each_char            -> enumerator
 *
 *  With a block given, calls the block with each successive character from +self+;
 *  returns +self+:
 *
 *    a = []
 *    'hello'.each_char do |char|
 *      a.push(char)
 *    end
 *    a # => ["h", "e", "l", "l", "o"]
 *    a = []
 *    'こんにちは'.each_char do |char|
 *      a.push(char)
 *    end
 *    a # => ["こ", "ん", "に", "ち", "は"]
 *
 *  With no block given, returns an enumerator.
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_each_char(VALUE str)
{
    RETURN_SIZED_ENUMERATOR(str, 0, 0, rb_str_each_char_size);
    return rb_str_enumerate_chars(str, 0);
}

/*
 *  call-seq:
 *    chars -> array_of_characters
 *
 *  Returns an array of the characters in +self+:
 *
 *    'hello'.chars     # => ["h", "e", "l", "l", "o"]
 *    'こんにちは'.chars # => ["こ", "ん", "に", "ち", "は"]
 *    ''.chars          # => []
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_chars(VALUE str)
{
    VALUE ary = WANTARRAY("chars", rb_str_strlen(str));
    return rb_str_enumerate_chars(str, ary);
}

static VALUE
rb_str_enumerate_codepoints(VALUE str, VALUE ary)
{
    VALUE orig = str;
    int n;
    unsigned int c;
    const char *ptr, *end;
    rb_encoding *enc;
    int enc_asciicompat;

    if (single_byte_optimizable(str))
        return rb_str_enumerate_bytes(str, ary);

    str = rb_str_new_frozen(str);
    ptr = RSTRING_PTR(str);
    end = RSTRING_END(str);
    enc = STR_ENC_GET(str);
    enc_asciicompat = rb_enc_asciicompat(enc);

    while (ptr < end) {
        /* Fast path: ASCII byte in an ASCII-compatible encoding is its own codepoint;
         * skip rb_enc_codepoint_len and return the byte directly.
         */
        n = 1;
        c = (enc_asciicompat && ISASCII(*ptr)) ?
            (unsigned char)*ptr : rb_enc_codepoint_len(ptr, end, &n, enc);
        ENUM_ELEM(ary, UINT2NUM(c));
        ptr += n;
    }
    RB_GC_GUARD(str);
    if (ary)
        return ary;
    else
        return orig;
}

/*
 *  call-seq:
 *    each_codepoint {|codepoint| ... } -> self
 *    each_codepoint                  -> enumerator
 *
 *  With a block given, calls the block with each successive codepoint from +self+;
 *  each {codepoint}[https://en.wikipedia.org/wiki/Code_point] is the integer value for a character;
 *  returns +self+:
 *
 *    a = []
 *    'hello'.each_codepoint do |codepoint|
 *      a.push(codepoint)
 *    end
 *    a # => [104, 101, 108, 108, 111]
 *    a = []
 *    'こんにちは'.each_codepoint do |codepoint|
 *      a.push(codepoint)
 *    end
 *    a # => [12371, 12435, 12395, 12385, 12399]
 *
 *  With no block given, returns an enumerator.
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_each_codepoint(VALUE str)
{
    RETURN_SIZED_ENUMERATOR(str, 0, 0, rb_str_each_char_size);
    return rb_str_enumerate_codepoints(str, 0);
}

/*
 *  call-seq:
 *    codepoints -> array_of_integers
 *
 *  Returns an array of the codepoints in +self+;
 *  each codepoint is the integer value for a character:
 *
 *    'hello'.codepoints     # => [104, 101, 108, 108, 111]
 *    'こんにちは'.codepoints # => [12371, 12435, 12395, 12385, 12399]
 *    ''.codepoints          # => []
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_codepoints(VALUE str)
{
    VALUE ary = WANTARRAY("codepoints", rb_str_strlen(str));
    return rb_str_enumerate_codepoints(str, ary);
}

static regex_t *
get_reg_grapheme_cluster(rb_encoding *enc)
{
    int encidx = rb_enc_to_index(enc);

    const OnigUChar source_ascii[] = "\\X";
    const OnigUChar *source = source_ascii;
    size_t source_len = sizeof(source_ascii) - 1;

    switch (encidx) {
#define CHARS_16BE(x) (OnigUChar)((x)>>8), (OnigUChar)(x)
#define CHARS_16LE(x) (OnigUChar)(x), (OnigUChar)((x)>>8)
#define CHARS_32BE(x) CHARS_16BE((x)>>16), CHARS_16BE(x)
#define CHARS_32LE(x) CHARS_16LE(x), CHARS_16LE((x)>>16)
#define CASE_UTF(e) \
      case ENCINDEX_UTF_##e: { \
        static const OnigUChar source_UTF_##e[] = {CHARS_##e('\\'), CHARS_##e('X')}; \
        source = source_UTF_##e; \
        source_len = sizeof(source_UTF_##e); \
        break; \
      }
        CASE_UTF(16BE); CASE_UTF(16LE); CASE_UTF(32BE); CASE_UTF(32LE);
#undef CASE_UTF
#undef CHARS_16BE
#undef CHARS_16LE
#undef CHARS_32BE
#undef CHARS_32LE
    }

    regex_t *reg_grapheme_cluster;
    OnigErrorInfo einfo;
    int r = onig_new(&reg_grapheme_cluster, source, source + source_len,
                        ONIG_OPTION_DEFAULT, enc, OnigDefaultSyntax, &einfo);
    if (r) {
        UChar message[ONIG_MAX_ERROR_MESSAGE_LEN];
        onig_error_code_to_str(message, r, &einfo);
        rb_fatal("cannot compile grapheme cluster regexp: %s", (char *)message);
    }

    return reg_grapheme_cluster;
}

static regex_t *
get_cached_reg_grapheme_cluster(rb_encoding *enc)
{
    int encidx = rb_enc_to_index(enc);
    static regex_t *reg_grapheme_cluster_utf8 = NULL;

    if (encidx == rb_utf8_encindex()) {
        regex_t *reg = RUBY_ATOMIC_PTR_LOAD(reg_grapheme_cluster_utf8);
        if (!reg) {
            reg = get_reg_grapheme_cluster(enc);
            regex_t *prev = RUBY_ATOMIC_PTR_CAS(reg_grapheme_cluster_utf8, NULL, reg);
            if (prev) {
                onig_free(reg);
                reg = prev;
            }
        }

        return reg;
    }

    return NULL;
}

/*
 * The keyword argument unicode_consistent: in `opts` (nil for none), which
 * Onigmo ignores, or the magic comment of the caller without it. `opts` is not
 * modified, as an enumerator keeps it.
 */
static bool
str_unicode_consistent_from_opts(VALUE opts, rb_encoding *enc)
{
    static ID keywords[1];

    if (NIL_P(opts)) return str_caller_unicode_consistent_p(enc);
    if (!keywords[0]) {
        keywords[0] = rb_intern_const("unicode_consistent");
    }
    rb_get_kwargs(opts, keywords, 0, 1, NULL);
    VALUE value = rb_hash_lookup2(opts, ID2SYM(keywords[0]), Qundef);
    if (UNDEF_P(value)) return str_caller_unicode_consistent_p(enc);
    return rb_bool_expected(value, "unicode_consistent", TRUE);
}

static VALUE
rb_str_each_grapheme_cluster_size(VALUE str, VALUE args, VALUE eobj)
{
    size_t grapheme_cluster_count = 0;
    rb_encoding *enc = get_encoding(str);
    const char *ptr, *end;
    VALUE opts = Qnil;

    if (RTEST(args)) {
        rb_scan_args_kw(RB_SCAN_ARGS_LAST_HASH_KEYWORDS, RARRAY_LENINT(args), RARRAY_CONST_PTR(args), "0:", &opts);
    }

#ifdef USE_NARAKU
    /* The boundaries of the grapheme clusters by Naraku, without a regexp:
     * as \X (CR LF or one character in a non-Unicode encoding). */
    const nk_encoding_t *nk = enc->naraku_encoding;
    nk_charset_mode_t mode = str_unicode_consistent_from_opts(opts, enc) ? NK_CHARSET_CONSISTENT : NK_CHARSET_COMPAT;
    if (nk && !rb_enc_unicode_p(enc) && mode == NK_CHARSET_COMPAT) {
        /* Naraku counts the characters and the pairs CR LF without a scan of
         * the clusters, as fast as the length: no interrupt check. A string
         * known to be ASCII has a character per byte, as in US-ASCII, so
         * that only the pairs CR LF are counted. */
        if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT) nk = &nk_encoding_us_ascii;
        return SIZET2NUM(nk_encoding_grapheme_count(nk, NK_CHARSET_COMPAT, (const uint8_t *)RSTRING_PTR(str), RSTRING_LEN(str)));
    }
    if (nk) {
        /* the interrupt checks may run other threads that modify str */
        str = rb_str_new_frozen(str);
        const uint8_t *p = (const uint8_t *)RSTRING_PTR(str);
        size_t n = RSTRING_LEN(str);
        nk_grapheme_state_t state = NK_GRAPHEME_STATE_INIT;
        size_t check_at = NARAKU_GRAPHEME_INTERRUPT_BYTES;
        for (size_t i = 0; i < n; grapheme_cluster_count++) {
            i += nk_encoding_grapheme_next_inline(nk, mode, &state, p + i, n - i);
            if (i >= check_at) {
                rb_thread_check_ints();
                check_at = i + NARAKU_GRAPHEME_INTERRUPT_BYTES;
            }
        }
        RB_GC_GUARD(str);
        return SIZET2NUM(grapheme_cluster_count);
    }
#else
    str_unicode_consistent_from_opts(opts, enc);
#endif

    if (!rb_enc_unicode_p(enc)) {
        return rb_str_length(str);
    }

    bool cached_reg_grapheme_cluster = true;
    regex_t *reg_grapheme_cluster = get_cached_reg_grapheme_cluster(enc);
    if (!reg_grapheme_cluster) {
        reg_grapheme_cluster = get_reg_grapheme_cluster(enc);
        cached_reg_grapheme_cluster = false;
    }

    /* interrupt checks in onig_match may run other threads that modify str */
    str = rb_str_new_frozen(str);
    ptr = RSTRING_PTR(str);
    end = RSTRING_END(str);

    while (ptr < end) {
        OnigPosition len = onig_match(reg_grapheme_cluster,
                                      (const OnigUChar *)ptr, (const OnigUChar *)end,
                                      (const OnigUChar *)ptr, NULL, 0);
        if (len <= 0) break;
        grapheme_cluster_count++;
        ptr += len;
    }

    if (!cached_reg_grapheme_cluster) {
        onig_free(reg_grapheme_cluster);
    }

    RB_GC_GUARD(str);
    return SIZET2NUM(grapheme_cluster_count);
}

struct enumerate_grapheme_clusters_args {
    VALUE str;
    VALUE ary;
    regex_t *reg_grapheme_cluster;
};

static VALUE
enumerate_grapheme_clusters(VALUE v)
{
    struct enumerate_grapheme_clusters_args *args = (struct enumerate_grapheme_clusters_args *)v;
    VALUE str = args->str;
    const char *ptr0, *ptr, *end;

    ptr0 = ptr = RSTRING_PTR(str);
    end = RSTRING_END(str);

    while (ptr < end) {
        OnigPosition len = onig_match(args->reg_grapheme_cluster,
                                      (const OnigUChar *)ptr, (const OnigUChar *)end,
                                      (const OnigUChar *)ptr, NULL, 0);
        if (len <= 0) break;
        ENUM_ELEM(args->ary, rb_str_subseq(str, ptr-ptr0, len));
        ptr += len;
    }

    return Qnil;
}

static VALUE
free_reg_grapheme_cluster(VALUE reg_grapheme_cluster)
{
    onig_free((regex_t *)reg_grapheme_cluster);
    return Qnil;
}

static VALUE
rb_str_enumerate_grapheme_clusters(VALUE str, VALUE ary, VALUE opts)
{
    VALUE orig = str;
    rb_encoding *enc = get_encoding(str);

#ifdef USE_NARAKU
    /* The boundaries of the grapheme clusters by Naraku, without a regexp:
     * as \X (CR LF or one character in a non-Unicode encoding). */
    const nk_encoding_t *nk = enc->naraku_encoding;
    nk_charset_mode_t mode = str_unicode_consistent_from_opts(opts, enc) ? NK_CHARSET_CONSISTENT : NK_CHARSET_COMPAT;
    if (nk) {
        /* the block and the interrupt checks may modify str */
        str = rb_str_new_frozen(str);
        const uint8_t *p = (const uint8_t *)RSTRING_PTR(str);
        size_t n = RSTRING_LEN(str);
        nk_grapheme_state_t state = NK_GRAPHEME_STATE_INIT;
        size_t check_at = NARAKU_GRAPHEME_INTERRUPT_BYTES;
        for (size_t i = 0; i < n;) {
            size_t len = nk_encoding_grapheme_next_inline(nk, mode, &state, p + i, n - i);
            ENUM_ELEM(ary, rb_str_subseq(str, i, len));
            i += len;
            if (i >= check_at) {
                rb_thread_check_ints();
                check_at = i + NARAKU_GRAPHEME_INTERRUPT_BYTES;
            }
        }
        RB_GC_GUARD(str);
        return ary ? ary : orig;
    }
#else
    str_unicode_consistent_from_opts(opts, enc);
#endif

    if (!rb_enc_unicode_p(enc)) {
        return rb_str_enumerate_chars(str, ary);
    }

    /* the block and interrupt checks in onig_match may modify str */
    str = rb_str_new_frozen(str);

    struct enumerate_grapheme_clusters_args args = {
        .str = str,
        .ary = ary,
        .reg_grapheme_cluster = get_cached_reg_grapheme_cluster(enc),
    };

    if (args.reg_grapheme_cluster) {
        enumerate_grapheme_clusters((VALUE)&args);
    }
    else {
        /* The regexp is not cached, so it must be freed even if the block
         * breaks or raises. */
        args.reg_grapheme_cluster = get_reg_grapheme_cluster(enc);

        rb_ensure(enumerate_grapheme_clusters, (VALUE)&args,
                  free_reg_grapheme_cluster, (VALUE)args.reg_grapheme_cluster);
    }

    RB_GC_GUARD(str);
    if (ary)
        return ary;
    else
        return orig;
}

/*
 *  call-seq:
 *    each_grapheme_cluster(unicode_consistent: false) {|grapheme_cluster| ... } -> self
 *    each_grapheme_cluster(unicode_consistent: false)                          -> enumerator
 *
 *  With a block given, calls the given block with each successive grapheme cluster from +self+
 *  (see {Unicode Grapheme Cluster Boundaries}[https://www.unicode.org/reports/tr29/#Grapheme_Cluster_Boundaries]);
 *  returns +self+:
 *
 *    a = []
 *    'hello'.each_grapheme_cluster do |grapheme_cluster|
 *      a.push(grapheme_cluster)
 *    end
 *    a  # => ["h", "e", "l", "l", "o"]
 *
 *    a = []
 *    'こんにちは'.each_grapheme_cluster do |grapheme_cluster|
 *      a.push(grapheme_cluster)
 *    end
 *    a # => ["こ", "ん", "に", "ち", "は"]
 *
 *  With no block given, returns an enumerator.
 *
 *  For +unicode_consistent+, see String#grapheme_clusters.
 *
 *  Related: see {Iterating}[rdoc-ref:String@Iterating].
 *
 */

static VALUE
rb_str_each_grapheme_cluster(int argc, VALUE *argv, VALUE str)
{
    VALUE opts;
    rb_encoding *enc = get_encoding(str);

    rb_scan_args(argc, argv, "0:", &opts);
    str_unicode_consistent_from_opts(opts, enc);
    if (!rb_block_given_p()) {
        VALUE enumerator = SIZED_ENUMERATOR_KW(str, argc, argv, rb_str_each_grapheme_cluster_size, rb_keyword_given_p());
#ifdef USE_NARAKU
        rb_enumerator_set_regexp_feature_set(enumerator, str_enc_unicode_consistent_matters_p(enc) ? rb_caller_regexp_feature_set() : 0);
#endif
        return enumerator;
    }
    return rb_str_enumerate_grapheme_clusters(str, 0, opts);
}

/*
 *  call-seq:
 *    grapheme_clusters(unicode_consistent: false) -> array_of_grapheme_clusters
 *
 *  Returns an array of the grapheme clusters in +self+
 *  (see {Unicode Grapheme Cluster Boundaries}[https://www.unicode.org/reports/tr29/#Grapheme_Cluster_Boundaries]):
 *
 *    s = "ä-pqr-b̈-xyz-c̈"
 *    s.size                   # => 16
 *    s.bytesize               # => 19
 *    s.grapheme_clusters.size # => 13
 *    s.grapheme_clusters
 *    # => ["ä", "-", "p", "q", "r", "-", "b̈", "-", "x", "y", "z", "-", "c̈"]
 *
 *  Details:
 *
 *    s = "ä"
 *    s.grapheme_clusters             # => ["ä"]           # One grapheme cluster.
 *    s.bytes                         # => [97, 204, 136]  # Three bytes.
 *    s.chars                         # => ["a", "̈"]       # Two characters.
 *    s.chars.map {|char| char.ord }  # => [97, 776]       # Their values.
 *
 *  In an encoding that is not Unicode, a grapheme cluster is CR LF or one character;
 *  with <tt>unicode_consistent: true</tt>, the boundaries are those of the characters
 *  mapped to Unicode:
 *
 *    s = "ｶﾞ".encode('Shift_JIS') # Halfwidth "ｶ" and the voiced sound mark.
 *    s.grapheme_clusters.size                           # => 2
 *    s.grapheme_clusters(unicode_consistent: true).size # => 1
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_grapheme_clusters(int argc, VALUE *argv, VALUE str)
{
    VALUE opts;

    rb_scan_args(argc, argv, "0:", &opts);
    VALUE ary = WANTARRAY("grapheme_clusters", rb_str_strlen(str));
    return rb_str_enumerate_grapheme_clusters(str, ary, opts);
}

static rb_len_t
chopped_length(VALUE str)
{
    rb_encoding *enc = STR_ENC_GET(str);
    const char *p, *p2, *beg, *end;

    beg = RSTRING_PTR(str);
    end = beg + RSTRING_LEN(str);
    if (beg >= end) return 0;
    p = rb_enc_prev_char(beg, end, end, enc);
    if (!p) return 0;
    if (p > beg && rb_enc_ascget(p, end, 0, enc) == '\n') {
        p2 = rb_enc_prev_char(beg, p, end, enc);
        if (p2 && rb_enc_ascget(p2, end, 0, enc) == '\r') p = p2;
    }
    return p - beg;
}

/*
 *  call-seq:
 *    chop! -> self or nil
 *
 *  Like String#chop, except that:
 *
 *  - Removes trailing characters from +self+ (not from a copy of +self+).
 *  - Returns +self+ if any characters are removed, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_chop_bang(VALUE str)
{
    str_modify_keep_cr(str);
    if (RSTRING_LEN(str) > 0) {
        rb_len_t len;
        len = chopped_length(str);
        STR_SET_LEN(str, len);
        TERM_FILL(&RSTRING_PTR(str)[len], TERM_LEN(str));
        if (ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) {
            ENC_CODERANGE_CLEAR(str);
        }
        return str;
    }
    return Qnil;
}


/*
 *  call-seq:
 *    chop -> new_string
 *
 *  Returns a new string copied from +self+, with trailing characters possibly removed.
 *
 *  Removes <tt>"\r\n"</tt> if those are the last two characters.
 *
 *    "abc\r\n".chop      # => "abc"
 *    "こんにちは\r\n".chop # => "こんにちは"
 *
 *  Otherwise removes the last character if it exists.
 *
 *    'abcd'.chop     # => "abc"
 *    'こんにちは'.chop # => "こんにち"
 *    ''.chop         # => ""
 *
 *  If you only need to remove the newline separator at the end of the string,
 *  String#chomp is a better alternative.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_chop(VALUE str)
{
    return rb_str_subseq(str, 0, chopped_length(str));
}

static rb_len_t
smart_chomp(VALUE str, const char *e, const char *p)
{
    rb_encoding *enc = rb_enc_get(str);
    if (rb_enc_mbminlen(enc) > 1) {
        /* a receiver shorter than one character has nothing to chomp */
        if (e - p < rb_enc_mbminlen(enc)) return e - p;
        const char *pp = rb_enc_left_char_head(p, e-rb_enc_mbminlen(enc), e, enc);
        if (rb_enc_is_newline(pp, e, enc)) {
            e = pp;
        }
        pp = e - rb_enc_mbminlen(enc);
        if (pp >= p) {
            pp = rb_enc_left_char_head(p, pp, e, enc);
            if (rb_enc_ascget(pp, e, 0, enc) == '\r') {
                e = pp;
            }
        }
    }
    else {
        switch (*(e-1)) { /* not e[-1] to get rid of VC bug */
          case '\n':
            if (--e > p && *(e-1) == '\r') {
                --e;
            }
            break;
          case '\r':
            --e;
            break;
        }
    }
    return e - p;
}

static rb_len_t
chompped_length(VALUE str, VALUE rs)
{
    rb_encoding *enc;
    int newline;
    const char *pp, *e, *rsptr;
    rb_len_t rslen;
    const char *const p = RSTRING_PTR(str);
    rb_len_t len = RSTRING_LEN(str);

    if (len == 0) return 0;
    e = p + len;
    if (rs == rb_default_rs) {
        return smart_chomp(str, e, p);
    }

    enc = rb_enc_get(str);
    RSTRING_GETMEM(rs, rsptr, rslen);
    if (rslen == 0) {
        if (rb_enc_mbminlen(enc) > 1) {
            while (e - p >= rb_enc_mbminlen(enc)) {
                pp = rb_enc_left_char_head(p, e-rb_enc_mbminlen(enc), e, enc);
                if (!rb_enc_is_newline(pp, e, enc)) break;
                e = pp;
                pp -= rb_enc_mbminlen(enc);
                if (pp >= p) {
                    pp = rb_enc_left_char_head(p, pp, e, enc);
                    if (rb_enc_ascget(pp, e, 0, enc) == '\r') {
                        e = pp;
                    }
                }
            }
        }
        else {
            while (e > p && *(e-1) == '\n') {
                --e;
                if (e > p && *(e-1) == '\r')
                    --e;
            }
        }
        return e - p;
    }
    if (rslen > len) return len;

    enc = rb_enc_get(rs);
    newline = rsptr[rslen-1];
    if (rslen == rb_enc_mbminlen(enc)) {
        if (rslen == 1) {
            if (newline == '\n')
                return smart_chomp(str, e, p);
        }
        else {
            if (rb_enc_is_newline(rsptr, rsptr+rslen, enc))
                return smart_chomp(str, e, p);
        }
    }

    enc = rb_enc_check(str, rs);
    if (is_broken_string(rs)) {
        return len;
    }
    pp = e - rslen;
    if (p[len-1] == newline &&
        (rslen <= 1 ||
         memcmp(rsptr, pp, rslen) == 0)) {
        if (at_char_boundary(p, pp, e, enc))
            return len - rslen;
        RB_GC_GUARD(rs);
    }
    return len;
}

/*!
 * Returns the separator for arguments of rb_str_chomp.
 *
 * @return returns rb_rs ($/) as default, the default value of rb_rs ($/) is "\n".
 */
static VALUE
chomp_rs(int argc, const VALUE *argv)
{
    rb_check_arity(argc, 0, 1);
    if (argc > 0) {
        VALUE rs = argv[0];
        if (!NIL_P(rs)) StringValue(rs);
        return rs;
    }
    else {
        return rb_rs;
    }
}

static VALUE
str_shrink(VALUE str, rb_len_t len)
{
    str_modify_keep_cr(str);
    STR_SET_LEN(str, len);
    TERM_FILL(&RSTRING_PTR(str)[len], TERM_LEN(str));
    if (ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) {
        ENC_CODERANGE_CLEAR(str);
    }
    return str;
}

VALUE
rb_str_chomp_string(VALUE str, VALUE rs)
{
    rb_len_t olen = RSTRING_LEN(str);
    rb_len_t len = chompped_length(str, rs);
    if (len >= olen) return Qnil;
    return str_shrink(str, len);
}

/*
 *  call-seq:
 *    chomp!(line_sep = $/) -> self or nil
 *
 *  Like String#chomp, except that:
 *
 *  - Removes trailing characters from +self+ (not from a copy of +self+).
 *  - Returns +self+ if any characters are removed, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_chomp_bang(int argc, VALUE *argv, VALUE str)
{
    VALUE rs;
    str_modifiable(str);
    if (RSTRING_LEN(str) == 0 && argc < 2) return Qnil;
    rs = chomp_rs(argc, argv);
    if (NIL_P(rs)) return Qnil;
    return rb_str_chomp_string(str, rs);
}


/*
 *  call-seq:
 *    chomp(line_sep = $/) -> new_string
 *
 *  Returns a new string copied from +self+, with trailing characters possibly removed:
 *
 *  When +line_sep+ is <tt>"\n"</tt>, removes the last one or two characters
 *  if they are <tt>"\r"</tt>, <tt>"\n"</tt>, or <tt>"\r\n"</tt>
 *  (but not <tt>"\n\r"</tt>):
 *
 *    $/                    # => "\n"
 *    "abc\r".chomp         # => "abc"
 *    "abc\n".chomp         # => "abc"
 *    "abc\r\n".chomp       # => "abc"
 *    "abc\n\r".chomp       # => "abc\n"
 *    "こんにちは\r\n".chomp  # => "こんにちは"
 *
 *  When +line_sep+ is <tt>''</tt> (an empty string),
 *  removes multiple trailing occurrences of <tt>"\n"</tt> or <tt>"\r\n"</tt>
 *  (but not <tt>"\r"</tt> or <tt>"\n\r"</tt>):
 *
 *    "abc\n\n\n".chomp('')           # => "abc"
 *    "abc\r\n\r\n\r\n".chomp('')     # => "abc"
 *    "abc\n\n\r\n\r\n\n\n".chomp('') # => "abc"
 *    "abc\n\r\n\r\n\r".chomp('')     # => "abc\n\r\n\r\n\r"
 *    "abc\r\r\r".chomp('')           # => "abc\r\r\r"
 *
 *  When +line_sep+ is neither <tt>"\n"</tt> nor <tt>''</tt>,
 *  removes a single trailing line separator if there is one:
 *
 *    'abcd'.chomp('cd')   # => "ab"
 *    'abcdcd'.chomp('cd') # => "abcd"
 *    'abcd'.chomp('xx')   # => "abcd"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_chomp(int argc, VALUE *argv, VALUE str)
{
    VALUE rs = chomp_rs(argc, argv);
    if (NIL_P(rs)) return str_duplicate(rb_cString, str);
    return rb_str_subseq(str, 0, chompped_length(str, rs));
}

static void
tr_setup_table_multi(char table[TR_TABLE_SIZE], VALUE *tablep, VALUE *ctablep,
                     VALUE str, int num_selectors, VALUE *selectors)
{
    int i;

    for (i=0; i<num_selectors; i++) {
        VALUE selector = selectors[i];
        rb_encoding *enc;

        StringValue(selector);
        enc = rb_enc_check(str, selector);
        tr_setup_table(selector, table, i==0, tablep, ctablep, enc);
    }
}

static rb_len_t
lstrip_offset(VALUE str, const char *s, const char *e, rb_encoding *enc)
{
    const char *const start = s;

    if (!s || s >= e) return 0;

    /* remove spaces at head */
    if (single_byte_optimizable(str)) {
        while (s < e && (*s == '\0' || ascii_isspace(*s))) s++;
    }
    else {
        while (s < e) {
            int n;
            unsigned int cc = rb_enc_codepoint_len(s, e, &n, enc);

            if (cc && !rb_isspace(cc)) break;
            s += n;
        }
    }
    return s - start;
}

static rb_len_t
lstrip_offset_table(VALUE str, const char *s, const char *e, rb_encoding *enc,
                    char table[TR_TABLE_SIZE], VALUE del, VALUE nodel)
{
    const char *const start = s;

    if (!s || s >= e) return 0;

    /* remove leading characters in the table */
    while (s < e) {
        int n;
        unsigned int cc = rb_enc_codepoint_len(s, e, &n, enc);

        if (!tr_find(cc, table, del, nodel)) break;
        s += n;
    }
    return s - start;
}

/*
 *  call-seq:
 *    lstrip!(*selectors) -> self or nil
 *
 *  Like String#lstrip, except that:
 *
 *  - Performs stripping in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any characters are stripped, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_lstrip_bang(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    char *start;
    rb_len_t olen, loffset;

    str_modify_keep_cr(str);
    enc = STR_ENC_GET(str);
    RSTRING_GETMEM(str, start, olen);
    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        str_modify_keep_cr(str);
        enc = STR_ENC_GET(str);
        RSTRING_GETMEM(str, start, olen);

        loffset = lstrip_offset_table(str, start, start+olen, enc, table, del, nodel);
    }
    else {
        loffset = lstrip_offset(str, start, start+olen, enc);
    }

    if (loffset > 0) {
        rb_len_t len = olen-loffset;
        memmove(start, start + loffset, len);
        STR_SET_LEN(str, len);
        TERM_FILL(start+len, rb_enc_mbminlen(enc));
        if (argc > 0 && ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) ENC_CODERANGE_CLEAR(str);
        return str;
    }
    return Qnil;
}


/*
 *  call-seq:
 *    lstrip(*selectors) -> new_string
 *
 *  Returns a copy of +self+ with leading whitespace removed;
 *  see {Whitespace in Strings}[rdoc-ref:String@Whitespace+in+Strings]:
 *
 *    whitespace = "\x00\t\n\v\f\r "
 *    s = whitespace + 'abc' + whitespace
 *    # => "\u0000\t\n\v\f\r abc\u0000\t\n\v\f\r "
 *    s.lstrip
 *    # => "abc\u0000\t\n\v\f\r "
 *
 *  If +selectors+ are given, removes characters of +selectors+ from the beginning of +self+:
 *
 *    s = "---abc+++"
 *    s.lstrip("-") # => "abc+++"
 *
 *  +selectors+ must be valid character selectors (see {Character Selectors}[rdoc-ref:character_selectors.rdoc]),
 *  and may use any of its valid forms, including negation, ranges, and escapes:
 *
 *    "01234abc56789".lstrip("0-9") # "abc56789"
 *    "01234abc56789".lstrip("0-9", "^4-6") # "4abc56789"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_lstrip(int argc, VALUE *argv, VALUE str)
{
    const char *start;
    rb_len_t len, loffset;

    RSTRING_GETMEM(str, start, len);
    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        RSTRING_GETMEM(str, start, len);

        loffset = lstrip_offset_table(str, start, start+len, STR_ENC_GET(str), table, del, nodel);
    }
    else {
        loffset = lstrip_offset(str, start, start+len, STR_ENC_GET(str));
    }
    if (loffset <= 0) return str_duplicate(rb_cString, str);
    return rb_str_subseq(str, loffset, len - loffset);
}

static rb_len_t
rstrip_offset(VALUE str, const char *s, const char *e, rb_encoding *enc)
{
    const char *t;

    rb_str_check_dummy_enc(enc);
    if (rb_enc_str_coderange(str) == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eEncCompatError, "invalid byte sequence in %s", rb_enc_name(enc));
    }
    if (!s || s >= e) return 0;
    t = e;

    /* remove trailing spaces or '\0's */
    if (single_byte_optimizable(str)) {
        unsigned char c;
        while (s < t && ((c = *(t-1)) == '\0' || ascii_isspace(c))) t--;
    }
    else {
        const char *tp;

        while ((tp = rb_enc_prev_char(s, t, e, enc)) != NULL) {
            unsigned int c = rb_enc_codepoint(tp, e, enc);
            if (c && !rb_isspace(c)) break;
            t = tp;
        }
    }
    return e - t;
}

static rb_len_t
rstrip_offset_table(VALUE str, const char *s, const char *e, rb_encoding *enc,
                    char table[TR_TABLE_SIZE], VALUE del, VALUE nodel)
{
    const char *t, *tp;

    rb_str_check_dummy_enc(enc);
    if (rb_enc_str_coderange(str) == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eEncCompatError, "invalid byte sequence in %s", rb_enc_name(enc));
    }
    if (!s || s >= e) return 0;
    t = e;

    /* remove trailing characters in the table */
    while ((tp = rb_enc_prev_char(s, t, e, enc)) != NULL) {
        unsigned int c = rb_enc_codepoint(tp, e, enc);
        if (!tr_find(c, table, del, nodel)) break;
        t = tp;
    }

    return e - t;
}

/*
 *  call-seq:
 *    rstrip!(*selectors) -> self or nil
 *
 *  Like String#rstrip, except that:
 *
 *  - Performs stripping in +self+ (not in a copy of +self+).
 *  - Returns +self+ if any characters are stripped, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_rstrip_bang(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    char *start;
    rb_len_t olen, roffset;

    str_modify_keep_cr(str);
    enc = STR_ENC_GET(str);
    RSTRING_GETMEM(str, start, olen);
    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        str_modify_keep_cr(str);
        enc = STR_ENC_GET(str);
        RSTRING_GETMEM(str, start, olen);

        roffset = rstrip_offset_table(str, start, start+olen, enc, table, del, nodel);
    }
    else {
        roffset = rstrip_offset(str, start, start+olen, enc);
    }
    if (roffset > 0) {
        rb_len_t len = olen - roffset;

        STR_SET_LEN(str, len);
        TERM_FILL(start+len, rb_enc_mbminlen(enc));
        if (argc > 0 && ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) ENC_CODERANGE_CLEAR(str);
        return str;
    }
    return Qnil;
}


/*
 *  call-seq:
 *    rstrip(*selectors) -> new_string
 *
 *  Returns a copy of +self+ with trailing whitespace removed;
 *  see {Whitespace in Strings}[rdoc-ref:String@Whitespace+in+Strings]:
 *
 *    whitespace = "\x00\t\n\v\f\r "
 *    s = whitespace + 'abc' + whitespace
 *    s        # => "\u0000\t\n\v\f\r abc\u0000\t\n\v\f\r "
 *    s.rstrip # => "\u0000\t\n\v\f\r abc"
 *
 *  If +selectors+ are given, removes characters of +selectors+ from the end of +self+:
 *
 *    s = "---abc+++"
 *    s.rstrip("+") # => "---abc"
 *
 *  +selectors+ must be valid character selectors (see {Character Selectors}[rdoc-ref:character_selectors.rdoc]),
 *  and may use any of its valid forms, including negation, ranges, and escapes:
 *
 *    "01234abc56789".rstrip("0-9") # "01234abc"
 *    "01234abc56789".rstrip("0-9", "^4-6") # "01234abc56"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_rstrip(int argc, VALUE *argv, VALUE str)
{
    rb_encoding *enc;
    const char *start;
    rb_len_t olen, roffset;

    enc = STR_ENC_GET(str);
    RSTRING_GETMEM(str, start, olen);
    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        enc = STR_ENC_GET(str);

        RSTRING_GETMEM(str, start, olen);
        roffset = rstrip_offset_table(str, start, start+olen, enc, table, del, nodel);
    }
    else {
        roffset = rstrip_offset(str, start, start+olen, enc);
    }
    if (roffset <= 0) return str_duplicate(rb_cString, str);
    return rb_str_subseq(str, 0, olen-roffset);
}


/*
 *  call-seq:
 *    strip!(*selectors) -> self or nil
 *
 *  Like String#strip, except that:
 *
 *  - Any modifications are made to +self+.
 *  - Returns +self+ if any modification are made, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_strip_bang(int argc, VALUE *argv, VALUE str)
{
    char *start;
    rb_len_t olen, loffset, roffset;
    rb_encoding *enc;

    str_modify_keep_cr(str);
    enc = STR_ENC_GET(str);
    RSTRING_GETMEM(str, start, olen);

    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        str_modify_keep_cr(str);
        enc = STR_ENC_GET(str);
        RSTRING_GETMEM(str, start, olen);

        loffset = lstrip_offset_table(str, start, start+olen, enc, table, del, nodel);
        roffset = rstrip_offset_table(str, start+loffset, start+olen, enc, table, del, nodel);
    }
    else {
        loffset = lstrip_offset(str, start, start+olen, enc);
        roffset = rstrip_offset(str, start+loffset, start+olen, enc);
    }

    if (loffset > 0 || roffset > 0) {
        rb_len_t len = olen-roffset;
        if (loffset > 0) {
            len -= loffset;
            memmove(start, start + loffset, len);
        }
        STR_SET_LEN(str, len);
        TERM_FILL(start+len, rb_enc_mbminlen(enc));
        if (argc > 0 && ENC_CODERANGE(str) != ENC_CODERANGE_7BIT) ENC_CODERANGE_CLEAR(str);
        return str;
    }
    return Qnil;
}


/*
 *  call-seq:
 *    strip(*selectors) -> new_string
 *
 *  Returns a copy of +self+ with leading and trailing whitespace removed;
 *  see {Whitespace in Strings}[rdoc-ref:String@Whitespace+in+Strings]:
 *
 *    whitespace = "\x00\t\n\v\f\r "
 *    s = whitespace + 'abc' + whitespace
 *    # => "\u0000\t\n\v\f\r abc\u0000\t\n\v\f\r "
 *    s.strip # => "abc"
 *
 *  If +selectors+ are given, removes characters of +selectors+ from both ends of +self+:
 *
 *    s = "---abc+++"
 *    s.strip("-+") # => "abc"
 *    s.strip("+-") # => "abc"
 *
 *  +selectors+ must be valid character selectors (see {Character Selectors}[rdoc-ref:character_selectors.rdoc]),
 *  and may use any of its valid forms, including negation, ranges, and escapes:
 *
 *    "01234abc56789".strip("0-9") # "abc"
 *    "01234abc56789".strip("0-9", "^4-6") # "4abc56"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 */

static VALUE
rb_str_strip(int argc, VALUE *argv, VALUE str)
{
    const char *start;
    rb_len_t olen, loffset, roffset;
    rb_encoding *enc = STR_ENC_GET(str);

    RSTRING_GETMEM(str, start, olen);

    if (argc > 0) {
        char table[TR_TABLE_SIZE];
        VALUE del = 0, nodel = 0;

        tr_setup_table_multi(table, &del, &nodel, str, argc, argv);

        /* the selector conversion may have modified str */
        enc = STR_ENC_GET(str);
        RSTRING_GETMEM(str, start, olen);

        loffset = lstrip_offset_table(str, start, start+olen, enc, table, del, nodel);
        roffset = rstrip_offset_table(str, start+loffset, start+olen, enc, table, del, nodel);
    }
    else {
        loffset = lstrip_offset(str, start, start+olen, enc);
        roffset = rstrip_offset(str, start+loffset, start+olen, enc);
    }

    if (loffset <= 0 && roffset <= 0) return str_duplicate(rb_cString, str);
    return rb_str_subseq(str, loffset, olen-loffset-roffset);
}

static VALUE
scan_once(VALUE str, VALUE pat, struct pat_successive *succ, int set_backref_str)
{
    VALUE result = Qnil;
    rb_len_t *start = &succ->start;
    rb_len_t end, pos = rb_pat_search_next(pat, str, succ, set_backref_str, NULL);
    if (pos >= 0) {
        VALUE match = Qnil;
        if (BUILTIN_TYPE(pat) == T_STRING) {
            end = pos + RSTRING_LEN(pat);
        }
        else {
            match = rb_backref_get();
            pos = RMATCH_BEG(match, 0);
            end = RMATCH_END(match, 0);
        }

        if (pos == end) {
            rb_encoding *enc = STR_ENC_GET(str);
            /*
             * Always consume at least one character of the input string
             */
            if (RSTRING_LEN(str) > end)
                *start = end + rb_enc_fast_mbclen(RSTRING_PTR(str) + end,
                                                  RSTRING_END(str), enc);
            else
                *start = end + 1;
        }
        else {
            *start = end;
        }

        if (NIL_P(match) || RMATCH_NREGS(match) == 1) {
            result = rb_str_subseq(str, pos, end - pos);
            return result;
        }
        else {
            int num_regs = RMATCH_NREGS(match);
            result = rb_ary_new2(num_regs);
            for (int i = 1; i < num_regs; i++) {
                VALUE s = Qnil;
                if (RMATCH_BEG(match, i) >= 0) {
                    s = rb_str_subseq(str, RMATCH_BEG(match, i), RMATCH_END(match, i) - RMATCH_BEG(match, i));
                }

                rb_ary_push(result, s);
            }
        }

        RB_GC_GUARD(match);
    }

    return result;
}


struct str_scan_args {
    VALUE str;
    VALUE pat;
    struct pat_successive *succ;
};

static VALUE str_scan_body(VALUE args);

/*
 *  call-seq:
 *    scan(pattern) -> array_of_results
 *    scan(pattern) {|result| ... } -> self
 *
 *  Matches a pattern against +self+:
 *
 *  - If +pattern+ is a Regexp, the pattern used is +pattern+ itself.
 *  - If +pattern+ is a string, the pattern used is <tt>Regexp.quote(pattern)</tt>.
 *
 *  Generates a collection of matching results
 *  and updates {regexp-related global variables}[rdoc-ref:Regexp@Global+Variables]:
 *
 *  - If the pattern contains no groups, each result is a matched substring.
 *  - If the pattern contains groups, each result is an array
 *    containing a matched substring for each group.
 *
 *  With no block given, returns an array of the results:
 *
 *    'cruel world'.scan(/\w+/)      # => ["cruel", "world"]
 *    'cruel world'.scan(/.../)      # => ["cru", "el ", "wor"]
 *    'cruel world'.scan(/(...)/)    # => [["cru"], ["el "], ["wor"]]
 *    'cruel world'.scan(/(..)(..)/) # => [["cr", "ue"], ["l ", "wo"]]
 *    'こんにちは'.scan(/../)         # => ["こん", "にち"]
 *    'abracadabra'.scan('ab')       # => ["ab", "ab"]
 *    'abracadabra'.scan('nosuch')   # => []
 *
 *  With a block given, calls the block with each result; returns +self+:
 *
 *    'cruel world'.scan(/\w+/) {|w| p w }
 *    # => "cruel"
 *    # => "world"
 *    'cruel world'.scan(/(.)(.)/) {|x, y| p [x, y] }
 *    # => ["c", "r"]
 *    # => ["u", "e"]
 *    # => ["l", " "]
 *    # => ["w", "o"]
 *    # => ["r", "l"]
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_scan(VALUE str, VALUE pat)
{
    struct pat_successive succ;
    struct str_scan_args args = {str, pat, &succ};
    return pat_successive_run(pat, str_scan_body, &args, &succ);
}

static VALUE
str_scan_body(VALUE args)
{
    VALUE str = ((struct str_scan_args *)args)->str;
    VALUE pat = ((struct str_scan_args *)args)->pat;
    struct pat_successive *succ = ((struct str_scan_args *)args)->succ;
    VALUE result;
    rb_len_t last = -1, prev = 0;
    const char *p = RSTRING_PTR(str);
    rb_len_t len = RSTRING_LEN(str);

    pat = get_pat_quoted(pat, 1);
    mustnot_broken(str);
    pat_successive_init(succ, 0);
    if (!rb_block_given_p()) {
        VALUE ary = rb_ary_new();
        int set_backref_str = 1;

        while (!NIL_P(result = scan_once(str, pat, succ, set_backref_str))) {
            set_backref_str = 0;
            last = prev;
            prev = succ->start;
            rb_ary_push(ary, result);
        }
        if (last >= 0) pat_set_last_match(pat, str, succ, last, NULL);
        else rb_backref_set(Qnil);
        return ary;
    }

    while (!NIL_P(result = scan_once(str, pat, succ, 1))) {
        last = prev;
        prev = succ->start;
        rb_yield(result);
        str_mod_check(str, p, len);
    }
    if (last >= 0) pat_set_last_match(pat, str, succ, last, NULL);
    return str;
}


/*
 *  call-seq:
 *    hex -> integer
 *
 *  Interprets the leading substring of +self+ as hexadecimal, possibly signed;
 *  returns its value as an integer.
 *
 *  The leading substring is interpreted as hexadecimal when it begins with:
 *
 *  - One or more character representing hexadecimal digits
 *    (each in one of the ranges <tt>'0'..'9'</tt>, <tt>'a'..'f'</tt>, or <tt>'A'..'F'</tt>);
 *    the string to be interpreted ends at the first character that does not represent a hexadecimal digit:
 *
 *      'f'.hex        # => 15
 *      '11'.hex       # => 17
 *      'FFF'.hex      # => 4095
 *      'fffg'.hex     # => 4095
 *      'foo'.hex      # => 15   # 'f' hexadecimal, 'oo' not.
 *      'bar'.hex      # => 186  # 'ba' hexadecimal, 'r' not.
 *      'deadbeef'.hex # => 3735928559
 *
 *  - <tt>'0x'</tt> or <tt>'0X'</tt>, followed by one or more hexadecimal digits:
 *
 *      '0xfff'.hex    # => 4095
 *      '0xfffg'.hex   # => 4095
 *
 *  Any of the above may prefixed with <tt>'-'</tt>, which negates the interpreted value:
 *
 *    '-fff'.hex      # => -4095
 *    '-0xFFF'.hex    # => -4095
 *
 *  For any substring not described above, returns zero:
 *
 *    'xxx'.hex     # => 0
 *    ''.hex        # => 0
 *
 *  Note that, unlike #oct, this method interprets only hexadecimal,
 *  and not binary, octal, or decimal notations:
 *
 *    '0b111'.hex   # => 45329
 *    '0o777'.hex   # => 0
 *    '0d999'.hex   # => 55705
 *
 *  Related: See {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 */

static VALUE
rb_str_hex(VALUE str)
{
    return rb_str_to_inum(str, 16, FALSE);
}


/*
 *  call-seq:
 *    oct -> integer
 *
 *  Interprets the leading substring of +self+ as octal, binary, decimal, or hexadecimal, possibly signed;
 *  returns their value as an integer.
 *
 *  In brief:
 *
 *    # Interpreted as octal.
 *    '777'.oct   # => 511
 *    '777x'.oct  # => 511
 *    '0777'.oct  # => 511
 *    '0o777'.oct # => 511
 *    '-777'.oct  # => -511
 *    # Not interpreted as octal.
 *    '0b111'.oct # => 7     # Interpreted as binary.
 *    '0d999'.oct # => 999   # Interpreted as decimal.
 *    '0xfff'.oct # => 4095  # Interpreted as hexadecimal.
 *
 *  The leading substring is interpreted as octal when it begins with:
 *
 *  - One or more character  representing octal digits
 *    (each in the range <tt>'0'..'7'</tt>);
 *    the string to be interpreted ends at the first character that does not represent an octal digit:
 *
 *      '7'.oct      # => 7
 *      '11'.oct     # => 9
 *      '777'.oct    # => 511
 *      '0777'.oct   # => 511
 *      '7778'.oct   # => 511
 *      '777x'.oct   # => 511
 *
 *  - <tt>'0o'</tt>, followed by one or more octal digits:
 *
 *      '0o777'.oct  # => 511
 *      '0o7778'.oct # => 511
 *
 *  The leading substring is _not_ interpreted as octal when it begins with:
 *
 *  - <tt>'0b'</tt>, followed by one or more characters representing binary digits
 *    (each in the range <tt>'0'..'1'</tt>);
 *    the string to be interpreted ends at the first character that does not represent a binary digit.
 *    the string is interpreted as binary digits (base 2):
 *
 *      '0b111'.oct  # => 7
 *      '0b1112'.oct # => 7
 *
 *  - <tt>'0d'</tt>, followed by one or more characters representing decimal digits
 *    (each in the range <tt>'0'..'9'</tt>);
 *    the string to be interpreted ends at the first character that does not represent a decimal digit.
 *    the string is interpreted as decimal digits (base 10):
 *
 *      '0d999'.oct  # => 999
 *      '0d999x'.oct # => 999
 *
 *  - <tt>'0x'</tt>, followed by one or more characters representing hexadecimal digits
 *    (each in one of the ranges <tt>'0'..'9'</tt>, <tt>'a'..'f'</tt>, or <tt>'A'..'F'</tt>);
 *    the string to be interpreted ends at the first character that does not represent a hexadecimal digit.
 *    the string is interpreted as hexadecimal digits (base 16):
 *
 *      '0xfff'.oct  # => 4095
 *      '0xfffg'.oct # => 4095
 *
 *  Any of the above may prefixed with <tt>'-'</tt>, which negates the interpreted value:
 *
 *    '-777'.oct   # => -511
 *    '-0777'.oct  # => -511
 *    '-0b111'.oct # => -7
 *    '-0xfff'.oct # => -4095
 *
 *  For any substring not described above, returns zero:
 *
 *    'foo'.oct      # => 0
 *    ''.oct         # => 0
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 */

static VALUE
rb_str_oct(VALUE str)
{
    return rb_str_to_inum(str, -8, FALSE);
}

#ifndef HAVE_CRYPT_R
# include "ruby/thread_native.h"
# include "ruby/atomic.h"

static struct {
    rb_nativethread_lock_t lock;
} crypt_mutex = {PTHREAD_MUTEX_INITIALIZER};
#endif

/*
 *  call-seq:
 *    crypt(salt_str) -> new_string
 *
 *  Returns the string generated by calling <code>crypt(3)</code>
 *  standard library function with <code>str</code> and
 *  <code>salt_str</code>, in this order, as its arguments.  Please do
 *  not use this method any longer.  It is legacy; provided only for
 *  backward compatibility with ruby scripts in earlier days.  It is
 *  bad to use in contemporary programs for several reasons:
 *
 *  * Behaviour of C's <code>crypt(3)</code> depends on the OS it is
 *    run.  The generated string lacks data portability.
 *
 *  * On some OSes such as Mac OS, <code>crypt(3)</code> never fails
 *    (i.e. silently ends up in unexpected results).
 *
 *  * On some OSes such as Mac OS, <code>crypt(3)</code> is not
 *    thread safe.
 *
 *  * So-called "traditional" usage of <code>crypt(3)</code> is very
 *    very very weak.  According to its manpage, Linux's traditional
 *    <code>crypt(3)</code> output has only 2**56 variations; too
 *    easy to brute force today.  And this is the default behaviour.
 *
 *  * In order to make things robust some OSes implement so-called
 *    "modular" usage. To go through, you have to do a complex
 *    build-up of the <code>salt_str</code> parameter, by hand.
 *    Failure in generation of a proper salt string tends not to
 *    yield any errors; typos in parameters are normally not
 *    detectable.
 *
 *    * For instance, in the following example, the second invocation
 *      of String#crypt is wrong; it has a typo in "round=" (lacks
 *      "s").  However the call does not fail and something unexpected
 *      is generated.
 *
 *         "foo".crypt("$5$rounds=1000$salt$") # OK, proper usage
 *         "foo".crypt("$5$round=1000$salt$")  # Typo not detected
 *
 *  * Even in the "modular" mode, some hash functions are considered
 *    archaic and no longer recommended at all; for instance module
 *    <code>$1$</code> is officially abandoned by its author: see
 *    http://phk.freebsd.dk/sagas/md5crypt_eol/ .  For another
 *    instance module <code>$3$</code> is considered completely
 *    broken: see the manpage of FreeBSD.
 *
 *  * On some OS such as Mac OS, there is no modular mode. Yet, as
 *    written above, <code>crypt(3)</code> on Mac OS never fails.
 *    This means even if you build up a proper salt string it
 *    generates a traditional DES hash anyways, and there is no way
 *    for you to be aware of.
 *
 *        "foo".crypt("$5$rounds=1000$salt$") # => "$5fNPQMxC5j6."
 *
 *  If for some reason you cannot migrate to other secure contemporary
 *  password hashing algorithms, install the string-crypt gem and
 *  <code>require 'string/crypt'</code> to continue using it.
 */

static VALUE
rb_str_crypt(VALUE str, VALUE salt)
{
#ifdef HAVE_CRYPT_R
    VALUE databuf;
    struct crypt_data *data;
#   define CRYPT_END() ALLOCV_END(databuf)
#else
    char *tmp_buf;
    extern char *crypt(const char *, const char *);
#   define CRYPT_END() rb_nativethread_lock_unlock(&crypt_mutex.lock)
#endif
    VALUE result;
    const char *s, *saltp, *res;
#ifdef BROKEN_CRYPT
    char salt_8bit_clean[3];
#endif

    StringValue(salt);
    mustnot_wchar(str);
    mustnot_wchar(salt);
    s = StringValueCStr(str);
    saltp = RSTRING_PTR(salt);
    if (RSTRING_LEN(salt) < 2 || !saltp[0] || !saltp[1]) {
        rb_raise(rb_eArgError, "salt too short (need >=2 bytes)");
    }

#ifdef BROKEN_CRYPT
    if (!ISASCII((unsigned char)saltp[0]) || !ISASCII((unsigned char)saltp[1])) {
        salt_8bit_clean[0] = saltp[0] & 0x7f;
        salt_8bit_clean[1] = saltp[1] & 0x7f;
        salt_8bit_clean[2] = '\0';
        saltp = salt_8bit_clean;
    }
#endif
#ifdef HAVE_CRYPT_R
    data = ALLOCV(databuf, sizeof(struct crypt_data));
# ifdef HAVE_STRUCT_CRYPT_DATA_INITIALIZED
    data->initialized = 0;
# endif
    res = crypt_r(s, saltp, data);
#else
    rb_nativethread_lock_lock(&crypt_mutex.lock);
    res = crypt(s, saltp);
#endif
    if (!res) {
        int err = errno;
        CRYPT_END();
        rb_syserr_fail(err, "crypt");
    }
#ifdef HAVE_CRYPT_R
    result = rb_str_new_cstr(res);
    CRYPT_END();
#else
    // We need to copy this buffer because it's static and we need to unlock the mutex
    // before allocating a new object (the string to be returned). If we allocate while
    // holding the lock, we could run GC which fires the VM barrier and causes a deadlock
    // if other ractors are waiting on this lock.
    size_t res_size = strlen(res);
    tmp_buf = ALLOCA_N(char, res_size); // should be small enough to alloca
    memcpy(tmp_buf, res, res_size);
    CRYPT_END();
    result = rb_str_new(tmp_buf, res_size);
#endif
    return result;
}


/*
 *  call-seq:
 *    ord -> integer
 *
 *  Returns the integer ordinal of the first character of +self+:
 *
 *    'h'.ord         # => 104
 *    'hello'.ord     # => 104
 *    'こんにちは'.ord  # => 12371
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_ord(VALUE s)
{
    unsigned int c;

    c = rb_enc_codepoint(RSTRING_PTR(s), RSTRING_END(s), STR_ENC_GET(s));
    return UINT2NUM(c);
}
/*
 *  call-seq:
 *    sum(n = 16) -> integer
 *
 *  Returns a basic +n+-bit {checksum}[https://en.wikipedia.org/wiki/Checksum] of the characters in +self+;
 *  the checksum is the sum of the binary value of each byte in +self+,
 *  modulo <tt>2**n - 1</tt>:
 *
 *    'hello'.sum     # => 532
 *    'hello'.sum(4)  # => 4
 *    'hello'.sum(64) # => 532
 *    'こんにちは'.sum  # => 2582
 *
 *  This is not a particularly strong checksum.
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_sum(int argc, VALUE *argv, VALUE str)
{
    int bits = 16;
    char *ptr, *p, *pend;
    rb_len_t len;
    VALUE sum = INT2FIX(0);
    unsigned long sum0 = 0;

    if (rb_check_arity(argc, 0, 1) && (bits = NUM2INT(argv[0])) < 0) {
        bits = 0;
    }
    ptr = p = RSTRING_PTR(str);
    len = RSTRING_LEN(str);
    pend = p + len;

    while (p < pend) {
        if (FIXNUM_MAX - UCHAR_MAX < sum0) {
            sum = rb_funcall(sum, '+', 1, LONG2FIX(sum0));
            str_mod_check(str, ptr, len);
            sum0 = 0;
        }
        sum0 += (unsigned char)*p;
        p++;
    }

    if (bits == 0) {
        if (sum0) {
            sum = rb_funcall(sum, '+', 1, LONG2FIX(sum0));
        }
    }
    else {
        if (sum == INT2FIX(0)) {
            if (bits < (int)sizeof(long)*CHAR_BIT) {
                sum0 &= (((unsigned long)1)<<bits)-1;
            }
            sum = LONG2FIX(sum0);
        }
        else {
            VALUE mod;

            if (sum0) {
                sum = rb_funcall(sum, '+', 1, LONG2FIX(sum0));
            }

            mod = rb_funcall(INT2FIX(1), idLTLT, 1, INT2FIX(bits));
            mod = rb_funcall(mod, '-', 1, INT2FIX(1));
            sum = rb_funcall(sum, '&', 1, mod);
        }
    }
    return sum;
}

static VALUE
rb_str_justify(int argc, VALUE *argv, VALUE str, char jflag)
{
    rb_encoding *enc;
    VALUE w;
    rb_len_t width, len, flen = 1, fclen = 1;
    VALUE res;
    char *p;
    const char *f = " ";
    rb_len_t n, size, llen, rlen, llen2 = 0, rlen2 = 0;
    VALUE pad;
    int singlebyte = 1, cr, pad_whole;
    int termlen;

    rb_scan_args(argc, argv, "11", &w, &pad);
    enc = STR_ENC_GET(str);
    width = NUM2LEN(w);
    if (argc == 2) {
        StringValue(pad);
        enc = rb_enc_check(str, pad);
        f = RSTRING_PTR(pad);
        flen = RSTRING_LEN(pad);
        fclen = str_strlen(pad, enc); /* rb_enc_check */
        singlebyte = single_byte_optimizable(pad);
        if (flen == 0 || fclen == 0) {
            rb_raise(rb_eArgError, "zero width padding");
        }
    }
    else if (!rb_enc_asciicompat(enc) && !rb_enc_dummy_p(enc)) {
        /* The default " " is one byte; in UTF-16 or UTF-32 it needs encoding. */
        int n = rb_enc_codelen(' ', enc);
        pad = rb_enc_str_new(0, n, enc);
        rb_enc_mbcput(' ', RSTRING_PTR(pad), enc);
        f = RSTRING_PTR(pad);
        flen = n;
        singlebyte = 0;
    }
    termlen = rb_enc_mbminlen(enc);
    len = str_strlen(str, enc); /* rb_enc_check */
    if (width < 0 || len >= width) return str_duplicate(rb_cString, str);
    n = width - len;
    llen = (jflag == 'l') ? 0 : ((jflag == 'r') ? n : n/2);
    rlen = n - llen;
    /* Only the start of pad may be used, which can leave out its non-ASCII part. */
    pad_whole = llen / fclen + rlen / fclen > 0;
    cr = str_part_coderange(str, enc);
    if (flen > 1) {
        llen2 = str_offset(f, f + flen, llen % fclen, enc, singlebyte);
        rlen2 = str_offset(f, f + flen, rlen % fclen, enc, singlebyte);
    }
    size = RSTRING_LEN(str);
    if ((len = llen / fclen + rlen / fclen) >= RB_LEN_MAX / flen ||
        (len *= flen) >= RB_LEN_MAX - llen2 - rlen2 ||
        (len += llen2 + rlen2) >= RB_LEN_MAX - size) {
        rb_raise(rb_eArgError, "argument too big");
    }
    len += size;
    res = str_enc_new(rb_cString, 0, len, enc);
    p = RSTRING_PTR(res);
    if (flen <= 1) {
        memset(p, *f, llen);
        p += llen;
    }
    else {
        while (llen >= fclen) {
            memcpy(p,f,flen);
            p += flen;
            llen -= fclen;
        }
        if (llen > 0) {
            memcpy(p, f, llen2);
            p += llen2;
        }
    }
    memcpy(p, RSTRING_PTR(str), size);
    p += size;
    if (flen <= 1) {
        memset(p, *f, rlen);
        p += rlen;
    }
    else {
        while (rlen >= fclen) {
            memcpy(p,f,flen);
            p += flen;
            rlen -= fclen;
        }
        if (rlen > 0) {
            memcpy(p, f, rlen2);
            p += rlen2;
        }
    }
    TERM_FILL(p, termlen);
    STR_SET_LEN(res, p-RSTRING_PTR(res));

    if (argc == 2) {
        int pad_cr = ENC_CODERANGE(pad);
        if (pad_cr != ENC_CODERANGE_7BIT && !pad_whole) pad_cr = ENC_CODERANGE_UNKNOWN;
        cr = ENC_CODERANGE_AND(cr, pad_cr);
    }
    if (cr != ENC_CODERANGE_BROKEN)
        ENC_CODERANGE_SET(res, cr);

    RB_GC_GUARD(pad);
    return res;
}


/*
 *  call-seq:
 *    ljust(width, pad_string = ' ') -> new_string
 *
 *  Returns a copy of +self+, left-justified and, if necessary, right-padded with the +pad_string+:
 *
 *    'hello'.ljust(10)       # => "hello     "
 *    '  hello'.ljust(10)     # => "  hello   "
 *    'hello'.ljust(10, 'ab') # => "helloababa"
 *    'こんにちは'.ljust(10)   # => "こんにちは     "
 *
 *  If <tt>width <= self.length</tt>, returns a copy of +self+:
 *
 *    'hello'.ljust(5)  # => "hello"
 *    'hello'.ljust(1)  # => "hello"  # Does not truncate to width.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_ljust(int argc, VALUE *argv, VALUE str)
{
    return rb_str_justify(argc, argv, str, 'l');
}

/*
 *  call-seq:
 *    rjust(width, pad_string = ' ') -> new_string
 *
 *  Returns a right-justified copy of +self+.
 *
 *  If integer argument +width+ is greater than the size (in characters) of +self+,
 *  returns a new string of length +width+ that is a copy of +self+,
 *  right justified and padded on the left with +pad_string+:
 *
 *    'hello'.rjust(10)       # => "     hello"
 *    'hello  '.rjust(10)     # => "   hello  "
 *    'hello'.rjust(10, 'ab') # => "ababahello"
 *    'こんにちは'.rjust(10)    # => "     こんにちは"
 *
 *  If <tt>width <= self.size</tt>, returns a copy of +self+:
 *
 *    'hello'.rjust(5, 'ab')  # => "hello"
 *    'hello'.rjust(1, 'ab')  # => "hello"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_rjust(int argc, VALUE *argv, VALUE str)
{
    return rb_str_justify(argc, argv, str, 'r');
}


/*
 *  call-seq:
 *    center(size, pad_string = ' ') -> new_string
 *
 *  Returns a centered copy of +self+.
 *
 *  If integer argument +size+ is greater than the size (in characters) of +self+,
 *  returns a new string of length +size+ that is a copy of +self+,
 *  centered and padded on one or both ends with +pad_string+:
 *
 *    'hello'.center(6)             # => "hello "               # Padded on one end.
 *    'hello'.center(10)            # => "  hello   "           # Padded on both ends.
 *    'hello'.center(20, '-|')      # => "-|-|-|-hello-|-|-|-|" # Some padding repeated.
 *    'hello'.center(10, 'abcdefg') # => "abhelloabc"           # Some padding not used.
 *    '  hello  '.center(13)        # => "    hello    "
 *    'こんにちは'.center(10)         # => "  こんにちは   "      # Multi-byte characters.
 *
 *  If +size+ is less than or equal to the size of +self+, returns an unpadded copy of +self+:
 *
 *    'hello'.center(5)   # => "hello"
 *    'hello'.center(-10) # => "hello"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_center(int argc, VALUE *argv, VALUE str)
{
    return rb_str_justify(argc, argv, str, 'c');
}

/*
 *  call-seq:
 *    partition(pattern) -> [pre_match, first_match, post_match]
 *
 *  Returns a 3-element array of substrings of +self+.
 *
 *  If +pattern+ is matched, returns the array:
 *
 *    [pre_match, first_match, post_match]
 *
 *  where:
 *
 *  - +first_match+ is the first-found matching substring.
 *  - +pre_match+ and +post_match+ are the preceding and following substrings.
 *
 *  If +pattern+ is not matched, returns the array:
 *
 *    [self.dup, "", ""]
 *
 *  Note that in the examples below, a returned string <tt>'hello'</tt>
 *  is a copy of +self+, not +self+.
 *
 *  If +pattern+ is a Regexp, performs the equivalent of <tt>self.match(pattern)</tt>
 *  (also setting {matched-data variables}[rdoc-ref:language/globals.md@Matched+Data]):
 *
 *    'hello'.partition(/h/)  # => ["", "h", "ello"]
 *    'hello'.partition(/l/)  # => ["he", "l", "lo"]
 *    'hello'.partition(/l+/) # => ["he", "ll", "o"]
 *    'hello'.partition(/o/)  # => ["hell", "o", ""]
 *    'hello'.partition(/^/)  # => ["", "", "hello"]
 *    'hello'.partition(//)   # => ["", "", "hello"]
 *    'hello'.partition(/$/)  # => ["hello", "", ""]
 *    'hello'.partition(/x/)  # => ["hello", "", ""]
 *
 *  If +pattern+ is not a Regexp, converts it to a string (if it is not already one),
 *  then performs the equivalent of <tt>self.index(pattern)</tt>
 *  (and does _not_ set {matched-data global variables}[rdoc-ref:language/globals.md@Matched+Data]):
 *
 *    'hello'.partition('h')     # => ["", "h", "ello"]
 *    'hello'.partition('l')     # => ["he", "l", "lo"]
 *    'hello'.partition('ll')    # => ["he", "ll", "o"]
 *    'hello'.partition('o')     # => ["hell", "o", ""]
 *    'hello'.partition('')      # => ["", "", "hello"]
 *    'hello'.partition('x')     # => ["hello", "", ""]
 *    'こんにちは'.partition('に') # => ["こん", "に", "ちは"]
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_partition(VALUE str, VALUE sep)
{
    rb_len_t pos;

    sep = get_pat_quoted(sep, 0);
    if (RB_TYPE_P(sep, T_REGEXP)) {
        if (rb_reg_search(sep, str, 0, 0) < 0) {
            goto failed;
        }
        VALUE match = rb_backref_get();

        pos = RMATCH_BEG(match, 0);
        sep = rb_str_subseq(str, pos, RMATCH_END(match, 0) - pos);
    }
    else {
        pos = rb_str_index(str, sep, 0);
        if (pos < 0) goto failed;
    }

    rb_len_t rpos = pos + RSTRING_LEN(sep);
    if (rpos > RSTRING_LEN(str)) goto failed;
    return rb_ary_new3(3, rb_str_subseq(str, 0, pos),
                          sep,
                          rb_str_subseq(str, rpos, RSTRING_LEN(str)-rpos));

  failed:
    return rb_ary_new3(3, str_duplicate(rb_cString, str), str_new_empty_String(str), str_new_empty_String(str));
}

/*
 *  call-seq:
 *    rpartition(pattern) -> [pre_match, last_match, post_match]
 *
 *  Returns a 3-element array of substrings of +self+.
 *
 *  Searches +self+ for a match of +pattern+, seeking the _last_ match.
 *
 *  If +pattern+ is not matched, returns the array:
 *
 *    ["", "", self.dup]
 *
 *  If +pattern+ is matched, returns the array:
 *
 *    [pre_match, last_match, post_match]
 *
 *  where:
 *
 *  - +last_match+ is the last-found matching substring.
 *  - +pre_match+ and +post_match+ are the preceding and following substrings.
 *
 *  The pattern used is:
 *
 *  - +pattern+ itself, if it is a Regexp.
 *  - <tt>Regexp.quote(pattern)</tt>, if +pattern+ is a string.
 *
 *  Note that in the examples below, a returned string <tt>'hello'</tt> is a copy of +self+, not +self+.
 *
 *  If +pattern+ is a Regexp, searches for the last matching substring
 *  (also setting {matched-data global variables}[rdoc-ref:language/globals.md@Matched+Data]):
 *
 *    'hello'.rpartition(/l/)     # => ["hel", "l", "o"]
 *    'hello'.rpartition(/ll/)    # => ["he", "ll", "o"]
 *    'hello'.rpartition(/h/)     # => ["", "h", "ello"]
 *    'hello'.rpartition(/o/)     # => ["hell", "o", ""]
 *    'hello'.rpartition(//)      # => ["hello", "", ""]
 *    'hello'.rpartition(/x/)     # => ["", "", "hello"]
 *    'こんにちは'.rpartition(/に/) # => ["こん", "に", "ちは"]
 *
 *  If +pattern+ is not a Regexp, converts it to a string (if it is not already one),
 *  then searches for the last matching substring
 *  (and does _not_ set {matched-data global variables}[rdoc-ref:language/globals.md@Matched+Data]):
 *
 *    'hello'.rpartition('l')     # => ["hel", "l", "o"]
 *    'hello'.rpartition('ll')    # => ["he", "ll", "o"]
 *    'hello'.rpartition('h')     # => ["", "h", "ello"]
 *    'hello'.rpartition('o')     # => ["hell", "o", ""]
 *    'hello'.rpartition('')      # => ["hello", "", ""]
 *    'こんにちは'.rpartition('に') # => ["こん", "に", "ちは"]
 *
 *  Related: see {Converting to Non-String}[rdoc-ref:String@Converting+to+Non-String].
 *
 */

static VALUE
rb_str_rpartition(VALUE str, VALUE sep)
{
    rb_len_t pos;

    sep = get_pat_quoted(sep, 0);
    if (RB_TYPE_P(sep, T_REGEXP)) {
        pos = RSTRING_LEN(str);
        if (rb_reg_search(sep, str, pos, 1) < 0) {
            goto failed;
        }
        VALUE match = rb_backref_get();

        pos = RMATCH_BEG(match, 0);
        sep = rb_str_subseq(str, pos, RMATCH_END(match, 0) - pos);
    }
    else {
        /* str may have been modified by #to_str above */
        pos = rb_str_byterindex(str, sep, RSTRING_LEN(str));
        if (pos < 0) {
            goto failed;
        }
    }

    rb_len_t rpos = pos + RSTRING_LEN(sep);
    if (rpos > RSTRING_LEN(str)) goto failed;
    return rb_ary_new3(3, rb_str_subseq(str, 0, pos),
                          sep,
                          rb_str_subseq(str, rpos, RSTRING_LEN(str)-rpos));
  failed:
    return rb_ary_new3(3, str_new_empty_String(str), str_new_empty_String(str), str_duplicate(rb_cString, str));
}

/*
 *  call-seq:
 *    start_with?(*patterns) -> true or false
 *
 *  Returns whether +self+ starts with any of the given +patterns+.
 *
 *  For each argument, the pattern used is:
 *
 *  - The pattern itself, if it is a Regexp.
 *  - <tt>Regexp.quote(pattern)</tt>, if it is a string.
 *
 *  Returns +true+ if any pattern matches the beginning, +false+ otherwise:
 *
 *    'hello'.start_with?('hell')               # => true
 *    'hello'.start_with?(/H/i)                 # => true
 *    'hello'.start_with?('heaven', 'hell')     # => true
 *    'hello'.start_with?('heaven', 'paradise') # => false
 *    'こんにちは'.start_with?('こ')              # => true
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_start_with(int argc, VALUE *argv, VALUE str)
{
    int i;

    for (i=0; i<argc; i++) {
        VALUE tmp = argv[i];
        if (RB_TYPE_P(tmp, T_REGEXP)) {
            if (rb_reg_start_with_p(tmp, str))
                return Qtrue;
        }
        else {
            const char *p, *s, *e;
            rb_len_t slen, tlen;
            rb_encoding *enc;

            StringValue(tmp);
            enc = rb_enc_check(str, tmp);
            if ((tlen = RSTRING_LEN(tmp)) == 0) return Qtrue;
            if ((slen = RSTRING_LEN(str)) < tlen) continue;
            p = RSTRING_PTR(str);
            e = p + slen;
            s = p + tlen;
            if (!at_char_right_boundary(p, s, e, enc))
                continue;
            if (memcmp(p, RSTRING_PTR(tmp), tlen) == 0)
                return Qtrue;
        }
    }
    return Qfalse;
}

/*
 *  call-seq:
 *    end_with?(*strings) -> true or false
 *
 *  Returns whether +self+ ends with any of the given +strings+:
 *
 *    'foo'.end_with?('oo')         # => true
 *    'foo'.end_with?('bar', 'oo')  # => true
 *    'foo'.end_with?('bar', 'baz') # => false
 *    'foo'.end_with?('')           # => true
 *    'こんにちは'.end_with?('は')   # => true
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 *
 */

static VALUE
rb_str_end_with(int argc, VALUE *argv, VALUE str)
{
    int i;

    for (i=0; i<argc; i++) {
        VALUE tmp = argv[i];
        const char *p, *s, *e;
        rb_len_t slen, tlen;
        rb_encoding *enc;

        StringValue(tmp);
        enc = rb_enc_check(str, tmp);
        if ((tlen = RSTRING_LEN(tmp)) == 0) return Qtrue;
        if ((slen = RSTRING_LEN(str)) < tlen) continue;
        p = RSTRING_PTR(str);
        e = p + slen;
        s = e - tlen;
        if (!at_char_boundary(p, s, e, enc))
            continue;
        if (memcmp(s, RSTRING_PTR(tmp), tlen) == 0)
            return Qtrue;
    }
    return Qfalse;
}

/*!
 * Returns the length of the <i>prefix</i> to be deleted in the given <i>str</i>,
 * returning 0 if <i>str</i> does not start with the <i>prefix</i>.
 *
 * @param str the target
 * @param prefix the prefix
 * @retval 0 if the given <i>str</i> does not start with the given <i>prefix</i>
 * @retval Positive-Integer otherwise
 */
static rb_len_t
deleted_prefix_length(VALUE str, VALUE prefix)
{
    const char *strptr, *prefixptr;
    rb_len_t olen, prefixlen;
    rb_encoding *enc = rb_enc_get(str);

    StringValue(prefix);

    if (!is_broken_string(prefix) ||
        !rb_enc_asciicompat(enc) ||
        !rb_enc_asciicompat(rb_enc_get(prefix))) {
        enc = rb_enc_check(str, prefix);
    }

    /* return 0 if not start with prefix */
    prefixlen = RSTRING_LEN(prefix);
    if (prefixlen <= 0) return 0;
    olen = RSTRING_LEN(str);
    if (olen < prefixlen) return 0;
    strptr = RSTRING_PTR(str);
    prefixptr = RSTRING_PTR(prefix);
    if (memcmp(strptr, prefixptr, prefixlen) != 0) return 0;
    if (is_broken_string(prefix)) {
        if (!is_broken_string(str)) {
            /* prefix in a valid string cannot be broken */
            return 0;
        }
        const char *strend = strptr + olen;
        const char *after_prefix = strptr + prefixlen;
        if (!at_char_right_boundary(strptr, after_prefix, strend, enc)) {
            /* prefix does not end at char-boundary */
            return 0;
        }
    }
    /* prefix part in `str` also should be valid. */

    return prefixlen;
}

/*
 *  call-seq:
 *    delete_prefix!(prefix) -> self or nil
 *
 *  Like String#delete_prefix, except that +self+ is modified in place;
 *  returns +self+ if the prefix is removed, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_delete_prefix_bang(VALUE str, VALUE prefix)
{
    rb_len_t prefixlen;
    str_modify_keep_cr(str);

    prefixlen = deleted_prefix_length(str, prefix);
    if (prefixlen <= 0) return Qnil;

    return rb_str_drop_bytes(str, prefixlen);
}

/*
 *  call-seq:
 *    delete_prefix(prefix) -> new_string
 *
 *  Returns a copy of +self+ with leading substring +prefix+ removed:
 *
 *    'oof'.delete_prefix('o')          # => "of"
 *    'oof'.delete_prefix('oo')         # => "f"
 *    'oof'.delete_prefix('oof')        # => ""
 *    'oof'.delete_prefix('x')          # => "oof"
 *    'こんにちは'.delete_prefix('こん')  # => "にちは"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_delete_prefix(VALUE str, VALUE prefix)
{
    rb_len_t prefixlen;

    prefixlen = deleted_prefix_length(str, prefix);
    if (prefixlen <= 0) return str_duplicate(rb_cString, str);

    return rb_str_subseq(str, prefixlen, RSTRING_LEN(str) - prefixlen);
}

/*!
 * Returns the length of the <i>suffix</i> to be deleted in the given <i>str</i>,
 * returning 0 if <i>str</i> does not end with the <i>suffix</i>.
 *
 * @param str the target
 * @param suffix the suffix
 * @retval 0 if the given <i>str</i> does not end with the given <i>suffix</i>
 * @retval Positive-Integer otherwise
 */
static rb_len_t
deleted_suffix_length(VALUE str, VALUE suffix)
{
    const char *strptr, *suffixptr;
    rb_len_t olen, suffixlen;
    rb_encoding *enc;

    StringValue(suffix);
    if (is_broken_string(suffix)) return 0;
    enc = rb_enc_check(str, suffix);

    /* return 0 if not start with suffix */
    suffixlen = RSTRING_LEN(suffix);
    if (suffixlen <= 0) return 0;
    olen = RSTRING_LEN(str);
    if (olen < suffixlen) return 0;
    strptr = RSTRING_PTR(str);
    suffixptr = RSTRING_PTR(suffix);
    const char *strend = strptr + olen;
    const char *before_suffix = strend - suffixlen;
    if (memcmp(before_suffix, suffixptr, suffixlen) != 0) return 0;
    if (!at_char_boundary(strptr, before_suffix, strend, enc)) return 0;

    return suffixlen;
}

/*
 *  call-seq:
 *    delete_suffix!(suffix) -> self or nil
 *
 *  Like String#delete_suffix, except that +self+ is modified in place;
 *  returns +self+ if the suffix is removed, +nil+ otherwise.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 */

static VALUE
rb_str_delete_suffix_bang(VALUE str, VALUE suffix)
{
    rb_len_t suffixlen;
    str_modifiable(str);

    suffixlen = deleted_suffix_length(str, suffix);
    if (suffixlen <= 0) return Qnil;

    return str_shrink(str, RSTRING_LEN(str) - suffixlen);
}

/*
 *  call-seq:
 *    delete_suffix(suffix) -> new_string
 *
 *  Returns a copy of +self+ with trailing substring <tt>suffix</tt> removed:
 *
 *    'foo'.delete_suffix('o')           # => "fo"
 *    'foo'.delete_suffix('oo')          # => "f"
 *    'foo'.delete_suffix('foo')         # => ""
 *    'foo'.delete_suffix('f')           # => "foo"
 *    'foo'.delete_suffix('x')           # => "foo"
 *    'こんにちは'.delete_suffix('ちは')  # => "こんに"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_delete_suffix(VALUE str, VALUE suffix)
{
    rb_len_t suffixlen;

    suffixlen = deleted_suffix_length(str, suffix);
    if (suffixlen <= 0) return str_duplicate(rb_cString, str);

    return rb_str_subseq(str, 0, RSTRING_LEN(str) - suffixlen);
}

void
rb_str_setter(VALUE val, ID id, VALUE *var)
{
    if (!NIL_P(val) && !RB_TYPE_P(val, T_STRING)) {
        rb_raise(rb_eTypeError, "value of %"PRIsVALUE" must be String", rb_id2str(id));
    }
    *var = val;
}

static void
nil_setter_warning(ID id)
{
    rb_warn_deprecated("non-nil '%"PRIsVALUE"'", NULL, rb_id2str(id));
}

void
rb_deprecated_str_setter(VALUE val, ID id, VALUE *var)
{
    rb_str_setter(val, id, var);
    if (!NIL_P(*var)) {
        nil_setter_warning(id);
    }
}

static void
rb_fs_setter(VALUE val, ID id, VALUE *var)
{
    val = rb_fs_check(val);
    if (!val) {
        rb_raise(rb_eTypeError,
                 "value of %"PRIsVALUE" must be String or Regexp",
                 rb_id2str(id));
    }
    if (!NIL_P(val)) {
        nil_setter_warning(id);
    }
    *var = val;
}


/*
 *  call-seq:
 *    force_encoding(encoding) -> self
 *
 *  Changes the encoding of +self+ to the given +encoding+,
 *  which may be a string encoding name or an Encoding object;
 *  does not change the underlying bytes;
 *  returns self:
 *
 *    s = 'łał'
 *    s.bytes                   # => [197, 130, 97, 197, 130]
 *    s.encoding                # => #<Encoding:UTF-8>
 *    s.force_encoding('ascii') # => "\xC5\x82a\xC5\x82"
 *    s.encoding                # => #<Encoding:US-ASCII>
 *    s.bytes                   # => [197, 130, 97, 197, 130]
 *
 *  Makes the change even if the given +encoding+ is invalid
 *  for +self+ (as is the change above):
 *
 *    s.valid_encoding?         # => false
 *
 *  See {Encodings}[rdoc-ref:encodings.rdoc].
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */

static VALUE
rb_str_force_encoding(VALUE str, VALUE enc)
{
    str_modifiable(str);

    rb_encoding *encoding = rb_to_encoding(enc);
    int idx = rb_enc_to_index(encoding);

    // If the encoding is unchanged, we do nothing.
    if (ENCODING_GET(str) == idx) {
        return str;
    }

    rb_enc_associate_index(str, idx);

    // If the coderange was 7bit and the new encoding is ASCII-compatible
    // we can keep the coderange.
    if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT && encoding && rb_enc_asciicompat(encoding)) {
        return str;
    }

    ENC_CODERANGE_CLEAR(str);
    return str;
}

/*
 *  call-seq:
 *    b -> new_string
 *
 *  Returns a copy of +self+ that has ASCII-8BIT encoding;
 *  the underlying bytes are not modified:
 *
 *    s = "\x99"
 *    s.encoding   # => #<Encoding:UTF-8>
 *    t = s.b      # => "\x99"
 *    t.encoding   # => #<Encoding:ASCII-8BIT>
 *
 *    s = "\u4095" # => "䂕"
 *    s.encoding   # => #<Encoding:UTF-8>
 *    s.bytes      # => [228, 130, 149]
 *    t = s.b      # => "\xE4\x82\x95"
 *    t.encoding   # => #<Encoding:ASCII-8BIT>
 *    t.bytes      # => [228, 130, 149]
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */

static VALUE
rb_str_b(VALUE str)
{
    VALUE str2;
    if (STR_EMBED_P(str)) {
        str2 = str_alloc_embed(rb_cString, RSTRING_LEN(str) + TERM_LEN(str));
    }
    else {
        str2 = str_alloc_heap(rb_cString);
    }
    str_replace_shared_without_enc(str2, str);

    if (rb_enc_asciicompat(STR_ENC_GET(str))) {
        // BINARY strings can never be broken; they're either 7-bit ASCII or VALID.
        // If we know the receiver's code range then we know the result's code range.
        int cr = ENC_CODERANGE(str);
        switch (cr) {
          case ENC_CODERANGE_7BIT:
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_7BIT);
            break;
          case ENC_CODERANGE_BROKEN:
          case ENC_CODERANGE_VALID:
            ENC_CODERANGE_SET(str2, ENC_CODERANGE_VALID);
            break;
          default:
            ENC_CODERANGE_CLEAR(str2);
            break;
        }
    }

    return str2;
}

/* Defined as a leaf builtin in string.rb, so this must never raise or call into Ruby. */
static VALUE
rb_str_valid_encoding_p(VALUE str)
{
    int cr = rb_enc_str_coderange(str);

    return RBOOL(cr != ENC_CODERANGE_BROKEN);
}

/* Defined as a leaf builtin in string.rb, so this must never raise or call into Ruby. */
static VALUE
rb_str_is_ascii_only_p(VALUE str)
{
    int cr = rb_enc_str_coderange(str);

    return RBOOL(cr == ENC_CODERANGE_7BIT);
}

VALUE
rb_str_ellipsize(VALUE str, rb_len_t len)
{
    static const char ellipsis[] = "...";
    const rb_len_t ellipsislen = sizeof(ellipsis) - 1;
    rb_encoding *const enc = rb_enc_get(str);
    const rb_len_t blen = RSTRING_LEN(str);
    const char *const p = RSTRING_PTR(str), *e = p + blen;
    VALUE estr, ret = 0;

    if (len < 0) rb_raise(rb_eIndexError, "negative length %"PRIdLEN, len);
    if (len * rb_enc_mbminlen(enc) >= blen ||
        (e = rb_enc_nth(p, e, len, enc)) - p == blen) {
        ret = str;
    }
    else if (len <= ellipsislen ||
             !(e = rb_enc_step_back(p, e, e, len = ellipsislen, enc))) {
        if (rb_enc_asciicompat(enc)) {
            ret = rb_str_new(ellipsis, len);
            rb_enc_associate(ret, enc);
        }
        else {
            estr = rb_usascii_str_new(ellipsis, len);
            ret = rb_str_encode(estr, rb_enc_from_encoding(enc), 0, Qnil);
        }
    }
    else if (ret = rb_str_subseq(str, 0, e - p), rb_enc_asciicompat(enc)) {
        rb_str_cat(ret, ellipsis, ellipsislen);
    }
    else {
        estr = rb_str_encode(rb_usascii_str_new(ellipsis, ellipsislen),
                             rb_enc_from_encoding(enc), 0, Qnil);
        rb_str_append(ret, estr);
    }
    return ret;
}

static VALUE
str_compat_and_valid(VALUE str, rb_encoding *enc)
{
    int cr;
    str = StringValue(str);
    cr = rb_enc_str_coderange(str);
    if (cr == ENC_CODERANGE_BROKEN) {
        rb_raise(rb_eArgError, "replacement must be valid byte sequence '%+"PRIsVALUE"'", str);
    }
    else {
        rb_encoding *e = STR_ENC_GET(str);
        if (cr == ENC_CODERANGE_7BIT ? rb_enc_mbminlen(enc) != 1 : enc != e) {
            rb_raise(rb_eEncCompatError, "incompatible character encodings: %s and %s",
                     rb_enc_inspect_name(enc), rb_enc_inspect_name(e));
        }
    }
    return str;
}

static VALUE enc_str_scrub(rb_encoding *enc, VALUE str, VALUE repl, int cr);

VALUE
rb_str_scrub(VALUE str, VALUE repl)
{
    rb_encoding *enc = STR_ENC_GET(str);
    return enc_str_scrub(enc, str, repl, ENC_CODERANGE(str));
}

VALUE
rb_enc_str_scrub(rb_encoding *enc, VALUE str, VALUE repl)
{
    int cr = ENC_CODERANGE_UNKNOWN;
    if (enc == STR_ENC_GET(str)) {
        /* cached coderange makes sense only when enc equals the
         * actual encoding of str */
        cr = ENC_CODERANGE(str);
    }
    return enc_str_scrub(enc, str, repl, cr);
}

static VALUE
enc_str_scrub(rb_encoding *enc, VALUE str, VALUE repl, int cr)
{
    int encidx;
    VALUE buf = Qnil;
    const char *rep, *p, *e, *p1, *sp;
    rb_len_t replen = -1;
    rb_len_t slen;

    if (rb_block_given_p()) {
        if (!NIL_P(repl))
            rb_raise(rb_eArgError, "both of block and replacement given");
        replen = 0;
    }

    if (ENC_CODERANGE_CLEAN_P(cr))
        return Qnil;

    if (!NIL_P(repl)) {
        repl = str_compat_and_valid(repl, enc);
    }

    if (rb_enc_dummy_p(enc)) {
        return Qnil;
    }
    encidx = rb_enc_to_index(enc);

#define DEFAULT_REPLACE_CHAR(str) do { \
        RBIMPL_ATTR_NONSTRING() static const char replace[sizeof(str)-1] = str; \
        rep = replace; replen = (int)sizeof(replace); \
    } while (0)

    slen = RSTRING_LEN(str);
    p = RSTRING_PTR(str);
    e = RSTRING_END(str);
    p1 = p;
    sp = p;

    if (rb_enc_asciicompat(enc)) {
        int rep7bit_p;
        if (!replen) {
            rep = NULL;
            rep7bit_p = FALSE;
        }
        else if (!NIL_P(repl)) {
            rep = RSTRING_PTR(repl);
            replen = RSTRING_LEN(repl);
            rep7bit_p = (ENC_CODERANGE(repl) == ENC_CODERANGE_7BIT);
        }
        else if (encidx == rb_utf8_encindex()) {
            DEFAULT_REPLACE_CHAR("\xEF\xBF\xBD");
            rep7bit_p = FALSE;
        }
        else {
            DEFAULT_REPLACE_CHAR("?");
            rep7bit_p = TRUE;
        }
        cr = ENC_CODERANGE_7BIT;

        p = search_nonascii(p, e);
        if (!p) {
            p = e;
        }
        while (p < e) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (MBCLEN_NEEDMORE_P(ret)) {
                break;
            }
            else if (MBCLEN_CHARFOUND_P(ret)) {
                cr = ENC_CODERANGE_VALID;
                p += MBCLEN_CHARFOUND_LEN(ret);
                /* After a multibyte character, fast-skip the following ASCII run. */
                p = search_nonascii(p, e);
                if (!p) {
                    p = e;
                    break;
                }
            }
            else if (MBCLEN_INVALID_P(ret)) {
                /*
                 * p1~p: valid ascii/multibyte chars
                 * p ~e: invalid bytes + unknown bytes
                 */
                rb_len_t clen = rb_enc_mbmaxlen(enc);
                if (NIL_P(buf)) buf = rb_str_buf_new(RSTRING_LEN(str));
                if (p > p1) {
                    rb_str_buf_cat(buf, p1, p - p1);
                }

                if (e - p < clen) clen = e - p;
                if (clen <= 2) {
                    clen = 1;
                }
                else {
                    const char *q = p;
                    clen--;
                    for (; clen > 1; clen--) {
                        ret = rb_enc_precise_mbclen(q, q + clen, enc);
                        if (MBCLEN_NEEDMORE_P(ret)) break;
                        if (MBCLEN_INVALID_P(ret)) continue;
                        UNREACHABLE;
                    }
                }
                if (rep) {
                    rb_str_buf_cat(buf, rep, replen);
                    if (!rep7bit_p) cr = ENC_CODERANGE_VALID;
                }
                else {
                    repl = rb_yield(rb_enc_str_new(p, clen, enc));
                    str_mod_check(str, sp, slen);
                    repl = str_compat_and_valid(repl, enc);
                    rb_str_buf_cat(buf, RSTRING_PTR(repl), RSTRING_LEN(repl));
                    if (ENC_CODERANGE(repl) == ENC_CODERANGE_VALID)
                        cr = ENC_CODERANGE_VALID;
                }
                p += clen;
                p1 = p;
                p = search_nonascii(p, e);
                if (!p) {
                    p = e;
                    break;
                }
            }
            else {
                UNREACHABLE;
            }
        }
        if (NIL_P(buf)) {
            if (p == e) {
                if (enc == STR_ENC_GET(str)) str_memoize_coderange(str, cr);
                return Qnil;
            }
            buf = rb_str_buf_new(RSTRING_LEN(str));
        }
        if (p1 < p) {
            rb_str_buf_cat(buf, p1, p - p1);
        }
        if (p < e) {
            if (rep) {
                rb_str_buf_cat(buf, rep, replen);
                if (!rep7bit_p) cr = ENC_CODERANGE_VALID;
            }
            else {
                repl = rb_yield(rb_enc_str_new(p, e-p, enc));
                str_mod_check(str, sp, slen);
                repl = str_compat_and_valid(repl, enc);
                rb_str_buf_cat(buf, RSTRING_PTR(repl), RSTRING_LEN(repl));
                if (ENC_CODERANGE(repl) == ENC_CODERANGE_VALID)
                    cr = ENC_CODERANGE_VALID;
            }
        }
    }
    else {
        /* ASCII incompatible */
        rb_len_t mbminlen = rb_enc_mbminlen(enc);
        if (!replen) {
            rep = NULL;
        }
        else if (!NIL_P(repl)) {
            rep = RSTRING_PTR(repl);
            replen = RSTRING_LEN(repl);
        }
        else if (encidx == ENCINDEX_UTF_16BE) {
            DEFAULT_REPLACE_CHAR("\xFF\xFD");
        }
        else if (encidx == ENCINDEX_UTF_16LE) {
            DEFAULT_REPLACE_CHAR("\xFD\xFF");
        }
        else if (encidx == ENCINDEX_UTF_32BE) {
            DEFAULT_REPLACE_CHAR("\x00\x00\xFF\xFD");
        }
        else if (encidx == ENCINDEX_UTF_32LE) {
            DEFAULT_REPLACE_CHAR("\xFD\xFF\x00\x00");
        }
        else {
            DEFAULT_REPLACE_CHAR("?");
        }

        while (p < e) {
            int ret = rb_enc_precise_mbclen(p, e, enc);
            if (MBCLEN_NEEDMORE_P(ret)) {
                break;
            }
            else if (MBCLEN_CHARFOUND_P(ret)) {
                p += MBCLEN_CHARFOUND_LEN(ret);
            }
            else if (MBCLEN_INVALID_P(ret)) {
                const char *q = p;
                rb_len_t clen = rb_enc_mbmaxlen(enc);
                if (NIL_P(buf)) buf = rb_str_buf_new(RSTRING_LEN(str));
                if (p > p1) rb_str_buf_cat(buf, p1, p - p1);

                if (e - p < clen) clen = e - p;
                if (clen <= mbminlen * 2) {
                    clen = mbminlen;
                }
                else {
                    clen -= mbminlen;
                    for (; clen > mbminlen; clen-=mbminlen) {
                        ret = rb_enc_precise_mbclen(q, q + clen, enc);
                        if (MBCLEN_NEEDMORE_P(ret)) break;
                        if (MBCLEN_INVALID_P(ret)) continue;
                        UNREACHABLE;
                    }
                }
                if (rep) {
                    rb_str_buf_cat(buf, rep, replen);
                }
                else {
                    repl = rb_yield(rb_enc_str_new(p, clen, enc));
                    str_mod_check(str, sp, slen);
                    repl = str_compat_and_valid(repl, enc);
                    rb_str_buf_cat(buf, RSTRING_PTR(repl), RSTRING_LEN(repl));
                }
                p += clen;
                p1 = p;
            }
            else {
                UNREACHABLE;
            }
        }
        if (NIL_P(buf)) {
            if (p == e) {
                if (enc == STR_ENC_GET(str)) str_memoize_coderange(str, ENC_CODERANGE_VALID);
                return Qnil;
            }
            buf = rb_str_buf_new(RSTRING_LEN(str));
        }
        if (p1 < p) {
            rb_str_buf_cat(buf, p1, p - p1);
        }
        if (p < e) {
            if (rep) {
                rb_str_buf_cat(buf, rep, replen);
            }
            else {
                repl = rb_yield(rb_enc_str_new(p, e-p, enc));
                str_mod_check(str, sp, slen);
                repl = str_compat_and_valid(repl, enc);
                rb_str_buf_cat(buf, RSTRING_PTR(repl), RSTRING_LEN(repl));
            }
        }
        cr = ENC_CODERANGE_VALID;
    }
    /* repl may be a new string, converted from the argument (rep points into
     * it) or returned by the block, and rb_str_buf_cat may trigger GC while
     * resizing buf before copying from it. Guarding the variable keeps each
     * value assigned to it on the stack until the next assignment. */
    RB_GC_GUARD(repl);
    rb_enc_associate(buf, enc);
    ENC_CODERANGE_SET(buf, cr);
    return buf;
}

/*
 *  call-seq:
 *    scrub(replacement_string = default_replacement_string) -> new_string
 *    scrub{|sequence| ... } -> new_string
 *
 *  Returns a copy of +self+ with each invalid byte sequence replaced
 *  by the given +replacement_string+.
 *
 *  With no block given, replaces each invalid sequence
 *  with the given +default_replacement_string+
 *  (by default, <tt>"�"</tt> for a Unicode encoding, <tt>'?'</tt> otherwise):
 *
 *    "foo\x81\x81bar".scrub                            # => "foo��bar"
 *    "foo\x81\x81bar".force_encoding('US-ASCII').scrub # => "foo??bar"
 *    "foo\x81\x81bar".scrub('xyzzy')                   # => "fooxyzzyxyzzybar"
 *
 *  With a block given, calls the block with each invalid sequence,
 *  and replaces that sequence with the return value of the block:
 *
 *    "foo\x81\x81bar".scrub {|sequence| p sequence; 'XYZZY' } # => "fooXYZZYXYZZYbar"
 *
 *  Output :
 *
 *    "\x81"
 *    "\x81"
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */
static VALUE
str_scrub(int argc, VALUE *argv, VALUE str)
{
    VALUE repl = argc ? (rb_check_arity(argc, 0, 1), argv[0]) : Qnil;
    VALUE new = rb_str_scrub(str, repl);
    return NIL_P(new) ? str_duplicate(rb_cString, str): new;
}

/*
 *  call-seq:
 *    scrub!(replacement_string = default_replacement_string) -> self
 *    scrub!{|sequence| ... } -> self
 *
 *  Like String#scrub, except that:
 *
 *  - Any replacements are made in +self+.
 *  - Returns +self+.
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */
static VALUE
str_scrub_bang(int argc, VALUE *argv, VALUE str)
{
    VALUE repl = argc ? (rb_check_arity(argc, 0, 1), argv[0]) : Qnil;
    VALUE new = rb_str_scrub(str, repl);
    if (!NIL_P(new)) rb_str_replace(str, new);
    return str;
}

#ifdef USE_NARAKU
/* The normalization by Naraku, without lib/unicode_normalize: the scan by the
 * quick check of the UCD copies a text that is already normalized. */

/* The form and the mode of the arguments of unicode_normalize and so on
 * (`*form_valid` is false for an unknown form, whose error comes after the
 * encoding's). */
static VALUE
str_normalize_args(int argc, VALUE *argv, rb_encoding *enc, nk_normalization_form_t *form, bool *form_valid, nk_charset_mode_t *mode)
{
    VALUE form_value = Qnil, opts;
    int positional = rb_scan_args(argc, argv, "01:", &form_value, &opts);
    *mode = str_unicode_consistent_from_opts(opts, enc) ? NK_CHARSET_CONSISTENT : NK_CHARSET_COMPAT;
    *form_valid = true;
    if (positional == 0) {
        *form = NK_NORMALIZATION_NFC;
    }
    else if (form_value == ID2SYM(rb_intern("nfc"))) {
        *form = NK_NORMALIZATION_NFC;
    }
    else if (form_value == ID2SYM(rb_intern("nfd"))) {
        *form = NK_NORMALIZATION_NFD;
    }
    else if (form_value == ID2SYM(rb_intern("nfkc"))) {
        *form = NK_NORMALIZATION_NFKC;
    }
    else if (form_value == ID2SYM(rb_intern("nfkd"))) {
        *form = NK_NORMALIZATION_NFKD;
    }
    else {
        *form = NK_NORMALIZATION_NFC;
        *form_valid = false;
    }
    return form_value;
}

/* Raises the error of the normalization of str: Encoding::CompatibilityError
 * for an encoding without the normalization, and ArgumentError
 * for an invalid byte sequence (in every encoding, as for UTF-8 before). */
NORETURN(static void str_normalize_raise(nk_error_t err, rb_encoding *enc));
static void
str_normalize_raise(nk_error_t err, rb_encoding *enc)
{
    if (err == NK_ERR_UNSUPPORTED_ENCODING) {
        rb_raise(rb_eEncCompatError, "Unicode Normalization not appropriate for %s", rb_enc_name(enc));
    }
    if (err == NK_ERR_INVALID_BYTE_SEQUENCE) {
        rb_raise(rb_eArgError, "invalid byte sequence in %s", rb_enc_name(enc));
    }
    rb_raise(rb_eRuntimeError, "Unicode Normalization failed: %s", (const char *)nk_error_message(err));
}

/* The Naraku encoding of str: Encoding::CompatibilityError for an encoding
 * that Naraku does not have (the dummy ones) or that has no normalization.
 * With an unknown form, ArgumentError after that check, except for US-ASCII,
 * which is as it is (as before). Returns NULL when str is as it is. */
static const nk_encoding_t *
str_normalize_encoding(VALUE str, rb_encoding *enc, nk_charset_mode_t mode, bool form_valid, VALUE form_value)
{
    const nk_encoding_t *nk = enc->naraku_encoding;
    if (!nk) {
        str_normalize_raise(NK_ERR_UNSUPPORTED_ENCODING, enc);
    }
    bool normalized;
    nk_error_t err = nk_encoding_is_normalized(nk, mode, NK_NORMALIZATION_NFC, (const uint8_t *)"", 0, &normalized);
    if (err != NK_SUCCESS) {
        str_normalize_raise(err, enc);
    }
    if (!form_valid) {
        if (nk->scheme == NK_SCHEME_US_ASCII) {
            return NULL;
        }
        rb_raise(rb_eArgError, "Invalid normalization form %"PRIsVALUE".", form_value);
    }
    /* A string of known 7-bit ASCII is in every form (the ASCII characters
     * of an ASCII-compatible encoding are ASCII). */
    if (ENC_CODERANGE(str) == ENC_CODERANGE_7BIT && rb_enc_asciicompat(enc)) {
        return NULL;
    }
    return nk;
}

/* Whether str is in the form (str as it is: NULL from str_normalize_encoding).
 * Naraku reads str only up to the first piece that the normalization changes;
 * an invalid byte sequence after it is an error by the coderange of str, which
 * the string keeps, without another scan of the rest by Naraku. */
static bool
str_normalized_p(VALUE str, const nk_encoding_t *nk, nk_charset_mode_t mode, nk_normalization_form_t form, rb_encoding *enc)
{
    if (!nk) return true;
    size_t n = RSTRING_LEN(str), span = 0;
    nk_error_t err = nk_encoding_normalized_span(nk, mode, form, (const uint8_t *)RSTRING_PTR(str), n, &span);
    RB_GC_GUARD(str);
    if (err != NK_SUCCESS) {
        str_normalize_raise(err, enc);
    }
    if (span == n) return true;
    if (rb_enc_str_coderange(str) == ENC_CODERANGE_BROKEN) {
        str_normalize_raise(NK_ERR_INVALID_BYTE_SEQUENCE, enc);
    }
    return false;
}

/* The normalization of str (not normalized) as a new string. The output grows
 * whenever Naraku stops before the end of the input. */
static VALUE
str_normalize_new(VALUE str, const nk_encoding_t *nk, nk_charset_mode_t mode, nk_normalization_form_t form, rb_encoding *enc)
{
    size_t n = RSTRING_LEN(str);
    size_t cap = n + n / 4 + 16;
    VALUE out = rb_str_new(NULL, (long)cap);
    size_t read = 0, written = 0;
    for (;;) {
        nk_normalize_t r = nk_encoding_normalize(nk, mode, form, (const uint8_t *)RSTRING_PTR(str) + read, n - read,
                                                 (uint8_t *)RSTRING_PTR(out) + written, cap - written);
        read += r.read;
        written += r.written;
        if (r.error != NK_SUCCESS) {
            str_normalize_raise(r.error, enc);
        }
        if (read == n) break;
        if (cap > LONG_MAX / 2) rb_raise(rb_eArgError, "string size too big");
        cap *= 2;
        rb_str_resize(out, (long)cap);
    }
    RB_GC_GUARD(str);
    rb_str_resize(out, (long)written);
    rb_enc_associate(out, enc);
    return out;
}

static VALUE
str_unicode_normalize(int argc, VALUE *argv, VALUE str, bool bang)
{
    nk_normalization_form_t form;
    bool form_valid;
    nk_charset_mode_t mode;
    rb_encoding *enc = STR_ENC_GET(str);
    VALUE form_value = str_normalize_args(argc, argv, enc, &form, &form_valid, &mode);
    const nk_encoding_t *nk = str_normalize_encoding(str, enc, mode, form_valid, form_value);
    if (str_normalized_p(str, nk, mode, form, enc)) {
        if (bang) {
            rb_check_frozen(str);
            return str;
        }
        return str_duplicate(rb_cString, str);
    }
    VALUE normalized = str_normalize_new(str, nk, mode, form, enc);
    return bang ? rb_str_replace(str, normalized) : normalized;
}

#else
static ID id_normalize;
static ID id_normalized_p;
static VALUE mUnicodeNormalize;

static VALUE
unicode_normalize_common(int argc, VALUE *argv, VALUE str, ID id)
{
    static int UnicodeNormalizeRequired = 0;
    VALUE argv2[2], opts;
    int positional = rb_scan_args(argc, argv, "01:", &argv2[1], &opts);

    str_unicode_consistent_from_opts(opts, STR_ENC_GET(str));
    if (!UnicodeNormalizeRequired) {
        rb_require("unicode_normalize/normalize.rb");
        UnicodeNormalizeRequired = 1;
    }
    argv2[0] = str;
    return rb_funcallv(mUnicodeNormalize, id, positional+1, argv2);
}

#endif

/*
 *  call-seq:
 *    unicode_normalize(form = :nfc, unicode_consistent: false) -> string
 *
 *  Returns a copy of +self+ with
 *  {Unicode normalization}[https://unicode.org/reports/tr15] applied.
 *
 *  Argument +form+ must be one of the following symbols
 *  (see {Unicode normalization forms}[https://unicode.org/reports/tr15/#Norm_Forms]):
 *
 *  - +:nfc+: Canonical decomposition, followed by canonical composition.
 *  - +:nfd+: Canonical decomposition.
 *  - +:nfkc+: Compatibility decomposition, followed by canonical composition.
 *  - +:nfkd+: Compatibility decomposition.
 *
 *  The encoding of +self+ must be one of:
 *
 *  - <tt>Encoding::UTF_8</tt>.
 *  - <tt>Encoding::UTF_16BE</tt>.
 *  - <tt>Encoding::UTF_16LE</tt>.
 *  - <tt>Encoding::UTF_32BE</tt>.
 *  - <tt>Encoding::UTF_32LE</tt>.
 *  - <tt>Encoding::GB18030</tt>.
 *  - <tt>Encoding::UCS_2BE</tt>.
 *  - <tt>Encoding::UCS_4BE</tt>.
 *
 *  With <tt>unicode_consistent: true</tt>, a string in any other encoding
 *  is normalized through its characters mapped to Unicode,
 *  except the parts whose results the encoding cannot represent,
 *  which are not changed:
 *
 *    s = "ｶﾞ".encode('Shift_JIS') # Halfwidth "ｶﾞ".
 *    s.unicode_normalize(:nfkc, unicode_consistent: true) == "ガ".encode('Shift_JIS') # => true
 *
 *  Examples:
 *
 *    "a\u0300".unicode_normalize       # => "à"  # Lowercase 'a' with grave accens.
 *    "a\u0300".unicode_normalize(:nfd) # => "à"  # Same.
 *
 *  Related: see {Converting to New String}[rdoc-ref:String@Converting+to+New+String].
 *
 */
static VALUE
rb_str_unicode_normalize(int argc, VALUE *argv, VALUE str)
{
#ifdef USE_NARAKU
    return str_unicode_normalize(argc, argv, str, false);
#else
    return unicode_normalize_common(argc, argv, str, id_normalize);
#endif
}

/*
 *  call-seq:
 *    unicode_normalize!(form = :nfc, unicode_consistent: false) -> self
 *
 *  Like String#unicode_normalize, except that the normalization
 *  is performed on +self+ (not on a copy of +self+).
 *
 *  Related: see {Modifying}[rdoc-ref:String@Modifying].
 *
 */
static VALUE
rb_str_unicode_normalize_bang(int argc, VALUE *argv, VALUE str)
{
#ifdef USE_NARAKU
    return str_unicode_normalize(argc, argv, str, true);
#else
    return rb_str_replace(str, unicode_normalize_common(argc, argv, str, id_normalize));
#endif
}

/*  call-seq:
 *   unicode_normalized?(form = :nfc, unicode_consistent: false) -> true or false
 *
 *  Returns whether +self+ is in the given +form+ of Unicode normalization;
 *  see String#unicode_normalize.
 *
 *  The +form+ must be one of +:nfc+, +:nfd+, +:nfkc+, or +:nfkd+.
 *
 *  Examples:
 *
 *    "a\u0300".unicode_normalized?       # => false
 *    "a\u0300".unicode_normalized?(:nfd) # => true
 *    "\u00E0".unicode_normalized?        # => true
 *    "\u00E0".unicode_normalized?(:nfd)  # => false
 *
 *
 *  Raises an exception if +self+ is not in a Unicode encoding:
 *
 *    s = "\xE0".force_encoding(Encoding::ISO_8859_1)
 *    s.unicode_normalized? # Raises Encoding::CompatibilityError
 *
 *  Related: see {Querying}[rdoc-ref:String@Querying].
 */
static VALUE
rb_str_unicode_normalized_p(int argc, VALUE *argv, VALUE str)
{
#ifdef USE_NARAKU
    nk_normalization_form_t form;
    bool form_valid;
    nk_charset_mode_t mode;
    rb_encoding *enc = STR_ENC_GET(str);
    VALUE form_value = str_normalize_args(argc, argv, enc, &form, &form_valid, &mode);
    const nk_encoding_t *nk = str_normalize_encoding(str, enc, mode, form_valid, form_value);
    return RBOOL(str_normalized_p(str, nk, mode, form, enc));
#else
    return unicode_normalize_common(argc, argv, str, id_normalized_p);
#endif
}

/**********************************************************************
 * Document-class: Symbol
 *
 * A +Symbol+ object represents a named identifier inside the Ruby interpreter.
 *
 * You can create a +Symbol+ object explicitly with:
 *
 * - A {symbol literal}[rdoc-ref:syntax/literals.rdoc@Symbol+Literals].
 *
 * The same +Symbol+ object will be
 * created for a given name or string for the duration of a program's
 * execution, regardless of the context or meaning of that name. Thus
 * if <code>Fred</code> is a constant in one context, a method in
 * another, and a class in a third, the +Symbol+ <code>:Fred</code>
 * will be the same object in all three contexts.
 *
 *     module One
 *       class Fred
 *       end
 *       $f1 = :Fred
 *     end
 *     module Two
 *       Fred = 1
 *       $f2 = :Fred
 *     end
 *     def Fred()
 *     end
 *     $f3 = :Fred
 *     $f1.object_id   #=> 2514190
 *     $f2.object_id   #=> 2514190
 *     $f3.object_id   #=> 2514190
 *
 * Constant, method, and variable names are returned as symbols:
 *
 *     module One
 *       Two = 2
 *       def three; 3 end
 *       @four = 4
 *       @@five = 5
 *       $six = 6
 *     end
 *     seven = 7
 *
 *     One.constants
 *     # => [:Two]
 *     One.instance_methods(true)
 *     # => [:three]
 *     One.instance_variables
 *     # => [:@four]
 *     One.class_variables
 *     # => [:@@five]
 *     global_variables.grep(/six/)
 *     # => [:$six]
 *     local_variables
 *     # => [:seven]
 *
 * A +Symbol+ object differs from a String object in that
 * a +Symbol+ object represents an identifier, while a String object
 * represents text or data.
 *
 * == What's Here
 *
 * First, what's elsewhere. Class +Symbol+:
 *
 * - Inherits from {class Object}[rdoc-ref:Object@Whats+Here].
 * - Includes {module Comparable}[rdoc-ref:Comparable@Whats+Here].
 *
 * Here, class +Symbol+ provides methods that are useful for:
 *
 * - {Querying}[rdoc-ref:Symbol@Methods+for+Querying]
 * - {Comparing}[rdoc-ref:Symbol@Methods+for+Comparing]
 * - {Converting}[rdoc-ref:Symbol@Methods+for+Converting]
 *
 * === Methods for Querying
 *
 * - ::all_symbols: Returns an array of the symbols currently in Ruby's symbol table.
 * - #=~: Returns the index of the first substring in symbol that matches a
 *   given Regexp or other object; returns +nil+ if no match is found.
 * - #[], #slice : Returns a substring of symbol
 *   determined by a given index, start/length, or range, or string.
 * - #empty?: Returns +true+ if +self.length+ is zero; +false+ otherwise.
 * - #encoding: Returns the Encoding object that represents the encoding
 *   of symbol.
 * - #end_with?: Returns +true+ if symbol ends with
 *   any of the given strings.
 * - #match: Returns a MatchData object if symbol
 *   matches a given Regexp; +nil+ otherwise.
 * - #match?: Returns +true+ if symbol
 *   matches a given Regexp; +false+ otherwise.
 * - #length, #size: Returns the number of characters in symbol.
 * - #start_with?: Returns +true+ if symbol starts with
 *   any of the given strings.
 *
 * === Methods for Comparing
 *
 * - #<=>: Returns -1, 0, or 1 as a given symbol is smaller than, equal to,
 *   or larger than symbol.
 * - #==, #===: Returns +true+ if a given symbol has the same content and
 *   encoding.
 * - #casecmp: Ignoring case, returns -1, 0, or 1 as a given
 *   symbol is smaller than, equal to, or larger than symbol.
 * - #casecmp?: Returns +true+ if symbol is equal to a given symbol
 *   after Unicode case folding; +false+ otherwise.
 *
 * === Methods for Converting
 *
 * - #capitalize: Returns symbol with the first character upcased
 *   and all other characters downcased.
 * - #downcase: Returns symbol with all characters downcased.
 * - #inspect: Returns the string representation of +self+ as a symbol literal.
 * - #name: Returns the frozen string corresponding to symbol.
 * - #succ, #next: Returns the symbol that is the successor to symbol.
 * - #swapcase: Returns symbol with all upcase characters downcased
 *   and all downcase characters upcased.
 * - #to_proc: Returns a Proc object which responds to the method named by symbol.
 * - #to_s, #id2name: Returns the string corresponding to +self+.
 * - #to_sym, #intern: Returns +self+.
 * - #upcase: Returns symbol with all characters upcased.
 *
 */


/*
 *  call-seq:
 *    self == other -> true or false
 *
 *  Returns whether +other+ is the same object as +self+.
 */

#define sym_equal rb_obj_equal

static int
sym_printable(const char *s, const char *send, rb_encoding *enc)
{
    while (s < send) {
        int n;
        int c = rb_enc_precise_mbclen(s, send, enc);

        if (!MBCLEN_CHARFOUND_P(c)) return FALSE;
        n = MBCLEN_CHARFOUND_LEN(c);
        c = rb_enc_mbc_to_codepoint(s, send, enc);
        if (!rb_enc_isprint(c, enc)) return FALSE;
        s += n;
    }
    return TRUE;
}

int
rb_str_symname_p(VALUE sym)
{
    rb_encoding *enc;
    const char *ptr;
    rb_len_t len;
    rb_encoding *resenc = rb_default_internal_encoding();

    if (resenc == NULL) resenc = rb_default_external_encoding();
    enc = STR_ENC_GET(sym);
    ptr = RSTRING_PTR(sym);
    len = RSTRING_LEN(sym);
    if ((resenc != enc && !rb_str_is_ascii_only_p(sym)) || len != (rb_len_t)strlen(ptr) ||
        !rb_enc_symname2_p(ptr, len, enc) || !sym_printable(ptr, ptr + len, enc)) {
        return FALSE;
    }
    return TRUE;
}

VALUE
rb_str_quote_unprintable(VALUE str)
{
    rb_encoding *enc;
    const char *ptr;
    rb_len_t len;
    rb_encoding *resenc;

    Check_Type(str, T_STRING);
    resenc = rb_default_internal_encoding();
    if (resenc == NULL) resenc = rb_default_external_encoding();
    enc = STR_ENC_GET(str);
    ptr = RSTRING_PTR(str);
    len = RSTRING_LEN(str);
    if ((resenc != enc && !rb_str_is_ascii_only_p(str)) ||
        !sym_printable(ptr, ptr + len, enc)) {
        return rb_str_escape(str);
    }
    return str;
}

VALUE
rb_id_quote_unprintable(ID id)
{
    VALUE str = rb_id2str(id);
    if (!rb_str_symname_p(str)) {
        return rb_str_escape(str);
    }
    return str;
}

/*
 *  call-seq:
 *    inspect -> string
 *
 *  Returns a string representation of +self+ (including the leading colon):
 *
 *    :foo.inspect # => ":foo"
 *
 *  Related:  Symbol#to_s, Symbol#name.
 *
 */

static VALUE
sym_inspect(VALUE sym)
{
    VALUE str = rb_sym2str(sym);
    const char *ptr;
    rb_len_t len;
    char *dest;

    if (!rb_str_symname_p(str)) {
        str = rb_str_inspect(str);
        len = RSTRING_LEN(str);
        rb_str_resize(str, len + 1);
        dest = RSTRING_PTR(str);
        memmove(dest + 1, dest, len);
    }
    else {
        rb_encoding *enc = STR_ENC_GET(str);
        VALUE orig_str = str;

        len = RSTRING_LEN(orig_str);
        str = rb_enc_str_new(0, len + 1, enc);

        // Get data pointer after allocation
        ptr = RSTRING_PTR(orig_str);
        dest = RSTRING_PTR(str);
        memcpy(dest + 1, ptr, len);

        RB_GC_GUARD(orig_str);
    }
    dest[0] = ':';

    RUBY_ASSERT_BUILTIN_TYPE(str, T_STRING);

    return str;
}

VALUE
rb_sym_to_s(VALUE sym)
{
    return rb_sym2str(sym);
}

VALUE
rb_sym_proc_call(ID mid, int argc, const VALUE *argv, int kw_splat, VALUE passed_proc)
{
    VALUE obj;

    if (argc < 1) {
        rb_raise(rb_eArgError, "no receiver given");
    }
    obj = argv[0];
    return rb_funcall_with_block_kw(obj, mid, argc - 1, argv + 1, passed_proc, kw_splat);
}

/*
 *  call-seq:
 *    succ
 *
 *  Equivalent to <tt>self.to_s.succ.to_sym</tt>:
 *
 *    :foo.succ # => :fop
 *
 *  Related: String#succ.
 */

static VALUE
sym_succ(VALUE sym)
{
    return rb_str_intern(rb_str_succ(rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    self <=> other -> -1, 0, 1, or nil
 *
 *  Compares +self+ and +other+, using String#<=>.
 *
 *  Returns:
 *
 *  - <tt>self.to_s <=> other.to_s</tt>, if +other+ is a symbol.
 *  - +nil+, otherwise.
 *
 *  Examples:
 *
 *    :bar <=> :foo  # => -1
 *    :foo <=> :foo  # => 0
 *    :foo <=> :bar  # => 1
 *    :foo <=> 'bar' # => nil
 *
 *  \Class \Symbol includes module Comparable,
 *  each of whose methods uses Symbol#<=> for comparison.
 *
 *  Related: String#<=>.
 */

static VALUE
sym_cmp(VALUE sym, VALUE other)
{
    if (!SYMBOL_P(other)) {
        return Qnil;
    }
    return rb_str_cmp_m(rb_sym2str(sym), rb_sym2str(other));
}

/*
 *  call-seq:
 *    casecmp(object) -> -1, 0, 1, or nil
 *
 *  Like Symbol#<=>, but case-insensitive;
 *  equivalent to <tt>self.to_s.casecmp(object.to_s)</tt>:
 *
 *    lower = :abc
 *    upper = :ABC
 *    upper.casecmp(lower) # => 0
 *    lower.casecmp(lower) # => 0
 *    lower.casecmp(upper) # => 0
 *
 *  Returns nil if +self+ and +object+ have incompatible encodings,
 *  or if +object+ is not a symbol:
 *
 *    sym = 'äöü'.encode("ISO-8859-1").to_sym
 *    other_sym = 'ÄÖÜ'
 *    sym.casecmp(other_sym) # => nil
 *    :foo.casecmp(2)        # => nil
 *
 *  Unlike Symbol#casecmp?,
 *  case-insensitivity does not work for characters outside of 'A'..'Z' and 'a'..'z':
 *
 *    lower = :äöü
 *    upper = :ÄÖÜ
 *    upper.casecmp(lower) # => -1
 *    lower.casecmp(lower) # => 0
 *    lower.casecmp(upper) # => 1
 *
 *  Related: Symbol#casecmp?, String#casecmp.
 *
 */

static VALUE
sym_casecmp(VALUE sym, VALUE other)
{
    if (!SYMBOL_P(other)) {
        return Qnil;
    }
    return str_casecmp(rb_sym2str(sym), rb_sym2str(other));
}

/*
 *  call-seq:
 *    casecmp?(object, *mapping) -> true, false, or nil
 *
 *  Returns +true+ if +self+ and +object+ are equal after Unicode case folding
 *  (that of Symbol#foldcase with the given +mapping+), otherwise +false+:
 *
 *    lower = :abc
 *    upper = :ABC
 *    upper.casecmp?(lower) # => true
 *    lower.casecmp?(lower) # => true
 *    lower.casecmp?(upper) # => true
 *
 *  Returns nil if +self+ and +object+ have incompatible encodings,
 *  or if +object+ is not a symbol:
 *
 *    sym = 'äöü'.encode("ISO-8859-1").to_sym
 *    other_sym = 'ÄÖÜ'
 *    sym.casecmp?(other_sym) # => nil
 *    :foo.casecmp?(2)        # => nil
 *
 *  Unlike Symbol#casecmp, works for characters outside of 'A'..'Z' and 'a'..'z':
 *
 *    lower = :äöü
 *    upper = :ÄÖÜ
 *    upper.casecmp?(lower) # => true
 *    lower.casecmp?(lower) # => true
 *    lower.casecmp?(upper) # => true
 *
 *  Related: Symbol#casecmp, String#casecmp?.
 *
 */

static VALUE
sym_casecmp_p(int argc, VALUE *argv, VALUE sym)
{
    rb_check_arity(argc, 1, UNLIMITED_ARGUMENTS);
    VALUE other = SYMBOL_P(argv[0]) ? rb_sym2str(argv[0]) : Qnil;
    return str_casecmp_p(rb_sym2str(sym), other, argc - 1, argv + 1);
}

/*
 *  call-seq:
 *    self =~ other -> integer or nil
 *
 *  Equivalent to <tt>self.to_s =~ other</tt>,
 *  including possible updates to global variables;
 *  see String#=~.
 *
 */

static VALUE
sym_match(VALUE sym, VALUE other)
{
    return rb_str_match(rb_sym2str(sym), other);
}

/*
 *  call-seq:
 *    match(pattern, offset = 0) -> matchdata or nil
 *    match(pattern, offset = 0) {|matchdata| } -> object
 *
 *  Equivalent to <tt>self.to_s.match</tt>,
 *  including possible updates to global variables;
 *  see String#match.
 *
 */

static VALUE
sym_match_m(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_match_m(argc, argv, rb_sym2str(sym));
}

/*
 *  call-seq:
 *    match?(pattern, offset) -> true or false
 *
 *  Equivalent to <tt>sym.to_s.match?</tt>;
 *  see String#match.
 *
 */

static VALUE
sym_match_m_p(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_match_m_p(argc, argv, sym);
}

/*
 *  call-seq:
 *    self[offset] -> string or nil
 *    self[offset, size] -> string or nil
 *    self[range] -> string or nil
 *    self[regexp, capture = 0] -> string or nil
 *    self[substring] -> string or nil
 *
 *  Equivalent to <tt>symbol.to_s[]</tt>; see String#[].
 *
 */

static VALUE
sym_aref(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_aref_m(argc, argv, rb_sym2str(sym));
}

/*
 *  call-seq:
 *    length -> integer
 *
 *  Equivalent to <tt>self.to_s.length</tt>; see String#length.
 */

static VALUE
sym_length(VALUE sym)
{
    return rb_str_length(rb_sym2str(sym));
}

/*
 *  call-seq:
 *    upcase(mapping) -> symbol
 *
 *  Equivalent to <tt>sym.to_s.upcase.to_sym</tt>.
 *
 *  See String#upcase.
 *
 */

static VALUE
sym_upcase(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_intern(rb_str_upcase(argc, argv, rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    downcase(mapping) -> symbol
 *
 *  Equivalent to <tt>sym.to_s.downcase.to_sym</tt>.
 *
 *  See String#downcase.
 *
 *  Related: Symbol#upcase.
 *
 */

static VALUE
sym_downcase(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_intern(rb_str_downcase(argc, argv, rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    foldcase(mapping) -> symbol
 *
 *  Equivalent to <tt>sym.to_s.foldcase.to_sym</tt>.
 *
 *  See String#foldcase.
 *
 */

static VALUE
sym_foldcase(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_intern(rb_str_foldcase(argc, argv, rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    capitalize(mapping) -> symbol
 *
 *  Equivalent to <tt>sym.to_s.capitalize.to_sym</tt>.
 *
 *  See String#capitalize.
 *
 */

static VALUE
sym_capitalize(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_intern(rb_str_capitalize(argc, argv, rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    swapcase(mapping) -> symbol
 *
 *  Equivalent to <tt>sym.to_s.swapcase.to_sym</tt>.
 *
 *  See String#swapcase.
 *
 */

static VALUE
sym_swapcase(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_intern(rb_str_swapcase(argc, argv, rb_sym2str(sym)));
}

/*
 *  call-seq:
 *    start_with?(*string_or_regexp) -> true or false
 *
 *  Equivalent to <tt>self.to_s.start_with?</tt>; see String#start_with?.
 *
 */

static VALUE
sym_start_with(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_start_with(argc, argv, rb_sym2str(sym));
}

/*
 *  call-seq:
 *    end_with?(*strings) -> true or false
 *
 *
 *  Equivalent to <tt>self.to_s.end_with?</tt>; see String#end_with?.
 *
 */

static VALUE
sym_end_with(int argc, VALUE *argv, VALUE sym)
{
    return rb_str_end_with(argc, argv, rb_sym2str(sym));
}

/*
 *  call-seq:
 *    encoding -> encoding
 *
 *  Equivalent to <tt>self.to_s.encoding</tt>; see String#encoding.
 *
 */

static VALUE
sym_encoding(VALUE sym)
{
    return rb_obj_encoding(rb_sym2str(sym));
}

static VALUE
string_for_symbol(VALUE name)
{
    if (!RB_TYPE_P(name, T_STRING)) {
        VALUE tmp = rb_check_string_type(name);
        if (NIL_P(tmp)) {
            rb_raise(rb_eTypeError, "%+"PRIsVALUE" is not a symbol nor a string",
                     name);
        }
        name = tmp;
    }
    return name;
}

ID
rb_to_id(VALUE name)
{
    if (SYMBOL_P(name)) {
        return SYM2ID(name);
    }
    name = string_for_symbol(name);
    return rb_intern_str(name);
}

VALUE
rb_to_symbol(VALUE name)
{
    if (SYMBOL_P(name)) {
        return name;
    }
    name = string_for_symbol(name);
    return rb_str_intern(name);
}

/*
 *  call-seq:
 *    Symbol.all_symbols -> array_of_symbols
 *
 *  Returns an array of all symbols currently in Ruby's symbol table:
 *
 *    Symbol.all_symbols.size    # => 9334
 *    Symbol.all_symbols.take(3) # => [:!, :"\"", :"#"]
 *
 */

static VALUE
sym_all_symbols(VALUE _)
{
    return rb_sym_all_symbols();
}

VALUE
rb_str_to_interned_str(VALUE str)
{
    return rb_fstring(str);
}

VALUE
rb_interned_str(const char *ptr, rb_len_t len)
{
    struct RString fake_str = {RBASIC_INIT};
    int encidx = ENCINDEX_US_ASCII;
    int coderange = ENC_CODERANGE_7BIT;
    if (len > 0 && search_nonascii(ptr, ptr + len)) {
        encidx = ENCINDEX_ASCII_8BIT;
        coderange = ENC_CODERANGE_VALID;
    }
    VALUE str = setup_fake_str(&fake_str, ptr, len, encidx);
    ENC_CODERANGE_SET(str, coderange);
    return register_fstring(str, true, false);
}

VALUE
rb_interned_str_cstr(const char *ptr)
{
    return rb_interned_str(ptr, strlen(ptr));
}

VALUE
rb_enc_interned_str(const char *ptr, rb_len_t len, rb_encoding *enc)
{
    if (enc != NULL && UNLIKELY(rb_enc_autoload_p(enc))) {
        rb_enc_autoload(enc);
    }

    struct RString fake_str = {RBASIC_INIT};
    return register_fstring(rb_setup_fake_str(&fake_str, ptr, len, enc), true, false);
}

VALUE
rb_enc_literal_str(const char *ptr, rb_len_t len, rb_encoding *enc)
{
    return rb_enc_literal_str_cr(ptr, len, enc, ENC_CODERANGE_UNKNOWN);
}

VALUE
rb_enc_literal_str_cr(const char *ptr, rb_len_t len, rb_encoding *enc, int cr)
{
    if (enc != NULL && UNLIKELY(rb_enc_autoload_p(enc))) {
        rb_enc_autoload(enc);
    }

    struct RString fake_str = {RBASIC_INIT};
    VALUE str = rb_setup_fake_str(&fake_str, ptr, len, enc);
    ENC_CODERANGE_SET(str, cr);
    str = register_fstring(str, true, true);
    RUBY_ASSERT(RB_OBJ_SHAREABLE_P(str) && (rb_gc_verify_shareable(str), 1));
    return str;
}

VALUE
rb_enc_interned_str_cstr(const char *ptr, rb_encoding *enc)
{
    return rb_enc_interned_str(ptr, strlen(ptr), enc);
}

#if USE_YJIT || USE_ZJIT
void
rb_jit_str_concat_codepoint(VALUE str, VALUE codepoint)
{
    if (RB_LIKELY(ENCODING_GET_INLINED(str) == rb_ascii8bit_encindex())) {
        ssize_t code = RB_NUM2SSIZE(codepoint);

        if (RB_LIKELY(code >= 0 && code < 0xff)) {
            rb_str_buf_cat_byte(str, (char) code);
            return;
        }
    }

    rb_str_concat(str, codepoint);
}
#endif

static int
fstring_set_class_i(VALUE *str, void *data)
{
    RBASIC_SET_CLASS(*str, rb_cString);

    return ST_CONTINUE;
}

void
Init_String(void)
{
    rb_cString  = rb_define_class("String", rb_cObject);

    rb_concurrent_set_foreach_with_replace(fstring_table_obj, fstring_set_class_i, NULL);

    rb_include_module(rb_cString, rb_mComparable);
    rb_define_alloc_func(rb_cString, empty_str_alloc);
    rb_define_singleton_method(rb_cString, "new", rb_str_s_new, -1);
    rb_define_singleton_method(rb_cString, "try_convert", rb_str_s_try_convert, 1);
    rb_define_method(rb_cString, "replace", rb_str_replace, 1);
    rb_define_method(rb_cString, "initialize_copy", rb_str_replace, 1);
    rb_define_method(rb_cString, "<=>", rb_str_cmp_m, 1);
    rb_define_method(rb_cString, "==", rb_str_equal, 1);
    rb_define_method(rb_cString, "===", rb_str_equal, 1);
    rb_define_method(rb_cString, "eql?", rb_str_eql, 1);
    rb_define_method(rb_cString, "hash", rb_str_hash_m, 0);
    rb_define_method(rb_cString, "casecmp", rb_str_casecmp, 1);
    rb_define_method(rb_cString, "casecmp?", rb_str_casecmp_p, -1);
    rb_define_method(rb_cString, "+", rb_str_plus, 1);
    rb_define_method(rb_cString, "*", rb_str_times, 1);
    rb_define_method(rb_cString, "%", rb_str_format_m, 1);
    rb_define_method(rb_cString, "[]", rb_str_aref_m, -1);
    rb_define_method(rb_cString, "[]=", rb_str_aset_m, -1);
    rb_define_method(rb_cString, "insert", rb_str_insert, 2);
    rb_define_method(rb_cString, "length", rb_str_length, 0);
    rb_define_method(rb_cString, "size", rb_str_length, 0);
    rb_define_method(rb_cString, "bytesize", rb_str_bytesize, 0);
    rb_define_method(rb_cString, "empty?", rb_str_empty, 0);
    rb_define_method(rb_cString, "=~", rb_str_match, 1);
    rb_define_method(rb_cString, "match", rb_str_match_m, -1);
    rb_define_method(rb_cString, "match?", rb_str_match_m_p, -1);
    rb_define_method(rb_cString, "succ", rb_str_succ, 0);
    rb_define_method(rb_cString, "succ!", rb_str_succ_bang, 0);
    rb_define_method(rb_cString, "next", rb_str_succ, 0);
    rb_define_method(rb_cString, "next!", rb_str_succ_bang, 0);
    rb_define_method(rb_cString, "upto", rb_str_upto, -1);
    rb_define_method(rb_cString, "index", rb_str_index_m, -1);
    rb_define_method(rb_cString, "byteindex", rb_str_byteindex_m, -1);
    rb_define_method(rb_cString, "rindex", rb_str_rindex_m, -1);
    rb_define_method(rb_cString, "byterindex", rb_str_byterindex_m, -1);
    rb_define_method(rb_cString, "clear", rb_str_clear, 0);
    rb_define_method(rb_cString, "chr", rb_str_chr, 0);
    rb_define_method(rb_cString, "getbyte", rb_str_getbyte, 1);
    rb_define_method(rb_cString, "setbyte", rb_str_setbyte, 2);
    rb_define_method(rb_cString, "bit_get", rb_str_bit_get, -1);
    rb_define_method(rb_cString, "bit_set?", rb_str_bit_set_p, -1);
    rb_define_method(rb_cString, "bit_set", rb_str_bit_set, -1);
    rb_define_method(rb_cString, "bit_clear", rb_str_bit_clear, -1);
    rb_define_method(rb_cString, "bit_flip", rb_str_bit_flip, -1);
    rb_define_method(rb_cString, "bit_put", rb_str_bit_put, -1);
    rb_define_method(rb_cString, "bit_count", rb_str_bit_count, -1);
    rb_define_method(rb_cString, "bit_index", rb_str_bit_index, -1);
    rb_define_method(rb_cString, "bitwise_not", rb_str_bitwise_not, 0);
    rb_define_method(rb_cString, "bitwise_not!", rb_str_bitwise_not_bang, 0);
    rb_define_method(rb_cString, "bitwise_and", rb_str_bitwise_and, 1);
    rb_define_method(rb_cString, "bitwise_and!", rb_str_bitwise_and_bang, 1);
    rb_define_method(rb_cString, "bitwise_or", rb_str_bitwise_or, 1);
    rb_define_method(rb_cString, "bitwise_or!", rb_str_bitwise_or_bang, 1);
    rb_define_method(rb_cString, "bitwise_xor", rb_str_bitwise_xor, 1);
    rb_define_method(rb_cString, "bitwise_xor!", rb_str_bitwise_xor_bang, 1);
    rb_define_method(rb_cString, "byteslice", rb_str_byteslice, -1);
    rb_define_method(rb_cString, "bytesplice", rb_str_bytesplice, -1);
    rb_define_method(rb_cString, "scrub", str_scrub, -1);
    rb_define_method(rb_cString, "scrub!", str_scrub_bang, -1);
    rb_define_method(rb_cString, "freeze", rb_str_freeze, 0);
    rb_define_method(rb_cString, "+@", str_uplus, 0);
    rb_define_method(rb_cString, "-@", str_uminus, 0);
    rb_define_method(rb_cString, "dup", rb_str_dup_m, 0);
    rb_define_alias(rb_cString, "dedup", "-@");

    rb_define_method(rb_cString, "to_i", rb_str_to_i, -1);
    rb_define_method(rb_cString, "to_f", rb_str_to_f, 0);
    rb_define_method(rb_cString, "to_s", rb_str_to_s, 0);
    rb_define_method(rb_cString, "to_str", rb_str_to_s, 0);
    rb_define_method(rb_cString, "inspect", rb_str_inspect, 0);
    rb_define_method(rb_cString, "dump", rb_str_dump, 0);
    rb_define_method(rb_cString, "undump", str_undump, 0);

    sym_ascii      = ID2SYM(rb_intern_const("ascii"));
    sym_turkic     = ID2SYM(rb_intern_const("turkic"));
    sym_lithuanian = ID2SYM(rb_intern_const("lithuanian"));
    sym_fold       = ID2SYM(rb_intern_const("fold"));
    sym_unicode_consistent = ID2SYM(rb_intern_const("unicode_consistent"));

    rb_define_method(rb_cString, "upcase", rb_str_upcase, -1);
    rb_define_method(rb_cString, "downcase", rb_str_downcase, -1);
    rb_define_method(rb_cString, "capitalize", rb_str_capitalize, -1);
    rb_define_method(rb_cString, "swapcase", rb_str_swapcase, -1);
    rb_define_method(rb_cString, "foldcase", rb_str_foldcase, -1);

    rb_define_method(rb_cString, "upcase!", rb_str_upcase_bang, -1);
    rb_define_method(rb_cString, "downcase!", rb_str_downcase_bang, -1);
    rb_define_method(rb_cString, "capitalize!", rb_str_capitalize_bang, -1);
    rb_define_method(rb_cString, "swapcase!", rb_str_swapcase_bang, -1);
    rb_define_method(rb_cString, "foldcase!", rb_str_foldcase_bang, -1);

    rb_define_method(rb_cString, "hex", rb_str_hex, 0);
    rb_define_method(rb_cString, "oct", rb_str_oct, 0);
    rb_define_method(rb_cString, "split", rb_str_split_m, -1);
    rb_define_method(rb_cString, "lines", rb_str_lines, -1);
    rb_define_method(rb_cString, "bytes", rb_str_bytes, 0);
    rb_define_method(rb_cString, "chars", rb_str_chars, 0);
    rb_define_method(rb_cString, "codepoints", rb_str_codepoints, 0);
    rb_define_method(rb_cString, "grapheme_clusters", rb_str_grapheme_clusters, -1);
    rb_define_method(rb_cString, "reverse", rb_str_reverse, 0);
    rb_define_method(rb_cString, "reverse!", rb_str_reverse_bang, 0);
    rb_define_method(rb_cString, "concat", rb_str_concat_multi, -1);
    rb_define_method(rb_cString, "append_as_bytes", rb_str_append_as_bytes, -1);
    rb_define_method(rb_cString, "<<", rb_str_concat, 1);
    rb_define_method(rb_cString, "prepend", rb_str_prepend_multi, -1);
    rb_define_method(rb_cString, "crypt", rb_str_crypt, 1);
    rb_define_method(rb_cString, "intern", rb_str_intern, 0); /* in symbol.c */
    rb_define_method(rb_cString, "to_sym", rb_str_intern, 0); /* in symbol.c */
    rb_define_method(rb_cString, "ord", rb_str_ord, 0);

    rb_define_method(rb_cString, "include?", rb_str_include, 1);
    rb_define_method(rb_cString, "start_with?", rb_str_start_with, -1);
    rb_define_method(rb_cString, "end_with?", rb_str_end_with, -1);

    rb_define_method(rb_cString, "scan", rb_str_scan, 1);

    rb_define_method(rb_cString, "ljust", rb_str_ljust, -1);
    rb_define_method(rb_cString, "rjust", rb_str_rjust, -1);
    rb_define_method(rb_cString, "center", rb_str_center, -1);

    rb_define_method(rb_cString, "sub", rb_str_sub, -1);
    rb_define_method(rb_cString, "gsub", rb_str_gsub, -1);
    rb_define_method(rb_cString, "chop", rb_str_chop, 0);
    rb_define_method(rb_cString, "chomp", rb_str_chomp, -1);
    rb_define_method(rb_cString, "strip", rb_str_strip, -1);
    rb_define_method(rb_cString, "lstrip", rb_str_lstrip, -1);
    rb_define_method(rb_cString, "rstrip", rb_str_rstrip, -1);
    rb_define_method(rb_cString, "delete_prefix", rb_str_delete_prefix, 1);
    rb_define_method(rb_cString, "delete_suffix", rb_str_delete_suffix, 1);

    rb_define_method(rb_cString, "sub!", rb_str_sub_bang, -1);
    rb_define_method(rb_cString, "gsub!", rb_str_gsub_bang, -1);
    rb_define_method(rb_cString, "chop!", rb_str_chop_bang, 0);
    rb_define_method(rb_cString, "chomp!", rb_str_chomp_bang, -1);
    rb_define_method(rb_cString, "strip!", rb_str_strip_bang, -1);
    rb_define_method(rb_cString, "lstrip!", rb_str_lstrip_bang, -1);
    rb_define_method(rb_cString, "rstrip!", rb_str_rstrip_bang, -1);
    rb_define_method(rb_cString, "delete_prefix!", rb_str_delete_prefix_bang, 1);
    rb_define_method(rb_cString, "delete_suffix!", rb_str_delete_suffix_bang, 1);

    rb_define_method(rb_cString, "tr", rb_str_tr, -1);
    rb_define_method(rb_cString, "tr_s", rb_str_tr_s, 2);
    rb_define_method(rb_cString, "delete", rb_str_delete, -1);
    rb_define_method(rb_cString, "squeeze", rb_str_squeeze, -1);
    rb_define_method(rb_cString, "count", rb_str_count, -1);

    rb_define_method(rb_cString, "tr!", rb_str_tr_bang, -1);
    rb_define_method(rb_cString, "tr_s!", rb_str_tr_s_bang, 2);
    rb_define_method(rb_cString, "delete!", rb_str_delete_bang, -1);
    rb_define_method(rb_cString, "squeeze!", rb_str_squeeze_bang, -1);

    rb_define_method(rb_cString, "each_line", rb_str_each_line, -1);
    rb_define_method(rb_cString, "each_byte", rb_str_each_byte, 0);
    rb_define_method(rb_cString, "each_char", rb_str_each_char, 0);
    rb_define_method(rb_cString, "each_codepoint", rb_str_each_codepoint, 0);
    rb_define_method(rb_cString, "each_grapheme_cluster", rb_str_each_grapheme_cluster, -1);

    rb_define_method(rb_cString, "sum", rb_str_sum, -1);

    rb_define_method(rb_cString, "slice", rb_str_aref_m, -1);
    rb_define_method(rb_cString, "slice!", rb_str_slice_bang, -1);

    rb_define_method(rb_cString, "partition", rb_str_partition, 1);
    rb_define_method(rb_cString, "rpartition", rb_str_rpartition, 1);

    rb_define_method(rb_cString, "encoding", rb_obj_encoding, 0); /* in encoding.c */
    rb_define_method(rb_cString, "force_encoding", rb_str_force_encoding, 1);
    rb_define_method(rb_cString, "b", rb_str_b, 0);

#ifndef USE_NARAKU
    /* define UnicodeNormalize module here so that we don't have to look it up */
    mUnicodeNormalize          = rb_define_module("UnicodeNormalize");
    id_normalize               = rb_intern_const("normalize");
    id_normalized_p            = rb_intern_const("normalized?");
#endif

    rb_define_method(rb_cString, "unicode_normalize", rb_str_unicode_normalize, -1);
    rb_define_method(rb_cString, "unicode_normalize!", rb_str_unicode_normalize_bang, -1);
    rb_define_method(rb_cString, "unicode_normalized?", rb_str_unicode_normalized_p, -1);

    rb_fs = Qnil;
    rb_define_hooked_variable("$;", &rb_fs, 0, rb_fs_setter);
    rb_define_hooked_variable("$-F", &rb_fs, 0, rb_fs_setter);
    rb_gc_register_address(&rb_fs);

    rb_cSymbol = rb_define_class("Symbol", rb_cObject);
    rb_include_module(rb_cSymbol, rb_mComparable);
    rb_undef_alloc_func(rb_cSymbol);
    rb_undef_method(CLASS_OF(rb_cSymbol), "new");
    rb_define_singleton_method(rb_cSymbol, "all_symbols", sym_all_symbols, 0);

    rb_define_method(rb_cSymbol, "==", sym_equal, 1);
    rb_define_method(rb_cSymbol, "===", sym_equal, 1);
    rb_define_method(rb_cSymbol, "inspect", sym_inspect, 0);
    rb_define_method(rb_cSymbol, "to_proc", rb_sym_to_proc, 0); /* in proc.c */
    rb_define_method(rb_cSymbol, "succ", sym_succ, 0);
    rb_define_method(rb_cSymbol, "next", sym_succ, 0);

    rb_define_method(rb_cSymbol, "<=>", sym_cmp, 1);
    rb_define_method(rb_cSymbol, "casecmp", sym_casecmp, 1);
    rb_define_method(rb_cSymbol, "casecmp?", sym_casecmp_p, -1);
    rb_define_method(rb_cSymbol, "=~", sym_match, 1);

    rb_define_method(rb_cSymbol, "[]", sym_aref, -1);
    rb_define_method(rb_cSymbol, "slice", sym_aref, -1);
    rb_define_method(rb_cSymbol, "length", sym_length, 0);
    rb_define_method(rb_cSymbol, "size", sym_length, 0);
    rb_define_method(rb_cSymbol, "match", sym_match_m, -1);
    rb_define_method(rb_cSymbol, "match?", sym_match_m_p, -1);

    rb_define_method(rb_cSymbol, "upcase", sym_upcase, -1);
    rb_define_method(rb_cSymbol, "downcase", sym_downcase, -1);
    rb_define_method(rb_cSymbol, "capitalize", sym_capitalize, -1);
    rb_define_method(rb_cSymbol, "swapcase", sym_swapcase, -1);
    rb_define_method(rb_cSymbol, "foldcase", sym_foldcase, -1);

    rb_define_method(rb_cSymbol, "start_with?", sym_start_with, -1);
    rb_define_method(rb_cSymbol, "end_with?", sym_end_with, -1);

    rb_define_method(rb_cSymbol, "encoding", sym_encoding, 0);
}

#include "string.rbinc"
