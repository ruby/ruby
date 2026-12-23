#ifndef INTERNAL_CLASS_H                                 /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_CLASS_H
/**
 * @author     Ruby developers <ruby-core@ruby-lang.org>
 * @copyright  This  file  is   a  part  of  the   programming  language  Ruby.
 *             Permission  is hereby  granted,  to  either redistribute  and/or
 *             modify this file, provided that  the conditions mentioned in the
 *             file COPYING are met.  Consult the file for details.
 * @brief      Internal header for Class.
 */
#include "id.h"
#include "id_table.h"           /* for struct rb_id_table */
#include "internal/box.h"
#include "internal/gc.h"        /* for rb_gc_shref_forget */
#include "internal/object.h"
#include "internal/serial.h"    /* for rb_serial_t */
#include "ractor_core.h"        /* for rb_ractor_main_p */
#include "internal/static_assert.h"
#include "internal/variable.h"  /* for rb_class_ivar_set */
#include "ruby/internal/stdbool.h"     /* for bool */
#include "ruby/intern.h"        /* for rb_alloc_func_t */
#include "ruby/ruby.h"          /* for struct RBasic */
#include "shape.h"
#include "ruby_assert.h"
#include "vm_core.h"
#include "vm_sync.h"
#include "method.h"             /* for rb_cref_t */

#ifdef RCLASS_SUPER
# undef RCLASS_SUPER
#endif

struct rb_cvar_class_tbl_entry {
    VALUE imemo_flags;
    uint32_t index;
    rb_serial_t global_cvar_state;
    const rb_cref_t *cref;
    VALUE class_value;
};

struct rb_classext_struct {
    const rb_box_t *box;
    VALUE super;
    VALUE fields_obj; // Fields are either ivar or other internal properties stored inline
    // Read by other Ractors instead of fields_obj, which only the owner touches: the same
    // fields, holding Qshref where the value is unshareable.  0 until one asks the owner.
    VALUE pub_fields_obj;
    struct rb_id_table *m_tbl;
    struct rb_id_table *const_tbl;
    VALUE callable_m_tbl; /* a marked id table, replaced (copy-on-write) when shared */
    VALUE cc_tbl; /* { ID => { cme, [cc1, cc2, ...] }, ... } */
    VALUE cvc_tbl;
    VALUE *superclasses;
    /**
     * imemo_subclasses VALUE tracking this class's subclasses.
     * Only used in prime classext. Lazily allocated on first subclass addition.
     * Singleton classes aren't tracked; a class whose only subclasses have
     * been singleton classes holds RCLASS_SUBCLASSES_SINGLETON_ONLY instead.
     * Never reset to 0, so non-zero means the class has had a subclass.
     */
    VALUE subclasses;

    const VALUE origin_;
    const VALUE refined_class;
    union {
        struct {
            rb_alloc_func_t allocator;
            VALUE classpath;
        } class;
        struct {
            VALUE attached_object;
            VALUE reserved;
        } singleton_class;
        struct {
            const VALUE includer;
            VALUE refinement_iclasses;
        } iclass;
    } as;
    /* Id of the Ractor that created this class/module; only that Ractor may modify
     * it.  0 is the main Ractor, so a program that never leaves it stores nothing.
     * Ids are never reused, so a terminated owner leaves the class read-only for
     * everybody.  Prime classext only; always 0 for T_ICLASS. */
    rb_serial_t owner_ractor_id;
    uint16_t superclass_depth;
    attr_index_t max_iv_count;
    uint8_t variation_count;
    /* make_singleton_class() must call the JIT's no-singleton-class invalidation hook for
     * this class. The enabled JIT has code assuming its instances have no singleton class. */
    bool jit_singleton_class_tracked;
    bool superclasses_with_self; // not a bit field: other Ractors set the ones below without the VM lock
    bool permanent_classpath : 1;
    bool shared_const_tbl : 1;
    bool iclass_is_origin : 1;
    bool iclass_origin_shared_mtbl : 1;
    bool expect_no_ivar : 1;
    bool has_struct_inline_field : 1; // See RCLASS_STRUCT_INLINE_FIELD.
};
typedef struct rb_classext_struct rb_classext_t;

STATIC_ASSERT(shape_max_variations, SHAPE_MAX_VARIATIONS < (1 << (sizeof(((rb_classext_t *)0)->variation_count) * CHAR_BIT)));

struct RClass {
    struct RBasic basic;
    VALUE object_id;
    /*
     * If box_classext_tbl is NULL, then the prime classext is readable (because no other classext exists).
     * For the check whether writable or not, check flag RCLASS_PRIME_CLASSEXT_WRITABLE
     */
};

struct RClass_and_rb_classext_t {
    struct RClass rclass;
    rb_classext_t classext;
    /* VALUE struct_inline_field (optional) */
};

#if SIZEOF_VALUE >= SIZEOF_LONG_LONG
// A class/module without the optional struct_inline_field fits the 160B slot on 64-bit.
// If it needs to grow beyond this then the assertion can change, but at least you'll be
// aware.
// On 32bit platforms there is no variable width allocation so it doesn't matter.
STATIC_ASSERT(sizeof_rb_classext_t, sizeof(struct RClass_and_rb_classext_t) <= 160);
#endif

struct RClass_boxable {
    struct RClass_and_rb_classext_t base;
    st_table *box_classext_tbl; // box_object -> (rb_classext_t *)
    /* VALUE struct_inline_field (optional) */
};

#if SIZEOF_VALUE >= SIZEOF_LONG_LONG
// The largest class, boxable with the struct_inline_field, fits the 256B slot.
STATIC_ASSERT(sizeof_rclass_boxable, sizeof(struct RClass_boxable) + sizeof(VALUE) <= 256);
#endif

static const uint16_t RCLASS_MAX_SUPERCLASS_DEPTH = ((uint16_t)-1);

static inline bool RCLASS_SINGLETON_P(VALUE klass);

static inline bool RCLASS_PRIME_CLASSEXT_READABLE_P(VALUE obj);
static inline bool RCLASS_PRIME_CLASSEXT_WRITABLE_P(VALUE obj);
static inline void RCLASS_SET_PRIME_CLASSEXT_WRITABLE(VALUE obj, bool writable);

#define RCLASS_EXT_PRIME(c) (&((struct RClass_and_rb_classext_t*)(c))->classext)
#define RCLASS_EXT_PRIME_P(ext, c) (&((struct RClass_and_rb_classext_t*)(c))->classext == ext)

// Class ownership. See rb_classext_struct::owner_ractor_id.
#define RCLASSEXT_OWNER_RACTOR_ID(ext) (ext->owner_ractor_id)

static inline rb_serial_t
RCLASS_OWNER_RACTOR_ID(VALUE klass)
{
    return RCLASS_EXT_PRIME(klass)->owner_ractor_id;
}

static inline void
RCLASS_SET_OWNER_RACTOR_ID(VALUE klass, rb_serial_t ractor_id)
{
    // not a VALUE: no write barrier, nothing for the GC to mark or move
    RCLASS_EXT_PRIME(klass)->owner_ractor_id = ractor_id;
}

static inline bool
RCLASS_JIT_SINGLETON_CLASS_TRACKED_P(VALUE klass)
{
    return RCLASS_EXT_PRIME(klass)->jit_singleton_class_tracked;
}

bool rb_class_owned_by_ractor_p(rb_serial_t owner_id); // rb_class_owned_p's slow half
void rb_class_owner_check(VALUE klass);      // raise Ractor::IsolationError unless rb_class_owned_p(klass)

// true if the current Ractor created klass.  Inline because the class ivar and
// constant read paths take it on every access.
static inline bool
rb_class_owned_p(VALUE klass)
{
    rb_serial_t owner_id = RCLASS_OWNER_RACTOR_ID(klass);
    if (LIKELY(!owner_id)) return rb_ractor_main_p(); // the only case single-Ractor programs take
    return rb_class_owned_by_ractor_p(owner_id);
}

static inline rb_classext_t * RCLASS_EXT_READABLE_IN_BOX(VALUE obj, const rb_box_t *box);
static inline rb_classext_t * RCLASS_EXT_READABLE(VALUE obj);
static inline rb_classext_t * RCLASS_EXT_WRITABLE_IN_BOX(VALUE obj, const rb_box_t *box);
static inline rb_classext_t * RCLASS_EXT_WRITABLE(VALUE obj);

// Raw accessor
#define RCLASSEXT_BOX(ext) (ext->box)
#define RCLASSEXT_SUPER(ext) (ext->super)
#define RCLASSEXT_FIELDS_OBJ(ext) rbimpl_atomic_value_load(&(ext)->fields_obj, RBIMPL_ATOMIC_ACQUIRE)
#define RCLASSEXT_PUB_FIELDS_OBJ(ext) rbimpl_atomic_value_load(&(ext)->pub_fields_obj, RBIMPL_ATOMIC_ACQUIRE)
// In a pub_fields_obj: the value is unshareable, or not yet known to be shareable; ask the owner.
// An unused special constant, so it is never marked and never a real field value.
#define Qshref ((VALUE)(USE_FLONUM ? 0x34 : 0x12))
#define RCLASSEXT_M_TBL(ext) (ext->m_tbl)
#define RCLASSEXT_CONST_TBL(ext) (ext->const_tbl)
#define RCLASSEXT_CALLABLE_M_TBL(ext) (ext->callable_m_tbl)
#define RCLASSEXT_CC_TBL(ext) (ext->cc_tbl)
#define RCLASSEXT_CVC_TBL(ext) (ext->cvc_tbl)
#define RCLASSEXT_SUPERCLASS_DEPTH(ext) (ext->superclass_depth)
#define RCLASSEXT_SUPERCLASSES(ext) (ext->superclasses)
#define RCLASSEXT_SUBCLASSES(ext) (ext->subclasses)
#define RCLASSEXT_ORIGIN(ext) (ext->origin_)
#define RCLASSEXT_REFINED_CLASS(ext) (ext->refined_class)
// class.allocator/singleton_class.attached_object are not accessed directly via RCLASSEXT_*
#define RCLASSEXT_INCLUDER(ext) (ext->as.iclass.includer)
#define RCLASSEXT_PERMANENT_CLASSPATH(ext) (ext->permanent_classpath)
#define RCLASSEXT_SHARED_CONST_TBL(ext) (ext->shared_const_tbl)
#define RCLASSEXT_ICLASS_IS_ORIGIN(ext) (ext->iclass_is_origin)
#define RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext) (ext->iclass_origin_shared_mtbl)
#define RCLASSEXT_SUPERCLASSES_WITH_SELF(ext) (ext->superclasses_with_self)
#define RCLASSEXT_CLASSPATH(ext) (ext->as.class.classpath)
#define RCLASSEXT_MODULE_REFINEMENT_ICLASSES(ext) (ext->as.iclass.refinement_iclasses)

static inline void RCLASSEXT_SET_ORIGIN(rb_classext_t *ext, VALUE klass, VALUE origin);
static inline void RCLASSEXT_SET_INCLUDER(rb_classext_t *ext, VALUE klass, VALUE includer);

/* Prime classext entry accessor for very specific reason */
#define RCLASS_PRIME_BOX(c) (RCLASS_EXT_PRIME(c)->box)
// To invalidate CC by inserting&invalidating method entry into tables containing the target cme
// See clear_method_cache_by_id_in_class()
#define RCLASS_PRIME_FIELDS_OBJ(c) RCLASSEXT_FIELDS_OBJ(RCLASS_EXT_PRIME(c))
#define RCLASS_PRIME_M_TBL(c) (RCLASS_EXT_PRIME(c)->m_tbl)
#define RCLASS_PRIME_CONST_TBL(c) (RCLASS_EXT_PRIME(c)->const_tbl)
#define RCLASS_PRIME_CALLABLE_M_TBL(c) (RCLASS_EXT_PRIME(c)->callable_m_tbl)
#define RCLASS_PRIME_CC_TBL(c) (RCLASS_EXT_PRIME(c)->cc_tbl)
#define RCLASS_M_TBL_NOT_PRIME_P(c, tbl) (RCLASS_EXT_PRIME(c)->m_tbl != tbl)
#define RCLASS_CALLABLE_M_TBL_NOT_PRIME_P(c, tbl) (RCLASS_EXT_PRIME(c)->callable_m_tbl != tbl)
#define RCLASS_CC_TBL_NOT_PRIME_P(c, tbl) (RCLASS_EXT_PRIME(c)->cc_tbl != tbl)

// Read accessor, regarding box
#define RCLASS_SUPER(c) (RCLASS_EXT_READABLE(c)->super)
#define RCLASS_M_TBL(c) (RCLASS_EXT_READABLE(c)->m_tbl)
#define RCLASS_CONST_TBL(c) (RCLASS_EXT_READABLE(c)->const_tbl)
/*
 * Both cc_tbl/callable_m_tbl are cache-like and always be changed when referreed,
 * so always those should be writable.
 */
#define RCLASS_CVC_TBL(c) (RCLASS_EXT_READABLE(c)->cvc_tbl)
#define RCLASS_SUBCLASSES(c) RUBY_ATOMIC_VALUE_LOAD(RCLASS_EXT_PRIME(c)->subclasses)
#define RCLASS_ORIGIN(c) (RCLASS_EXT_READABLE(c)->origin_)
#define RICLASS_IS_ORIGIN_P(c) (RCLASS_EXT_READABLE(c)->iclass_is_origin)
#define RCLASS_PERMANENT_CLASSPATH_P(c) (RCLASS_EXT_READABLE(c)->permanent_classpath)
#define RCLASS_CLASSPATH(c) (RCLASS_EXT_READABLE(c)->as.class.classpath)

// Superclasses can't be changed after initialization
#define RCLASS_SUPERCLASS_DEPTH(c) (RCLASS_EXT_PRIME(c)->superclass_depth)
#define RCLASS_SUPERCLASSES(c) ((VALUE *)rbimpl_atomic_ptr_load((void **)&RCLASS_EXT_PRIME(c)->superclasses, RBIMPL_ATOMIC_ACQUIRE))
#define RCLASS_SUPERCLASSES_WITH_SELF_P(c) (RCLASS_EXT_PRIME(c)->superclasses_with_self)

// Ruby Box doesn't make changes on these refined_class/attached_object/includer
#define RCLASS_REFINED_CLASS(c) (RCLASS_EXT_PRIME(c)->refined_class)
#define RCLASS_ATTACHED_OBJECT(c) (RCLASS_EXT_PRIME(c)->as.singleton_class.attached_object)
#define RCLASS_INCLUDER(c) (RCLASS_EXT_PRIME(c)->as.iclass.includer)
#define RCLASS_MODULE_REFINEMENT_ICLASSES(c) (RCLASS_EXT_PRIME(c)->as.iclass.refinement_iclasses)

// max IV count and variation count are just hints, so they don't need to be per-box
#define RCLASS_MAX_IV_COUNT(ext) (RCLASS_EXT_PRIME(ext)->max_iv_count)
#define RCLASS_VARIATION_COUNT(ext) (RCLASS_EXT_PRIME(ext)->variation_count)

// Writable classext entries (instead of RCLASS_SET_*) because member data will be operated directly
#define RCLASS_WRITABLE_M_TBL(c) (RCLASS_EXT_WRITABLE(c)->m_tbl)
#define RCLASS_WRITABLE_CONST_TBL(c) (RCLASS_EXT_WRITABLE(c)->const_tbl)
#define RCLASS_WRITABLE_CALLABLE_M_TBL(c) (RCLASS_EXT_WRITABLE(c)->callable_m_tbl)
#define RCLASS_WRITABLE_CC_TBL(c) (RCLASS_EXT_WRITABLE(c)->cc_tbl)
#define RCLASS_WRITABLE_CVC_TBL(c) (RCLASS_EXT_WRITABLE(c)->cvc_tbl)

static inline void RCLASS_SET_SUPER(VALUE klass, VALUE super);
static inline void RCLASS_WRITE_SUPER(VALUE klass, VALUE super);
static inline void RCLASS_SET_CONST_TBL(VALUE klass, struct rb_id_table *table, bool shared);
static inline void RCLASS_WRITE_CONST_TBL(VALUE klass, struct rb_id_table *table, bool shared);
static inline void RCLASS_WRITE_CALLABLE_M_TBL(VALUE klass, VALUE table);
static inline void RCLASS_WRITE_CC_TBL(VALUE klass, VALUE table);
static inline void RCLASS_SET_CVC_TBL(VALUE klass, VALUE table);
static inline void RCLASS_WRITE_CVC_TBL(VALUE klass, VALUE table);

static inline void RCLASS_WRITE_SUPERCLASSES(VALUE klass, size_t depth, VALUE *superclasses, bool with_self);
static inline void RCLASS_SET_SUBCLASSES(VALUE klass, VALUE subclasses);
static inline VALUE RCLASS_SUBCLASSES_LIST(VALUE klass);

// Stored in subclasses by a class whose only subclasses have been singleton classes
#define RCLASS_SUBCLASSES_SINGLETON_ONLY Qtrue

static inline void RCLASS_SET_ORIGIN(VALUE klass, VALUE origin);
static inline void RCLASS_WRITE_ORIGIN(VALUE klass, VALUE origin);
static inline void RICLASS_SET_ORIGIN_SHARED_MTBL(VALUE iclass);
static inline void RICLASS_WRITE_ORIGIN_SHARED_MTBL(VALUE iclass);
static inline bool RICLASS_OWNS_M_TBL_P(VALUE iclass);

static inline void RCLASS_SET_REFINED_CLASS(VALUE klass, VALUE refined);
static inline rb_alloc_func_t RCLASS_ALLOCATOR(VALUE klass);
static inline void RCLASS_SET_ALLOCATOR(VALUE klass, rb_alloc_func_t allocator);
static inline VALUE RCLASS_SET_ATTACHED_OBJECT(VALUE klass, VALUE attached_object);

static inline void RCLASS_SET_INCLUDER(VALUE iclass, VALUE klass);
static inline void RCLASS_SET_MODULE_REFINEMENT_ICLASSES(VALUE iclass, VALUE table);
static inline void RCLASS_SET_MAX_IV_COUNT(VALUE klass, attr_index_t count);
static inline void RCLASS_SET_CLASSPATH(VALUE klass, VALUE classpath, bool permanent);
static inline void RCLASS_WRITE_CLASSPATH(VALUE klass, VALUE classpath, bool permanent);

#define RCLASS_IS_ROOT FL_USER0
// 1 is for RUBY_FL_SINGLETON or RMODULE_IS_REFINEMENT
#define RCLASS_PRIME_CLASSEXT_WRITABLE FL_USER2
#define RCLASS_BOXABLE FL_USER4
#define RCLASS_ALLOCATOR_DEFINED FL_USER5

static inline st_table *
RCLASS_CLASSEXT_TBL(VALUE klass)
{
    if (FL_TEST_RAW(klass, RCLASS_BOXABLE)) {
        struct RClass_boxable *box_klass = (struct RClass_boxable *)klass;
        return box_klass->box_classext_tbl;
    }
    return NULL;
}

static inline void
RCLASS_SET_CLASSEXT_TBL(VALUE klass, st_table *tbl)
{
    RUBY_ASSERT(FL_TEST_RAW(klass, RCLASS_BOXABLE));
    struct RClass_boxable *box_klass = (struct RClass_boxable *)klass;
    box_klass->box_classext_tbl = tbl;
}

/* A "struct inline field" is stored right after the class in the same slot
 * if its `has_struct_inline_field` is true.
 * It starts as nil and belongs to the class, not to a box.
 * Subclasses and copies of the class inherit the same value.
 */
static inline bool
RCLASS_HAS_STRUCT_INLINE_FIELD(VALUE klass)
{
    return RCLASS_EXT_PRIME(klass)->has_struct_inline_field;
}

static inline VALUE *
RCLASS_STRUCT_INLINE_FIELD_PTR(VALUE klass)
{
    RUBY_ASSERT(RCLASS_HAS_STRUCT_INLINE_FIELD(klass));
    size_t offset = FL_TEST_RAW(klass, RCLASS_BOXABLE) ? sizeof(struct RClass_boxable) : sizeof(struct RClass_and_rb_classext_t);
    return (VALUE *)((char *)klass + offset);
}

static inline VALUE
RCLASS_STRUCT_INLINE_FIELD(VALUE klass)
{
    return *RCLASS_STRUCT_INLINE_FIELD_PTR(klass);
}

static inline void
RCLASS_SET_STRUCT_INLINE_FIELD(VALUE klass, VALUE value)
{
    RB_OBJ_WRITE(klass, RCLASS_STRUCT_INLINE_FIELD_PTR(klass), value);
}

/* class.c */
rb_classext_t * rb_class_duplicate_classext(rb_classext_t *orig, VALUE obj, const rb_box_t *box, int *first_set);
void rb_class_ensure_writable(VALUE obj);

void rb_class_set_box_classext(VALUE obj, const rb_box_t *box, rb_classext_t *ext);

static inline int
RCLASS_SET_BOX_CLASSEXT(VALUE obj, const rb_box_t *box, rb_classext_t *ext)
{
    int first_set = 0;
    st_table *tbl = RCLASS_CLASSEXT_TBL(obj);
    VM_ASSERT(BOX_MUTABLE_P(box)); // Setting non-prime classext never happens on the master box
    VM_ASSERT(box->box_object);
    VM_ASSERT(RCLASSEXT_BOX(ext) == box);
    if (!tbl) {
        tbl = st_init_numtable_with_size(1);
        RCLASS_SET_CLASSEXT_TBL(obj, tbl);
    }
    if (rb_st_table_size(tbl) == 0) {
        first_set = 1;
    }

    rb_class_set_box_classext(obj, box, ext);

    return first_set;
}

#define VM_ASSERT_BOXABLE_TYPE(klass) \
    VM_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE) || RB_TYPE_P(klass, T_ICLASS), "%s is not boxable type", rb_type_str(BUILTIN_TYPE(klass)))

static inline bool
RCLASS_PRIME_CLASSEXT_READABLE_P(VALUE klass)
{
    VM_ASSERT(klass != 0, "klass should be a valid object");
    VM_ASSERT_BOXABLE_TYPE(klass);
    // if the lookup table exists, then it means the prime classext is NOT directly readable.
    return !FL_TEST_RAW(klass, RCLASS_BOXABLE) || RCLASS_CLASSEXT_TBL(klass) == NULL;
}

static inline bool
RCLASS_PRIME_CLASSEXT_WRITABLE_P(VALUE klass)
{
    VM_ASSERT(klass != 0, "klass should be a valid object");
    VM_ASSERT_BOXABLE_TYPE(klass);
    RBIMPL_ASSUME(klass != 0);
    return FL_TEST_RAW(klass, RCLASS_PRIME_CLASSEXT_WRITABLE);
}

static inline void
RCLASS_SET_PRIME_CLASSEXT_WRITABLE(VALUE klass, bool writable)
{
    VM_ASSERT(klass != 0, "klass should be a valid object");
    VM_ASSERT_BOXABLE_TYPE(klass);
    if (writable) {
        rb_obj_flags_update_atomic(klass, RCLASS_PRIME_CLASSEXT_WRITABLE, 0);
    }
    else {
        rb_obj_flags_update_atomic(klass, 0, RCLASS_PRIME_CLASSEXT_WRITABLE);
    }
}

static inline rb_classext_t *
RCLASS_EXT_TABLE_LOOKUP_INTERNAL(VALUE obj, const rb_box_t *box)
{
    st_data_t classext_ptr;
    st_table *classext_tbl = RCLASS_CLASSEXT_TBL(obj);
    if (classext_tbl) {
        if (rb_st_lookup(classext_tbl, (st_data_t)box->box_object, &classext_ptr)) {
            return (rb_classext_t *)classext_ptr;
        }
    }
    return NULL;
}

static inline rb_classext_t *
RCLASS_EXT_READABLE_LOOKUP(VALUE obj, const rb_box_t *box)
{
    rb_classext_t *ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);
    if (ext)
        return ext;
    // Classext for the ns not found. Refer the prime one instead.
    return RCLASS_EXT_PRIME(obj);
}

static inline rb_classext_t *
RCLASS_EXT_READABLE_IN_BOX(VALUE obj, const rb_box_t *box)
{
    if (BOX_MASTER_P(box)
        || RCLASS_PRIME_CLASSEXT_READABLE_P(obj)) {
        return RCLASS_EXT_PRIME(obj);
    }
    return RCLASS_EXT_READABLE_LOOKUP(obj, box);
}

static inline rb_classext_t *
RCLASS_EXT_READABLE(VALUE obj)
{
    const rb_box_t *box;
    if (RCLASS_PRIME_CLASSEXT_READABLE_P(obj)) {
        return RCLASS_EXT_PRIME(obj);
    }
    // delay determining the current box to optimize for unmodified classes
    box = rb_current_box();
    if (BOX_MASTER_P(box)) {
        return RCLASS_EXT_PRIME(obj);
    }
    return RCLASS_EXT_READABLE_LOOKUP(obj, box);
}

static inline rb_classext_t *
RCLASS_EXT_WRITABLE_LOOKUP(VALUE obj, const rb_box_t *box)
{
    rb_classext_t *ext;
    int first_set = 0;

    ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);
    if (ext)
        return ext;

    RB_VM_LOCKING() {
        // re-check the classext is not created to avoid the multi-thread race
        ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);
        if (!ext) {
            ext = rb_class_duplicate_classext(RCLASS_EXT_PRIME(obj), obj, box, &first_set);
            if (first_set) {
                // TODO: are there any case that a class/module become non-writable after its birthtime?
                RCLASS_SET_PRIME_CLASSEXT_WRITABLE(obj, false);
            }
        }
    }
    return ext;
}

static inline rb_classext_t *
RCLASS_EXT_WRITABLE_IN_BOX(VALUE obj, const rb_box_t *box)
{
    if (BOX_MASTER_P(box)
        || RCLASS_PRIME_CLASSEXT_WRITABLE_P(obj)) {
        return RCLASS_EXT_PRIME(obj);
    }
    return RCLASS_EXT_WRITABLE_LOOKUP(obj, box);
}

static inline rb_classext_t *
RCLASS_EXT_WRITABLE(VALUE obj)
{
    const rb_box_t *box;
    if (LIKELY(RCLASS_PRIME_CLASSEXT_WRITABLE_P(obj))) {
        return RCLASS_EXT_PRIME(obj);
    }
    // delay determining the current box to optimize for unmodified classes
    box = rb_current_box();
    if (BOX_MASTER_P(box)) {
        return RCLASS_EXT_PRIME(obj);
    }
    return RCLASS_EXT_WRITABLE_LOOKUP(obj, box);
}

// Read the current box's cc_tbl without duplicating classext, or return 0 if none exists yet.
static inline VALUE
RCLASS_EXISTING_CC_TBL(VALUE obj)
{
    if (LIKELY(RCLASS_PRIME_CLASSEXT_WRITABLE_P(obj))) {
        return RUBY_ATOMIC_VALUE_LOAD(RCLASS_EXT_PRIME(obj)->cc_tbl);
    }
    const rb_box_t *box = rb_current_box();
    if (BOX_MASTER_P(box)) {
        return RUBY_ATOMIC_VALUE_LOAD(RCLASS_EXT_PRIME(obj)->cc_tbl);
    }
    rb_classext_t *ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(obj, box);
    return ext ? RUBY_ATOMIC_VALUE_LOAD(ext->cc_tbl) : 0;
}

static inline void
RCLASSEXT_SET_ORIGIN(rb_classext_t *ext, VALUE klass, VALUE origin)
{
    RB_OBJ_WRITE(klass, &(RCLASSEXT_ORIGIN(ext)), origin);
}

static inline void
RCLASSEXT_SET_INCLUDER(rb_classext_t *ext, VALUE klass, VALUE includer)
{
    RUBY_ASSERT(RB_TYPE_P(klass, T_ICLASS));
    RB_OBJ_WRITE(klass, &(RCLASSEXT_INCLUDER(ext)), includer);
}

/* class.c */
typedef void rb_class_classext_foreach_callback_func(rb_classext_t *classext, bool is_prime, VALUE box_value, void *arg);
void rb_class_classext_foreach(VALUE klass, rb_class_classext_foreach_callback_func *func, void *arg);
void rb_class_subclass_add(VALUE super, VALUE klass);
void rb_class_foreach_subclass(VALUE klass, void (*f)(VALUE, VALUE), VALUE);
void rb_class_update_superclasses(VALUE);
int rb_singleton_class_internal_p(VALUE sklass);
VALUE rb_class_set_super(VALUE klass, VALUE super);
VALUE rb_class_boot(VALUE);
VALUE rb_class_new_with_struct_inline_field(VALUE super);
VALUE rb_class_alloc_with_struct_inline_field_of(VALUE from);
VALUE rb_module_s_alloc(VALUE klass);
VALUE rb_make_metaclass(VALUE, VALUE);
VALUE rb_include_class_new(VALUE, VALUE);
VALUE rb_define_class_id_under_no_pin(VALUE outer, ID id, VALUE super);
VALUE rb_obj_methods(int argc, const VALUE *argv, VALUE obj);
VALUE rb_obj_protected_methods(int argc, const VALUE *argv, VALUE obj);
VALUE rb_obj_private_methods(int argc, const VALUE *argv, VALUE obj);
VALUE rb_obj_public_methods(int argc, const VALUE *argv, VALUE obj);
VALUE rb_class_undefined_instance_methods(VALUE mod);
VALUE rb_special_singleton_class(VALUE);
VALUE rb_singleton_class_clone_and_attach(VALUE obj, VALUE attach);
VALUE rb_singleton_class_get(VALUE obj);
void rb_undef_methods_from(VALUE klass, VALUE super);
VALUE rb_class_inherited(VALUE, VALUE);
VALUE rb_keyword_error_new(const char *, VALUE);

rb_classext_t *rb_class_unlink_classext(VALUE klass, const rb_box_t *box);
void rb_class_classext_free(VALUE klass, rb_classext_t *ext, bool is_prime);
void rb_iclass_classext_free(VALUE klass, rb_classext_t *ext, bool is_prime);
void rb_freeze_singleton_class(VALUE attached_object);

RUBY_SYMBOL_EXPORT_BEGIN

/* for objspace */
VALUE rb_class_super_of(VALUE klass);
VALUE rb_class_singleton_p(VALUE klass);
unsigned char rb_class_variation_count(VALUE klass);

RUBY_SYMBOL_EXPORT_END

static inline bool
RCLASS_SINGLETON_P(VALUE klass)
{
    RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE) || RB_TYPE_P(klass, T_ICLASS));
    return RB_BUILTIN_TYPE(klass) == T_CLASS && FL_TEST_RAW(klass, FL_SINGLETON);
}

static inline void
RCLASS_SET_SUPER(VALUE klass, VALUE super)
{
    RB_OBJ_WRITE(klass, &RCLASSEXT_SUPER(RCLASS_EXT_PRIME(klass)), super);
}

static inline void
RCLASS_WRITE_SUPER(VALUE klass, VALUE super)
{
    RB_OBJ_WRITE(klass, &RCLASSEXT_SUPER(RCLASS_EXT_WRITABLE(klass)), super);
}

bool rb_class_fields_accessible_p(VALUE klass); // for assertions: may this Ractor touch fields_obj
// for klass's owner (or a dead owner's successor): see class_pub_fields in variable.c
VALUE rb_class_pub_fields_ensure(VALUE klass, rb_classext_t *ext);
void rb_class_pub_fields_keep(VALUE klass, rb_classext_t *ext);
void rb_class_pub_ivar_written(VALUE klass, attr_index_t index, VALUE val, bool new_ivar);
bool rb_class_owner_field_get(rb_classext_t *ext, ID id, VALUE *val);
void rb_class_pub_field_shared(VALUE klass, rb_classext_t *ext, ID id, VALUE val);

static inline VALUE
RCLASS_WRITABLE_FIELDS_OBJ(VALUE obj)
{
    RUBY_ASSERT(RB_TYPE_P(obj, RUBY_T_CLASS) || RB_TYPE_P(obj, RUBY_T_MODULE));
    RUBY_ASSERT(rb_class_fields_accessible_p(obj));
    return RCLASSEXT_FIELDS_OBJ(RCLASS_EXT_WRITABLE(obj));
}

static inline VALUE
RCLASS_READABLE_FIELDS_OBJ(VALUE obj)
{
    RUBY_ASSERT(RB_TYPE_P(obj, RUBY_T_CLASS) || RB_TYPE_P(obj, RUBY_T_MODULE));
    RUBY_ASSERT(rb_class_fields_accessible_p(obj));
    return RCLASSEXT_FIELDS_OBJ(RCLASS_EXT_READABLE(obj));
}

static inline void
RCLASSEXT_SET_FIELDS_OBJ(VALUE obj, rb_classext_t *ext, VALUE fields_obj)
{
    RUBY_ASSERT(RB_TYPE_P(obj, RUBY_T_CLASS) || RB_TYPE_P(obj, RUBY_T_MODULE));

    const VALUE old = ext->fields_obj;
    RB_OBJ_ATOMIC_WRITE(obj, &ext->fields_obj, fields_obj);
    // a new fields_obj may have another shape: other Ractors ask the owner for a new copy
    rbimpl_atomic_value_store(&ext->pub_fields_obj, 0, RBIMPL_ATOMIC_RELEASE);
    // only the owner ever saw old, so no other Ractor can still be reading it
    if (old && old != fields_obj) rb_gc_shref_forget(old);
    rb_class_pub_fields_keep(obj, ext);
}

static inline void
RCLASSEXT_SET_PUB_FIELDS_OBJ(VALUE obj, rb_classext_t *ext, VALUE pub_fields_obj)
{
    RB_OBJ_ATOMIC_WRITE(obj, &ext->pub_fields_obj, pub_fields_obj);
}

static inline void
RCLASS_WRITABLE_SET_FIELDS_OBJ(VALUE obj, VALUE fields_obj)
{
    RUBY_ASSERT(RB_TYPE_P(obj, RUBY_T_CLASS) || RB_TYPE_P(obj, RUBY_T_MODULE));

    RCLASSEXT_SET_FIELDS_OBJ(obj, RCLASS_EXT_WRITABLE(obj), fields_obj);
}

static inline uint32_t
RCLASS_FIELDS_COUNT(VALUE obj)
{
    RUBY_ASSERT(RB_TYPE_P(obj, RUBY_T_CLASS) || RB_TYPE_P(obj, RUBY_T_MODULE));

    VALUE fields_obj = RCLASS_WRITABLE_FIELDS_OBJ(obj);
    if (fields_obj) {
        if (rb_obj_shape_complex_p(fields_obj)) {
            return (uint32_t)rb_st_table_size(rb_imemo_fields_complex_tbl(fields_obj));
        }
        else {
            return RSHAPE_LEN(RBASIC_SHAPE_ID(fields_obj));
        }
    }
    return 0;
}

static inline void
RCLASS_SET_M_TBL(VALUE klass, struct rb_id_table *table)
{
    RCLASSEXT_M_TBL(RCLASS_EXT_PRIME(klass)) = table;
}

static inline void
RCLASS_WRITE_M_TBL(VALUE klass, struct rb_id_table *table)
{
    RCLASSEXT_M_TBL(RCLASS_EXT_WRITABLE(klass)) = table;
}

static inline void
RCLASS_SET_CONST_TBL(VALUE klass, struct rb_id_table *table, bool shared)
{
    rb_classext_t *ext = RCLASS_EXT_PRIME(klass);
    RCLASSEXT_CONST_TBL(ext) = table;
    if (shared)
        RCLASSEXT_SHARED_CONST_TBL(ext) = true;
}

static inline void
RCLASS_WRITE_CONST_TBL(VALUE klass, struct rb_id_table *table, bool shared)
{
    rb_classext_t *ext = RCLASS_EXT_WRITABLE(klass);
    RCLASSEXT_CONST_TBL(ext) = table;
    if (shared)
        RCLASSEXT_SHARED_CONST_TBL(ext) = true;
}

static inline void
RCLASS_WRITE_CALLABLE_M_TBL(VALUE klass, VALUE table)
{
    RB_OBJ_ATOMIC_WRITE(klass, &RCLASSEXT_CALLABLE_M_TBL(RCLASS_EXT_WRITABLE(klass)), table);
}

static inline void
RCLASS_WRITE_CC_TBL(VALUE klass, VALUE table)
{
    RB_OBJ_ATOMIC_WRITE(klass, &RCLASSEXT_CC_TBL(RCLASS_EXT_WRITABLE(klass)), table);
}

static inline void
RCLASS_SET_CVC_TBL(VALUE klass, VALUE table)
{
    RB_OBJ_ATOMIC_WRITE(klass, &RCLASSEXT_CVC_TBL(RCLASS_EXT_PRIME(klass)), table);
}

static inline void
RCLASS_WRITE_CVC_TBL(VALUE klass, VALUE table)
{
    RB_OBJ_ATOMIC_WRITE(klass, &RCLASSEXT_CVC_TBL(RCLASS_EXT_WRITABLE(klass)), table);
}

static inline void
RCLASS_SET_REFINED_CLASS(VALUE klass, VALUE refined)
{
    RB_OBJ_WRITE(klass, &RCLASSEXT_REFINED_CLASS(RCLASS_EXT_PRIME(klass)), refined);
}

static inline rb_alloc_func_t
RCLASS_ALLOCATOR(VALUE klass)
{
    RBIMPL_ASSERT_TYPE(klass, T_CLASS);
    RUBY_ASSERT(!RCLASS_SINGLETON_P(klass));
    return RCLASS_EXT_PRIME(klass)->as.class.allocator;
}

static inline void
RCLASS_SET_ALLOCATOR(VALUE klass, rb_alloc_func_t allocator)
{
    RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS));
    RUBY_ASSERT(!RCLASS_SINGLETON_P(klass));
    RCLASS_EXT_PRIME(klass)->as.class.allocator = allocator; // Allocator is set only on the initial definition
}

static inline void
RCLASS_SET_ORIGIN(VALUE klass, VALUE origin)
{
    rb_classext_t *ext = RCLASS_EXT_PRIME(klass);
    RB_OBJ_WRITE(klass, &RCLASSEXT_ORIGIN(ext), origin);
    if (klass != origin) RCLASSEXT_ICLASS_IS_ORIGIN(RCLASS_EXT_WRITABLE(origin)) = true;
}

static inline void
RCLASS_WRITE_ORIGIN(VALUE klass, VALUE origin)
{
    rb_classext_t *ext = RCLASS_EXT_WRITABLE(klass);
    RB_OBJ_WRITE(klass, &RCLASSEXT_ORIGIN(ext), origin);
    if (klass != origin) RCLASSEXT_ICLASS_IS_ORIGIN(RCLASS_EXT_WRITABLE(origin)) = true;
}

static inline void
RICLASS_SET_ORIGIN_SHARED_MTBL(VALUE iclass)
{
    RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(RCLASS_EXT_PRIME(iclass)) = true;
}

static inline void
RICLASS_WRITE_ORIGIN_SHARED_MTBL(VALUE iclass)
{
    RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(RCLASS_EXT_WRITABLE(iclass)) = true;
}

static inline bool
RICLASS_OWNS_M_TBL_P(VALUE iclass)
{
    rb_classext_t *ext = RCLASS_EXT_READABLE(iclass);
    return RCLASSEXT_ICLASS_IS_ORIGIN(ext) && !RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext);
}

static inline bool
RICLASS_FOR_REFINEMENT_P(VALUE iclass)
{
    return BUILTIN_TYPE(iclass) == T_ICLASS &&
            RB_TYPE_P(RBASIC(iclass)->klass, T_MODULE) &&
            FL_TEST_RAW(RBASIC(iclass)->klass, RMODULE_IS_REFINEMENT);
}

static inline void
RCLASS_SET_INCLUDER(VALUE iclass, VALUE klass)
{
    RUBY_ASSERT(RB_TYPE_P(iclass, T_ICLASS));
    RB_OBJ_WRITE(iclass, &RCLASS_INCLUDER(iclass), klass);
}

static inline void
RCLASS_SET_MODULE_REFINEMENT_ICLASSES(VALUE iclass, VALUE table)
{
    RUBY_ASSERT(RB_TYPE_P(iclass, T_ICLASS));
    RB_OBJ_WRITE(iclass, &RCLASS_MODULE_REFINEMENT_ICLASSES(iclass), table);
}

static inline void
RCLASS_WRITE_SUPERCLASSES(VALUE klass, size_t depth, VALUE *superclasses, bool with_self)
{
    RUBY_ASSERT(depth <= RCLASS_MAX_SUPERCLASS_DEPTH);

    rb_classext_t *ext = RCLASS_EXT_PRIME(klass);
    RCLASSEXT_SUPERCLASS_DEPTH(ext) = depth;
    RCLASSEXT_SUPERCLASSES_WITH_SELF(ext) = with_self;
    rbimpl_atomic_ptr_store((volatile void **)&RCLASSEXT_SUPERCLASSES(ext), superclasses, RBIMPL_ATOMIC_RELEASE);
}

static inline void
RCLASS_SET_SUBCLASSES(VALUE klass, VALUE subclasses)
{
    rb_classext_t *ext = RCLASS_EXT_PRIME(klass);
    RUBY_ATOMIC_VALUE_SET(RCLASSEXT_SUBCLASSES(ext), subclasses);
    RB_OBJ_WRITTEN(klass, Qundef, subclasses);
}

/* The imemo_subclasses list of a prime classext, or 0 if it has none. */
static inline VALUE
RCLASSEXT_SUBCLASSES_LIST(rb_classext_t *ext)
{
    VALUE subclasses = RUBY_ATOMIC_VALUE_LOAD(RCLASSEXT_SUBCLASSES(ext));
    return subclasses == RCLASS_SUBCLASSES_SINGLETON_ONLY ? 0 : subclasses;
}

static inline VALUE
RCLASS_SUBCLASSES_LIST(VALUE klass)
{
    return RCLASSEXT_SUBCLASSES_LIST(RCLASS_EXT_PRIME(klass));
}

static inline void
RCLASS_SET_CLASSPATH(VALUE klass, VALUE classpath, bool permanent)
{
    rb_classext_t *ext = RCLASS_EXT_READABLE(klass);
    assert(BUILTIN_TYPE(klass) == T_CLASS || BUILTIN_TYPE(klass) == T_MODULE);
    assert(classpath == 0 || BUILTIN_TYPE(classpath) == T_STRING);
    assert(FL_TEST_RAW(classpath, RUBY_FL_SHAREABLE));

    RB_OBJ_WRITE(klass, &(RCLASSEXT_CLASSPATH(ext)), classpath);
    RCLASSEXT_PERMANENT_CLASSPATH(ext) = permanent;
}

static inline void
RCLASS_WRITE_CLASSPATH(VALUE klass, VALUE classpath, bool permanent)
{
    rb_classext_t *ext = RCLASS_EXT_WRITABLE(klass);
    assert(BUILTIN_TYPE(klass) == T_CLASS || BUILTIN_TYPE(klass) == T_MODULE);
    assert(classpath == 0 || BUILTIN_TYPE(classpath) == T_STRING);
    assert(!RB_FL_ABLE(classpath) || FL_TEST_RAW(classpath, RUBY_FL_SHAREABLE));

    RB_OBJ_WRITE(klass, &(RCLASSEXT_CLASSPATH(ext)), classpath);
    RCLASSEXT_PERMANENT_CLASSPATH(ext) = permanent;
}

static inline VALUE
RCLASS_SET_ATTACHED_OBJECT(VALUE klass, VALUE attached_object)
{
    assert(RCLASS_SINGLETON_P(klass));

    RB_OBJ_WRITE(klass, &RCLASS_EXT_PRIME(klass)->as.singleton_class.attached_object, attached_object);
    return attached_object;
}

static inline void
RCLASS_SET_MAX_IV_COUNT(VALUE klass, attr_index_t count)
{
    RUBY_ASSERT(klass != rb_cObject);
    RUBY_ASSERT(klass != rb_cBasicObject);

    RCLASS_MAX_IV_COUNT(klass) = count;
}

static inline void
RCLASS_SET_EXPECT_NO_IVAR(VALUE klass)
{
    RCLASS_EXT_PRIME(klass)->expect_no_ivar = true;
}

static inline bool
RCLASS_EXPECT_NO_IVAR(VALUE klass)
{
    return RCLASS_EXT_PRIME(klass)->expect_no_ivar;
}

#endif /* INTERNAL_CLASS_H */
