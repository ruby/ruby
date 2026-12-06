/**********************************************************************

  class.c -

  $Author$
  created at: Tue Aug 10 15:05:44 JST 1993

  Copyright (C) 1993-2007 Yukihiro Matsumoto

**********************************************************************/

/*!
 * \addtogroup class
 * \{
 */

#include "ruby/internal/config.h"
#include <ctype.h>

#include "constant.h"
#include "debug_counter.h"
#include "id_table.h"
#include "internal.h"
#include "internal/box.h"
#include "internal/class.h"
#include "internal/error.h"
#include "internal/eval.h"
#include "internal/gc.h"
#include "internal/hash.h"
#include "internal/object.h"
#include "internal/string.h"
#include "internal/variable.h"
#include "internal/vm.h"
#include "ruby/st.h"
#include "vm_core.h"
#include "ruby/ractor.h"
#include "ractor_core.h"
#include "yjit.h"
#include "zjit.h"

/* Flags of T_CLASS
 *
 * 0:    RCLASS_IS_ROOT
 *           The class has been added to the VM roots. Will always be marked and pinned.
 *           This is done for classes defined from C to allow storing them in global variables.
 * 1:    RUBY_FL_SINGLETON
 *           This class is a singleton class.
 * 2:    RCLASS_PRIME_CLASSEXT_WRITABLE
 *           This class's prime classext is the only classext and writable from any boxes.
 *           If unset, the prime classext is writable only from the root box.
 * 3:    RCLASS_IS_INITIALIZED
 *           Class has been initialized.
 * 4:    RCLASS_BOXABLE
 *           Is a builtin class that may be boxed. It larger than a normal class.
 */

/* Flags of T_ICLASS
 *
 * 2:    RCLASS_PRIME_CLASSEXT_WRITABLE
 *           This module's prime classext is the only classext and writable from any boxes.
 *           If unset, the prime classext is writable only from the root box.
 * 4:    RCLASS_BOXABLE
 *           Is a builtin class that may be boxed. It larger than a normal class.
 */

/* Flags of T_MODULE
 *
 * 0:    RCLASS_IS_ROOT
 *           The class has been added to the VM roots. Will always be marked and pinned.
 *           This is done for classes defined from C to allow storing them in global variables.
 * 1:    <reserved>
 *          Ensures that RUBY_FL_SINGLETON is never set on a T_MODULE. See `rb_class_real`.
 * 2:    RCLASS_PRIME_CLASSEXT_WRITABLE
 *           This module's prime classext is the only classext and writable from any boxes.
 *           If unset, the prime classext is writable only from the root box.
 * 3:    RCLASS_IS_INITIALIZED
 *           Module has been initialized.
 * 4:    RCLASS_BOXABLE
 *           Is a builtin class that may be boxed. It larger than a normal class.
 * 5:    RMODULE_IS_REFINEMENT
 *           Module is used for refinements.
 */

#define METACLASS_OF(k) RBASIC(k)->klass
#define SET_METACLASS_OF(k, cls) RBASIC_SET_CLASS(k, cls)

rb_classext_t *
rb_class_unlink_classext(VALUE klass, const rb_box_t *box)
{
    st_data_t ext;
    st_data_t key = (st_data_t)box->box_object;
    st_delete(box->classext_cow_classes, &klass, 0);
    st_delete(RCLASS_CLASSEXT_TBL(klass), &key, &ext);
    return (rb_classext_t *)ext;
}

void
rb_class_classext_free(VALUE klass, rb_classext_t *ext, bool is_prime)
{
    struct rb_id_table *tbl;

    rb_id_table_free(RCLASSEXT_M_TBL(ext));

    if (!RCLASSEXT_SHARED_CONST_TBL(ext) && (tbl = RCLASSEXT_CONST_TBL(ext)) != NULL) {
        rb_free_const_table(tbl);
    }

    if (RCLASSEXT_SUPERCLASSES_WITH_SELF(ext)) {
        RUBY_ASSERT(is_prime); // superclasses should only be used on prime
        size_t depth = RCLASSEXT_SUPERCLASS_DEPTH(ext);
        if (depth != RCLASS_MAX_SUPERCLASS_DEPTH) {
            depth++;
        }
        SIZED_FREE_N(RCLASSEXT_SUPERCLASSES(ext), depth);
    }

    if (!is_prime) { // the prime classext will be freed with RClass
        SIZED_FREE(ext);
    }
}

void
rb_iclass_classext_free(VALUE klass, rb_classext_t *ext, bool is_prime)
{
    if (RCLASSEXT_ICLASS_IS_ORIGIN(ext) && !RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext)) {
        /* Method table is not shared for origin iclasses of classes */
        rb_id_table_free(RCLASSEXT_M_TBL(ext));
    }

    if (RCLASSEXT_CALLABLE_M_TBL(ext) != NULL) {
        rb_id_table_free(RCLASSEXT_CALLABLE_M_TBL(ext));
    }

    if (!is_prime) { // the prime classext will be freed with RClass
        SIZED_FREE(ext);
    }
}

static void
iclass_free_orphan_classext(VALUE klass, rb_classext_t *ext)
{
    if (RCLASSEXT_ICLASS_IS_ORIGIN(ext) && !RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext)) {
        /* Method table is not shared for origin iclasses of classes */
        rb_id_table_free(RCLASSEXT_M_TBL(ext));
    }

    if (RCLASSEXT_CALLABLE_M_TBL(ext) != NULL) {
        rb_id_table_free(RCLASSEXT_CALLABLE_M_TBL(ext));
    }

    SIZED_FREE(ext);
}

struct rb_class_set_box_classext_args {
    VALUE obj;
    rb_classext_t *ext;
};

static int
set_box_classext_update(st_data_t *key_ptr, st_data_t *val_ptr, st_data_t a, int existing)
{
    struct rb_class_set_box_classext_args *args = (struct rb_class_set_box_classext_args *)a;

    if (existing) {
        if (LIKELY(BUILTIN_TYPE(args->obj) == T_ICLASS)) {
            iclass_free_orphan_classext(args->obj, (rb_classext_t *)*val_ptr);
        }
        else {
            rb_bug("Updating existing classext for non-iclass never happen");
        }
    }

    *val_ptr = (st_data_t)args->ext;

    return ST_CONTINUE;
}

void
rb_class_set_box_classext(VALUE obj, const rb_box_t *box, rb_classext_t *ext)
{
    struct rb_class_set_box_classext_args args = {
        .obj = obj,
        .ext = ext,
    };

    VM_ASSERT(BOX_MUTABLE_P(box));

    st_update(RCLASS_CLASSEXT_TBL(obj), (st_data_t)box->box_object, set_box_classext_update, (st_data_t)&args);

    // The classext references are now visible via the classext table,
    // so we must issue the write barrier before any further allocations
    // (e.g. st_insert below) that could trigger GC.
    rb_gc_writebarrier_remember(obj);

    st_insert(box->classext_cow_classes, (st_data_t)obj, 0);
}

RUBY_EXTERN rb_serial_t ruby_vm_global_cvar_state;

struct duplicate_id_tbl_data {
    struct rb_id_table *tbl;
    VALUE klass;
};

static enum rb_id_table_iterator_result
duplicate_classext_m_tbl_i(ID key, VALUE value, void *data)
{
    struct duplicate_id_tbl_data *arg = (struct duplicate_id_tbl_data *)data;
    rb_method_entry_t *me = (rb_method_entry_t *)value;
    rb_method_table_insert0(arg->klass, arg->tbl, key, me, false);
    return ID_TABLE_CONTINUE;
}

/* Fills ext's m_tbl with a copy of orig.  The table is stored on ext before it is filled
 * so the GC, which can run at any allocation here, always sees the entries through klass.
 * For an ICLASS it only marks the m_tbl when ICLASS_IS_ORIGIN is set, so set that first. */
static void
duplicate_classext_m_tbl(rb_classext_t *ext, struct rb_id_table *orig, VALUE klass, bool init_missing)
{
    if (!orig) {
        RCLASSEXT_M_TBL(ext) = init_missing ? rb_id_table_create(0) : NULL;
        return;
    }
    struct rb_id_table *tbl = rb_id_table_create(rb_id_table_size(orig));
    RCLASSEXT_M_TBL(ext) = tbl;
    struct duplicate_id_tbl_data data = {
        .tbl = tbl,
        .klass = klass,
    };
    rb_id_table_foreach(orig, duplicate_classext_m_tbl_i, &data);
}

static rb_const_entry_t *
duplicate_classext_const_entry(rb_const_entry_t *src, VALUE klass)
{
    // See also: setup_const_entry (variable.c)
    rb_const_entry_t *dst = ZALLOC(rb_const_entry_t);

    dst->flag = src->flag;
    dst->line = src->line;
    RB_OBJ_WRITE(klass, &dst->value, src->value);
    RB_OBJ_WRITE(klass, &dst->u.file, src->u.file);

    return dst;
}

static enum rb_id_table_iterator_result
duplicate_classext_const_tbl_i(ID key, VALUE value, void *data)
{
    struct duplicate_id_tbl_data *arg = (struct duplicate_id_tbl_data *)data;
    rb_const_entry_t *entry = duplicate_classext_const_entry((rb_const_entry_t *)value, arg->klass);

    rb_id_table_insert(arg->tbl, key, (VALUE)entry);

    return ID_TABLE_CONTINUE;
}

static struct rb_id_table *
duplicate_classext_const_tbl(struct rb_id_table *src, VALUE klass)
{
    struct rb_id_table *dst;

    if (!src)
        return NULL;

    dst = rb_id_table_create(rb_id_table_size(src));

    struct duplicate_id_tbl_data data = {
        .tbl = dst,
        .klass = klass,
    };
    rb_id_table_foreach(src, duplicate_classext_const_tbl_i, (void *)&data);

    return dst;
}

static void
class_duplicate_iclass_classext(VALUE iclass, rb_classext_t *mod_ext, const rb_box_t *box)
{
    RUBY_ASSERT(RB_TYPE_P(iclass, T_ICLASS));

    rb_classext_t *src = RCLASS_EXT_PRIME(iclass);
    rb_classext_t *ext = RCLASS_EXT_TABLE_LOOKUP_INTERNAL(iclass, box);
    int first_set = 0;

    if (ext) {
        // iclass classext for the ns is only for cc/callable_m_tbl if it's created earlier than module's one
        rb_invalidate_method_caches(RCLASSEXT_CALLABLE_M_TBL(ext), RCLASSEXT_CC_TBL(ext));
    }

    ext = ZALLOC(rb_classext_t);

    RCLASSEXT_BOX(ext) = box;

    VM_ASSERT(FL_TEST_RAW(iclass, RCLASS_BOXABLE));
    first_set = RCLASS_SET_BOX_CLASSEXT(iclass, box, ext);

    RCLASSEXT_SUPER(ext) = RCLASSEXT_SUPER(src);

    RCLASSEXT_ICLASS_IS_ORIGIN(ext) = RCLASSEXT_ICLASS_IS_ORIGIN(src);
    RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext) = RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(src);

    // See also: rb_include_class_new()
    if (RCLASSEXT_ICLASS_IS_ORIGIN(src) && !RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(src)) {
        duplicate_classext_m_tbl(ext, RCLASSEXT_M_TBL(src), iclass, true);
    }
    else {
        RCLASSEXT_M_TBL(ext) = RCLASSEXT_M_TBL(mod_ext);
    }

    RCLASSEXT_CONST_TBL(ext) = RCLASSEXT_CONST_TBL(mod_ext);
    RCLASSEXT_CVC_TBL(ext) = RCLASSEXT_CVC_TBL(mod_ext);

    // Those are cache and should be recreated when methods are called
    // RCLASSEXT_CALLABLE_M_TBL(ext) = NULL;
    // RCLASSEXT_CC_TBL(ext) = NULL;

    // Subclasses/back-pointers are only in the prime classext.

    RCLASSEXT_SET_ORIGIN(ext, iclass, RCLASSEXT_ORIGIN(src));
    RCLASSEXT_SET_INCLUDER(ext, iclass, RCLASSEXT_INCLUDER(src));

    if (first_set) {
        RCLASS_SET_PRIME_CLASSEXT_WRITABLE(iclass, false);
    }
}

rb_classext_t *
rb_class_duplicate_classext(rb_classext_t *orig, VALUE klass, const rb_box_t *box, int *first_set)
{
    VM_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE) || RB_TYPE_P(klass, T_ICLASS));

    rb_classext_t *ext = ZALLOC(rb_classext_t);
    bool dup_iclass = RB_TYPE_P(klass, T_MODULE) ? true : false;

    RCLASSEXT_BOX(ext) = box;

    /* Everything made below is reachable only through this classext, so put
     * it where the GC can find it before allocating any of it. */
    *first_set = RCLASS_SET_BOX_CLASSEXT(klass, box, ext);

    RCLASSEXT_SUPER(ext) = RCLASSEXT_SUPER(orig);

    RCLASSEXT_ICLASS_IS_ORIGIN(ext) = true;
    duplicate_classext_m_tbl(ext, RCLASSEXT_M_TBL(orig), klass, dup_iclass);
    RCLASSEXT_ICLASS_ORIGIN_SHARED_MTBL(ext) = false;

    VALUE orig_fields_obj = RCLASSEXT_FIELDS_OBJ(orig);
    if (orig_fields_obj) {
        RCLASSEXT_SET_FIELDS_OBJ(klass, ext, rb_imemo_fields_clone(orig_fields_obj));
    }

    if (RCLASSEXT_SHARED_CONST_TBL(orig)) {
        RCLASSEXT_CONST_TBL(ext) = RCLASSEXT_CONST_TBL(orig);
        RCLASSEXT_SHARED_CONST_TBL(ext) = true;
    }
    else {
        RCLASSEXT_CONST_TBL(ext) = duplicate_classext_const_tbl(RCLASSEXT_CONST_TBL(orig), klass);
        RCLASSEXT_SHARED_CONST_TBL(ext) = false;
    }
    /*
     * callable_m_tbl is for `super` chain, and entries will be created when the super chain is called.
     * so initially, it can be NULL and let it be created lazily.
     * RCLASSEXT_CALLABLE_M_TBL(ext) = NULL;
     *
     * cc_tbl is for method inline cache, and method calls from different boxes never occur on
     * the same code, so the copied classext should have a different cc_tbl from the prime one.
     * RCLASSEXT_CC_TBL(copy) = NULL
     */

    VALUE cvc_table = RCLASSEXT_CVC_TBL(orig);
    if (cvc_table) {
        cvc_table = rb_marked_id_table_dup(cvc_table);
    }
    else if (dup_iclass) {
        cvc_table = rb_marked_id_table_new(2);
    }
    RB_OBJ_WRITE(klass, &RCLASSEXT_CVC_TBL(ext), cvc_table);

    // Subclasses/back-pointers are only in the prime classext.

    RCLASSEXT_SET_ORIGIN(ext, klass, RCLASSEXT_ORIGIN(orig));
    /*
     * Members not copied to box's classext values
     * * refined_class
     * * as.class.allocator / as.singleton_class.attached_object
     * * includer
     * * max IV count
     * * variation count
     */
    RCLASSEXT_PERMANENT_CLASSPATH(ext) = RCLASSEXT_PERMANENT_CLASSPATH(orig);
    RCLASSEXT_CLASSPATH(ext) = RCLASSEXT_CLASSPATH(orig);

    /* For the usual T_CLASS/T_MODULE, iclass flags are always false */

    if (dup_iclass) {
        /*
         * ICLASS has the same m_tbl/const_tbl/cvc_tbl with the included module.
         * So the module's classext is copied, its tables should be also referred
         * by the ICLASS's classext for the box.
         *
         * Subclasses are only in the prime classext, so read from orig.
         */
        VALUE subs_v = RCLASSEXT_SUBCLASSES(orig);
        if (subs_v) {
            struct rb_subclasses *subs = (struct rb_subclasses *)subs_v;
            VALUE *entries = rb_imemo_subclasses_entries(subs_v);
            for (uint32_t i = 0; i < subs->count; i++) {
                VALUE iclass = entries[i];
                if (!iclass) continue;

                /* every node in the subclass list should be an ICLASS built from this module */
                VM_ASSERT(RB_TYPE_P(iclass, T_ICLASS));
                VM_ASSERT(RBASIC_CLASS(iclass) == klass);

                if (FL_TEST_RAW(iclass, RCLASS_BOXABLE)) {
                    // Non-boxable ICLASSes (included by classes in main/user boxes) can't
                    // hold per-box classexts, and their includer classes also can't, so
                    // method lookup through them always uses the prime classext.
                    class_duplicate_iclass_classext(iclass, ext, box);
                }
            }
        }
    }

    return ext;
}

void
rb_class_ensure_writable(VALUE klass)
{
    VM_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE) || RB_TYPE_P(klass, T_ICLASS));
    RCLASS_EXT_WRITABLE(klass);
}

struct class_classext_foreach_arg {
    rb_class_classext_foreach_callback_func *func;
    void * callback_arg;
};

static int
class_classext_foreach_i(st_data_t key, st_data_t value, st_data_t arg)
{
    struct class_classext_foreach_arg *foreach_arg = (struct class_classext_foreach_arg *)arg;
    rb_class_classext_foreach_callback_func *func = foreach_arg->func;
    func((rb_classext_t *)value, false, (VALUE)key, foreach_arg->callback_arg);
    return ST_CONTINUE;
}

void
rb_class_classext_foreach(VALUE klass, rb_class_classext_foreach_callback_func *func, void *arg)
{
    st_table *tbl = RCLASS_CLASSEXT_TBL(klass);
    struct class_classext_foreach_arg foreach_arg;
    if (tbl) {
        foreach_arg.func = func;
        foreach_arg.callback_arg = arg;
        rb_st_foreach(tbl, class_classext_foreach_i, (st_data_t)&foreach_arg);
    }
    func(RCLASS_EXT_PRIME(klass), true, (VALUE)NULL, arg);
}

VALUE
rb_class_super_of(VALUE klass)
{
    return RCLASS_SUPER(klass);
}

VALUE
rb_class_singleton_p(VALUE klass)
{
    return RCLASS_SINGLETON_P(klass);
}

unsigned char
rb_class_variation_count(VALUE klass)
{
    return RCLASS_VARIATION_COUNT(klass);
}

static void
push_subclass_entry_to_list(VALUE super, VALUE klass)
{
    RUBY_ASSERT(
            (RB_TYPE_P(super, T_MODULE) && RB_TYPE_P(klass, T_ICLASS)) ||
            (RB_TYPE_P(super, T_CLASS) && RB_TYPE_P(klass, T_CLASS)) ||
            (RB_TYPE_P(klass, T_ICLASS) && !NIL_P(RCLASS_REFINED_CLASS(klass)))
            );

    RB_VM_LOCKING() {
        VALUE subs_v = RCLASS_SUBCLASSES(super);
        struct rb_subclasses *subs = (struct rb_subclasses *)subs_v;

        if (!subs || subs->count == subs->capacity) {
            VALUE *old_entries = subs ? rb_imemo_subclasses_entries(subs_v) : NULL;
            uint32_t live = 0;
            for (uint32_t i = 0; subs && i < subs->count; i++) {
                if (old_entries[i]) live++;
            }

            uint32_t cap = subs ? subs->capacity : 2;
            if (live * 2 >= cap) cap *= 2;

            VALUE new_v = rb_imemo_subclasses_new(cap);
            struct rb_subclasses *new_subs = (struct rb_subclasses *)new_v;
            VALUE *new_entries = rb_imemo_subclasses_entries(new_v);
            for (uint32_t i = 0; subs && i < subs->count; i++) {
                VALUE entry = old_entries[i];
                if (entry) {
                    new_entries[new_subs->count++] = entry;
                    RB_OBJ_WRITTEN(new_v, Qundef, entry);
                }
            }
            RCLASS_SET_SUBCLASSES(super, new_v);
            subs_v = new_v;
            subs = new_subs;
        }

        rb_imemo_subclasses_entries(subs_v)[subs->count++] = klass;
        RB_OBJ_WRITTEN(subs_v, Qundef, klass);
    }
}

void
rb_class_subclass_add(VALUE super, VALUE klass)
{
    if (super && !UNDEF_P(super)) {
        RUBY_ASSERT(RB_TYPE_P(super, T_CLASS) || RB_TYPE_P(super, T_MODULE));
        RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_ICLASS));
        push_subclass_entry_to_list(super, klass);
    }
}

static void
rb_module_add_to_subclasses_list(VALUE module, VALUE iclass)
{
    if (module && !UNDEF_P(module)) {
        RUBY_ASSERT(RB_TYPE_P(module, T_MODULE));
        RUBY_ASSERT(RB_TYPE_P(iclass, T_ICLASS));
        push_subclass_entry_to_list(module, iclass);
    }
}

void
rb_class_foreach_subclass(VALUE klass, void (*f)(VALUE, VALUE), VALUE arg)
{
    VALUE subs_v = RCLASS_SUBCLASSES(klass);
    if (!subs_v) return;

    struct rb_subclasses *subs = (struct rb_subclasses *)subs_v;
    VALUE *entries = rb_imemo_subclasses_entries(subs_v);
    for (uint32_t i = 0; i < subs->count; i++) {
        VALUE curklass = entries[i];
        if (curklass) {
            f(curklass, arg);
        }
    }
}

static void
class_switch_superclass(VALUE super, VALUE klass)
{
    // No need to remove from old super's subclasses list — the GC
    // will nullify the weak reference when appropriate.
    rb_class_subclass_add(super, klass);
}

/**
 * Allocates a struct RClass for a new class, iclass, or module.
 *
 * @param type      The type of the RClass (T_CLASS, T_ICLASS, or T_MODULE)
 * @param klass     value for basic.klass of the returned object.
 * @return          an uninitialized Class/IClass/Module object.
 * @pre  `klass` must refer to a class or module
 *
 * @note this function is not Class#allocate.
 */
static VALUE
class_alloc0(enum ruby_value_type type, VALUE klass, bool boxable, bool struct_inline_field)
{
    const rb_box_t *box = rb_current_box();

    if (!ruby_box_init_done) {
        boxable = true;
    }

    size_t alloc_size = sizeof(struct RClass_and_rb_classext_t);
    if (boxable) {
        alloc_size = sizeof(struct RClass_boxable);
    }
    if (struct_inline_field) alloc_size += sizeof(VALUE);

    RUBY_ASSERT(type == T_CLASS || type == T_ICLASS || type == T_MODULE);

    VALUE flags = type | FL_SHAREABLE;
    if (boxable) flags |= RCLASS_BOXABLE;

    shape_id_t shape_id = ROOT_SHAPE_ID;
    if (boxable) {
        shape_id |= SHAPE_ID_LAYOUT_OTHER;
    }
    else {
        shape_id |= SHAPE_ID_LAYOUT_RCLASS;
    }

    struct RClass *obj = (struct RClass *)rb_newobj(GET_EC(), klass, flags, shape_id, true, alloc_size);

    obj->object_id = 0;

    memset(RCLASS_EXT_PRIME(obj), 0, sizeof(rb_classext_t));

    // The creating Ractor owns the new class/module; an iclass has no owner.
    // Singleton classes of classes/modules override this below.
    if (type != T_ICLASS && UNLIKELY(!rb_ractor_main_p())) {
        RCLASS_SET_OWNER_RACTOR_ID((VALUE)obj, rb_ractor_id(GET_RACTOR()));
    }

    /* ZALLOC
      RCLASS_CONST_TBL(obj) = 0;
      RCLASS_M_TBL(obj) = 0;
      RCLASS_FIELDS(obj) = 0;
      RCLASS_SET_SUPER((VALUE)obj, 0);
     */

    if (boxable) {
        ((struct RClass_boxable *)obj)->box_classext_tbl = NULL;
    }

    RCLASS_EXT_PRIME(obj)->has_struct_inline_field = struct_inline_field;
    if (struct_inline_field) *RCLASS_STRUCT_INLINE_FIELD_PTR((VALUE)obj) = Qnil;

    RCLASS_PRIME_BOX((VALUE)obj) = box;
    // Classes/Modules defined in user boxes are
    // writable directly because it exists only in a box.
    RCLASS_SET_PRIME_CLASSEXT_WRITABLE((VALUE)obj, !boxable || BOX_USER_P(box));

    RCLASS_SET_ORIGIN((VALUE)obj, (VALUE)obj);
    RCLASS_SET_REFINED_CLASS((VALUE)obj, Qnil);

    return (VALUE)obj;
}

static VALUE
class_alloc(enum ruby_value_type type, VALUE klass)
{
    bool boxable = rb_box_available() && BOX_MASTER_P(rb_current_box());
    return class_alloc0(type, klass, boxable, false);
}

bool
rb_class_owned_by_ractor_p(rb_serial_t owner_id)
{
    return owner_id == rb_ractor_id(GET_RACTOR());
}

/* A singleton class has no class path of its own, so name it by the object it
 * belongs to, as rb_class_modify_check does for a frozen one.  No dispatch: the
 * object belongs to another Ractor. */
static VALUE
class_owner_name(VALUE klass)
{
    if (!RCLASS_SINGLETON_P(klass)) return rb_class_path(klass);

    VALUE obj = RCLASS_ATTACHED_OBJECT(klass);
    return (RB_TYPE_P(obj, T_CLASS) || RB_TYPE_P(obj, T_MODULE)) ? rb_class_path(obj) : rb_any_to_s(obj);
}

/* The eigenclass of klass, if it has one of its own, else 0. */
static VALUE
class_own_metaclass(VALUE klass)
{
    VALUE meta = METACLASS_OF(klass);
    return (RCLASS_SINGLETON_P(meta) && RCLASS_ATTACHED_OBJECT(meta) == klass) ? meta : 0;
}

/* Only for a singleton class whose attached object has just changed hands through
 * Ractor#send(move: true).  Deliberately unreachable from Ruby. */
void
rb_class_take_ownership(VALUE klass)
{
    // keep class_alloc0's "0 means main" encoding
    rb_serial_t id = rb_ractor_main_p() ? 0 : rb_ractor_id(GET_RACTOR());

    // and up the eigenclass chain: each one belongs to the class below it
    do {
        RCLASS_SET_OWNER_RACTOR_ID(klass, id);
    } while ((klass = class_own_metaclass(klass)) != 0);
}

void
rb_class_owner_check(VALUE klass)
{
    if (UNLIKELY(!rb_class_owned_p(klass))) {
        rb_raise(rb_eRactorIsolationError,
                 "can not modify %"PRIsVALUE" because it is created by another Ractor",
                 class_owner_name(klass));
    }
}

static VALUE
class_associate_super(VALUE klass, VALUE super, bool init)
{
    if (super && !UNDEF_P(super)) {
        // Only maintain subclass lists for T_CLASS→T_CLASS relationships.
        // Include/prepend inserts ICLASSes into the super chain, but T_CLASS
        // subclass lists should track only the immutable T_CLASS→T_CLASS link.
        if (RB_TYPE_P(klass, T_CLASS) && RB_TYPE_P(super, T_CLASS)) {
            if (RCLASS_SINGLETON_P(klass)) {
                // Instead of adding singleton classes to the subclass list,
                // just set a flag so that method cache invalidation takes the
                // tree path.
                FL_SET_RAW(super, RCLASS_HAS_SUBCLASSES);
            }
            else {
                class_switch_superclass(super, klass);
            }
        }
    }
    if (init) {
        RCLASS_SET_SUPER(klass, super);
    }
    else {
        RCLASS_WRITE_SUPER(klass, super);
    }
    rb_class_update_superclasses(klass);
    return super;
}

VALUE
rb_class_set_super(VALUE klass, VALUE super)
{
    return class_associate_super(klass, super, false);
}

static void
class_initialize_method_table(VALUE c)
{
    // initialize the prime classext m_tbl
    RCLASS_SET_M_TBL(c, rb_id_table_create(0));
}

static void
class_clear_method_table(VALUE c)
{
    RCLASS_WRITE_M_TBL(c, rb_id_table_create(0));
}

static VALUE
class_boot_boxable(VALUE super, bool boxable, bool struct_inline_field)
{
    VALUE klass = class_alloc0(T_CLASS, rb_cClass, boxable, struct_inline_field);

    // initialize method table prior to class_associate_super()
    // because class_associate_super() may cause GC and promote klass
    class_initialize_method_table(klass);

    class_associate_super(klass, super, true);
    if (super && !UNDEF_P(super)) {
        RCLASS_SET_ALLOCATOR(klass, RCLASS_ALLOCATOR(super));
        rb_class_set_initialized(klass);
    }

    return (VALUE)klass;
}

/**
 * A utility function that wraps class_alloc.
 *
 * allocates a class and initializes safely.
 * @param super     a class from which the new class derives.
 * @return          a class object.
 * @pre  `super` must be a class.
 * @post the metaclass of the new class is Class.
 */
VALUE
rb_class_boot(VALUE super)
{
    return class_boot_boxable(super, false, false);
}

static VALUE *
class_superclasses_including_self(VALUE klass)
{
    if (RCLASS_SUPERCLASSES_WITH_SELF_P(klass))
        return RCLASS_SUPERCLASSES(klass);

    size_t depth = RCLASS_SUPERCLASS_DEPTH(klass);
    VALUE *superclasses = xmalloc(sizeof(VALUE) * (depth + 1));
    if (depth > 0)
        memcpy(superclasses, RCLASS_SUPERCLASSES(klass), sizeof(VALUE) * depth);
    superclasses[depth] = klass;

    return superclasses;
}

void
rb_class_update_superclasses(VALUE klass)
{
    VALUE *superclasses;
    size_t super_depth;
    VALUE super = RCLASS_SUPER(klass);

    if (!RB_TYPE_P(klass, T_CLASS)) return;
    if (UNDEF_P(super)) return;

    // If the superclass array is already built
    if (RCLASS_SUPERCLASSES(klass))
        return;

    // find the proper superclass
    while (super != Qfalse && !RB_TYPE_P(super, T_CLASS)) {
        super = RCLASS_SUPER(super);
    }

    // For BasicObject and uninitialized classes, depth=0 and ary=NULL
    if (super == Qfalse)
        return;

    // Sometimes superclasses are set before the full ancestry tree is built
    // This happens during metaclass construction
    if (super != rb_cBasicObject && !RCLASS_SUPERCLASS_DEPTH(super)) {
        rb_class_update_superclasses(super);

        // If it is still unset we need to try later
        if (!RCLASS_SUPERCLASS_DEPTH(super))
            return;
    }

    super_depth = RCLASS_SUPERCLASS_DEPTH(super);
    if (RCLASS_SUPERCLASSES_WITH_SELF_P(super)) {
        superclasses = RCLASS_SUPERCLASSES(super);
    }
    else {
        superclasses = class_superclasses_including_self(super);
        RCLASS_WRITE_SUPERCLASSES(super, super_depth, superclasses, true);
    }

    size_t depth = super_depth == RCLASS_MAX_SUPERCLASS_DEPTH ? super_depth : super_depth + 1;
    RCLASS_WRITE_SUPERCLASSES(klass, depth, superclasses, false);
}

void
rb_check_inheritable(VALUE super)
{
    if (!RB_TYPE_P(super, T_CLASS)) {
        rb_raise(rb_eTypeError, "superclass must be an instance of Class (given an instance of %"PRIsVALUE")",
                 rb_obj_class(super));
    }
    if (RCLASS_SINGLETON_P(super)) {
        rb_raise(rb_eTypeError, "can't make subclass of singleton class");
    }
    if (super == rb_cClass) {
        rb_raise(rb_eTypeError, "can't make subclass of Class");
    }
}

static void
class_copy_struct_inline_field(VALUE klass, VALUE from)
{
    if (RCLASS_HAS_STRUCT_INLINE_FIELD(from)) {
        RCLASS_SET_STRUCT_INLINE_FIELD(klass, RCLASS_STRUCT_INLINE_FIELD(from));
    }
}

// The new class has an inline field if +struct_inline_field+ asks for one or +super+
// has one, whose value it starts with.
static VALUE
class_new(VALUE super, bool struct_inline_field)
{
    Check_Type(super, T_CLASS);
    rb_check_inheritable(super);
    VALUE klass = class_boot_boxable(super, false, struct_inline_field || RCLASS_HAS_STRUCT_INLINE_FIELD(super));
    class_copy_struct_inline_field(klass, super);

    RCLASS_SET_MAX_IV_COUNT(klass, RCLASS_MAX_IV_COUNT(super));
    RUBY_ASSERT(getenv("RUBY_BOX") || RCLASS_PRIME_CLASSEXT_WRITABLE_P(klass));

    return klass;
}

VALUE
rb_class_new(VALUE super)
{
    return class_new(super, false);
}

VALUE
rb_class_new_with_struct_inline_field(VALUE super)
{
    return class_new(super, true);
}

// A class that is not set up yet, with the inline field of +from+ if it has one:
// the class to copy, or the superclass to be.
VALUE
rb_class_alloc_with_struct_inline_field_of(VALUE from)
{
    VALUE klass = class_boot_boxable(0, false, RCLASS_HAS_STRUCT_INLINE_FIELD(from));
    class_copy_struct_inline_field(klass, from);
    return klass;
}

static void
clone_method(VALUE new_klass, ID mid, const rb_method_entry_t *me)
{
    rb_method_entry_set(new_klass, mid, me, METHOD_ENTRY_VISI(me));
}

struct clone_method_arg {
    VALUE new_klass;
};

static enum rb_id_table_iterator_result
clone_method_i(ID key, VALUE value, void *data)
{
    const struct clone_method_arg *arg = (struct clone_method_arg *)data;
    clone_method(arg->new_klass, key, (const rb_method_entry_t *)value);
    return ID_TABLE_CONTINUE;
}

struct clone_const_arg {
    VALUE klass;
    struct rb_id_table *tbl;
};

static int
clone_const(ID key, const rb_const_entry_t *ce, struct clone_const_arg *arg)
{
    rb_const_entry_t *nce = ALLOC(rb_const_entry_t);
    MEMCPY(nce, ce, rb_const_entry_t, 1);
    RB_OBJ_WRITTEN(arg->klass, Qundef, ce->value);
    RB_OBJ_WRITTEN(arg->klass, Qundef, ce->u.file);

    rb_id_table_insert(arg->tbl, key, (VALUE)nce);
    return ID_TABLE_CONTINUE;
}

static enum rb_id_table_iterator_result
clone_const_i(ID key, VALUE value, void *data)
{
    return clone_const(key, (const rb_const_entry_t *)value, data);
}

static void
class_init_copy_check(VALUE clone, VALUE orig)
{
    if (orig == rb_cBasicObject) {
        rb_raise(rb_eTypeError, "can't copy the root class");
    }
    RUBY_ASSERT(!RCLASS_INITIALIZED_P(clone));
    if (RCLASS_SINGLETON_P(orig)) {
        rb_raise(rb_eTypeError, "can't copy singleton class");
    }
}

struct cvc_table_copy_ctx {
    VALUE clone;
    VALUE new_table;
};

static struct rb_cvar_class_tbl_entry *
cvc_table_entry_alloc(void)
{
    return (struct rb_cvar_class_tbl_entry *)SHAREABLE_IMEMO_NEW(struct rb_cvar_class_tbl_entry, imemo_cvar_entry, 0);
}

static enum rb_id_table_iterator_result
cvc_table_copy(ID id, VALUE val, void *data)
{
    struct cvc_table_copy_ctx *ctx = (struct cvc_table_copy_ctx *)data;
    struct rb_cvar_class_tbl_entry * orig_entry;
    orig_entry = (struct rb_cvar_class_tbl_entry *)val;

    struct rb_cvar_class_tbl_entry *ent;

    ent = cvc_table_entry_alloc();
    RB_OBJ_WRITE((VALUE)ent, &ent->class_value, ctx->clone);
    RB_OBJ_WRITE(ctx->clone, &ent->cref, orig_entry->cref);
    ent->global_cvar_state = orig_entry->global_cvar_state;
    rb_marked_id_table_insert(ctx->new_table, id, (VALUE)ent);

    return ID_TABLE_CONTINUE;
}

static void
copy_tables(VALUE clone, VALUE orig)
{
    if (RCLASS_CONST_TBL(clone)) {
        rb_free_const_table(RCLASS_CONST_TBL(clone));
        RCLASS_WRITE_CONST_TBL(clone, 0, false);
    }
    if (RCLASS_CVC_TBL(orig)) {
        VALUE rb_cvc_tbl = RCLASS_CVC_TBL(orig);
        VALUE rb_cvc_tbl_dup = rb_marked_id_table_new(rb_marked_id_table_size(rb_cvc_tbl));

        struct cvc_table_copy_ctx ctx;
        ctx.clone = clone;
        ctx.new_table = rb_cvc_tbl_dup;
        rb_marked_id_table_foreach(rb_cvc_tbl, cvc_table_copy, &ctx);
        RCLASS_WRITE_CVC_TBL(clone, rb_cvc_tbl_dup);
    }
    rb_id_table_free(RCLASS_M_TBL(clone));
    RCLASS_WRITE_M_TBL(clone, 0);
    if (!RB_TYPE_P(clone, T_ICLASS)) {
        rb_fields_tbl_copy(clone, orig);
    }
    if (RCLASS_CONST_TBL(orig)) {
        struct clone_const_arg arg;
        struct rb_id_table *const_tbl;
        struct rb_id_table *orig_tbl = RCLASS_CONST_TBL(orig);
        arg.klass = clone;
        RB_VM_LOCKING() { // orig's owner may be removing constants (rb_const_remove)
            arg.tbl = const_tbl = rb_id_table_create(rb_id_table_size(orig_tbl));
            rb_id_table_foreach(orig_tbl, clone_const_i, &arg);
        }
        RCLASS_WRITE_CONST_TBL(clone, const_tbl, false);
        rb_gc_writebarrier_remember(clone);
    }
}

static bool ensure_origin(VALUE klass);

void
rb_class_set_initialized(VALUE klass)
{
    RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS) || RB_TYPE_P(klass, T_MODULE));
    FL_SET_RAW(klass, RCLASS_IS_INITIALIZED);
    /* no more re-initialization */
}

void
rb_module_check_initializable(VALUE mod)
{
    if (RCLASS_INITIALIZED_P(mod)) {
        rb_raise(rb_eTypeError, "already initialized module");
    }
}

static enum rb_id_table_iterator_result
move_check_const_i(ID id, VALUE v, void *data)
{
    const rb_const_entry_t *ce = (const rb_const_entry_t *)v;
    if (!UNDEF_P(ce->value) && !rb_ractor_shareable_p(ce->value)) {
        rb_raise(rb_eRactorIsolationError,
                 "can not move an object whose singleton class has constant %"PRIsVALUE
                 " referring to an unshareable object", rb_id2str(id));
    }
    return ID_TABLE_CONTINUE;
}

static int
move_check_field_i(ID id, VALUE val, st_data_t arg)
{
    if ((rb_is_instance_id(id) || rb_is_class_id(id)) && !rb_ractor_shareable_p(val)) {
        rb_raise(rb_eRactorIsolationError,
                 "can not move an object whose singleton class has variable %"PRIsVALUE
                 " referring to an unshareable object", rb_id2str(id));
    }
    return ST_CONTINUE;
}

/* The receiver of a moved object becomes the owner of its singleton class
 * (rb_class_take_ownership), so nothing the sender keeps may stay readable there. */
void
rb_class_check_singleton_movable(VALUE klass)
{
    do {
        if (RCLASS_CONST_TBL(klass)) {
            rb_id_table_foreach(RCLASS_CONST_TBL(klass), move_check_const_i, NULL);
        }
        rb_ivar_foreach_buffered(klass, move_check_field_i, 0);
    } while ((klass = class_own_metaclass(klass)) != 0);
}

// the copy would carry the owner's field values, which only the owner may read
static void
init_copy_owner_check(VALUE orig)
{
    VALUE meta = METACLASS_OF(orig);
    if (!rb_class_owned_p(orig) || (RCLASS_SINGLETON_P(meta) && !rb_class_owned_p(meta))) {
        rb_raise(rb_eRactorIsolationError, "can not copy a class/module created by another Ractor");
    }
}

// Give `clone` its own origin and its own copies of the iclasses between
// `orig` and the origin of `orig`. For when `orig` has prepended modules.
static void
class_copy_prepended_chain(VALUE clone, VALUE orig)
{
    VALUE p = RCLASS_SUPER(orig);
    VALUE orig_origin = RCLASS_ORIGIN(orig);
    VALUE prev_clone_p = clone;
    VALUE origin_stack = rb_ary_hidden_new(2);
    VALUE origin[2];
    VALUE clone_p = 0;
    rb_len_t origin_len;
    int add_subclass;
    VALUE clone_origin;

    ensure_origin(clone);
    clone_origin = RCLASS_ORIGIN(clone);

    while (p && p != orig_origin) {
        if (BUILTIN_TYPE(p) != T_ICLASS) {
            rb_bug("non iclass between module/class and origin");
        }
        clone_p = class_alloc(T_ICLASS, METACLASS_OF(p));
        RCLASS_SET_M_TBL(clone_p, RCLASS_M_TBL(p));
        rb_class_set_super(prev_clone_p, clone_p);
        prev_clone_p = clone_p;
        RCLASS_SET_CONST_TBL(clone_p, RCLASS_CONST_TBL(p), false);
        RCLASS_SET_INCLUDER(clone_p, clone);
        add_subclass = TRUE;
        if (p != RCLASS_ORIGIN(p)) {
            origin[0] = clone_p;
            origin[1] = RCLASS_ORIGIN(p);
            rb_ary_cat(origin_stack, origin, 2);
        }
        else if ((origin_len = RARRAY_LEN(origin_stack)) > 1 &&
                 RARRAY_AREF(origin_stack, origin_len - 1) == p) {
            RCLASS_WRITE_ORIGIN(RARRAY_AREF(origin_stack, (origin_len -= 2)), clone_p);
            RICLASS_WRITE_ORIGIN_SHARED_MTBL(clone_p);
            rb_ary_resize(origin_stack, origin_len);
            add_subclass = FALSE;
        }
        if (add_subclass) {
            rb_module_add_to_subclasses_list(METACLASS_OF(p), clone_p);
        }
        p = RCLASS_SUPER(p);
    }

    if (p == orig_origin) {
        if (clone_p) {
            rb_class_set_super(clone_p, clone_origin);
            rb_class_set_super(clone_origin, RCLASS_SUPER(orig_origin));
        }
        copy_tables(clone_origin, orig_origin);
        if (RCLASS_M_TBL(orig_origin)) {
            struct clone_method_arg arg;
            arg.new_klass = clone;
            class_initialize_method_table(clone_origin);
            rb_id_table_foreach(RCLASS_M_TBL(orig_origin), clone_method_i, &arg);
        }
    }
    else {
        rb_bug("no origin for class that has origin");
    }

    rb_class_update_superclasses(clone);
}

/* :nodoc: */
VALUE
rb_mod_init_copy(VALUE clone, VALUE orig)
{
    /* Only class or module is valid here, but other classes may enter here and
     * only hit an exception on the OBJ_INIT_COPY checks
     */
    switch (BUILTIN_TYPE(clone)) {
      case T_CLASS:
        class_init_copy_check(clone, orig);
        break;
      case T_MODULE:
        rb_module_check_initializable(clone);
        break;
      default:
        break;
    }
    if (!OBJ_INIT_COPY(clone, orig)) return clone;

    RUBY_ASSERT(RB_TYPE_P(orig, T_CLASS) || RB_TYPE_P(orig, T_MODULE));
    RUBY_ASSERT(BUILTIN_TYPE(clone) == BUILTIN_TYPE(orig));

    init_copy_owner_check(orig);

    if (RCLASS_INITIALIZED_P(orig)) {
        rb_class_set_initialized(clone);
    }

    if (!RCLASS_SINGLETON_P(CLASS_OF(clone))) {
        RBASIC_SET_CLASS(clone, rb_singleton_class_clone(orig));
        rb_singleton_class_attached(METACLASS_OF(clone), (VALUE)clone);
    }
    if (BUILTIN_TYPE(clone) == T_CLASS) {
        RCLASS_SET_ALLOCATOR(clone, RCLASS_ALLOCATOR(orig));
        if (RCLASS_HAS_STRUCT_INLINE_FIELD(orig) && !RCLASS_HAS_STRUCT_INLINE_FIELD(clone)) {
            // Not allocated by Class#dup or Class#clone, and it cannot be grown now.
            rb_raise(rb_eTypeError, "can't copy %"PRIsVALUE" into an allocated class", orig);
        }
        class_copy_struct_inline_field(clone, orig);
    }
    copy_tables(clone, orig);
    if (RCLASS_M_TBL(orig)) {
        struct clone_method_arg arg;
        arg.new_klass = clone;
        class_initialize_method_table(clone);
        rb_id_table_foreach(RCLASS_M_TBL(orig), clone_method_i, &arg);
    }

    if (RCLASS_ORIGIN(orig) == orig) {
        rb_class_set_super(clone, RCLASS_SUPER(orig));
    }
    else {
        class_copy_prepended_chain(clone, orig);
    }

    if (RB_TYPE_P(clone, T_CLASS)) {
        VALUE super = RCLASS_SUPER(clone);
        if (super && RB_TYPE_P(super, T_ICLASS)) {
            class_switch_superclass(rb_class_superclass(clone), clone);
        }
    }

    return clone;
}

VALUE
rb_singleton_class_clone(VALUE obj)
{
    return rb_singleton_class_clone_and_attach(obj, Qundef);
}

// Clone and return the singleton class of `obj` if it has been created and is attached to `obj`.
VALUE
rb_singleton_class_clone_and_attach(VALUE obj, VALUE attach)
{
    const VALUE klass = METACLASS_OF(obj);

    // Note that `rb_singleton_class()` can create situations where `klass` is
    // attached to an object other than `obj`. In which case `obj` does not have
    // a material singleton class attached yet and there is no singleton class
    // to clone.
    if (!(RCLASS_SINGLETON_P(klass) && RCLASS_ATTACHED_OBJECT(klass) == obj)) {
        // nothing to clone
        return klass;
    }
    else {
        /* copy singleton(unnamed) class */
        bool klass_of_clone_is_new;
        RUBY_ASSERT(RB_TYPE_P(klass, T_CLASS));
        VALUE clone = class_alloc(T_CLASS, 0);

        if (BUILTIN_TYPE(obj) == T_CLASS) {
            klass_of_clone_is_new = true;
            RBASIC_SET_CLASS(clone, clone);
        }
        else {
            VALUE klass_metaclass_clone = rb_singleton_class_clone(klass);
            // When `METACLASS_OF(klass) == klass_metaclass_clone`, it means the
            // recursive call did not clone `METACLASS_OF(klass)`.
            klass_of_clone_is_new = (METACLASS_OF(klass) != klass_metaclass_clone);
            RBASIC_SET_CLASS(clone, klass_metaclass_clone);
        }

        // initialize method table before any GC chance
        class_initialize_method_table(clone);

        // With prepended modules, the chain up to the origin is copied below.
        // Sharing it would have the clone run the methods of `klass`.
        rb_class_set_super(clone, RCLASS_SUPER(RCLASS_ORIGIN(klass)));
        rb_fields_tbl_copy(clone, klass);
        if (RCLASS_CONST_TBL(klass)) {
            struct clone_const_arg arg;
            struct rb_id_table *table;
            arg.klass = clone;
            RB_VM_LOCKING() { // see copy_tables
                arg.tbl = table = rb_id_table_create(rb_id_table_size(RCLASS_CONST_TBL(klass)));
                rb_id_table_foreach(RCLASS_CONST_TBL(klass), clone_const_i, &arg);
            }
            RCLASS_SET_CONST_TBL(clone, table, false);
        }
        if (!UNDEF_P(attach)) {
            rb_singleton_class_attached(clone, attach);
        }
        {
            struct clone_method_arg arg;
            arg.new_klass = clone;
            rb_id_table_foreach(RCLASS_M_TBL(klass), clone_method_i, &arg);
        }
        if (RCLASS_ORIGIN(klass) != klass) {
            class_copy_prepended_chain(clone, klass);
        }
        if (klass_of_clone_is_new) {
            rb_singleton_class_attached(METACLASS_OF(clone), clone);
        }
        FL_SET(clone, FL_SINGLETON);

        return clone;
    }
}

void
rb_singleton_class_attached(VALUE klass, VALUE obj)
{
    if (RCLASS_SINGLETON_P(klass)) {
        RCLASS_SET_ATTACHED_OBJECT(klass, obj);
    }
}

/*!
 * whether k is a meta^(n)-class of Class class
 * @retval 1 if \a k is a meta^(n)-class of Class class (n >= 0)
 * @retval 0 otherwise
 */
#define META_CLASS_OF_CLASS_CLASS_P(k)  (METACLASS_OF(k) == (k))

static int
rb_singleton_class_has_metaclass_p(VALUE sklass)
{
    return RCLASS_ATTACHED_OBJECT(METACLASS_OF(sklass)) == sklass;
}

int
rb_singleton_class_internal_p(VALUE sklass)
{
    return (RB_TYPE_P(RCLASS_ATTACHED_OBJECT(sklass), T_CLASS) &&
            !rb_singleton_class_has_metaclass_p(sklass));
}

/**
 * whether k has a metaclass
 * @retval 1 if \a k has a metaclass
 * @retval 0 otherwise
 */
#define HAVE_METACLASS_P(k) \
    (FL_TEST(METACLASS_OF(k), FL_SINGLETON) && \
     rb_singleton_class_has_metaclass_p(k))

/**
 * ensures `klass` belongs to its own eigenclass.
 * @return the eigenclass of `klass`
 * @post `klass` belongs to the returned eigenclass.
 *       i.e. the attached object of the eigenclass is `klass`.
 * @note this macro creates a new eigenclass if necessary.
 */
#define ENSURE_EIGENCLASS(klass) \
    (HAVE_METACLASS_P(klass) ? METACLASS_OF(klass) : make_metaclass(klass))


/**
 * Creates a metaclass of `klass`
 * @param klass     a class
 * @return          created metaclass for the class
 * @pre `klass` is a Class object
 * @pre `klass` has no singleton class.
 * @post the class of `klass` is the returned class.
 * @post the returned class is meta^(n+1)-class when `klass` is a meta^(n)-klass for n >= 0
 */
static inline VALUE
make_metaclass(VALUE klass)
{
    VALUE super;
    VALUE metaclass = class_boot_boxable(Qundef, FL_TEST_RAW(klass, RCLASS_BOXABLE), false);

    FL_SET(metaclass, FL_SINGLETON);
    // owned by the attached class's owner, not by whoever triggered the lazy creation
    RCLASS_SET_OWNER_RACTOR_ID(metaclass, RCLASS_OWNER_RACTOR_ID(klass));
    rb_singleton_class_attached(metaclass, klass);

    if (META_CLASS_OF_CLASS_CLASS_P(klass)) {
        SET_METACLASS_OF(klass, metaclass);
        SET_METACLASS_OF(metaclass, metaclass);
    }
    else {
        VALUE tmp = METACLASS_OF(klass); /* for a meta^(n)-class klass, tmp is meta^(n)-class of Class class */
        SET_METACLASS_OF(klass, metaclass);
        SET_METACLASS_OF(metaclass, ENSURE_EIGENCLASS(tmp));
    }

    super = RCLASS_SUPER(klass);
    while (RB_TYPE_P(super, T_ICLASS)) super = RCLASS_SUPER(super);
    class_associate_super(metaclass, super ? ENSURE_EIGENCLASS(super) : rb_cClass, true);
    rb_class_set_initialized(metaclass);

    // Full class ancestry may not have been filled until we reach here.
    rb_class_update_superclasses(METACLASS_OF(metaclass));

    return metaclass;
}

/**
 * Creates a singleton class for `obj` without attaching it. The new class
 * records `obj` as its attached object, but `obj`'s class stays the same until
 * attach_singleton_class(), so nothing can reach the new class through `obj`.
 * @pre `obj` must not be an immediate nor a special const.
 * @pre `obj` must not be a Class object.
 * @pre `obj` has no singleton class.
 */
static inline VALUE
make_singleton_class_unattached(VALUE obj)
{
    VALUE orig_class = METACLASS_OF(obj);
    VALUE klass = class_alloc0(T_CLASS, rb_cClass, FL_TEST_RAW(orig_class, RCLASS_BOXABLE), false);
    FL_SET(klass, FL_SINGLETON);
    if (RB_TYPE_P(obj, T_MODULE)) {
        // as in make_metaclass: the module's owner, not the lazy creator
        RCLASS_SET_OWNER_RACTOR_ID(klass, RCLASS_OWNER_RACTOR_ID(obj));
    }
    else if (rb_ractor_shareable_p(obj)) {
        // A shareable object is no single Ractor's, so its singleton class stays the
        // main Ractor's rather than being claimed by whoever materialized it.
        RCLASS_SET_OWNER_RACTOR_ID(klass, 0);
    }
    class_initialize_method_table(klass);
    class_associate_super(klass, orig_class, true);
    if (orig_class && !UNDEF_P(orig_class)) {
        rb_class_set_initialized(klass);
    }
    rb_singleton_class_attached(klass, obj);
    SET_METACLASS_OF(klass, METACLASS_OF(rb_class_real(orig_class)));
    return klass;
}

// Set obj's class to klass, a singleton class from make_singleton_class_unattached().
static inline void
attach_singleton_class(VALUE obj, VALUE klass)
{
    VALUE orig_class = METACLASS_OF(obj);
    RUBY_ASSERT(RCLASS_SINGLETON_P(klass) && RCLASS_ATTACHED_OBJECT(klass) == obj);
    // Nothing gave obj a singleton class in the meantime, e.g. through Ruby
    // code or an interrupt check. Attaching klass would discard it.
    RUBY_ASSERT(NIL_P(rb_singleton_class_get(obj)));

    RBASIC_SET_CLASS(obj, klass);
    rb_yjit_invalidate_no_singleton_class(orig_class);
    rb_zjit_invalidate_no_singleton_class(orig_class);
}

/**
 * Creates a singleton class for `obj`.
 * @pre `obj` must not be an immediate nor a special const.
 * @pre `obj` must not be a Class object.
 * @pre `obj` has no singleton class.
 */
static inline VALUE
make_singleton_class(VALUE obj)
{
    VALUE klass = make_singleton_class_unattached(obj);
    attach_singleton_class(obj, klass);
    return klass;
}


static VALUE
boot_defclass(const char *name, VALUE super)
{
    VALUE obj = rb_class_boot(super);
    ID id = rb_intern(name);

    rb_const_set((rb_cObject ? rb_cObject : obj), id, obj);
    rb_vm_register_global_object(obj);
    return obj;
}

/***********************************************************************
 *
 * Document-class: Refinement
 *
 *  Refinement is a class of the +self+ (current context) inside +refine+
 *  statement. It allows to import methods from other modules, see #import_methods.
 */

#if 0 /* for RDoc */
/*
 * Document-method: Refinement#import_methods
 *
 *  call-seq:
 *     import_methods(module, ...)    -> self
 *
 *  Imports methods from modules. Unlike Module#include,
 *  Refinement#import_methods copies methods and adds them into the refinement,
 *  so the refinement is activated in the imported methods.
 *
 *  Note that due to method copying, only methods defined in Ruby code can be imported.
 *
 *     module StrUtils
 *       def indent(level)
 *         ' ' * level + self
 *       end
 *     end
 *
 *     module M
 *       refine String do
 *         import_methods StrUtils
 *       end
 *     end
 *
 *     using M
 *     "foo".indent(3)
 *     #=> "   foo"
 *
 *     module M
 *       refine String do
 *         import_methods Enumerable
 *         # Can't import method which is not defined with Ruby code: Enumerable#drop
 *       end
 *     end
 *
 */

static VALUE
refinement_import_methods(int argc, VALUE *argv, VALUE refinement)
{
}
# endif

/*!
 *--
 * \private
 * Initializes the world of objects and classes.
 *
 * At first, the function bootstraps the class hierarchy.
 * It initializes the most fundamental classes and their metaclasses.
 * - \c BasicObject
 * - \c Object
 * - \c Module
 * - \c Class
 * After the bootstrap step, the class hierarchy becomes as the following
 * diagram.
 *
 * \image html boottime-classes.png
 *
 * Then, the function defines classes, modules and methods as usual.
 * \ingroup class
 *++
 */

void
Init_class_hierarchy(void)
{
    rb_cBasicObject = boot_defclass("BasicObject", 0);
    RCLASS_SET_ALLOCATOR(rb_cBasicObject, rb_class_allocate_instance);
    FL_SET_RAW(rb_cBasicObject, RCLASS_ALLOCATOR_DEFINED);
    rb_class_set_initialized(rb_cBasicObject);
    RCLASS_SET_EXPECT_NO_IVAR(rb_cBasicObject);

    rb_cObject = boot_defclass("Object", rb_cBasicObject);
    RCLASS_SET_EXPECT_NO_IVAR(rb_cObject);

    /* resolve class name ASAP for order-independence */
    rb_set_class_path_string(rb_cObject, rb_cObject, rb_fstring_lit("Object"));

    rb_cModule = boot_defclass("Module", rb_cObject);
    rb_cClass =  boot_defclass("Class",  rb_cModule);
    rb_cRefinement =  boot_defclass("Refinement",  rb_cModule);

#if 0 /* for RDoc */
    // we pretend it to be public, otherwise RDoc will ignore it
    rb_define_method(rb_cRefinement, "import_methods", refinement_import_methods, -1);
#endif

    rb_const_set(rb_cObject, rb_intern_const("BasicObject"), rb_cBasicObject);
    RBASIC_SET_CLASS(rb_cClass, rb_cClass);
    RBASIC_SET_CLASS(rb_cModule, rb_cClass);
    RBASIC_SET_CLASS(rb_cObject, rb_cClass);
    RBASIC_SET_CLASS(rb_cRefinement, rb_cClass);
    RBASIC_SET_CLASS(rb_cBasicObject, rb_cClass);

    ENSURE_EIGENCLASS(rb_cRefinement);
}


/**
 * @internal
 * Creates a new *singleton class* for an object.
 *
 * @pre `obj` has no singleton class.
 * @note DO NOT USE the function in an extension libraries. Use @ref rb_singleton_class.
 * @param obj     An object.
 * @param unused  ignored.
 * @return        The singleton class of the object.
 */
VALUE
rb_make_metaclass(VALUE obj, VALUE unused)
{
    if (BUILTIN_TYPE(obj) == T_CLASS) {
        return make_metaclass(obj);
    }
    else {
        return make_singleton_class(obj);
    }
}

VALUE
rb_define_class_id(ID id, VALUE super)
{
    VALUE klass;

    if (!super) super = rb_cObject;
    klass = rb_class_new(super);
    rb_make_metaclass(klass, METACLASS_OF(super));

    return klass;
}


/**
 * Calls Class#inherited.
 * @param super  A class which will be called #inherited.
 *               NULL means Object class.
 * @param klass  A Class object which derived from `super`
 * @return the value `Class#inherited` returns
 * @pre Each of `super` and `klass` must be a `Class` object.
 */
VALUE
rb_class_inherited(VALUE super, VALUE klass)
{
    ID inherited;
    if (!super) super = rb_cObject;
    CONST_ID(inherited, "inherited");
    return rb_funcallv_uncached(super, inherited, 1, &klass);
}

#ifdef rb_define_class
#undef rb_define_class
#endif
VALUE
rb_define_class(const char *name, VALUE super)
{
    return rb_define_class_under(rb_cObject, name, super);
}

#ifdef rb_define_class_under
#undef rb_define_class_under
#endif
VALUE
rb_define_class_under(VALUE outer, const char *name, VALUE super)
{
    return rb_define_class_id_under(outer, rb_intern(name), super);
}

VALUE
rb_define_class_id_under_no_pin(VALUE outer, ID id, VALUE super)
{
    VALUE klass;

    if (rb_const_defined_at(outer, id)) {
        klass = rb_const_get_at(outer, id);
        if (!RB_TYPE_P(klass, T_CLASS)) {
            if (outer == rb_cObject) {
                rb_raise(rb_eTypeError, "%s is not a class (%"PRIsVALUE")",
                         rb_id2name(id), rb_obj_class(klass));
            }
            else {
                rb_raise(rb_eTypeError, "%"PRIsVALUE"::%"PRIsVALUE" is not a class"
                         " (%"PRIsVALUE")",
                         outer, rb_id2str(id), rb_obj_class(klass));
            }
        }
        if (rb_class_real(RCLASS_SUPER(klass)) != super) {
            if (outer == rb_cObject) {
                rb_raise(rb_eTypeError, "superclass mismatch for class %s", rb_id2name(id));
            }
            else {
                rb_raise(rb_eTypeError, "superclass mismatch for class "
                         "%"PRIsVALUE"::%"PRIsVALUE""
                         " (%"PRIsVALUE" is given but was %"PRIsVALUE")",
                         outer, rb_id2str(id), RCLASS_SUPER(klass), super);
            }
        }

        return klass;
    }
    if (!super) {
        if (outer == rb_cObject) {
            rb_raise(rb_eArgError, "no super class for '%"PRIsVALUE"'", rb_id2str(id));
        }
        else {
            rb_raise(rb_eArgError, "no super class for '%"PRIsVALUE"::%"PRIsVALUE"'",
                 rb_class_path(outer), rb_id2str(id));
        }
    }
    klass = rb_define_class_id(id, super);
    rb_set_class_path_string(klass, outer, rb_id2str(id));
    rb_const_set(outer, id, klass);
    rb_class_inherited(super, klass);

    return klass;
}

VALUE
rb_define_class_id_under(VALUE outer, ID id, VALUE super)
{
    VALUE klass = rb_define_class_id_under_no_pin(outer, id, super);
    rb_vm_register_global_object(klass);
    return klass;
}

VALUE
rb_module_s_alloc(VALUE klass)
{
    VALUE mod = class_alloc(T_MODULE, klass);
    class_initialize_method_table(mod);
    return mod;
}

static inline VALUE
module_new(VALUE klass)
{
    VALUE mdl = class_alloc(T_MODULE, klass);
    class_initialize_method_table(mdl);
    return (VALUE)mdl;
}

VALUE
rb_module_new(void)
{
    return module_new(rb_cModule);
}

VALUE
rb_refinement_new(void)
{
    return module_new(rb_cRefinement);
}

// Kept for compatibility. Use rb_module_new() instead.
VALUE
rb_define_module_id(ID id)
{
    return rb_module_new();
}

#ifdef rb_define_module
#undef rb_define_module
#endif
VALUE
rb_define_module(const char *name)
{
    return rb_define_module_id_under(rb_cObject, rb_intern(name));
}

#ifdef rb_define_module_under
#undef rb_define_module_under
#endif
VALUE
rb_define_module_under(VALUE outer, const char *name)
{
    return rb_define_module_id_under(outer, rb_intern(name));
}

VALUE
rb_define_module_id_under(VALUE outer, ID id)
{
    VALUE module;

    if (rb_const_defined_at(outer, id)) {
        module = rb_const_get_at(outer, id);
        if (!RB_TYPE_P(module, T_MODULE)) {
            if (outer == rb_cObject) {
                rb_raise(rb_eTypeError, "%s is not a module (%"PRIsVALUE")",
                         rb_id2name(id), rb_obj_class(module));
            }
            else {
                rb_raise(rb_eTypeError, "%"PRIsVALUE"::%"PRIsVALUE" is not a module"
                         " (%"PRIsVALUE")",
                         outer, rb_id2str(id), rb_obj_class(module));
            }
        }
        /* Module may have been defined in Ruby and not pin-rooted */
        rb_vm_register_global_object(module);
        return module;
    }
    module = rb_module_new();
    rb_const_set(outer, id, module);
    rb_set_class_path_string(module, outer, rb_id2str(id));
    rb_vm_register_global_object(module);

    return module;
}

VALUE
rb_include_class_new(VALUE module, VALUE super)
{
    VALUE klass = class_alloc(T_ICLASS, rb_cClass);

    RCLASS_SET_M_TBL(klass, RCLASS_WRITABLE_M_TBL(module));

    RCLASS_SET_ORIGIN(klass, klass);
    if (BUILTIN_TYPE(module) == T_ICLASS) {
        module = METACLASS_OF(module);
    }
    RUBY_ASSERT(!RB_TYPE_P(module, T_ICLASS));
    if (RCLASS_WRITABLE_CONST_TBL(module)) {
        RCLASS_SET_CONST_TBL(klass, RCLASS_WRITABLE_CONST_TBL(module), true);
    }
    else {
        RCLASS_WRITE_CONST_TBL(module, rb_id_table_create(0), false);
        RCLASS_SET_CONST_TBL(klass, RCLASS_WRITABLE_CONST_TBL(module), true);
    }

    RCLASS_SET_CVC_TBL(klass, RCLASS_WRITABLE_CVC_TBL(module));

    class_associate_super(klass, super, true);
    RBASIC_SET_CLASS(klass, module);

    return (VALUE)klass;
}

static int include_modules_at(const VALUE klass, VALUE c, VALUE module, int search_super);
static int do_include_modules_at(const VALUE klass, VALUE c, VALUE module, int search_super, bool check_cyclic, bool extend_fastpath);

static void
ensure_includable(VALUE klass, VALUE module)
{
    rb_class_modify_check(klass);
    Check_Type(module, T_MODULE);
    rb_class_set_initialized(module);
    if (!NIL_P(rb_refinement_module_get_refined_class(module))) {
        rb_raise(rb_eArgError, "refinement module is not allowed");
    }
}

static void
include_module(VALUE klass, VALUE module, bool extend_fastpath)
{
    int changed = 0;

    ensure_includable(klass, module);

    changed = do_include_modules_at(klass, RCLASS_ORIGIN(klass), module, /*search_super=*/TRUE, /*check_cyclic=*/true, extend_fastpath);
    if (changed < 0)
        rb_raise(rb_eArgError, "cyclic include detected");

    if (RB_TYPE_P(klass, T_MODULE)) {
        VALUE subs_v = RCLASS_SUBCLASSES(klass);
        if (subs_v) {
            struct rb_subclasses *subs = (struct rb_subclasses *)subs_v;
            VALUE *entries = rb_imemo_subclasses_entries(subs_v);
            for (uint32_t i = 0; i < subs->count; i++) {
                VALUE check_class = entries[i];
                if (!check_class) continue;

                int do_include = 1;
                /* During lazy sweeping, the entry could be a dead object that
                 * has not yet been swept. */
                if (!rb_objspace_garbage_object_p(check_class)) {
                    VALUE walk = check_class;
                    while (walk) {
                        RUBY_ASSERT(!rb_objspace_garbage_object_p(walk));

                        if (RB_TYPE_P(walk, T_ICLASS) &&
                                (METACLASS_OF(walk) == module)) {
                            do_include = 0;
                        }
                        walk = RCLASS_SUPER(walk);
                    }

                    if (do_include) {
                        include_modules_at(check_class, RCLASS_ORIGIN(check_class), module, TRUE);
                    }
                }
            }
        }
    }
}

void
rb_include_module(VALUE klass, VALUE module)
{
    include_module(klass, module, /*extend_fastpath=*/false);
}

static enum rb_id_table_iterator_result
add_refined_method_entry_i(ID key, VALUE value, void *data)
{
    rb_add_refined_method_entry((VALUE)data, key);
    return ID_TABLE_CONTINUE;
}

static enum rb_id_table_iterator_result
clear_module_cache_i(ID id, VALUE val, void *data)
{
    VALUE klass = (VALUE)data;
    rb_clear_method_cache(klass, id);
    return ID_TABLE_CONTINUE;
}

static bool
module_in_super_chain(const VALUE klass, VALUE module)
{
    struct rb_id_table *const klass_m_tbl = RCLASS_M_TBL(RCLASS_ORIGIN(klass));
    if (klass_m_tbl) {
        while (module) {
            if (klass_m_tbl == RCLASS_M_TBL(module))
                return true;
            module = RCLASS_SUPER(module);
        }
    }
    return false;
}

// For each ID key in the class constant table, we're going to clear the VM's
// inline constant caches associated with it.
static enum rb_id_table_iterator_result
clear_constant_cache_i(ID id, VALUE value, void *data)
{
    rb_clear_constant_cache_for_id(id);
    return ID_TABLE_CONTINUE;
}

static int
do_include_modules_at(const VALUE klass, VALUE c, VALUE module, int search_super, bool check_cyclic, bool extend_fastpath)
{
    VALUE p, iclass, origin_stack = 0;
    int method_changed = 0;
    rb_len_t origin_len;
    VALUE klass_origin = RCLASS_ORIGIN(klass);
    VALUE original_klass = klass;

    if (check_cyclic && module_in_super_chain(klass, module))
        return -1;

    while (module) {
        int c_seen = FALSE;
        int superclass_seen = FALSE;
        struct rb_id_table *tbl;

        if (klass == c) {
            c_seen = TRUE;
        }
        if (klass_origin != c || search_super) {
            /* ignore if the module included already in superclasses for include,
             * ignore if the module included before origin class for prepend
             */
            for (p = RCLASS_SUPER(klass); p; p = RCLASS_SUPER(p)) {
                int type = BUILTIN_TYPE(p);
                if (klass_origin == p && !search_super)
                    break;
                if (c == p)
                    c_seen = TRUE;
                if (type == T_ICLASS) {
                    if (RCLASS_M_TBL(p) == RCLASS_M_TBL(module)) {
                        if (!superclass_seen && c_seen) {
                            c = p;  /* move insertion point */
                        }
                        goto skip;
                    }
                }
                else if (type == T_CLASS) {
                    superclass_seen = TRUE;
                }
            }
        }

        VALUE super_class = RCLASS_SUPER(c);

        // invalidate inline method cache
        RB_DEBUG_COUNTER_INC(cvar_include_invalidate);
        ruby_vm_global_cvar_state++;
        tbl = RCLASS_M_TBL(module);
        if (tbl && rb_id_table_size(tbl)) {
            if (search_super) { // include
                if (!extend_fastpath && super_class && !RB_TYPE_P(super_class, T_MODULE)) {
                    rb_id_table_foreach(tbl, clear_module_cache_i, (void *)super_class);
                }
            }
            else { // prepend
                if (!RB_TYPE_P(original_klass, T_MODULE)) {
                    rb_id_table_foreach(tbl, clear_module_cache_i, (void *)original_klass);
                }
            }
            method_changed = 1;
        }

        // setup T_ICLASS for the include/prepend module
        iclass = rb_include_class_new(module, super_class);
        c = rb_class_set_super(c, iclass);
        RCLASS_SET_INCLUDER(iclass, klass);
        if (module != RCLASS_ORIGIN(module)) {
            if (!origin_stack) origin_stack = rb_ary_hidden_new(2);
            VALUE origin[2] = {iclass, RCLASS_ORIGIN(module)};
            rb_ary_cat(origin_stack, origin, 2);
        }
        else if (origin_stack && (origin_len = RARRAY_LEN(origin_stack)) > 1 &&
                 RARRAY_AREF(origin_stack, origin_len - 1) == module) {
            RCLASS_WRITE_ORIGIN(RARRAY_AREF(origin_stack, (origin_len -= 2)), iclass);
            RICLASS_WRITE_ORIGIN_SHARED_MTBL(iclass);
            rb_ary_resize(origin_stack, origin_len);
        }

        VALUE m = module;
        if (BUILTIN_TYPE(m) == T_ICLASS) m = METACLASS_OF(m);
        rb_module_add_to_subclasses_list(m, iclass);

        if (BUILTIN_TYPE(klass) == T_MODULE && FL_TEST(klass, RMODULE_IS_REFINEMENT)) {
            VALUE refined_class =
                rb_refinement_module_get_refined_class(klass);

            rb_id_table_foreach(RCLASS_M_TBL(module), add_refined_method_entry_i, (void *)refined_class);
            RUBY_ASSERT(BUILTIN_TYPE(c) == T_MODULE);
        }

        tbl = RCLASS_CONST_TBL(module);
        if (tbl && rb_id_table_size(tbl))
            rb_id_table_foreach(tbl, clear_constant_cache_i, NULL);
      skip:
        module = RCLASS_SUPER(module);
    }

    return method_changed;
}

static int
include_modules_at(const VALUE klass, VALUE c, VALUE module, int search_super)
{
    return do_include_modules_at(klass, c, module, search_super, /*check_cyclic=*/true, /*extend_fastpath=*/false);
}

static VALUE singleton_class_of(const VALUE obj, bool ensure_eigenclass, VALUE extend_with);

void
rb_extend_object(VALUE obj, VALUE module)
{
    singleton_class_of(obj, /*ensure_eigenclass=*/true, /*extend_with=*/module);
}

static enum rb_id_table_iterator_result
move_refined_method(ID key, VALUE value, void *data)
{
    rb_method_entry_t *me = (rb_method_entry_t *)value;

    if (me->def->type == VM_METHOD_TYPE_REFINED) {
        VALUE klass = (VALUE)data;
        struct rb_id_table *tbl = RCLASS_WRITABLE_M_TBL(klass);

        if (me->def->body.refined.orig_me) {
            const rb_method_entry_t *orig_me = me->def->body.refined.orig_me, *new_me;
            RB_OBJ_WRITE(me, &me->def->body.refined.orig_me, NULL);
            new_me = rb_method_entry_clone(me);
            rb_method_table_insert(klass, tbl, key, new_me);
            rb_method_entry_copy(me, orig_me);
            return ID_TABLE_CONTINUE;
        }
        else {
            rb_method_table_insert(klass, tbl, key, me);
            return ID_TABLE_DELETE;
        }
    }
    else {
        return ID_TABLE_CONTINUE;
    }
}

static enum rb_id_table_iterator_result
cache_clear_refined_method(ID key, VALUE value, void *data)
{
    rb_method_entry_t *me = (rb_method_entry_t *) value;

    if (me->def->type == VM_METHOD_TYPE_REFINED && me->def->body.refined.orig_me) {
        VALUE klass = (VALUE)data;
        rb_clear_method_cache(klass, me->called_id);
    }
    // Refined method entries without an orig_me is going to stay in the method
    // table of klass, like before the move, so no need to clear the cache.

    return ID_TABLE_CONTINUE;
}

static bool
ensure_origin(VALUE klass)
{
    VALUE origin = RCLASS_ORIGIN(klass);
    if (origin == klass) {
        /* Create the box-local classext before reading m_tbl, so that the
         * origin shares the m_tbl with the box-local iclasses of klass,
         * as rb_prepend_module relies on that identity. */
        rb_class_ensure_writable(klass);
        origin = class_alloc(T_ICLASS, klass);
        RCLASS_SET_M_TBL(origin, RCLASS_M_TBL(klass));
        rb_class_set_super(origin, RCLASS_SUPER(klass));
        rb_class_set_super(klass, origin); // writes origin into RCLASS_SUPER(klass)
        RCLASS_WRITE_ORIGIN(klass, origin);

        // RCLASS_WRITE_ORIGIN marks origin as an origin, so this is the first
        // point that it sees M_TBL and may mark it
        rb_gc_writebarrier_remember(origin);

        class_clear_method_table(klass);
        rb_id_table_foreach(RCLASS_M_TBL(origin), cache_clear_refined_method, (void *)klass);
        rb_id_table_foreach(RCLASS_M_TBL(origin), move_refined_method, (void *)klass);
        return true;
    }
    return false;
}

void
rb_prepend_module(VALUE klass, VALUE module)
{
    int changed;
    bool klass_had_no_origin;

    ensure_includable(klass, module);
    if (module_in_super_chain(klass, module))
        rb_raise(rb_eArgError, "cyclic prepend detected");

    klass_had_no_origin = ensure_origin(klass);
    changed = do_include_modules_at(klass, klass, module, /*search_super=*/FALSE, /*check_cyclic=*/false, /*extend_fastpath=*/false);
    RUBY_ASSERT(changed >= 0); // already checked for cyclic prepend above
    if (changed) {
        rb_vm_check_redefinition_by_prepend(klass);
    }
    if (RB_TYPE_P(klass, T_MODULE)) {
        VALUE subs_v = RCLASS_SUBCLASSES(klass);
        VALUE klass_origin = RCLASS_ORIGIN(klass);
        struct rb_id_table *klass_m_tbl = RCLASS_M_TBL(klass);
        struct rb_id_table *klass_origin_m_tbl = RCLASS_M_TBL(klass_origin);
        if (subs_v) {
            struct rb_subclasses *subs = (struct rb_subclasses *)subs_v;
            VALUE *entries = rb_imemo_subclasses_entries(subs_v);
            VALUE new_origins = 0;
            for (uint32_t i = 0; i < subs->count; i++) {
                const VALUE subclass = entries[i];
                if (!subclass) continue;
                /* During lazy sweeping, the entry could be a dead object that
                 * has not yet been swept. */
                if (!rb_objspace_garbage_object_p(subclass)) {
                    /* An origin iclass backfilled by a previous prepend is
                     * registered in the subclasses list only so that method
                     * cache invalidation can reach it. The module is inserted
                     * between the includer's iclass and that origin when the
                     * includer's iclass is visited, so visiting the origin too
                     * would insert the module a second time. */
                    if (RICLASS_IS_ORIGIN_P(subclass)) continue;
                    if (klass_had_no_origin && klass_origin_m_tbl == RCLASS_M_TBL(subclass)) {
                        // backfill an origin iclass to handle refinements and future prepends
                        rb_id_table_foreach(RCLASS_M_TBL(subclass), clear_module_cache_i, (void *)subclass);
                        RCLASS_WRITE_M_TBL(subclass, klass_m_tbl);
                        VALUE origin = rb_include_class_new(klass_origin, RCLASS_SUPER(subclass));
                        rb_class_set_super(subclass, origin);
                        RCLASS_SET_INCLUDER(origin, RCLASS_INCLUDER(subclass));
                        RCLASS_WRITE_ORIGIN(subclass, origin);
                        RICLASS_SET_ORIGIN_SHARED_MTBL(origin);
                        if (!new_origins) new_origins = rb_ary_hidden_new(1);
                        rb_ary_push(new_origins, origin);
                    }
                    include_modules_at(subclass, subclass, module, FALSE);
                }
            }
            /* Register after the loop. Registering during it would visit the
             * new iclass and prepend module into it a second time. */
            if (new_origins) {
                for (rb_len_t i = 0; i < RARRAY_LEN(new_origins); i++) {
                    rb_module_add_to_subclasses_list(klass, RARRAY_AREF(new_origins, i));
                }
            }
            RB_GC_GUARD(new_origins);
        }
    }
}

/*
 *  call-seq:
 *     mod.included_modules -> array
 *
 *  Returns the list of modules included or prepended in <i>mod</i>
 *  or one of <i>mod</i>'s ancestors.
 *
 *     module Sub
 *     end
 *
 *     module Mixin
 *       prepend Sub
 *     end
 *
 *     module Outer
 *       include Mixin
 *     end
 *
 *     Mixin.included_modules   #=> [Sub]
 *     Outer.included_modules   #=> [Sub, Mixin]
 */

VALUE
rb_mod_included_modules(VALUE mod)
{
    VALUE ary = rb_ary_new();
    VALUE p;
    VALUE origin = RCLASS_ORIGIN(mod);

    for (p = RCLASS_SUPER(mod); p; p = RCLASS_SUPER(p)) {
        if (p != origin && RCLASS_ORIGIN(p) == p && BUILTIN_TYPE(p) == T_ICLASS) {
            VALUE m = METACLASS_OF(p);
            if (RB_TYPE_P(m, T_MODULE))
                rb_ary_push(ary, m);
        }
    }
    return ary;
}

/*
 *  call-seq:
 *     mod.include?(module)    -> true or false
 *
 *  Returns <code>true</code> if <i>module</i> is included
 *  or prepended in <i>mod</i> or one of <i>mod</i>'s ancestors.
 *
 *     module A
 *     end
 *     class B
 *       include A
 *     end
 *     class C < B
 *     end
 *     B.include?(A)   #=> true
 *     C.include?(A)   #=> true
 *     A.include?(A)   #=> false
 */

VALUE
rb_mod_include_p(VALUE mod, VALUE mod2)
{
    VALUE p;

    Check_Type(mod2, T_MODULE);
    for (p = RCLASS_SUPER(mod); p; p = RCLASS_SUPER(p)) {
        if (BUILTIN_TYPE(p) == T_ICLASS && !RICLASS_IS_ORIGIN_P(p)) {
            if (METACLASS_OF(p) == mod2) return Qtrue;
        }
    }
    return Qfalse;
}

/*
 *  call-seq:
 *    ancestors -> array
 *
 *  Returns an array of the modules that are ancestors of +self+
 *  and that +self+ includes or prepends, including +self+:
 *
 *    module MyModule
 *      include Math
 *      include Comparable
 *      prepend Enumerable
 *    end
 *    MyModule.ancestors    # => [Enumerable, MyModule, Comparable, Math]
 *
 *    class MyClass; end
 *    MyClass.ancestors     # => [MyClass, Object, JSON::GeneratorMethods, PP::ObjectMixin, Kernel, BasicObject]
 *
 *    Object.ancestors      # => [Object, JSON::GeneratorMethods, PP::ObjectMixin, Kernel, BasicObject]
 *    BasicObject.ancestors # => [BasicObject]
 *
 */

VALUE
rb_mod_ancestors(VALUE mod)
{
    VALUE p, ary = rb_ary_new();
    VALUE refined_class = Qnil;
    if (BUILTIN_TYPE(mod) == T_MODULE && FL_TEST(mod, RMODULE_IS_REFINEMENT)) {
        refined_class = rb_refinement_module_get_refined_class(mod);
    }

    for (p = mod; p; p = RCLASS_SUPER(p)) {
        if (p == refined_class) break;
        if (p != RCLASS_ORIGIN(p)) continue;
        if (BUILTIN_TYPE(p) == T_ICLASS) {
            rb_ary_push(ary, METACLASS_OF(p));
        }
        else {
            rb_ary_push(ary, p);
        }
    }
    return ary;
}

struct subclass_traverse_data
{
    VALUE buffer;
    long count;
    long maxcount;
    bool immediate_only;
};

static void
class_descendants_recursive(VALUE klass, VALUE v)
{
    struct subclass_traverse_data *data = (struct subclass_traverse_data *) v;

    if (RB_TYPE_P(klass, T_ICLASS)) return; // skip refinement ICLASSes

    if (!RCLASS_SINGLETON_P(klass)) {
        if (data->buffer && data->count < data->maxcount && !rb_objspace_garbage_object_p(klass)) {
            // assumes that this does not cause GC as long as the length does not exceed the capacity
            rb_ary_push(data->buffer, klass);
        }
        data->count++;
        if (data->immediate_only) return;
    }
    rb_class_foreach_subclass(klass, class_descendants_recursive, v);
}

static VALUE
class_descendants(VALUE klass, bool immediate_only)
{
    struct subclass_traverse_data data = { Qfalse, 0, -1, immediate_only };

    // estimate the count of subclasses
    rb_class_foreach_subclass(klass, class_descendants_recursive, (VALUE) &data);

    // the following allocation may cause GC which may change the number of subclasses
    data.buffer = rb_ary_new_capa(data.count);
    data.maxcount = data.count;
    data.count = 0;

    size_t gc_count = rb_gc_count();

    // enumerate subclasses
    rb_class_foreach_subclass(klass, class_descendants_recursive, (VALUE) &data);

    if (gc_count != rb_gc_count()) {
        rb_bug("GC must not occur during the subclass iteration of Class#descendants");
    }

    return data.buffer;
}

/*
 *  call-seq:
 *     subclasses -> array
 *
 *  Returns an array of classes where the receiver is the
 *  direct superclass of the class, excluding singleton classes.
 *  The order of the returned array is not defined.
 *
 *     class A; end
 *     class B < A; end
 *     class C < B; end
 *     class D < A; end
 *
 *     A.subclasses        #=> [D, B]
 *     B.subclasses        #=> [C]
 *     C.subclasses        #=> []
 *
 *  Anonymous subclasses (not associated with a constant) are
 *  returned, too:
 *
 *     c = Class.new(A)
 *     A.subclasses        # => [#<Class:0x00007f003c77bd78>, D, B]
 *
 *  Note that the parent does not hold references to subclasses
 *  and doesn't prevent them from being garbage collected. This
 *  means that the subclass might disappear when all references
 *  to it are dropped:
 *
 *     # drop the reference to subclass, it can be garbage-collected now
 *     c = nil
 *
 *     A.subclasses
 *     # It can be
 *     #  => [#<Class:0x00007f003c77bd78>, D, B]
 *     # ...or just
 *     #  => [D, B]
 *     # ...depending on whether garbage collector was run
 */

VALUE
rb_class_subclasses(VALUE klass)
{
    return class_descendants(klass, true);
}

struct descendants_traverse_data
{
    VALUE buffer;
    long count;
    long maxcount;
    st_table *visited;
};

static void module_descendants_recursive(VALUE entry, VALUE v);

static void
module_descendants_add(VALUE klass, struct descendants_traverse_data *data)
{
    // skip entries beyond the estimation to keep the enumeration pass allocation-free
    if (data->buffer && data->count >= data->maxcount) return;

    if (st_insert(data->visited, (st_data_t)klass, 1)) return; // already visited

    if (data->buffer) {
        // assumes that this does not cause GC as long as the length does not exceed the capacity
        rb_ary_push(data->buffer, klass);
    }
    data->count++;
    rb_class_foreach_subclass(klass, module_descendants_recursive, (VALUE)data);
}

// an include done in another box is not in the ancestors here if the includer
// has a classext per box, e.g. a module included into a builtin class
static bool
iclass_in_ancestors_p(VALUE iclass, VALUE includer)
{
    for (VALUE p = includer; p; p = RCLASS_SUPER(p)) {
        if (p == iclass) return true;
    }
    return false;
}

static void
module_descendants_recursive(VALUE entry, VALUE v)
{
    struct descendants_traverse_data *data = (struct descendants_traverse_data *)v;

    if (rb_objspace_garbage_object_p(entry)) return;

    if (RB_TYPE_P(entry, T_ICLASS)) {
        // resolve the ICLASS to the including class or module;
        // refinement ICLASSes have no includer
        VALUE includer = RCLASS_INCLUDER(entry);
        while (includer && RB_TYPE_P(includer, T_ICLASS)) {
            includer = RCLASS_INCLUDER(includer);
        }
        if (!includer || UNDEF_P(includer)) return;
        if (rb_objspace_garbage_object_p(includer)) return;
        if (RCLASS_SINGLETON_P(includer)) return; // e.g. Object#extend
        if (!iclass_in_ancestors_p(entry, includer)) return;
        module_descendants_add(includer, data);
    }
    else {
        if (RCLASS_SINGLETON_P(entry)) return;
        module_descendants_add(entry, data);
    }
}

/*
 *  call-seq:
 *     descendants -> array
 *
 *  Returns an array of classes and modules that have +self+ as an ancestor.
 *  Singleton classes and refinements are not included.
 *  The order of the returned array is not defined.
 *
 *     module A; end
 *     module B; include A; end
 *     class C; include B; end
 *     class D < C; end
 *
 *     A.descendants    #=> [B, C, D]
 *     B.descendants    #=> [C, D]
 *     C.descendants    #=> [D]
 *
 *  Note that +self+ does not hold references to its descendants;
 *  Thus even though all references to a module are dropped,
 *  the module may be reported as a descendant, depending on garbage collection.
 */

VALUE
rb_mod_descendants(VALUE mod)
{
    struct descendants_traverse_data data = { Qfalse, 0, -1, NULL };

    // estimate the count of descendants
    data.visited = st_init_numtable();
    st_insert(data.visited, (st_data_t)mod, 1); // exclude the receiver
    rb_class_foreach_subclass(mod, module_descendants_recursive, (VALUE)&data);
    st_free_table(data.visited);

    // the following allocation may cause GC which may change the number of descendants
    data.buffer = rb_ary_new_capa(data.count);
    data.maxcount = data.count;
    data.count = 0;
    // pre-sized so that st_insert() does not cause GC during the enumeration
    data.visited = st_init_numtable_with_size(data.maxcount + 1);
    st_insert(data.visited, (st_data_t)mod, 1); // exclude the receiver

    size_t gc_count = rb_gc_count();

    rb_class_foreach_subclass(mod, module_descendants_recursive, (VALUE)&data);

    if (gc_count != rb_gc_count()) {
        rb_bug("GC must not occur during the subclass iteration of Module#descendants");
    }
    st_free_table(data.visited);

    return data.buffer;
}

/*
 *  call-seq:
 *     attached_object -> object
 *
 *  Returns the object for which the receiver is the singleton class.
 *
 *  Raises an TypeError if the class is not a singleton class.
 *
 *  Raises a Ractor::IsolationError if the attached object is not shareable and
 *  belongs to another Ractor.
 *
 *     class Foo; end
 *
 *     Foo.singleton_class.attached_object        #=> Foo
 *     Foo.attached_object                        #=> TypeError: `Foo' is not a singleton class
 *     Foo.new.singleton_class.attached_object    #=> #<Foo:0x000000010491a370>
 *     TrueClass.attached_object                  #=> TypeError: `TrueClass' is not a singleton class
 *     NilClass.attached_object                   #=> TypeError: `NilClass' is not a singleton class
 */

VALUE
rb_class_attached_object(VALUE klass)
{
    if (!RCLASS_SINGLETON_P(klass)) {
        rb_raise(rb_eTypeError, "'%"PRIsVALUE"' is not a singleton class", klass);
    }

    const VALUE obj = RCLASS_ATTACHED_OBJECT(klass);

    /* A singleton class is shareable whatever it is attached to, so another Ractor can
     * hold one attached to an unshareable object.  Returning it would share it. */
    if (rb_objspace_foreign_object_p(obj) && !RB_OBJ_SHAREABLE_P(obj)) {
        /* No klass in the message: naming a singleton class inspects the very object we
         * must not touch from here. */
        rb_raise(rb_eRactorIsolationError,
                 "can not get an unshareable attached object from another Ractor");
    }

    return obj;
}

static void
ins_methods_push(st_data_t name, st_data_t ary)
{
    rb_ary_push((VALUE)ary, ID2SYM((ID)name));
}

static int
ins_methods_i(st_data_t name, st_data_t type, st_data_t ary)
{
    switch ((rb_method_visibility_t)type) {
      case METHOD_VISI_UNDEF:
      case METHOD_VISI_PRIVATE:
        break;
      default: /* everything but private */
        ins_methods_push(name, ary);
        break;
    }
    return ST_CONTINUE;
}

static int
ins_methods_type_i(st_data_t name, st_data_t type, st_data_t ary, rb_method_visibility_t visi)
{
    if ((rb_method_visibility_t)type == visi) {
        ins_methods_push(name, ary);
    }
    return ST_CONTINUE;
}

static int
ins_methods_prot_i(st_data_t name, st_data_t type, st_data_t ary)
{
    return ins_methods_type_i(name, type, ary, METHOD_VISI_PROTECTED);
}

static int
ins_methods_priv_i(st_data_t name, st_data_t type, st_data_t ary)
{
    return ins_methods_type_i(name, type, ary, METHOD_VISI_PRIVATE);
}

static int
ins_methods_pub_i(st_data_t name, st_data_t type, st_data_t ary)
{
    return ins_methods_type_i(name, type, ary, METHOD_VISI_PUBLIC);
}

static int
ins_methods_undef_i(st_data_t name, st_data_t type, st_data_t ary)
{
    return ins_methods_type_i(name, type, ary, METHOD_VISI_UNDEF);
}

struct method_entry_arg {
    st_table *list;
    int recur;
};

static enum rb_id_table_iterator_result
method_entry_i(ID key, VALUE value, void *data)
{
    const rb_method_entry_t *me = (const rb_method_entry_t *)value;
    struct method_entry_arg *arg = (struct method_entry_arg *)data;
    rb_method_visibility_t type;

    if (me->def->type == VM_METHOD_TYPE_REFINED) {
        VALUE owner = me->owner;
        me = rb_resolve_refined_method(Qnil, me);
        if (!me) return ID_TABLE_CONTINUE;
        if (!arg->recur && me->owner != owner) return ID_TABLE_CONTINUE;
    }
    if (!st_is_member(arg->list, key)) {
        if (UNDEFINED_METHOD_ENTRY_P(me)) {
            type = METHOD_VISI_UNDEF; /* none */
        }
        else {
            type = METHOD_ENTRY_VISI(me);
            RUBY_ASSERT(type != METHOD_VISI_UNDEF);
        }
        st_add_direct(arg->list, key, (st_data_t)type);
    }
    return ID_TABLE_CONTINUE;
}

static void
add_instance_method_list(VALUE mod, struct method_entry_arg *me_arg)
{
    struct rb_id_table *m_tbl = RCLASS_M_TBL(mod);
    if (!m_tbl) return;
    rb_id_table_foreach(m_tbl, method_entry_i, me_arg);
}

static bool
particular_class_p(VALUE mod)
{
    if (!mod) return false;
    if (RCLASS_SINGLETON_P(mod)) return true;
    if (BUILTIN_TYPE(mod) == T_ICLASS) return true;
    return false;
}

static VALUE
class_instance_method_list(int argc, const VALUE *argv, VALUE mod, int obj, int (*func) (st_data_t, st_data_t, st_data_t))
{
    VALUE ary;
    int recur = TRUE, prepended = 0;
    struct method_entry_arg me_arg;

    if (rb_check_arity(argc, 0, 1)) recur = RTEST(argv[0]);

    me_arg.list = st_init_numtable();
    me_arg.recur = recur;

    if (obj) {
        for (; particular_class_p(mod); mod = RCLASS_SUPER(mod)) {
            add_instance_method_list(mod, &me_arg);
        }
    }

    if (!recur && RCLASS_ORIGIN(mod) != mod) {
        mod = RCLASS_ORIGIN(mod);
        prepended = 1;
    }

    for (; mod; mod = RCLASS_SUPER(mod)) {
        add_instance_method_list(mod, &me_arg);
        if (BUILTIN_TYPE(mod) == T_ICLASS && !prepended) continue;
        if (!recur) break;
    }
    ary = rb_ary_new2(me_arg.list->num_entries);
    st_foreach(me_arg.list, func, ary);
    st_free_table(me_arg.list);

    return ary;
}

/*
 *  call-seq:
 *     mod.instance_methods(include_super=true)   -> array
 *
 *  Returns an array containing the names of the public and protected instance
 *  methods in the receiver. For a module, these are the public and protected methods;
 *  for a class, they are the instance (not singleton) methods. If the optional
 *  parameter is <code>false</code>, the methods of any ancestors are not included.
 *
 *     module A
 *       def method1()  end
 *     end
 *     class B
 *       include A
 *       def method2()  end
 *     end
 *     class C < B
 *       def method3()  end
 *     end
 *
 *     A.instance_methods(false)                   #=> [:method1]
 *     B.instance_methods(false)                   #=> [:method2]
 *     B.instance_methods(true).include?(:method1) #=> true
 *     C.instance_methods(false)                   #=> [:method3]
 *     C.instance_methods.include?(:method2)       #=> true
 *
 *  Note that method visibility changes in the current class, as well as aliases,
 *  are considered as methods of the current class by this method:
 *
 *     class C < B
 *       alias method4 method2
 *       protected :method2
 *     end
 *     C.instance_methods(false).sort               #=> [:method2, :method3, :method4]
 */

VALUE
rb_class_instance_methods(int argc, const VALUE *argv, VALUE mod)
{
    return class_instance_method_list(argc, argv, mod, 0, ins_methods_i);
}

/*
 *  call-seq:
 *     mod.protected_instance_methods(include_super=true)   -> array
 *
 *  Returns a list of the protected instance methods defined in
 *  <i>mod</i>. If the optional parameter is <code>false</code>, the
 *  methods of any ancestors are not included.
 */

VALUE
rb_class_protected_instance_methods(int argc, const VALUE *argv, VALUE mod)
{
    return class_instance_method_list(argc, argv, mod, 0, ins_methods_prot_i);
}

/*
 *  call-seq:
 *     mod.private_instance_methods(include_super=true)    -> array
 *
 *  Returns a list of the private instance methods defined in
 *  <i>mod</i>. If the optional parameter is <code>false</code>, the
 *  methods of any ancestors are not included.
 *
 *     module Mod
 *       def method1()  end
 *       private :method1
 *       def method2()  end
 *     end
 *     Mod.instance_methods           #=> [:method2]
 *     Mod.private_instance_methods   #=> [:method1]
 */

VALUE
rb_class_private_instance_methods(int argc, const VALUE *argv, VALUE mod)
{
    return class_instance_method_list(argc, argv, mod, 0, ins_methods_priv_i);
}

/*
 *  call-seq:
 *     mod.public_instance_methods(include_super=true)   -> array
 *
 *  Returns a list of the public instance methods defined in <i>mod</i>.
 *  If the optional parameter is <code>false</code>, the methods of
 *  any ancestors are not included.
 */

VALUE
rb_class_public_instance_methods(int argc, const VALUE *argv, VALUE mod)
{
    return class_instance_method_list(argc, argv, mod, 0, ins_methods_pub_i);
}

/*
 *  call-seq:
 *     mod.undefined_instance_methods   -> array
 *
 *  Returns a list of the undefined instance methods defined in <i>mod</i>.
 *  The undefined methods of any ancestors are not included.
 */

VALUE
rb_class_undefined_instance_methods(VALUE mod)
{
    VALUE include_super = Qfalse;
    return class_instance_method_list(1, &include_super, mod, 0, ins_methods_undef_i);
}

/*
 *  call-seq:
 *     obj.methods(regular=true)    -> array
 *
 *  Returns a list of the names of public and protected methods of
 *  <i>obj</i>. This will include all the methods accessible in
 *  <i>obj</i>'s ancestors.
 *  If the optional parameter is <code>false</code>, it
 *  returns an array of <i>obj</i>'s public and protected singleton methods,
 *  the array will not include methods in modules included in <i>obj</i>.
 *
 *     class Klass
 *       def klass_method()
 *       end
 *     end
 *     k = Klass.new
 *     k.methods[0..9]    #=> [:klass_method, :nil?, :===,
 *                        #    :==~, :!, :eql?
 *                        #    :hash, :<=>, :class, :singleton_class]
 *     k.methods.length   #=> 56
 *
 *     k.methods(false)   #=> []
 *     def k.singleton_method; end
 *     k.methods(false)   #=> [:singleton_method]
 *
 *     module M123; def m123; end end
 *     k.extend M123
 *     k.methods(false)   #=> [:singleton_method]
 */

VALUE
rb_obj_methods(int argc, const VALUE *argv, VALUE obj)
{
    rb_check_arity(argc, 0, 1);
    if (argc > 0 && !RTEST(argv[0])) {
        return rb_obj_singleton_methods(argc, argv, obj);
    }
    return class_instance_method_list(argc, argv, CLASS_OF(obj), 1, ins_methods_i);
}

/*
 *  call-seq:
 *     obj.protected_methods(all=true)   -> array
 *
 *  Returns the list of protected methods accessible to <i>obj</i>. If
 *  the <i>all</i> parameter is set to <code>false</code>, only those methods
 *  in the receiver will be listed.
 */

VALUE
rb_obj_protected_methods(int argc, const VALUE *argv, VALUE obj)
{
    return class_instance_method_list(argc, argv, CLASS_OF(obj), 1, ins_methods_prot_i);
}

/*
 *  call-seq:
 *     obj.private_methods(all=true)   -> array
 *
 *  Returns the list of private methods accessible to <i>obj</i>. If
 *  the <i>all</i> parameter is set to <code>false</code>, only those methods
 *  in the receiver will be listed.
 */

VALUE
rb_obj_private_methods(int argc, const VALUE *argv, VALUE obj)
{
    return class_instance_method_list(argc, argv, CLASS_OF(obj), 1, ins_methods_priv_i);
}

/*
 *  call-seq:
 *     obj.public_methods(all=true)   -> array
 *
 *  Returns the list of public methods accessible to <i>obj</i>. If
 *  the <i>all</i> parameter is set to <code>false</code>, only those methods
 *  in the receiver will be listed.
 */

VALUE
rb_obj_public_methods(int argc, const VALUE *argv, VALUE obj)
{
    return class_instance_method_list(argc, argv, CLASS_OF(obj), 1, ins_methods_pub_i);
}

/*
 *  call-seq:
 *     obj.singleton_methods(all=true)    -> array
 *
 *  Returns an array of the names of singleton methods for <i>obj</i>.
 *  If the optional <i>all</i> parameter is true, the list will include
 *  methods in modules included in <i>obj</i>.
 *  Only public and protected singleton methods are returned.
 *
 *     module Other
 *       def three() end
 *     end
 *
 *     class Single
 *       def Single.four() end
 *     end
 *
 *     a = Single.new
 *
 *     def a.one()
 *     end
 *
 *     class << a
 *       include Other
 *       def two()
 *       end
 *     end
 *
 *     Single.singleton_methods    #=> [:four]
 *     a.singleton_methods(false)  #=> [:two, :one]
 *     a.singleton_methods         #=> [:two, :one, :three]
 */

VALUE
rb_obj_singleton_methods(int argc, const VALUE *argv, VALUE obj)
{
    VALUE ary, klass, origin;
    struct method_entry_arg me_arg;
    struct rb_id_table *mtbl;
    int recur = TRUE;

    if (rb_check_arity(argc, 0, 1)) recur = RTEST(argv[0]);
    if (RB_TYPE_P(obj, T_CLASS) && RCLASS_SINGLETON_P(obj)) {
        rb_singleton_class(obj);
    }
    klass = CLASS_OF(obj);
    origin = RCLASS_ORIGIN(klass);
    me_arg.list = st_init_numtable();
    me_arg.recur = recur;
    if (klass && RCLASS_SINGLETON_P(klass)) {
        if ((mtbl = RCLASS_M_TBL(origin)) != 0) rb_id_table_foreach(mtbl, method_entry_i, &me_arg);
        klass = RCLASS_SUPER(klass);
    }
    if (recur) {
        while (klass && (RCLASS_SINGLETON_P(klass) || RB_TYPE_P(klass, T_ICLASS))) {
            if (klass != origin && (mtbl = RCLASS_M_TBL(klass)) != 0) rb_id_table_foreach(mtbl, method_entry_i, &me_arg);
            klass = RCLASS_SUPER(klass);
        }
    }
    ary = rb_ary_new2(me_arg.list->num_entries);
    st_foreach(me_arg.list, ins_methods_i, ary);
    st_free_table(me_arg.list);

    return ary;
}

/*!
 * \}
 */
/*!
 * \addtogroup defmethod
 * \{
 */

#ifdef rb_define_method_id
#undef rb_define_method_id
#endif
void
rb_define_method_id(VALUE klass, ID mid, VALUE (*func)(ANYARGS), int argc)
{
    rb_add_method_cfunc(klass, mid, func, argc, METHOD_VISI_PUBLIC);
}

#ifdef rb_define_method
#undef rb_define_method
#endif
void
rb_define_method(VALUE klass, const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_add_method_cfunc(klass, rb_intern(name), func, argc, METHOD_VISI_PUBLIC);
}

#ifdef rb_define_protected_method
#undef rb_define_protected_method
#endif
void
rb_define_protected_method(VALUE klass, const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_add_method_cfunc(klass, rb_intern(name), func, argc, METHOD_VISI_PROTECTED);
}

#ifdef rb_define_private_method
#undef rb_define_private_method
#endif
void
rb_define_private_method(VALUE klass, const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_add_method_cfunc(klass, rb_intern(name), func, argc, METHOD_VISI_PRIVATE);
}

void
rb_undef_method(VALUE klass, const char *name)
{
    rb_add_method(klass, rb_intern(name), VM_METHOD_TYPE_UNDEF, 0, METHOD_VISI_UNDEF);
}

static enum rb_id_table_iterator_result
undef_method_i(ID name, VALUE value, void *data)
{
    VALUE klass = (VALUE)data;
    rb_add_method(klass, name, VM_METHOD_TYPE_UNDEF, 0, METHOD_VISI_UNDEF);
    return ID_TABLE_CONTINUE;
}

void
rb_undef_methods_from(VALUE klass, VALUE super)
{
    struct rb_id_table *mtbl = RCLASS_M_TBL(super);
    if (mtbl) {
        rb_id_table_foreach(mtbl, undef_method_i, (void *)klass);
    }
}

/*!
 * \}
 */
/*!
 * \addtogroup class
 * \{
 */

static inline VALUE
special_singleton_class_of(VALUE obj)
{
    switch (obj) {
      case Qnil:   return rb_cNilClass;
      case Qfalse: return rb_cFalseClass;
      case Qtrue:  return rb_cTrueClass;
      default:     return Qnil;
    }
}

VALUE
rb_special_singleton_class(VALUE obj)
{
    return special_singleton_class_of(obj);
}

/**
 * @internal
 * Returns the singleton class of `obj`. Creates it if necessary.
 * If `extend_with` isn't 0, also includes that module into the singleton class.
 *
 * @note DO NOT expose the returned singleton class to
 *       outside of class.c.
 *       Use @ref rb_singleton_class instead for
 *       consistency of the metaclass hierarchy.
 */
static VALUE
singleton_class_of(const VALUE obj, bool ensure_eigenclass, VALUE extend_with)
{
    VALUE klass;
    bool extend_fastpath = false;
    const int obj_type = TYPE(obj);

    switch (obj_type) {
      case T_FIXNUM:
      case T_BIGNUM:
      case T_FLOAT:
      case T_SYMBOL:
        rb_raise(rb_eTypeError, "can't define singleton");

      case T_FALSE:
      case T_TRUE:
      case T_NIL:
        klass = special_singleton_class_of(obj);
        if (NIL_P(klass))
            rb_bug("unknown immediate %p", (void *)obj);
        if (extend_with) rb_include_module(klass, extend_with);
        return klass;

      case T_STRING:
        if (CHILLED_STRING_P(obj)) {
            CHILLED_STRING_MUTATED(obj);
        }
        else if (FL_TEST_RAW(obj, RSTRING_FSTR)) {
            rb_raise(rb_eTypeError, "can't define singleton");
        }
    }

    bool needs_lock = rb_multi_ractor_p() && rb_ractor_shareable_p(obj);
    unsigned int lev;
    if (needs_lock) {
        RB_VM_LOCK_ENTER_LEV(&lev);
    }
    {
        klass = METACLASS_OF(obj);
        if (!(RCLASS_SINGLETON_P(klass) &&
            RCLASS_ATTACHED_OBJECT(klass) == obj)) {
            // Gates for extend_fastpath; see below. Scope down to non-class
            // objects and avoid ractor race conditions with !needs_lock.
            if (!needs_lock && extend_with && obj_type != T_CLASS) {
                klass = make_singleton_class_unattached(obj);
                extend_fastpath = true;
            }
            else {
                klass = rb_make_metaclass(obj, klass);
            }
        }
        if (RB_OBJ_FROZEN_RAW(obj)) {
            // Freeze through rb_obj_freeze_inline so the singleton class also
            // gets a frozen shape_id, not just the FL_FREEZE flag.
            rb_obj_freeze_inline(klass);
        }
        if (ensure_eigenclass && obj_type == T_CLASS) {
            /* ensures an exposed class belongs to its own eigenclass */
            (void)ENSURE_EIGENCLASS(klass);
        }
    }
    if (needs_lock) {
        RB_VM_LOCK_LEAVE_LEV(&lev);
    }
    if (extend_fastpath) {
        // This is extend_fastpath for [Bug #22465].
        //
        // If we implement the include part of extend the same as a plain
        // include, then we trigger the tree invalidation path for CMEs. It
        // invalidates, for each overridden method in the module, the method
        // entry found at a higher point in the ancestry tree than the included
        // module. For `{}.extend(m)`, that's entries such as Hash#fetch. Call
        // sites and JIT code that never see the extended object still take a
        // cache miss or get invalidated.
        //
        // In case we (extend) are the ones freshly making a singleton class,
        // it's correct to avoid any method invalidation by tweaking the order
        // of operations. We create an unattached singleton class, do the
        // include on the singleton class, then attach the singleton class to
        // the object. Before attaching, the singleton class is unreachable, so
        // no method lookup could've gone through it -- nothing to invalidate.
        // (Sites cached on the old RBASIC_CLASS of the object will naturally
        // miss.)
        //
        // If the include raises, the singleton class is dropped without ever
        // being attached.
        include_module(klass, extend_with, /*extend_fastpath=*/true);
        attach_singleton_class(obj, klass);
    }
    else if (extend_with) {
        rb_include_module(klass, extend_with);
    }

    return klass;
}

#if RUBY_VERSION_SINCE(4, 2)
RBIMPL_TODO("make rb_freeze_singleton_class internal; remove from fl_type.h")
#endif
void
rb_freeze_singleton_class(VALUE attached_object)
{
    VALUE klass;

    /* Freeze singleton classes of singleton class, as singleton class is frozen, and so on  */
    /* In each iteration, check the current object's class pointer is the singleton class of the object. */
    while ((klass = RBASIC_CLASS(attached_object)) &&
                FL_TEST_RAW(klass, FL_SINGLETON) &&
                !OBJ_FROZEN_RAW(klass) &&
                (RCLASS_ATTACHED_OBJECT(klass) == attached_object)) {
        attached_object = klass;
        OBJ_FREEZE(attached_object);
    }
}

/**
 * Returns the singleton class of `obj`, or nil if obj is not a
 * singleton object.
 *
 * @param obj an arbitrary object.
 * @return the singleton class or nil.
 */
VALUE
rb_singleton_class_get(VALUE obj)
{
    VALUE klass;

    if (SPECIAL_CONST_P(obj)) {
        return rb_special_singleton_class(obj);
    }
    klass = METACLASS_OF(obj);
    if (!RCLASS_SINGLETON_P(klass)) return Qnil;
    if (RCLASS_ATTACHED_OBJECT(klass) != obj) return Qnil;
    return klass;
}

VALUE
rb_singleton_class(VALUE obj)
{
    return singleton_class_of(obj, /*ensure_eigenclass=*/true, /*extend_with=*/0);
}

/*!
 * \}
 */

/*!
 * \addtogroup defmethod
 * \{
 */

#ifdef rb_define_singleton_method
#undef rb_define_singleton_method
#endif
void
rb_define_singleton_method(VALUE obj, const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_define_method(singleton_class_of(obj, /*ensure_eigenclass=*/false, /*extend_with=*/0), name, func, argc);
}

#ifdef rb_define_module_function
#undef rb_define_module_function
#endif
void
rb_define_module_function(VALUE module, const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_define_private_method(module, name, func, argc);
    rb_define_singleton_method(module, name, func, argc);
}

#ifdef rb_define_global_function
#undef rb_define_global_function
#endif
void
rb_define_global_function(const char *name, VALUE (*func)(ANYARGS), int argc)
{
    rb_define_module_function(rb_mKernel, name, func, argc);
}

void
rb_define_alias(VALUE klass, const char *name1, const char *name2)
{
    rb_alias(klass, rb_intern(name1), rb_intern(name2));
}

void
rb_define_attr(VALUE klass, const char *name, int read, int write)
{
    rb_attr(klass, rb_intern(name), read, write, FALSE);
}

VALUE
rb_keyword_error_new(const char *error, VALUE keys)
{
    rb_len_t i = 0, len = RARRAY_LEN(keys);
    VALUE error_message = rb_sprintf("%s keyword%.*s", error, len > 1, "s");

    if (len > 0) {
        rb_str_cat_cstr(error_message, ": ");
        while (1) {
            const VALUE k = RARRAY_AREF(keys, i);
            rb_str_append(error_message, rb_inspect(k));
            if (++i >= len) break;
            rb_str_cat_cstr(error_message, ", ");
        }
    }

    return rb_exc_new_str(rb_eArgError, error_message);
}

NORETURN(static void rb_keyword_error(const char *error, VALUE keys));
static void
rb_keyword_error(const char *error, VALUE keys)
{
    rb_exc_raise(rb_keyword_error_new(error, keys));
}

NORETURN(static void unknown_keyword_error(VALUE hash, const ID *table, int keywords));
static void
unknown_keyword_error(VALUE hash, const ID *table, int keywords)
{
    int i;
    for (i = 0; i < keywords; i++) {
        st_data_t key = ID2SYM(table[i]);
        rb_hash_stlike_delete(hash, &key, NULL);
    }
    rb_keyword_error("unknown", rb_hash_keys(hash));
}


static int
separate_symbol(st_data_t key, st_data_t value, st_data_t arg)
{
    VALUE *kwdhash = (VALUE *)arg;
    if (!SYMBOL_P(key)) kwdhash++;
    if (!*kwdhash) *kwdhash = rb_hash_new();
    rb_hash_aset(*kwdhash, (VALUE)key, (VALUE)value);
    return ST_CONTINUE;
}

VALUE
rb_extract_keywords(VALUE *orighash)
{
    VALUE parthash[2] = {0, 0};
    VALUE hash = *orighash;

    if (RHASH_EMPTY_P(hash)) {
        *orighash = 0;
        return hash;
    }
    rb_hash_foreach(hash, separate_symbol, (st_data_t)&parthash);
    *orighash = parthash[1];
    if (parthash[1] && RBASIC_CLASS(hash) != rb_cHash) {
        RBASIC_SET_CLASS(parthash[1], RBASIC_CLASS(hash));
    }
    return parthash[0];
}

int
rb_get_kwargs(VALUE keyword_hash, const ID *table, int required, int optional, VALUE *values)
{
    int i = 0, j;
    int rest = 0;
    VALUE missing = Qnil;
    st_data_t key;

#define extract_kwarg(keyword, val) \
    (key = (st_data_t)(keyword), values ? \
     (rb_hash_stlike_delete(keyword_hash, &key, &(val)) || ((val) = Qundef, 0)) : \
     rb_hash_stlike_lookup(keyword_hash, key, NULL))

    if (NIL_P(keyword_hash)) keyword_hash = 0;

    if (optional < 0) {
        rest = 1;
        optional = -1-optional;
    }
    if (required) {
        for (; i < required; i++) {
            VALUE keyword = ID2SYM(table[i]);
            if (keyword_hash) {
                if (extract_kwarg(keyword, values[i])) {
                    continue;
                }
            }
            if (NIL_P(missing)) missing = rb_ary_hidden_new(1);
            rb_ary_push(missing, keyword);
        }
        if (!NIL_P(missing)) {
            rb_keyword_error("missing", missing);
        }
    }
    j = i;
    if (optional && keyword_hash) {
        for (i = 0; i < optional; i++) {
            if (extract_kwarg(ID2SYM(table[required+i]), values[required+i])) {
                j++;
            }
        }
    }
    if (!rest && keyword_hash) {
        if (RHASH_SIZE(keyword_hash) > (unsigned int)(values ? 0 : j)) {
            unknown_keyword_error(keyword_hash, table, required+optional);
        }
    }
    if (values && !keyword_hash) {
        for (i = 0; i < required + optional; i++) {
            values[i] = Qundef;
        }
    }
    return j;
#undef extract_kwarg
}

struct rb_scan_args_t {
    int kw_flag;
    int n_lead;
    int n_opt;
    int n_trail;
    bool f_var;
    bool f_hash;
    bool f_block;
};

static void
rb_scan_args_parse(int kw_flag, const char *fmt, struct rb_scan_args_t *arg)
{
    const char *p = fmt;

    memset(arg, 0, sizeof(*arg));
    arg->kw_flag = kw_flag;

    if (ISDIGIT(*p)) {
        arg->n_lead = *p - '0';
        p++;
        if (ISDIGIT(*p)) {
            arg->n_opt = *p - '0';
            p++;
        }
    }
    if (*p == '*') {
        arg->f_var = 1;
        p++;
    }
    if (ISDIGIT(*p)) {
        arg->n_trail = *p - '0';
        p++;
    }
    if (*p == ':') {
        arg->f_hash = 1;
        p++;
    }
    if (*p == '&') {
        arg->f_block = 1;
        p++;
    }
    if (*p != '\0') {
        rb_fatal("bad scan arg format: %s", fmt);
    }
}

static int
rb_scan_args_assign(const struct rb_scan_args_t *arg, int argc, const VALUE *const argv, va_list vargs)
{
    int i, argi = 0;
    VALUE *var, hash = Qnil;
#define rb_scan_args_next_param() va_arg(vargs, VALUE *)
    const int kw_flag = arg->kw_flag;
    const int n_lead = arg->n_lead;
    const int n_opt = arg->n_opt;
    const int n_trail = arg->n_trail;
    const int n_mand = n_lead + n_trail;
    const bool f_var = arg->f_var;
    const bool f_hash = arg->f_hash;
    const bool f_block = arg->f_block;

    /* capture an option hash - phase 1: pop from the argv */
    if (f_hash && argc > 0) {
        VALUE last = argv[argc - 1];
        if (rb_scan_args_keyword_p(kw_flag, last)) {
            hash = rb_hash_dup(last);
            argc--;
        }
    }

    if (argc < n_mand) {
        goto argc_error;
    }

    /* capture leading mandatory arguments */
    for (i = 0; i < n_lead; i++) {
        var = rb_scan_args_next_param();
        if (var) *var = argv[argi];
        argi++;
    }
    /* capture optional arguments */
    for (i = 0; i < n_opt; i++) {
        var = rb_scan_args_next_param();
        if (argi < argc - n_trail) {
            if (var) *var = argv[argi];
            argi++;
        }
        else {
            if (var) *var = Qnil;
        }
    }
    /* capture variable length arguments */
    if (f_var) {
        int n_var = argc - argi - n_trail;

        var = rb_scan_args_next_param();
        if (0 < n_var) {
            if (var) *var = rb_ary_new_from_values(n_var, &argv[argi]);
            argi += n_var;
        }
        else {
            if (var) *var = rb_ary_new();
        }
    }
    /* capture trailing mandatory arguments */
    for (i = 0; i < n_trail; i++) {
        var = rb_scan_args_next_param();
        if (var) *var = argv[argi];
        argi++;
    }
    /* capture an option hash - phase 2: assignment */
    if (f_hash) {
        var = rb_scan_args_next_param();
        if (var) *var = hash;
    }
    /* capture iterator block */
    if (f_block) {
        var = rb_scan_args_next_param();
        if (rb_block_given_p()) {
            *var = rb_block_proc();
        }
        else {
            *var = Qnil;
        }
    }

    if (argi == argc) {
        return argc;
    }

  argc_error:
    return -(argc + 1);
#undef rb_scan_args_next_param
}

static int
rb_scan_args_result(const struct rb_scan_args_t *const arg, int argc)
{
    const int n_lead = arg->n_lead;
    const int n_opt = arg->n_opt;
    const int n_trail = arg->n_trail;
    const int n_mand = n_lead + n_trail;
    const bool f_var = arg->f_var;

    if (argc >= 0) {
        return argc;
    }

    argc = -argc - 1;
    rb_error_arity(argc, n_mand, f_var ? UNLIMITED_ARGUMENTS : n_mand + n_opt);
    UNREACHABLE_RETURN(-1);
}

#undef rb_scan_args
int
rb_scan_args(int argc, const VALUE *argv, const char *fmt, ...)
{
    va_list vargs;
    struct rb_scan_args_t arg;
    rb_scan_args_parse(RB_SCAN_ARGS_PASS_CALLED_KEYWORDS, fmt, &arg);
    va_start(vargs,fmt);
    argc = rb_scan_args_assign(&arg, argc, argv, vargs);
    va_end(vargs);
    return rb_scan_args_result(&arg, argc);
}

#undef rb_scan_args_kw
int
rb_scan_args_kw(int kw_flag, int argc, const VALUE *argv, const char *fmt, ...)
{
    va_list vargs;
    struct rb_scan_args_t arg;
    rb_scan_args_parse(kw_flag, fmt, &arg);
    va_start(vargs,fmt);
    argc = rb_scan_args_assign(&arg, argc, argv, vargs);
    va_end(vargs);
    return rb_scan_args_result(&arg, argc);
}

/*!
 * \}
 */
